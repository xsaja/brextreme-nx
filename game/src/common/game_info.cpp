#include "app/app.h"
#include "core/input.h"
#include "gpu/backend.h"

namespace brextreme {
void Pad(int port, input::Pad& pad);  // diagnostics.cpp: pad_script.cpp's presses, then the L3 + R3 mark
void Opened(const char* path);         // diagnostics.cpp: stage, fighter and movie lines in the log
}
#ifdef __SWITCH__
namespace menu {
void Draw(double fps);  // switch/menu.cpp: the in-game menu, L3 + R3
}
#define BREXTREME_UI menu::Draw
#else
#define BREXTREME_UI nullptr
#endif

// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"Bloody Roar Extreme",       // window and splash
    .short_title = L"Bloody Roar Extreme", // message boxes
    .name = L"BREXTREME",                 // window classes, crash dumps, handover event
    .log = "brextreme",                   // log file prefix
    .settings = "brextreme-settings.toml",  // settings file beside the exe
    .splash = L"splash",                  // optional splash.png or splash.bmp beside the exe
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xbe with its folders beside it.",
    .images = {{"default.xbe", "BREXTREME"}},  // each recompiled xbe and its exe, for title launches
    .options = {},                        // game settings kept in the settings file
    .load = nullptr,                      // reads more from the settings file's toml::table
    .save = nullptr,                      // writes more into it
    .init = nullptr,                      // after the settings load, before the window and boot
    .loaded = nullptr,                    // image in memory, before its entry point runs
    .window = nullptr,                    // the game window is up
    .message = nullptr,                   // window messages first; true takes one
    .ui = BREXTREME_UI,                   // ImGui drawing each frame
    .pad = brextreme::Pad,                // scripted test presses, none unless asked for; L3 + R3 marks the log
    .rumble = nullptr,                    // changes a rumble before it is set
    .opened = brextreme::Opened,          // stage, fighter and movie lines in the log
};
