#include "update.h"

#include <switch.h>

#include <curl/curl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "build_info.h"
#include "core/log.h"
#include "settings_file.h"

namespace update {

namespace {

constexpr const char* kLatest = "https://api.github.com/repos/xsaja/brextreme-nx/releases/latest";
constexpr const char* kAsset = "brextreme.nro";
constexpr uint64_t kLargestNro = 200ull << 20;
constexpr uint64_t kSpare = 16ull << 20;  // free space asked for beside the download

enum Ask : uint32_t { kNothing, kCheck, kDownload };

std::atomic<Stage> g_stage{Stage::Idle};
std::atomic<uint32_t> g_ask{kNothing};
std::atomic<bool> g_cancel{false}, g_force{false};
std::atomic<uint64_t> g_done{0};
std::mutex g_lock;  // g_release
release::Info g_release;
std::string g_nro;
bool g_ask_at_start = false;
Thread g_thread;

struct Sink {
    FILE* file = nullptr;
    std::string* text = nullptr;
    uint64_t bytes = 0, most = 0;
    bool full = false;  // the SD card took less than it was given
    Sha256Context sha{};
};

size_t Receive(char* p, size_t size, size_t n, void* user) {
    Sink& s = *static_cast<Sink*>(user);
    const size_t len = size * n;
    if (s.bytes + len > s.most) return 0;
    if (s.text) s.text->append(p, len);
    if (s.file && std::fwrite(p, 1, len, s.file) != len) {
        s.full = true;
        return 0;
    }
    sha256ContextUpdate(&s.sha, p, len);
    s.bytes += len;
    if (s.file) g_done.store(s.bytes, std::memory_order_relaxed);
    return len;
}

int Progress(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return g_cancel.load(std::memory_order_relaxed); }

std::string Digest(Sha256Context& c) {
    uint8_t h[SHA256_HASH_SIZE];
    sha256ContextGetHash(&c, h);
    std::string s;
    char b[3];
    for (uint8_t v : h) {
        std::snprintf(b, sizeof(b), "%02x", v);
        s += b;
    }
    return s;
}

bool Online() {
    if (R_FAILED(nifmInitialize(NifmServiceType_User))) return false;
    NifmInternetConnectionType type;
    NifmInternetConnectionStatus status;
    u32 strength = 0;
    const Result rc = nifmGetInternetConnectionStatus(&type, &strength, &status);
    nifmExit();
    return R_SUCCEEDED(rc) && status == NifmInternetConnectionStatus_Connected;
}

// sockets and curl, once: this thread is the only one that uses them
bool Network() {
    static int up = -1;
    if (up < 0) {
        const Result rc = socketInitializeDefault();
        const CURLcode c = R_SUCCEEDED(rc) ? curl_global_init(CURL_GLOBAL_DEFAULT) : CURLE_FAILED_INIT;
        up = c == CURLE_OK;
        if (!up) LOGE("update: no network (sockets 0x%X, curl %d)", unsigned(rc), int(c));
    }
    return up == 1;
}

bool Fetch(const std::string& url, Sink& sink, long seconds, std::string& error) {
    if (!Online()) return error = "the console is not connected", false;
    if (!Network()) return error = "the console's network does not start", false;
    CURL* c = curl_easy_init();
    if (!c) return error = "curl does not start", false;
    sha256ContextCreate(&sink.sha);
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_USERAGENT, "brextreme-nx");  // GitHub refuses requests without one
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);  // a release's file is a redirect to its storage
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTPS));
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS, long(CURLPROTO_HTTPS));
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    if (seconds) curl_easy_setopt(c, CURLOPT_TIMEOUT, seconds);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);  // under 1 KB/s for 30 s: given up
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Receive);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, Progress);
    const CURLcode r = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (r == CURLE_OK) return true;
    error = sink.full ? "the SD card cannot be written"
                      : std::string(curl_easy_strerror(r)) + " (HTTP " + std::to_string(code) + ")";
    return false;
}

void DoCheck() {
    g_stage = Stage::Checking;
    g_cancel = false;
    std::string text, error;
    Sink sink;
    sink.text = &text;
    sink.most = 1 << 20;
    release::Info info;
    if (!Fetch(kLatest, sink, 20, error)) {
        LOGR("update: the latest version cannot be asked for: %s", error.c_str());
        g_stage = Stage::CheckFailed;
        return;
    }
    if (!release::Parse(text, kAsset, info) || info.bytes > kLargestNro) {
        LOGR("update: GitHub's answer (%zu bytes) has no %s that can be checked", text.size(), kAsset);
        g_stage = Stage::CheckFailed;
        return;
    }
    const bool newer = release::Later(info.version, Version()) || g_force;
    LOGR("update: running %s, published %s: %s", Version(), info.version.c_str(), newer ? "offered" : "up to date");
    {
        std::lock_guard lock(g_lock);
        g_release = info;
    }
    g_stage = newer ? Stage::Available : Stage::UpToDate;
}

// what reached the SD card, read back: the published file, and an NRO
bool OnCard(const std::string& path, const std::string& sha) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> b(1 << 20);
    Sha256Context c;
    sha256ContextCreate(&c);
    bool nro = false, first = true;
    for (size_t n; (n = std::fread(b.data(), 1, b.size(), f)) > 0; first = false) {
        if (first) nro = n >= 20 && !std::memcmp(b.data() + 16, "NRO0", 4);
        sha256ContextUpdate(&c, b.data(), n);
    }
    std::fclose(f);
    return nro && Digest(c) == sha;
}

bool Install(const release::Info& info, std::string& error) {
    const std::string fresh = g_nro + ".new", old = g_nro + ".old";
    struct stat st;
    if (stat(g_nro.c_str(), &st)) return error = "the program is not at " + g_nro, false;
    struct statvfs sd;
    if (!statvfs("sdmc:/", &sd) && uint64_t(sd.f_bavail) * sd.f_frsize < info.bytes + kSpare)
        return error = "not enough free space on the SD card", false;
    Sink sink;
    sink.most = info.bytes;
    std::vector<char> buffer(512 * 1024);  // outlives the file
    sink.file = std::fopen(fresh.c_str(), "wb");
    if (!sink.file) return error = "the SD card cannot be written", false;
    std::setvbuf(sink.file, buffer.data(), _IOFBF, buffer.size());
    bool ok = Fetch(info.url, sink, 0, error);
    if (std::fclose(sink.file) && ok) ok = false, error = "the SD card cannot be written";
    if (ok && (sink.bytes != info.bytes || Digest(sink.sha) != info.sha256))
        ok = false, error = "the download is not the published file";
    if (ok && !OnCard(fresh, info.sha256)) ok = false, error = "what the SD card holds is not the published file";
    if (ok && g_cancel) ok = false, error = "cancelled";
    if (ok) {
        std::remove(old.c_str());
        if (std::rename(g_nro.c_str(), old.c_str())) {
            ok = false, error = "the installed program cannot be set aside";
        } else if (std::rename(fresh.c_str(), g_nro.c_str())) {
            ok = false, error = "the new program cannot be put in place";
            if (std::rename(old.c_str(), g_nro.c_str())) error += ", and the old one is left as " + old;
        }
    }
    if (!ok) std::remove(fresh.c_str());
    return ok;
}

void DoDownload() {
    release::Info info;
    {
        std::lock_guard lock(g_lock);
        info = g_release;
    }
    if (info.url.empty()) return;
    g_done = 0;
    g_cancel = false;
    g_stage = Stage::Downloading;
    LOGR("update: downloading %s (%llu bytes)", info.version.c_str(), (unsigned long long)info.bytes);
    std::string error;
    if (Install(info, error)) {
        LOGR("update: %s is in place, the one before kept as .old; it runs from the next start", info.version.c_str());
        g_stage = Stage::Ready;
        return;
    }
    LOGR("update: not done: %s", error.c_str());
    g_stage = g_cancel ? Stage::Available : Stage::DownloadFailed;
}

void Loop(void*) {
    const u64 start = armGetSystemTick();
    bool asked = !g_ask_at_start, cleaned = false;
    for (;;) {
        svcSleepThread(200'000'000);
        const u64 seconds = armTicksToNs(armGetSystemTick() - start) / 1'000'000'000;
        // this version has run for a while: the one before it, and an unfinished download, are not needed
        if (!cleaned && seconds >= 90 && g_stage != Stage::Downloading && g_stage != Stage::Ready) {
            cleaned = true;
            for (const char* end : {".old", ".new"})
                if (!std::remove((g_nro + end).c_str())) LOGR("update: %s%s removed", g_nro.c_str(), end);
        }
        uint32_t ask = g_ask.exchange(kNothing);
        if (ask == kNothing && !asked && seconds >= 20) ask = kCheck;
        if (ask != kNothing) asked = true;
        const Stage s = g_stage;
        if (ask == kCheck && s != Stage::Ready) DoCheck();
        if (ask == kDownload && (s == Stage::Available || s == Stage::DownloadFailed)) DoDownload();
    }
}

}  // namespace

const char* Version() { return BREXTREME_VERSION; }

void Start(const std::string& nro, bool ask, bool force) {
    g_nro = nro;
    g_ask_at_start = ask;
    g_force = force;
    // 0x3B, the game threads' own: the lowest priority a homebrew process may give (0x3D was refused on the console).
    // It sleeps nearly always, and lives as long as the process, which ends without waiting for it
    Result rc = threadCreate(&g_thread, Loop, nullptr, nullptr, 256 << 10, 0x3B, -2);
    if (R_SUCCEEDED(rc)) rc = threadStart(&g_thread);
    if (R_FAILED(rc)) {
        LOGE("update: no thread for it (0x%X)", unsigned(rc));
        g_stage = Stage::CheckFailed;
        return;
    }
    LOGR("update: ready, running %s from %s", Version(), g_nro.c_str());
}

Stage Now() { return g_stage.load(std::memory_order_acquire); }

Status Get() {
    Status s;
    s.stage = Now();
    s.done = g_done.load(std::memory_order_relaxed);
    std::lock_guard lock(g_lock);
    s.version = g_release.version;
    s.bytes = g_release.bytes;
    return s;
}

void Check() { g_ask = kCheck; }
void Download() { g_ask = kDownload; }
void Cancel() { g_cancel = true; }

}  // namespace update
