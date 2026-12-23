#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace input {
struct Pad;
}

// the host side: window, settings
namespace app {

enum class DisplayMode : uint32_t { Fullscreen, Borderless, Windowed };
inline constexpr uint32_t kFpsCapRefresh = 1;  // fps_cap: just under the monitor's refresh rate

struct Settings {
    DisplayMode display_mode = DisplayMode::Borderless;
    uint32_t width = 0, height = 0;  // 0 is the desktop mode
    uint32_t render_percent = 100;   // of the output height
    uint32_t fps_cap = 60;           // 0 unlimited, kFpsCapRefresh the monitor's refresh rate
    bool vsync = true;
    bool vrr = false;                // variable refresh (G-SYNC / FreeSync): each frame up as soon as it is ready,
                                     // without waiting for the screen; vsync only counts with it off. Off by
                                     // default (27/10: black screens on 120-180 Hz monitors in the GoW with it on)
    uint32_t aniso = 0;              // 0 as the game asks
    bool interp = false;             // frame interpolation: a frame drawn halfway between each two of the game's
    uint32_t language = 1;           // Xbox XC_LANGUAGE defaults to English.
    uint32_t volume = 100;           // master volume, percent
    std::string anti_aliasing = "msaa4"; // off, smaa, msaa2, msaa4, msaa8.
    std::string upscaler = "off";    // temporal anti-aliasing: off, dlss, fsr, xess
    std::string upscaler_mode = "native";  // native (FSR / XeSS), quality, balanced, performance
    uint32_t upscaler_sharpness = 30;      // percent
    uint32_t deadzone = 0;           // sticks, percent of full tilt read as centred
    std::string game_path;           // the game's folder or disc image; empty: assets beside the exe or above it
    // the console button each pad button gives, by SDL's gamepad names, in Pad order: up down left right start back
    // left thumb right thumb, then A B X Y black white left trigger right trigger
    std::array<std::string, 16> buttons = {"dpup", "dpdown", "dpleft", "dpright", "start", "back", "leftstick",
                                           "rightstick", "a", "b", "x", "y", "rightshoulder", "leftshoulder",
                                           "lefttrigger", "righttrigger"};
    // keyboard and mouse as a controller
    bool keyboard = true;
    uint32_t keyboard_port = 1;      // the port they play on, 1 to 4, together with a pad plugged into it
    bool mouse = true;               // the mouse's buttons and its movement, which is the right stick
    uint32_t mouse_sensitivity = 50; // percent
    // the keys of each console button, in Pad order as above, then the left stick's up down left right and the right
    // stick's: names by position on a US keyboard, mouse1 to mouse5, several apart by spaces
    std::array<std::string, 24> keys = {"up", "down", "left", "right", "escape", "tab", "z", "c",
                                        "k enter mouse1", "l backspace mouse2", "j f", "i r mouse3", "e", "q",
                                        "space", "lshift", "w", "s", "a", "d", "num8", "num2", "num4", "num6"};
    std::string join_ip;                   // co-op: a host past the LAN the system link search also asks
};

// With vsync every picture waits for a refresh. A screen too slow for both pictures of an interpolated pair would hold
// the game back: 60 Hz ran it at half speed.
enum class Pairing {
    Wait,    // both fit
    Latest,  // more than one fits: each refresh shows the newest picture, without waiting or tearing
    Off,     // no room for in-between pictures
};
inline Pairing PairFrames(const Settings& s, uint32_t refresh) {
    if (!s.vsync || s.vrr || !refresh) return Pairing::Wait;
    const uint32_t fps = s.fps_cap > kFpsCapRefresh ? s.fps_cap : 60;
    if (refresh + 2 >= fps * 2) return Pairing::Wait;  // 119.88 Hz reads as 119
    return refresh * 2 >= fps * 3 ? Pairing::Latest : Pairing::Off;
}

Settings& Get();
void OpenVideo();
void VideoDisplayFailed();
bool VideoPad(int port, input::Pad& pad);
bool SaveVideo();
bool SaveGamePath();
void Load();
void Save();
void LogSettings();  // every setting, as the settings file has them
void LogSystem();    // the machine and the settings, at a run's start
void ApplyDisplay();  // any thread
struct Mode {
    uint32_t width, height;
};
Mode Desktop();
Mode Output();
float RenderScale(uint32_t guest_height);
// the output is 3:2 or wider: the console reports a widescreen TV and the frame is shown 16:9, else 4:3 as on a 4:3 TV
bool Widescreen();

std::filesystem::path ExeDir();
// Standalone stays portable. The launcher keeps mutable state across updates.
inline std::filesystem::path launcherData;
inline std::filesystem::path DataDir() { return launcherData.empty() ? ExeDir() : launcherData; }
inline std::filesystem::path CacheDir() { return launcherData.empty() ? ExeDir() : launcherData / "cache"; }
// the game in assets (game_files.cpp): its folder and this executable's xbe, from the extracted files or a disc
// image (.iso), which it mounts as D:; false after telling the player what is missing
struct GameFiles {
    std::filesystem::path dir;
    std::vector<uint8_t> xbe;
};
bool FindGame(GameFiles& game, const std::filesystem::path& selected = {});
// Embedded window icon with the Xbox title image as fallback.
void MakeWindowIcons(const std::vector<uint8_t>& xbe);
void* WindowIcon(bool little);  // an HICON
std::string Sha1(const std::vector<uint8_t>& data);  // lower case hex
// the recompiled code, <exe>.dll, built from the game in assets when missing or out of date (game_code.cpp) and
// loaded; false after telling the player why the game cannot start, or when they chose not to start it yet
bool PrepareGameCode(const GameFiles& game, bool prepareOnly = false);
int Instance();  // --instance N on the command line, 0 without: a second copy on this PC for system link tests
// development: FS2_TEST_WINDOW=x,y opens the windows centred on that point, on its monitor, and never activates them,
// for test runs beside someone using the PC; x and y get the point, and are left alone without it
bool TestWindow(int* x = nullptr, int* y = nullptr);
void* Window();  // HWND
// boot splash: GameInfo::splash .bmp or .png beside the exe, up before the game window
bool OpenSplash();        // window thread, at launch; false without one, and the game window opens at once
void SplashFirstFrame();  // the game's first Swap: waits out the splash's minimum, then opens the game window
void CloseSplash();       // window thread
void OpenGameWindow(bool apply = true);  // any thread but the window thread's; returns once the window is up
// relaunched: the previous instance keeps its window up until this one has shown its first frames (handover.cpp)
bool StartHandover();   // window thread, at launch; true: the game window starts hidden
bool HandingOver();
void FinishHandover();  // any thread but the window thread's: opens the game window, lets the old instance go

// held around ImGui: the window thread's messages and the renderer's frame
std::recursive_mutex& UiLock();

// what the game repo defines once
struct Option {  // a setting in the settings file, flag or value
    const char* key;
    bool* flag;
    uint32_t* value;
};
struct GameInfo {
    const wchar_t* title;        // window and splash
    const wchar_t* short_title;  // message boxes
    const wchar_t* name;         // window classes, crash dumps, handover event
    const char* log;             // log prefix
    const char* settings;        // settings file beside the exe
    const wchar_t* splash;       // .bmp or .png beside the exe
    const wchar_t* missing;      // message when neither the game files nor a disc image are found
    const wchar_t* release;      // the disc this build was made from, for the message about another release
    std::vector<std::pair<const char*, const char*>> images;  // xbe file name, executable name
    std::vector<Option> options;
    // the settings file's toml::table, for what options cannot hold
    void (*load)(const void* table);
    void (*save)(void* table);
    void (*init)();                // after the settings load, before the window and boot
    void (*loaded)();              // image in memory, before its entry runs
    void (*window)(void* hwnd);    // the game window is up, before boot
    // window thread, each message after ImGui's; true returns result instead of the host's handling
    bool (*message)(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
    void (*ui)(double fps);        // each frame inside the ImGui frame, UiLock held
    void (*pad)(int port, input::Pad& pad);  // a polled pad before the game gets it
    void (*rumble)(int port, uint16_t& left, uint16_t& right);
};
extern const GameInfo kGame;

// sleeps out the rest of the frame for the fps cap
void Pace();
uint32_t RefreshRate();  // of the game window's monitor, 0 when unreadable; any thread

}  // namespace app
