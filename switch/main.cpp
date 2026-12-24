// The Switch host: the applet's loop, the settings and folders under sdmc:/switch/brextreme-nx, the screen size; the game is
// described by app::kGame (game/src/common/game_info.cpp). BLACK-NX-PORT's switch/main.cpp with MVP's settings
// (xbox_720p) and title mode check.
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

#include <imgui.h>
#include <toml++/toml.hpp>

#include "app/app.h"
#include "build_info.h"
#include "build_stamp.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "host.h"
#include "image_symbols.h"
#include "kernel/kernel.h"
#include "menu.h"
#include "update.h"

namespace {

constexpr const char* kDir = "sdmc:/switch/brextreme-nx";

std::atomic<uint32_t> g_surface_epoch{0};
AppletOperationMode g_op_mode = AppletOperationMode_Handheld;  // the console's real mode
std::atomic<bool> g_docked{false};  // the mode the output follows: the real one, or ReverseNX-RT's when picked
bool g_saltynx = true;              // the saltynx setting

app::Mode ScreenMode() {
    return g_docked ? app::Mode{1920, 1080} : app::Mode{1280, 720};
}

}  // namespace

namespace host {

void* Window() { return nwindowGetDefault(); }
bool Foreground() { return true; }
uint32_t SurfaceEpoch() { return g_surface_epoch; }

void WindowPixels(int& w, int& h) {
    app::Mode m = ScreenMode();
    w = int(m.width);
    h = int(m.height);
}

}  // namespace host

namespace {
// buttons_by_name in the settings file: false (default) maps the face buttons by position, true by their letter
bool g_buttons_by_name = false;
// renderer in the settings file: "deko3d" (the console's own API, the default) or "vulkan" (NVK)
std::string g_renderer = "deko3d";
// deko3d_cached_upload: the upload ring CPU cached and cleaned before each submit, instead of uncached
bool g_dk_cached_upload = true;
// texture_check_frames: a texture nobody locked is hashed whole once in this many frames, sampled in the others
uint32_t g_texture_check_frames = 8;
// profile: the sampling profiler (profiler.cpp) writes logs/prof.bin
bool g_profile = false;
// core_layout: the title thread alone on core 0, the render thread on core 1, the rest on 2 (cores.cpp)
bool g_core_layout = false;
// frame_pacing: "vsync" (default) lets the screen pace the game when vsync is on and the cap is the refresh rate;
// "timer" also sleeps the title thread to its own 60 Hz grid, as before
std::string g_frame_pacing = "vsync";
// antialiasing: deko3d's pass over each frame, "off" (default), "fxaa" or "smaa" (about 4.7 ms of GPU at 960x720)
std::atomic<int> g_antialiasing{0};
constexpr const char* kAntialiasing[] = {"off", "fxaa", "smaa"};
// sharpness: deko3d's RCAS, in %
std::atomic<uint32_t> g_sharpness{0};
std::atomic<bool> g_vibration{true};
// update_check: asks GitHub once a start for a new version; update_test (only read) offers the published one always
bool g_update_check = true, g_update_test = false;
std::atomic<bool> g_quit{false};  // the menu's "close the game"
}  // namespace

namespace host {
bool ButtonsByName() { return g_buttons_by_name; }
bool UseDeko3d() { return g_renderer == "deko3d"; }
bool DekoCachedUpload() { return g_dk_cached_upload; }
uint32_t TextureCheckFrames() { return g_texture_check_frames; }
int Antialiasing() { return g_antialiasing.load(std::memory_order_relaxed); }
float Sharpness() { return g_sharpness.load(std::memory_order_relaxed) / 100.0f; }
bool Vibration() { return g_vibration.load(std::memory_order_relaxed); }
bool CoreLayout() { return g_core_layout; }
}  // namespace host

namespace app {

namespace {

std::filesystem::path File() { return ExeDir() / kGame.settings; }

toml::table Table() {
    const Settings& s = Get();
    // display_mode, width and height mean nothing on the Switch: the screen's size is the output
    toml::table t{{"render_percent", int64_t(s.render_percent)},
                  {"fps_cap", int64_t(s.fps_cap)},
                  {"vsync", s.vsync},
                  {"xbox_720p", s.xbox_720p},
                  {"language", s.language},
                  {"anisotropic_filtering", int64_t(s.aniso)},
                  {"buttons_by_name", g_buttons_by_name},
                  {"renderer", g_renderer},
                  {"antialiasing", kAntialiasing[g_antialiasing]},
                  {"sharpness", int64_t(g_sharpness.load())},
                  {"vibration", g_vibration.load()},
                  {"show_fps", menu::g_show_fps},
                  {"update_check", g_update_check},
                  {"frame_pacing", g_frame_pacing},
                  {"deko3d_cached_upload", g_dk_cached_upload},
                  {"texture_check_frames", int64_t(g_texture_check_frames)},
                  {"state_tracking", gpu::g_track_state},
                  {"render_spin_us", int64_t(gpu::g_render_spin_us.load())},
                  {"draw_copy", gpu::g_draw_copy.load()},
                  {"wide_view", gpu::g_wide_view.load()},
                  {"saltynx", g_saltynx},
                  {"profile", g_profile},
                  {"core_layout", g_core_layout},
                  {"reuse_constants", gpu::g_reuse_constants.load()},
                  {"cpu_mhz", int64_t(host::ClockWanted("cpu"))},
                  {"gpu_mhz", int64_t(host::ClockWanted("gpu"))},
                  {"mem_mhz", int64_t(host::ClockWanted("mem"))}};
    for (const Option& o : kGame.options) {
        if (o.flag) t.insert(o.key, *o.flag);
        else t.insert(o.key, int64_t(*o.value));
    }
    if (kGame.save) kGame.save(&t);
    return t;
}

}  // namespace

// the Switch starts at the console's own pace: 30 frames a second, vsync on, the frame at the screen's height
Settings DefaultSettings() {
    Settings s;
    s.render_percent = 100;
    s.fps_cap = 60;
    s.vsync = true;
    s.xbox_720p = false;  // stock 480 Xbox until 720p is tried on this title
    s.aniso = 2;  // the ground and walls seen at an angle stay sharp further away; almost free on the GPU
    // the vertices read by the render thread from the title's memory, not copied as each draw is made: 2.1 ms a frame
    // less of the title thread on stage 4's jet side (console test 19, looked right)
    gpu::g_draw_copy = false;
    gpu::g_track_state = true;  // the render thread compares only the render states and constants written
    gpu::g_wide_view = true;  // the fights in 16:9; false stretches the 4:3 picture
    gpu::g_reuse_constants = true;  // a draw with the previous draw's constants reuses their upload
    return s;
}

Settings& Get() {
    static Settings s = DefaultSettings();
    return s;
}

void Load() {
    Settings& s = Get();
    toml::table t;
    try {
        t = toml::parse_file(File().string());
    } catch (...) {
        return;
    }
    s.render_percent = t["render_percent"].value_or(s.render_percent);
    s.fps_cap = t["fps_cap"].value_or(s.fps_cap);
    s.vsync = t["vsync"].value_or(s.vsync);
    s.xbox_720p = t["xbox_720p"].value_or(s.xbox_720p);
    s.language = t["language"].value_or(s.language);
    s.aniso = t["anisotropic_filtering"].value_or(s.aniso);
    g_buttons_by_name = t["buttons_by_name"].value_or(g_buttons_by_name);
    g_renderer = t["renderer"].value_or(g_renderer);
    if (g_renderer != "vulkan") g_renderer = "deko3d";
    g_dk_cached_upload = t["deko3d_cached_upload"].value_or(g_dk_cached_upload);
    // files from before 0.2.0 have smaa = true or false instead
    const std::string aa = t["antialiasing"].value_or(std::string(t["smaa"].value_or(false) ? "smaa" : "off"));
    g_antialiasing = aa == "smaa" ? 2 : aa == "fxaa" ? 1 : 0;
    g_sharpness = std::min<uint32_t>(t["sharpness"].value_or(g_sharpness.load()), 100);
    g_vibration = t["vibration"].value_or(g_vibration.load());
    menu::g_show_fps = t["show_fps"].value_or(menu::g_show_fps);
    g_update_check = t["update_check"].value_or(g_update_check);
    g_update_test = t["update_test"].value_or(g_update_test);
    g_frame_pacing = t["frame_pacing"].value_or(g_frame_pacing);
    if (g_frame_pacing != "timer") g_frame_pacing = "vsync";
    gpu::g_track_state = t["state_tracking"].value_or(gpu::g_track_state);
    g_texture_check_frames = std::clamp<uint32_t>(t["texture_check_frames"].value_or(g_texture_check_frames), 1, 60);
    gpu::g_render_spin_us = std::min<uint32_t>(t["render_spin_us"].value_or(gpu::g_render_spin_us.load()), 2000);
    gpu::g_draw_copy = t["draw_copy"].value_or(gpu::g_draw_copy.load());
    gpu::g_wide_view = t["wide_view"].value_or(gpu::g_wide_view.load());
    g_saltynx = t["saltynx"].value_or(g_saltynx);
    g_profile = t["profile"].value_or(g_profile);
    g_core_layout = t["core_layout"].value_or(g_core_layout);
    gpu::g_reuse_constants = t["reuse_constants"].value_or(gpu::g_reuse_constants.load());
    for (const char* c : {"cpu", "gpu", "mem"})
        host::SetClockWanted(c, t[std::string(c) + "_mhz"].value_or(host::ClockWanted(c)));
    for (const Option& o : kGame.options) {
        if (o.flag) *o.flag = t[o.key].value_or(*o.flag);
        else *o.value = t[o.key].value_or(*o.value);
    }
    if (kGame.load) kGame.load(&t);
}

void Save() {
    std::ofstream f(File());
    f << Table() << "\n";
}

void LogSettings() {
    std::ostringstream text;
    text << Table();
    std::istringstream lines(text.str());
    LOGR("Settings:");
    for (std::string line; std::getline(lines, line);)
        if (!line.empty()) LOGR("  %s", line.c_str());
}

void LogSystem() {
    std::time_t now = std::time(nullptr);
    char date[32] = {};
    std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    LOGR("%ls (%s), %s, build %s (%s), Switch", kGame.title, IMAGE_XBE, date, BREXTREME_NX_BUILD, BREXTREME_NX_STAMP);
    LOGR("Path: %s", ExeDir().c_str());
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    LOGR("Applet: %s, memory %llu MB (%llu MB used)",
         appletGetAppletType() == AppletType_Application ? "application (full memory)" : "applet",
         (unsigned long long)(total >> 20), (unsigned long long)(used >> 20));
    Mode desk = Desktop();
    LOGR("Display: %ux%u (%s)", desk.width, desk.height, g_docked ? "docked" : "handheld");
    LogSettings();
}

void ApplyDisplay() {}

Mode Desktop() { return ScreenMode(); }

Mode Output() { return Desktop(); }

std::string SystemLanguage() {
    u64 code = 0;
    if (R_FAILED(setInitialize())) return {};
    Result rc = setGetSystemLanguage(&code);
    setExit();
    if (R_FAILED(rc)) return {};
    char text[9] = {};
    std::memcpy(text, &code, 8);  // "es", "es-419", "en-US"...
    return std::string(text, 2);
}

bool Widescreen() {
    Mode m = Output();
    return m.width * 2 >= m.height * 3;  // 3:2 or wider
}

float RenderScale(uint32_t guest_height) {
    float h = Output().height * (Get().render_percent / 100.0f);
    return guest_height ? std::max(h / guest_height, 0.1f) : 1.0f;
}

float RenderScaleX(uint32_t guest_width, uint32_t guest_height) {
    const float y = RenderScale(guest_height);
    if (!guest_width || !guest_height) return y;
    const float shown = Widescreen() ? 16.0f / 9.0f : 4.0f / 3.0f;
    return y * shown / (float(guest_width) / float(guest_height));
}

std::filesystem::path ExeDir() { return std::filesystem::path(kDir); }

int Instance() { return 0; }

void* Window() { return nwindowGetDefault(); }

// no splash and no relaunch into another executable on the Switch
bool OpenSplash() { return false; }
void SplashFirstFrame() {}
void CloseSplash() {}
void OpenGameWindow(bool) {}
bool StartHandover() { return false; }
bool HandingOver() { return false; }
void FinishHandover() {}

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    // with vsync the screen already paces the game: the render thread waits for the screen's image and the title
    // thread for the frame before. A second clock beside it drifts against the refresh, and its 1 ms sleeps overshoot
    // under load: frames missed the refresh now and then, with no frame queued to hide it
    if (g_frame_pacing == "vsync" && Get().vsync && cap >= 60) cap = 0;
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
    while (clock::now() + std::chrono::milliseconds(2) < next) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    while (clock::now() < next) std::this_thread::yield();
    gpu::g_perf_idle_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - now).count());
}

}  // namespace app

namespace {

void InitUi() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.BackendPlatformName = "switch_libnx";
    // the console's own font, at the sizes the menu writes in at 720p and 1080p; ImGui's if it cannot be had
    PlFontData font = {};
    if (R_SUCCEEDED(plInitialize(PlServiceType_User)) &&
        R_SUCCEEDED(plGetSharedFontByType(&font, PlSharedFontType_Standard)) && font.address && font.size) {
        ImFontConfig cfg;
        cfg.FontDataOwnedByAtlas = false;  // the system's shared memory: pl stays open
        for (float px : {19.0f, 22.0f, 28.0f, 33.0f, 42.0f})
            io.Fonts->AddFontFromMemoryTTF(font.address, int(font.size), px, &cfg);
    } else {
        LOGR("app: no shared font for the menu, ImGui's instead");
        io.Fonts->AddFontDefault();
    }
}

// a setting's literal in the file, for the menu
std::string Flag(bool on) { return on ? "true" : "false"; }
std::string Quoted(const std::string& s) { return '"' + s + '"'; }

void InitMenu() {
    using menu::Choice;
    const std::vector<Choice> yes_no = {{"false", {"No", "No"}}, {"true", {"Sí", "Yes"}}};
    menu::Host h;
    h.file = (app::ExeDir() / app::kGame.settings).string();
    h.spanish = app::SystemLanguage() == "es";
    h.close_game = [] { g_quit = true; };
    app::Settings& s = app::Get();
    std::vector<Choice> percent, sharp;
    static const char* const kPercent[] = {"0 %", "10 %", "20 %", "30 %", "40 %", "50 %", "60 %", "70 %", "80 %", "90 %", "100 %"};
    for (int p = 5; p <= 10; p++) percent.push_back({std::to_string(p * 10), {kPercent[p], kPercent[p]}});
    for (int p = 0; p <= 10; p++)
        sharp.push_back({std::to_string(p * 10), {p ? kPercent[p] : "No", p ? kPercent[p] : "Off"}});
    auto flag = [&](int tab, const char* key, menu::Text name, menu::Text help, auto* v) {
        h.settings.push_back({tab, key, name, help, false, yes_no, [v] { return Flag(*v); },
                              [v](const std::string& t) { *v = t == "true"; }});
    };
    flag(0, "wide_view", {"Vista 16:9", "16:9 view"},
         {"Los combates muestran más escenario a los lados, sin estirar la imagen. Si no, la imagen 4:3 se estira a toda la pantalla.",
          "Fights show more of the stage to the sides, with no stretching. Off, the 4:3 picture is stretched to the screen."},
         &gpu::g_wide_view);
    h.settings.push_back({0, "antialiasing", {"Suavizado de bordes", "Anti-aliasing"},
        {"Opcional: gasta GPU, la mejora es pequeña y en la base puede bajar los FPS. Mejor apagado.",
         "Optional: it costs GPU time for a small gain, and docked it may lower the frame rate. Best left off."},
        false, {{Quoted("off"), {"No", "Off"}}, {Quoted("fxaa"), {"FXAA", "FXAA"}}, {Quoted("smaa"), {"SMAA", "SMAA"}}},
        [] { return Quoted(kAntialiasing[g_antialiasing]); },
        [](const std::string& t) { g_antialiasing = t == Quoted("smaa") ? 2 : t == Quoted("fxaa") ? 1 : 0; }});
    h.settings.push_back({0, "sharpness", {"Nitidez", "Sharpness"},
        {"Opcional (AMD RCAS): gasta GPU, la mejora es pequeña y en la base puede bajar los FPS.",
         "Optional (AMD RCAS): it costs GPU time for a small gain, and docked it may lower the frame rate."},
        false, sharp, [] { return std::to_string(g_sharpness.load()); },
        [](const std::string& t) { g_sharpness = uint32_t(std::atoi(t.c_str())); }});
    h.settings.push_back({0, "render_percent", {"Resolución", "Resolution"},
        {"Respecto a la de la pantalla: 720p en portátil y 1080p en la base. Bájala si el juego va lento.",
         "Relative to the screen's: 720p handheld, 1080p docked. Lower it if the game is slow."},
        false, percent, [&s] { return std::to_string(s.render_percent); },
        [&s](const std::string& t) { s.render_percent = uint32_t(std::atoi(t.c_str())); }});
    h.settings.push_back({0, "anisotropic_filtering", {"Filtro anisótropo", "Anisotropic filtering"},
        {"Mantiene nítido el suelo a lo lejos.", "Keeps the ground sharp further away."},
        false, {{"0", {"No", "Off"}}, {"2", {"2x", "2x"}}, {"4", {"4x", "4x"}}, {"8", {"8x", "8x"}}, {"16", {"16x", "16x"}}},
        [&s] { return std::to_string(s.aniso); }, [&s](const std::string& t) { s.aniso = uint32_t(std::atoi(t.c_str())); }});
    flag(0, "vsync", {"Sincronización vertical", "Vertical sync"},
         {"Evita que la imagen se corte.", "Keeps the picture from tearing."}, &s.vsync);
    flag(0, "show_fps", {"Mostrar FPS", "Show FPS"},
         {"Los fotogramas por segundo, en una esquina.", "The frame rate, in a corner."}, &menu::g_show_fps);

    h.settings.push_back({1, "buttons_by_name", {"Botones A B X Y", "A B X Y buttons"},
        {"Por posición: como en un mando de Xbox, el botón de abajo es A. Por letra: cada botón es el de su nombre.",
         "By position: as on an Xbox pad, the bottom button is A. By letter: each button is the one of its name."},
        false, {{"false", {"Por posición", "By position"}}, {"true", {"Por letra", "By letter"}}},
        [] { return Flag(g_buttons_by_name); }, [](const std::string& t) { g_buttons_by_name = t == "true"; }});
    flag(1, "vibration", {"Vibración", "Vibration"},
         {"La vibración de los mandos.", "The controllers' rumble."}, &g_vibration);
    h.settings.push_back({1, "language", {"Idioma de la consola", "Console language"},
        {"El que lee el juego al arrancar, como el del menú de la Xbox. El juego puede no tener textos en todos.",
         "What the game reads at start, as the Xbox dashboard's. The game may not have texts in all of them."},
        true, {{Quoted("auto"), {"Automático", "Automatic"}}, {Quoted("en"), {"English", "English"}}, {Quoted("es"), {"Español", "Español"}},
               {Quoted("fr"), {"Français", "Français"}}, {Quoted("de"), {"Deutsch", "Deutsch"}}, {Quoted("it"), {"Italiano", "Italiano"}},
               {Quoted("pt"), {"Português", "Português"}}, {Quoted("ja"), {"Japonés", "Japanese"}}},
        {}, {}});
    h.settings.push_back({1, "renderer", {"Motor gráfico", "Renderer"},
        {"deko3d es el más rápido. Prueba Vulkan solo si algo se ve mal: no tiene suavizado ni nitidez.",
         "deko3d is the fastest. Try Vulkan only if something looks wrong: it has no anti-aliasing or sharpness."},
        true, {{Quoted("deko3d"), {"deko3d", "deko3d"}}, {Quoted("vulkan"), {"Vulkan", "Vulkan"}}}, {}, {}});
    flag(1, "update_check", {"Avisar de versiones", "Update notices"},
         {"Al abrir el juego pregunta a GitHub si hay una versión nueva. Nunca descarga nada por su cuenta.",
          "Asks GitHub for a new version when the game starts. It never downloads anything by itself."}, &g_update_check);
    // the two read at the next start only: what the menu shows is what the file will say
    static std::string language = Quoted(s.language), renderer = Quoted(g_renderer);
    for (menu::Setting& m : h.settings) {
        std::string* v = !std::strcmp(m.key, "language") ? &language : !std::strcmp(m.key, "renderer") ? &renderer : nullptr;
        if (!v) continue;
        m.get = [v] { return *v; };
        m.set = [v](const std::string& t) { *v = t; };
    }
    menu::Init(std::move(h));
}

}  // namespace

// libnx calls this for any CPU exception: the report goes to the log, then the process ends, so the log's last lines
// say where. pc - main + main's ELF address (aarch64-none-elf-nm brextreme.elf) is the ELF address.
int main(int, char**);

extern "C" {
alignas(16) u8 __nx_exception_stack[0x4000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void __libnx_exception_handler(ThreadExceptionDump* ctx) {
    uintptr_t base = reinterpret_cast<uintptr_t>(kernel::g_base);
    uint64_t far = ctx->far.x;
    LOGE("crash: exception %u at pc %016llX lr %016llX sp %016llX, address %016llX", ctx->error_desc,
         (unsigned long long)ctx->pc.x, (unsigned long long)ctx->lr.x, (unsigned long long)ctx->sp.x,
         (unsigned long long)far);
    LOGE("crash: main at %p; guest base %p%s", reinterpret_cast<void*>(&main), kernel::g_base,
         base && far >= base && far < base + (1ull << 32) ? "" : " (address outside guest memory)");
    if (base && far >= base && far < base + (1ull << 32)) LOGE("crash: guest address %08X", uint32_t(far - base));
    for (int i = 0; i < 29; i += 4)
        LOGE("crash: x%-2d %016llX %016llX %016llX %016llX", i, (unsigned long long)ctx->cpu_gprs[i].x,
             (unsigned long long)ctx->cpu_gprs[i + 1].x, (unsigned long long)ctx->cpu_gprs[i + 2].x,
             (unsigned long long)ctx->cpu_gprs[i + 3].x);
    // on a guest thread: its registers and the return addresses on its stack place the guest code
    if (kernel::Thread* t = kernel::Current(); t && t->ctx) {
        LOGE("crash: on guest thread %X", t->id);
        kernel::LogGuestStack(*t->ctx, 256);
    }
    logx::Flush();
    svcExitProcess();
}
}

// the driver (Mesa) ends the process with abort() or a failed assert, not a CPU exception: say where first
extern "C" [[noreturn]] void abort() {
    LOGE("crash: abort() called from %p (main at %p)", __builtin_return_address(0), reinterpret_cast<void*>(&main));
    logx::Flush();
    std::fflush(stderr);
    svcExitProcess();
    __builtin_unreachable();
}

extern "C" [[noreturn]] void __assert_func(const char* file, int line, const char* func, const char* expr) {
    LOGE("crash: assert %s failed in %s, %s:%d", expr, func ? func : "?", file, line);
    abort();
}

namespace {

// opened from the album (applet mode) the title gets a fraction of the memory: hbmenu must run over a game
bool TitleMode() {
    AppletType t = appletGetAppletType();
    return t == AppletType_Application || t == AppletType_SystemApplication;
}

// a message to the player before the game runs: the console's error applet, then the title ends
void Fatal(const char* text) {
    LOGE("%s", text);
    logx::Flush();
    ErrorApplicationConfig c;
    errorApplicationCreate(&c, text, nullptr);
    errorApplicationShow(&c);
}

}  // namespace

int main(int argc, char** argv) {
    // an uncaught C++ exception or std::abort ends the process without a CPU exception: say so in the log first
    std::set_terminate([] {
        try {
            if (auto e = std::current_exception()) std::rethrow_exception(e);
            LOGE("crash: std::terminate (abort, no exception)");
        } catch (const std::system_error& e) {
            LOGE("crash: uncaught std::system_error %d: %s", e.code().value(), e.what());
        } catch (const std::exception& e) {
            LOGE("crash: uncaught exception: %s", e.what());
        } catch (...) {
            LOGE("crash: uncaught exception of an unknown type");
        }
        logx::Flush();
        svcExitProcess();
    });
    appletLockExit();
    g_op_mode = appletGetOperationMode();
    g_docked = g_op_mode == AppletOperationMode_Console;
    std::filesystem::create_directories(std::filesystem::path(kDir) / "logs");
    // what the driver prints goes to stderr: a file beside the logs, written as it comes
    std::freopen((std::string(kDir) + "/logs/stderr.log").c_str(), "w", stderr);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    logx::Init((app::ExeDir() / "logs").string(), app::kGame.log);
    app::Load();
    if (app::kGame.init) app::kGame.init();
    host::OverlaysEnable(g_saltynx);
    host::OverlaysInit();  // before the game: its sm session can be lent for a moment if the process has no other
    g_docked = host::OverlaysDocked(g_op_mode == AppletOperationMode_Console);
    app::LogSystem();
    host::ApplyClocks();
    if (g_profile) host::StartProfiler();
    host::PgoStart();

    if (!TitleMode()) {
        Fatal("Bloody Roar Extreme necesita el modo titulo. Abre hbmenu manteniendo R mientras inicias cualquier "
              "juego instalado y elige Bloody Roar Extreme desde ahi (no desde el album).");
        appletUnlockExit();
        return 1;
    }
    // BREXTREME: video recording (holding Capture). In title mode the game this runs over may allow it, and the
    // system then asks the title for its recording memory: without appletInitializeGamePlayRecording the console's
    // fatal module itself went down (Atmosphere report for program 0100000000000034). 96 MB of the heap go to it.
    if (appletGetAppletType() == AppletType_Application) {
        Result rc = appletInitializeGamePlayRecording();
        LOGR("app: video recording %s (0x%X)", R_SUCCEEDED(rc) ? "ready" : "not available", unsigned(rc));
    }

    app::GameFiles game;
    if (!app::FindGame(game)) {
        Fatal("Bloody Roar Extreme: no se encontraron los archivos del juego (title ID 48550001). Copia default.xbe y "
              "sus carpetas, o el .iso, en sdmc:/switch/brextreme-nx/game.");
        appletUnlockExit();
        return 1;
    }

    LOGI("app: ImGui");
    InitUi();
    InitMenu();
    LOGI("app: controllers");
    input::Init();
    LOGI("app: game window hook");
    if (app::kGame.window) app::kGame.window(nwindowGetDefault());
    LOGI("app: booting the image");
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::ExeDir() / "hdd").string())) {
        Fatal("Bloody Roar Extreme no pudo arrancar. Mira el log en sdmc:/switch/brextreme-nx/logs.");
        appletUnlockExit();
        return 1;
    }

    // where this program is, for the updater: hbmenu and sphaira pass its path
    std::string nro = argc > 0 && argv && argv[0] ? argv[0] : "";
    if (nro.size() < 4 || nro.compare(nro.size() - 4, 4, ".nro")) nro = std::string(kDir) + "/brextreme.nro";
    update::Start(nro, g_update_check, g_update_test);

    // the applet's messages (HOME, docking, exit) on this thread; the game runs on its own
    auto alive = std::chrono::steady_clock::now();
    auto mem_t = alive;
    AppletFocusState focus = appletGetFocusState();
    u64 mem_peak = 0;
    while (appletMainLoop() && !g_quit) {
        // a line every 5 seconds: a log that stops with these still coming is a hang, not an exit
        if (std::chrono::steady_clock::now() - alive > std::chrono::seconds(5)) {
            alive = std::chrono::steady_clock::now();
            LOGI("app: alive");
        }
        // BREXTREME: the HOME menu and back, so a slow stretch in the log is not taken for the game's
        if (AppletFocusState f = appletGetFocusState(); f != focus) {
            focus = f;
            LOGR("app: %s", f == AppletFocusState_InFocus ? "back in the game" : "out of focus (HOME menu or an overlay)");
        }
        // BREXTREME: the memory in use every 30 seconds, for leaks over a long session
        if (std::chrono::steady_clock::now() - mem_t > std::chrono::seconds(30)) {
            mem_t = std::chrono::steady_clock::now();
            u64 total = 0, used = 0;
            svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
            svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
            mem_peak = std::max(mem_peak, used);
            LOGR("app: memory %llu of %llu MB used (most %llu MB)", (unsigned long long)(used >> 20),
                 (unsigned long long)(total >> 20), (unsigned long long)(mem_peak >> 20));
        }
        AppletOperationMode m = appletGetOperationMode();
        if (m != g_op_mode) {
            g_op_mode = m;
            LOGR("app: console %s", m == AppletOperationMode_Console ? "docked" : "handheld");
            host::ApplyClocks();  // the system set its own for the new mode
        }
        host::WatchClocks();
        host::PgoDump(false);
        // the output follows ReverseNX-RT's pick when there is one (no event for it: asked every 100 ms)
        bool docked = host::OverlaysDocked(m == AppletOperationMode_Console);
        if (docked != g_docked) {
            g_docked = docked;
            g_surface_epoch++;
            LOGR("app: output %s%s", docked ? "docked" : "handheld",
                 docked != (m == AppletOperationMode_Console) ? " (ReverseNX-RT)" : "");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    host::PgoDump(true);
    host::RestoreClocks();
    logx::Flush();
    kernel::Shutdown(0);
    appletUnlockExit();
    return 0;
}
