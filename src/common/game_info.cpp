#include "app/app.h"
#include "core/input.h"

namespace game {
void ScriptPad(int port, input::Pad& pad);  // pad_script.cpp
bool OsdMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);  // osd.cpp
void OsdUi(double fps);
}

// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"FIFA Street 2 Remade",                // window and splash
    .short_title = L"FIFA Street 2 Remade",          // message boxes
    .name = L"FIFAStreet2",                   // window classes, crash dumps, handover event
    .log = "fifast2",                         // log file prefix
    .settings = "settings.toml",              // settings file beside the exe
    .splash = L"splash",                      // optional splash.png or splash.bmp beside the exe
    .missing = L"Put your Xbox disc image (.iso) or default.xbe and the data folder in assets.",
    .release = L"USA, NTSC-U",               // the disc the xbe came from: the message about another release
    .images = {{"default.xbe", "FIFAStreet2"}},  // each recompiled xbe and its exe, for title launches
    .options = {},                            // game settings kept in the settings file
    .load = nullptr,                          // reads more from the settings file's toml::table
    .save = nullptr,                          // writes more into it
    .init = nullptr,                          // after the settings load, before the window and boot
    .loaded = nullptr,                        // image in memory, before its entry point runs
    .window = nullptr,                        // the game window is up
    .message = game::OsdMessage,              // window messages first; true takes one: F10, the meter
    .ui = game::OsdUi,                        // ImGui drawing each frame: the meter's line
    .pad = [](int port, input::Pad& pad) {
        game::ScriptPad(port,pad);
        app::VideoPad(port,pad);
    },                   // changes a polled pad: FS2_PAD test scripts
    .rumble = nullptr,                        // changes a rumble before it is set
};
