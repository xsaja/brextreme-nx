#include "menu.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>

#include "core/input.h"
#include "core/log.h"
#include "settings_file.h"
#include "update.h"

namespace menu {

bool g_show_fps = false;

namespace {

using Clock = std::chrono::steady_clock;

Host g_host;
std::atomic<bool> g_open{false};
std::atomic<int> g_port{0};
std::atomic<int64_t> g_drawn_ms{0};  // the last frame it was drawn (or opened) in
std::atomic<bool> g_wait_release[4];

// render thread only
int g_tab = 0, g_row = 0;
std::map<std::string, std::string> g_changed;  // key, literal: not yet in the file
bool g_restart = false;                          // one of them waits for the next start
update::Stage g_seen = update::Stage::Idle;
Clock::time_point g_toast_until{};

constexpr int kTabs = 3, kUpdateTab = 2;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

const char* T(const Text& t) { return g_host.spanish ? t.es : t.en; }

void SaveChanges() {
    if (g_changed.empty()) return;
    std::string text;
    {
        std::ifstream f(g_host.file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    // a whole new file, then the swap: a power cut leaves one of the two
    const std::string fresh = g_host.file + ".new";
    bool ok;
    {
        std::ofstream f(fresh, std::ios::binary);
        f << settings_file::WithValues(text, g_changed);
        f.close();
        ok = !f.fail();
    }
    if (ok) {
        std::remove(g_host.file.c_str());  // the SD card's rename does not replace
        ok = !std::rename(fresh.c_str(), g_host.file.c_str());
    }
    for (const auto& [key, value] : g_changed)
        LOGR("menu: %s = %s%s", key.c_str(), value.c_str(), ok ? "" : " (the settings file cannot be written)");
    g_changed.clear();
}

// the choice the setting is at, -1 for a value typed in the file that is none of them
int At(const Setting& s, const std::string& now) {
    for (size_t i = 0; i < s.choices.size(); i++)
        if (s.choices[i].value == now) return int(i);
    return -1;
}

void Step(const Setting& s, int by) {
    const std::string now = s.get();
    const int n = int(s.choices.size());
    int i = At(s, now);
    if (i >= 0) {
        i = std::clamp(i + by, 0, n - 1);
    } else {  // to the nearest on that side
        const double v = std::atof(now.c_str());
        i = by > 0 ? n - 1 : 0;
        for (int k = 0; k < n; k++) {
            const double c = std::atof(s.choices[k].value.c_str());
            if (by > 0 && c > v) { i = k; break; }
            if (by < 0 && c < v) i = k;
        }
    }
    if (s.choices[i].value == now) return;
    s.set(s.choices[i].value);
    g_changed[s.key] = s.choices[i].value;
    LOGR("menu: %s set to %s", s.key, s.choices[i].value.c_str());  // places the perf lines that follow
    g_restart |= s.restart;
}

// ---- drawing: everything in 720p units from the top left, scaled to the screen

constexpr ImU32 kPanel = IM_COL32(14, 12, 16, 236), kLine = IM_COL32(255, 255, 255, 34),
                kText = IM_COL32(240, 238, 236, 255), kDim = IM_COL32(170, 165, 162, 255),
                kAccent = IM_COL32(226, 62, 40, 255), kChosen = IM_COL32(226, 62, 40, 60),
                kGood = IM_COL32(120, 210, 120, 255);

struct Pen {
    ImDrawList* d;
    float s;
    // the font made for the nearest pixel size, so text is not resampled at 720p or 1080p
    ImFont* Font(float px) const {
        ImFont* best = nullptr;
        for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
            if (!best || std::abs(f->FontSize - px) < std::abs(best->FontSize - px)) best = f;
        return best;
    }
    float Width(const char* t, float size) const {
        return Font(size * s)->CalcTextSizeA(size * s, 1e9f, 0, t).x / s;
    }
    // align: 0 from x on, 0.5 centred on it, 1 up to it
    void Text(float x, float y, float size, ImU32 col, const char* t, float align = 0, float wrap = 0) const {
        if (align) x -= Width(t, size) * align;
        d->AddText(Font(size * s), size * s, ImVec2(std::round(x * s), std::round(y * s)), col, t, nullptr, wrap * s);
    }
    void Box(float x, float y, float w, float h, ImU32 col, float round = 0) const {
        d->AddRectFilled(ImVec2(x * s, y * s), ImVec2((x + w) * s, (y + h) * s), col, round * s);
    }
    void Arrow(float x, float y, float dir, ImU32 col) const {
        d->AddTriangleFilled(ImVec2((x + 5 * dir) * s, y * s), ImVec2((x - 4 * dir) * s, (y - 7) * s),
                             ImVec2((x - 4 * dir) * s, (y + 7) * s), col);
    }
    // a button's letter in a disc and what it does; the x after it
    float Button(float x, float y, const char* letter, const char* does) const {
        d->AddCircleFilled(ImVec2((x + 11) * s, y * s), 11 * s, IM_COL32(255, 255, 255, 40));
        Text(x + 11, y - 10, 19, kText, letter, 0.5f);
        Text(x + 28, y - 10, 19, kDim, does);
        return x + 28 + Width(does, 19) + 22;
    }
};

constexpr float kX = 24, kY = 24, kW = 588, kH = 672, kPad = 24, kRowH = 44, kTop = 128;

struct Keys {
    bool up, down, left, right, ok, back, l, r;
};

Keys ReadKeys() {
    auto hit = [](ImGuiKey a, ImGuiKey b, bool repeat) {
        return ImGui::IsKeyPressed(a, repeat) || ImGui::IsKeyPressed(b, repeat);
    };
    return {hit(ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, true),
            hit(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, true),
            hit(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, true),
            hit(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, true),
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false),
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false),
            ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false),
            ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)};
}

void DrawSettings(const Pen& p, const Keys& k) {
    std::vector<const Setting*> rows;
    for (const Setting& s : g_host.settings)
        if (s.tab == g_tab) rows.push_back(&s);
    const int n = int(rows.size());
    if (!n) return;
    if (k.up) g_row = (g_row + n - 1) % n;
    if (k.down) g_row = (g_row + 1) % n;
    g_row = std::clamp(g_row, 0, n - 1);
    if (k.left) Step(*rows[g_row], -1);
    if (k.right) Step(*rows[g_row], 1);
    if (k.ok) {  // round and round
        const Setting& s = *rows[g_row];
        if (At(s, s.get()) == int(s.choices.size()) - 1) Step(s, -int(s.choices.size()));
        else Step(s, 1);
    }
    const float right = kX + kW - kPad;
    for (int i = 0; i < n; i++) {
        const Setting& s = *rows[i];
        const float y = kTop + i * kRowH, mid = y + kRowH / 2;
        const bool on = i == g_row;
        if (on) {
            p.Box(kX + 8, y + 2, kW - 16, kRowH - 4, kChosen, 6);
            p.Box(kX + 8, y + 2, 4, kRowH - 4, kAccent, 2);
        }
        std::string name = T(s.name);
        if (s.restart) name += " *";
        p.Text(kX + kPad, mid - 12, 22, kText, name.c_str());
        const std::string now = s.get();
        const int at = At(s, now);
        const char* value = at >= 0 ? T(s.choices[at].name) : now.c_str();
        p.Text(right - 95, mid - 12, 22, on ? kText : kDim, value, 0.5f);
        if (on && at != 0) p.Arrow(right - 182, mid, -1, kAccent);
        if (on && at != int(s.choices.size()) - 1) p.Arrow(right - 8, mid, 1, kAccent);
    }
    const float y = kY + kH - 172;
    p.Box(kX + kPad, y, kW - 2 * kPad, 1, kLine);
    p.Text(kX + kPad, y + 12, 19, kDim, T(rows[g_row]->help), 0, kW - 2 * kPad);
    bool restarts = g_restart;
    for (const Setting* s : rows) restarts |= s->restart;
    if (restarts)
        p.Text(kX + kPad, kY + kH - 74, 19, g_restart ? kAccent : kDim,
               T(g_restart ? Text{"* Cierra y abre el juego para aplicarlo.", "* Close and reopen the game to apply it."}
                           : Text{"* Se aplica al volver a abrir el juego.", "* Applies the next time the game starts."}));
}

void DrawUpdate(const Pen& p, const Keys& k) {
    using update::Stage;
    const update::Status u = update::Get();
    const float x = kX + kPad;
    char line[160];
    std::snprintf(line, sizeof line, T({"Versión instalada: %s", "Installed version: %s"}), update::Version());
    p.Text(x, kTop + 8, 22, kText, line);
    Text what{}, button{};
    ImU32 col = kDim;
    void (*act)() = nullptr;
    switch (u.stage) {
        case Stage::Idle:
            what = {"Busca si hay una versión nueva en GitHub.", "Looks for a new version on GitHub."};
            button = {"Buscar ahora", "Check now"}, act = update::Check;
            break;
        case Stage::Checking: what = {"Buscando...", "Checking..."}; break;
        case Stage::UpToDate:
            what = {"Tienes la última versión.", "You have the latest version."}, col = kGood;
            button = {"Buscar otra vez", "Check again"}, act = update::Check;
            break;
        case Stage::CheckFailed:
            what = {"No se ha podido consultar. Comprueba la conexión a Internet de la consola.",
                    "Could not check. Look at the console's Internet connection."};
            button = {"Reintentar", "Try again"}, act = update::Check;
            break;
        case Stage::Available:
            what = {"Hay una versión nueva: %s (%d MB). Se conservan tus partidas y ajustes.",
                    "New version available: %s (%d MB). Your saves and settings are kept."}, col = kText;
            button = {"Descargar y actualizar", "Download and update"}, act = update::Download;
            break;
        case Stage::Downloading:
            what = {"Descargando la versión %s. Puedes cerrar el menú y seguir jugando.",
                    "Downloading version %s. You can close the menu and keep playing."}, col = kText;
            button = {"Cancelar", "Cancel"}, act = update::Cancel;
            break;
        case Stage::Ready:
            what = {"La versión %s está lista. Cierra el juego y vuelve a abrirlo.",
                    "Version %s is ready. Close the game and open it again."}, col = kGood;
            button = {"Cerrar el juego", "Close the game"}, act = g_host.close_game;
            break;
        case Stage::DownloadFailed:
            what = {"No se ha podido actualizar y tu versión sigue igual. Comprueba la conexión y el espacio libre de la "
                    "tarjeta SD.",
                    "The update failed and your version is unchanged. Check the connection and the SD card's free space."};
            button = {"Reintentar", "Try again"}, act = update::Download;
            break;
    }
    std::snprintf(line, sizeof line, T(what), u.version.c_str(), int((u.bytes + (1 << 20) - 1) >> 20));
    p.Text(x, kTop + 52, 22, col, line, 0, kW - 2 * kPad);
    if (u.stage == Stage::Downloading && u.bytes) {
        const float w = kW - 2 * kPad, part = std::min(1.0f, float(double(u.done) / double(u.bytes)));
        p.Box(x, kTop + 128, w, 12, kLine, 6);
        if (part > 0.03f) p.Box(x, kTop + 128, w * part, 12, kAccent, 6);
        std::snprintf(line, sizeof line, "%.1f / %.1f MB", u.done / 1048576.0, u.bytes / 1048576.0);
        p.Text(x, kTop + 146, 19, kDim, line);
    }
    if (act) {
        const float y = kTop + 190;
        p.Box(x, y, kW - 2 * kPad, 48, kAccent, 6);
        p.Text(kX + kW / 2, y + 12, 22, kText, T(button), 0.5f);
        if (k.ok) {
            if (act == g_host.close_game) SaveChanges();
            act();
        }
    }
}

void DrawMenu(const Pen& p, double fps) {
    const Keys k = ReadKeys();
    if (k.back) {
        for (auto& w : g_wait_release) w = true;
        g_open = false;
        return;
    }
    if (k.l || k.r) {
        g_tab = (g_tab + (k.r ? 1 : kTabs - 1)) % kTabs;
        g_row = 0;
    }
    p.Box(kX, kY, kW, kH, kPanel, 12);
    p.Text(kX + kPad, kY + 16, 28, kText, "Bloody Roar Extreme");
    char line[48];
    std::snprintf(line, sizeof line, "%.0f FPS", fps);
    p.Text(kX + kW - kPad, kY + 22, 19, kDim, line, 1);

    static constexpr Text kNames[kTabs] = {{"Imagen", "Picture"}, {"Juego", "Game"}, {"Actualizar", "Update"}};
    const float w = (kW - 2 * kPad) / kTabs, y = kY + 60;
    for (int i = 0; i < kTabs; i++) {
        const float x = kX + kPad + w * i;
        p.Text(x + w / 2, y, 22, i == g_tab ? kText : kDim, T(kNames[i]), 0.5f);
        p.Box(x, y + 30, w, i == g_tab ? 3 : 1, i == g_tab ? kAccent : kLine);
        const update::Stage s = update::Now();
        if (i == kUpdateTab && (s == update::Stage::Available || s == update::Stage::Ready))
            p.d->AddCircleFilled(ImVec2((x + w - 14) * p.s, (y + 12) * p.s), 5 * p.s, kAccent);
    }
    if (g_tab == kUpdateTab) DrawUpdate(p, k);
    else DrawSettings(p, k);

    const float foot = kY + kH - 24;
    float x = p.Button(kX + kPad, foot, "A", T({"Elegir", "Select"}));
    x = p.Button(x, foot, "B", T({"Cerrar", "Close"}));
    p.Text(x, foot - 10, 19, kDim, T({"L / R  Pestaña", "L / R  Tab"}));
}

void DrawToast(const Pen& p) {
    Text what{};
    if (g_seen == update::Stage::Available) what = {"Versión nueva %s: L3 + R3 para actualizar", "New version %s: L3 + R3 to update"};
    else if (g_seen == update::Stage::Ready)
        what = {"Versión %s lista: cierra y abre el juego", "Version %s ready: close and reopen the game"};
    else if (g_seen == update::Stage::DownloadFailed)
        what = {"No se ha podido descargar la versión %s", "Version %s could not be downloaded"};
    else return;
    char line[128];
    std::snprintf(line, sizeof line, T(what), update::Get().version.c_str());
    const float w = p.Width(line, 22) + 36, x = 1280 - 24 - w;
    p.Box(x, 24, w, 44, kPanel, 8);
    p.Box(x, 24, 4, 44, kAccent, 2);
    p.Text(x + 20, 34, 22, kText, line);
}

}  // namespace

void Init(Host host) { g_host = std::move(host); }

int Port() { return g_port; }

void Filter(int port, input::Pad& pad) {
    if (port < 0 || port > 3 || !pad.connected) return;
    static std::atomic<bool> held[4];
    static std::atomic<uint32_t> marks{0};
    const bool both = (pad.buttons & 0xC0) == 0xC0;  // left thumb 0x40, right thumb 0x80
    if (both && !held[port].exchange(true)) {
        if (g_open) {
            g_open = false;
        } else {
            g_port = port;
            g_drawn_ms = NowMs();
            g_open = true;
            // the menu's opening also marks the log, for a fault too quick to photograph
            LOGR("MARK %u: menu opened (player %d)", marks.fetch_add(1) + 1, port + 1);
        }
        for (auto& w : g_wait_release) w = true;
    }
    if (!both) held[port] = false;
    // open and yet not drawn for a while: the game must not be left without controllers
    if (g_open && NowMs() - g_drawn_ms > 4000) g_open = false;
    if (!g_open) {
        if (!g_wait_release[port]) return;
        bool down = pad.buttons != 0;
        for (uint8_t a : pad.analog) down |= a != 0;
        if (!down) {
            g_wait_release[port] = false;
            return;
        }
    }
    pad = input::Pad{};
    pad.connected = true;
}

bool Visible() {
    const update::Stage s = update::Now();
    if (s != g_seen) {
        g_seen = s;
        if (s == update::Stage::Available || s == update::Stage::Ready || s == update::Stage::DownloadFailed)
            g_toast_until = Clock::now() + std::chrono::seconds(10);
    }
    if (!g_open) SaveChanges();
    return g_open || g_show_fps || Clock::now() < g_toast_until;
}

void Draw(double fps) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    Pen p{ImGui::GetForegroundDrawList(), size.y / 720.0f};
    if (g_open) {
        g_drawn_ms = NowMs();
        DrawMenu(p, fps);
        return;
    }
    if (Clock::now() < g_toast_until) DrawToast(p);
    if (g_show_fps) {
        char line[24];
        std::snprintf(line, sizeof line, "%.0f FPS", fps);
        p.Box(12, 12, p.Width(line, 19) + 16, 28, IM_COL32(0, 0, 0, 140), 5);
        p.Text(20, 16, 19, kText, line);
    }
}

}  // namespace menu
