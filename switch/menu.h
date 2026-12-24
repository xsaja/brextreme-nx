#pragma once
// The in-game menu: L3 + R3 (both stick clicks) on any pad opens and closes it over the running game, which gets
// untouched controllers meanwhile. Drawn with ImGui's draw lists by the renderer's UI pass. No console calls here, so
// tools/menu_test draws it on the PC. The idea (settings that apply at once, only what changed saved, the pads held
// until released) is ReNut's game_menu (ChanseyIsTheBest); the code is this project's own.
#include <functional>
#include <string>
#include <vector>

namespace input {
struct Pad;
}

namespace menu {

struct Text {
    const char* es;
    const char* en;
};

struct Choice {
    std::string value;  // as the settings file writes it: true, 50, "fxaa" with its quotes
    Text name;
};

struct Setting {
    int tab;  // 0 picture, 1 game
    const char* key;
    Text name, help;
    bool restart;  // read at the next start only
    std::vector<Choice> choices;
    std::function<std::string()> get;
    std::function<void(const std::string&)> set;
};

struct Host {
    std::vector<Setting> settings;
    std::string file;    // the settings file
    bool spanish;
    void (*close_game)();
};

void Init(Host host);
// input.cpp, each polled pad before the game sees it: the opening buttons, and nothing else while it is open
void Filter(int port, input::Pad& pad);
int Port();      // the pad that opened it, for its navigation
// render thread. Visible: there is something to draw this frame; without it the UI pass is skipped whole
bool Visible();
void Draw(double fps);

extern bool g_show_fps;  // the show_fps setting

}  // namespace menu
