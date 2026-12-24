// menu_test (build.sh): switch/menu.cpp with a made-up host, and checks of switch/settings_file.cpp
#include <imgui.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "core/input.h"
#include "core/log.h"
#include "menu.h"
#include "settings_file.h"
#include "update.h"

namespace {

int g_failed = 0;
void Check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    g_failed += !ok;
}

update::Status g_status;
bool g_closed = false;
std::string g_out;

std::string Read(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// ImGui's triangles over a grey gradient, nearest texel: enough to look at the layout
void Render(const char* name) {
    const ImDrawData* dd = ImGui::GetDrawData();
    const int W = int(dd->DisplaySize.x), H = int(dd->DisplaySize.y);
    std::vector<uint8_t> px(size_t(W) * H * 3);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W * 3; x++) px[size_t(y) * W * 3 + x] = uint8_t(60 + 120 * y / H);
    unsigned char* tex;
    int tw, th;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&tex, &tw, &th);
    for (const ImDrawList* l : dd->CmdLists)
        for (const ImDrawCmd& c : l->CmdBuffer)
            for (unsigned i = 0; i < c.ElemCount; i += 3) {
                const ImDrawVert* v[3];
                for (int k = 0; k < 3; k++) v[k] = &l->VtxBuffer[int(l->IdxBuffer[int(c.IdxOffset + i) + k] + c.VtxOffset)];
                auto edge = [](ImVec2 a, ImVec2 b, float x, float y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
                const float area = edge(v[0]->pos, v[1]->pos, v[2]->pos.x, v[2]->pos.y);
                if (area == 0) continue;
                const int x0 = std::max(0, int(std::min({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x})));
                const int x1 = std::min(W - 1, int(std::max({v[0]->pos.x, v[1]->pos.x, v[2]->pos.x})));
                const int y0 = std::max(0, int(std::min({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y})));
                const int y1 = std::min(H - 1, int(std::max({v[0]->pos.y, v[1]->pos.y, v[2]->pos.y})));
                for (int y = y0; y <= y1; y++)
                    for (int x = x0; x <= x1; x++) {
                        const float a = edge(v[1]->pos, v[2]->pos, x + .5f, y + .5f) / area;
                        const float b = edge(v[2]->pos, v[0]->pos, x + .5f, y + .5f) / area, g = 1 - a - b;
                        // the shared edge of two triangles drawn once (roughly: enough for a look)
                        if (a < 0 || b <= 0 || g < 0) continue;
                        const float u = a * v[0]->uv.x + b * v[1]->uv.x + g * v[2]->uv.x;
                        const float w = a * v[0]->uv.y + b * v[1]->uv.y + g * v[2]->uv.y;
                        const uint8_t* t = tex + 4 * (size_t(std::clamp(int(w * th), 0, th - 1)) * tw + std::clamp(int(u * tw), 0, tw - 1));
                        auto ch = [&](int s) {
                            return a * float((v[0]->col >> s) & 255) + b * float((v[1]->col >> s) & 255) + g * float((v[2]->col >> s) & 255);
                        };
                        const float alpha = ch(24) / 255 * t[3] / 255;
                        uint8_t* p = &px[(size_t(y) * W + x) * 3];
                        for (int k = 0; k < 3; k++) p[k] = uint8_t(p[k] * (1 - alpha) + ch(8 * k) * alpha);
                    }
            }
    std::ofstream f(g_out + "/" + name + ".ppm", std::ios::binary);
    f << "P6\n" << W << " " << H << "\n255\n";
    f.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size()));
}

void Frame(ImGuiKey key = ImGuiKey_None, const char* shot = nullptr) {
    for (bool down : {true, false}) {
        if (key == ImGuiKey_None && !down) break;
        ImGuiIO& io = ImGui::GetIO();
        io.DeltaTime = 1 / 60.0f;
        if (key != ImGuiKey_None) io.AddKeyEvent(key, down);
        if (!menu::Visible()) return;
        ImGui::NewFrame();
        menu::Draw(59.94);
        ImGui::Render();
    }
    if (shot) Render(shot);
}

void Combo() {
    input::Pad p;
    p.connected = true;
    p.buttons = 0xC0;
    menu::Filter(0, p);
    Check(p.buttons == 0 && p.connected, "the game does not see L3 + R3");
}

}  // namespace

namespace logx {
void Write(Level, const char* f, ...) {
    va_list a;
    va_start(a, f);
    std::vprintf(f, a);
    std::printf("\n");
    va_end(a);
}
}  // namespace logx

namespace update {
const char* Version() { return "0.2.0"; }
Stage Now() { return g_status.stage; }
Status Get() { return g_status; }
void Check() { g_status.stage = Stage::Checking; }
void Download() { g_status.stage = Stage::Downloading; }
void Cancel() { g_status.stage = Stage::Available; }
}  // namespace update

int main(int argc, char** argv) {
    g_out = argc > 1 ? argv[1] : ".";
    // ---- the settings file
    const std::string toml = Read("switch/brextreme-settings.toml");
    using settings_file::WithValues;
    Check(WithValues(toml, {}) == toml, "no change leaves the file as it is");
    std::string t = WithValues(toml, {{"wide_view", "true"}, {"language", "\"es\""}, {"new_key", "5"}});
    Check(t.find("\nwide_view = true") != std::string::npos && t.find("\nlanguage = \"es\"") != std::string::npos &&
              t.find("\nnew_key = 5\n") != std::string::npos, "values replaced, a new key at the end");
    Check(std::count(t.begin(), t.end(), '#') == std::count(toml.begin(), toml.end(), '#'), "every comment kept");
    Check(WithValues("a = 1 # one\r\nb=\"x # y\"  # two\r\n", {{"a", "2"}, {"b", "\"z\""}}) ==
              "a = 2 # one\r\nb=\"z\"  # two\r\n", "comments beside a value, a # in a string and CRLF kept");
    Check(WithValues("a = 1\n[t]\na = 2\n", {{"a", "3"}, {"c", "4"}}) == "a = 3\nc = 4\n\n[t]\na = 2\n", "tables left alone");
    // ---- versions and GitHub's answer
    Check(release::Later("0.2.0", "0.1.0") && release::Later("v1.10.0", "1.9.2") && release::Later("1.0.1", "1.0"), "later versions");
    Check(!release::Later("0.2.0", "0.2.0") && !release::Later("0.1.0", "0.2.0") && !release::Later("nightly", "0.1") &&
              !release::Later("1.0-rc1", "0.1"), "same, older and not versions");
    release::Info info;
    if (argc > 2) {
        const std::string json = Read(argv[2]);
        Check(release::Parse(json, "brextreme.nro", info), "GitHub's own answer");
        std::printf("     %s, %llu bytes, %s\n     %s\n", info.version.c_str(), (unsigned long long)info.bytes,
                    info.sha256.c_str(), info.url.c_str());
        Check(!release::Parse(json, "other.nro", info), "a release without the program");
        Check(!release::Parse(json.substr(0, json.size() / 2), "brextreme.nro", info), "a cut answer");
    }
    Check(!release::Parse("", "x", info) && !release::Parse("{\"message\":\"rate limit\"}", "x", info) &&
              !release::Parse(std::string(5000, '['), "x", info), "answers that are not a release");

    // ---- the menu
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    for (float px : {19.0f, 22.0f, 28.0f, 33.0f, 42.0f}) io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/segoeui.ttf", px);
    io.Fonts->Build();
    io.DisplaySize = ImVec2(1280, 720);
    static bool wide = false;
    static std::string aa = "\"off\"", percent = "83", language = "\"auto\"";
    menu::Host h;
    h.file = g_out + "/settings.toml";
    std::ofstream(h.file, std::ios::binary) << toml;
    h.spanish = true;
    h.close_game = [] { g_closed = true; };
    h.settings.push_back({0, "wide_view", {"Vista 16:9", "16:9 view"},
        {"Los combates muestran más escenario a los lados, sin estirar la imagen. Si no, la imagen 4:3 se estira a toda la pantalla.", "x"},
        false, {{"false", {"No", "No"}}, {"true", {"Sí", "Yes"}}}, [] { return std::string(wide ? "true" : "false"); },
        [](const std::string& v) { wide = v == "true"; }});
    h.settings.push_back({0, "antialiasing", {"Suavizado de bordes", "Anti-aliasing"}, {"FXAA es ligero.", "x"}, false,
        {{"\"off\"", {"No", "Off"}}, {"\"fxaa\"", {"FXAA", "FXAA"}}, {"\"smaa\"", {"SMAA", "SMAA"}}},
        [] { return aa; }, [](const std::string& v) { aa = v; }});
    h.settings.push_back({0, "render_percent", {"Resolución", "Resolution"}, {"Bájala si va lento.", "x"}, false,
        {{"50", {"50 %", ""}}, {"80", {"80 %", ""}}, {"90", {"90 %", ""}}, {"100", {"100 %", ""}}},
        [] { return percent; }, [](const std::string& v) { percent = v; }});
    h.settings.push_back({1, "language", {"Idioma de la consola", "Console language"}, {"El que lee el juego al arrancar.", "x"}, true,
        {{"\"auto\"", {"Automático", "Automatic"}}, {"\"es\"", {"Español", "Español"}}},
        [] { return language; }, [](const std::string& v) { language = v; }});
    menu::Init(h);
    Check(!menu::Visible(), "nothing drawn while closed");
    Combo();
    Check(menu::Visible(), "L3 + R3 opens it");
    Frame(ImGuiKey_None, "1-imagen");
    Frame(ImGuiKey_GamepadDpadRight);
    Check(wide, "right turns the wide view on at once");
    Frame(ImGuiKey_GamepadDpadDown);
    Frame(ImGuiKey_GamepadFaceDown), Frame(ImGuiKey_GamepadFaceDown);
    Check(aa == "\"smaa\"", "A goes to the next");
    Frame(ImGuiKey_GamepadFaceDown);
    Check(aa == "\"off\"", "and round from the last");
    Frame(ImGuiKey_GamepadDpadRight);
    Frame(ImGuiKey_GamepadDpadDown), Frame(ImGuiKey_GamepadDpadLeft);
    Check(percent == "80", "a value typed in the file goes to the one below");
    Frame(ImGuiKey_GamepadR1), Frame(ImGuiKey_GamepadDpadRight);
    io.DisplaySize = ImVec2(1920, 1080);
    Frame(ImGuiKey_None, "2-juego-1080");
    io.DisplaySize = ImVec2(1280, 720);
    g_status = {update::Stage::Available, "0.3.0", 27922579, 0};
    Frame(ImGuiKey_GamepadR1, "3-disponible");
    Frame(ImGuiKey_GamepadFaceDown);
    g_status.done = 11 << 20;
    Frame(ImGuiKey_None, "4-descargando");
    g_status.stage = update::Stage::DownloadFailed;
    Frame(ImGuiKey_None, "5-fallo");
    input::Pad p;
    p.connected = true;
    p.buttons = 1;
    menu::Filter(1, p);
    Check(!p.buttons, "every pad is held while it is open");
    Frame(ImGuiKey_GamepadFaceRight);
    p.buttons = 0, p.analog[1] = 255;
    menu::Filter(0, p);
    Check(!p.analog[1], "the closing button does not reach the game");
    menu::Filter(0, p = input::Pad{.connected = true});
    p.buttons = 0x10;
    menu::Filter(0, p);
    Check(p.buttons == 0x10, "once released the game has its pad back");
    Frame(ImGuiKey_None, "6-aviso");
    const std::string saved = Read(h.file);
    Check(saved == WithValues(toml, {{"wide_view", "true"}, {"antialiasing", "\"fxaa\""}, {"render_percent", "80"}, {"language", "\"es\""}}),
          "closing saves what changed and nothing else");
    Combo();
    g_status.stage = update::Stage::Ready;
    Frame(ImGuiKey_GamepadFaceDown);
    Check(g_closed, "closes the game when the new version is ready");
    std::printf("%s\n", g_failed ? "FAILED" : "all ok");
    return g_failed != 0;
}
