// the settings file beside the exe
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <sstream>

#include "app/app.h"
#include "app/settings_file.h"
#include "core/log.h"
#include "core/text_file.h"

namespace app {

namespace {

const char* kModes[] = {"fullscreen", "borderless", "windowed"};

std::filesystem::path File() { return DataDir() / kGame.settings; }
std::filesystem::path BrokenFile() { return File().replace_extension(".broken.toml"); }  // as it was, with the bad lines

bool SaveKeys(std::initializer_list<const char*> keys);

}  // namespace

Settings& Get() {
    static Settings s;
    return s;
}

std::wstring Load() {
    Settings& s = Get();
    std::error_code ec;
    const auto file = text::Read(File());
    if (!file) {
        if (std::filesystem::exists(File(), ec)) LOGE("settings: the file cannot be read, using the defaults");
        return {};
    }
    std::vector<std::string> bad;
    const toml::table t = ParseSettings(*file, bad);
    std::string mode = t["display_mode"].value_or(std::string(kModes[uint32_t(s.display_mode)]));
    for (uint32_t i = 0; i < 3; i++)
        if (mode == kModes[i]) s.display_mode = DisplayMode(i);
    s.width = t["width"].value_or(s.width);
    s.height = t["height"].value_or(s.height);
    s.render_percent = t["render_percent"].value_or(s.render_percent);
    s.fps_cap = t["fps_cap"].value_or(s.fps_cap);
    s.vsync = t["vsync"].value_or(s.vsync);
    s.vrr = t["vrr"].value_or(s.vrr);
    s.aniso = t["anisotropic_filtering"].value_or(s.aniso);
    s.interp = t["frame_interpolation"].value_or(s.interp);
    s.language = t["language"].value_or(s.language);
    s.volume = std::min<uint32_t>(t["volume"].value_or(s.volume), 100);
    s.anti_aliasing = t["anti_aliasing"].value_or(s.anti_aliasing);
    s.upscaler = t["upscaler"].value_or(s.upscaler);
    s.upscaler_mode = t["upscaler_mode"].value_or(s.upscaler_mode);
    // An unknown name would leave the game without any anti-aliasing.
    auto known = [](std::string& v, std::initializer_list<const char*> names, const char* fallback) {
        if (std::find(names.begin(), names.end(), v) == names.end()) v = fallback;
    };
    known(s.anti_aliasing, {"off", "smaa", "msaa2", "msaa4", "msaa8"}, "msaa4");
    known(s.upscaler, {"off", "dlss", "fsr", "xess"}, "off");
    known(s.upscaler_mode, {"native", "quality", "balanced", "performance"}, "native");
    s.render_percent = std::clamp<uint32_t>(s.render_percent, 50, 200);
    s.aniso = std::min<uint32_t>(s.aniso, 16);
    // Older builds stored DLAA as native DLSS. Keep native resolution without temporal AA.
    if (s.upscaler == "dlss" && s.upscaler_mode != "quality" && s.upscaler_mode != "balanced" &&
        s.upscaler_mode != "performance") {
        s.upscaler = "off";
        s.upscaler_mode = "native";
    }
    s.upscaler_sharpness = std::min<uint32_t>(t["upscaler_sharpness"].value_or(s.upscaler_sharpness), 100);
    s.deadzone = std::min<uint32_t>(t["deadzone"].value_or(s.deadzone), 90);
    s.game_path = t["game_path"].value_or(s.game_path);
    if (const toml::table* b = t["buttons"].as_table()) {
        static const char* kNames[16] = {"up", "down", "left", "right", "start", "back", "ls", "rs",
                                         "a", "b", "x", "y", "black", "white", "lt", "rt"};
        for (size_t i = 0; i < 16; i++) s.buttons[i] = (*b)[kNames[i]].value_or(s.buttons[i]);
    }
    s.keyboard = t["keyboard"].value_or(s.keyboard);
    s.keyboard_port = std::clamp<uint32_t>(t["keyboard_port"].value_or(s.keyboard_port), 1, 4);
    s.mouse = t["mouse"].value_or(s.mouse);
    s.mouse_sensitivity = std::clamp<uint32_t>(t["mouse_sensitivity"].value_or(s.mouse_sensitivity), 1, 200);
    if (const toml::table* k = t["keys"].as_table()) {
        static const char* kNames[24] = {"up", "down", "left", "right", "start", "back", "ls", "rs",
                                         "a", "b", "x", "y", "black", "white", "lt", "rt",
                                         "stick_up", "stick_down", "stick_left", "stick_right",
                                         "rstick_up", "rstick_down", "rstick_left", "rstick_right"};
        for (size_t i = 0; i < 24; i++) s.keys[i] = (*k)[kNames[i]].value_or(s.keys[i]);
    }
    s.join_ip = t["join_ip"].value_or(s.join_ip);
    for (const Option& o : kGame.options) {
        if (o.flag) *o.flag = t[o.key].value_or(*o.flag);
        else *o.value = t[o.key].value_or(*o.value);
    }
    if (kGame.load) kGame.load(&t);
    if (bad.empty()) return {};

    // written anew without the bad lines, so that this is told once
    const bool kept = SaveKeys({});
    const auto name = File().filename().wstring();
    std::wstring told = L"The game cannot read " + name + L". All settings are back to their defaults.";
    if (bad.size() < kMostBadLines) {
        told = L"The game cannot read part of " + name + L". These settings are back to their defaults, all others are kept:\n";
        for (size_t i = 0; i < bad.size() && i < 10; ++i) told += L"\nLine " + std::filesystem::u8path(bad[i]).wstring().substr(0, 90);
        if (bad.size() > 10) told += L"\n...";
    }
    // only the name of the setting: its value can be private, and logs are posted
    for (auto& line : bad) LOGR("settings: cannot read line %.60s", line.substr(0, line.find('=')).c_str());
    return kept ? told + L"\n\nThe file as it was is now " + BrokenFile().filename().wstring() + L"." : told;
}

namespace {

toml::table Table() {
    const Settings& s = Get();
    toml::table t{{"display_mode", kModes[uint32_t(s.display_mode)]},
                  {"width", int64_t(s.width)},
                  {"height", int64_t(s.height)},
                  {"render_percent", int64_t(s.render_percent)},
                  {"fps_cap", int64_t(s.fps_cap)},
                  {"vsync", s.vsync},
                  {"vrr", s.vrr},
                  {"anisotropic_filtering", int64_t(s.aniso)},
                  {"frame_interpolation", s.interp},
                  {"language", int64_t(s.language)},
                  {"volume", int64_t(s.volume)},
                  {"anti_aliasing", s.anti_aliasing},
                  {"upscaler", s.upscaler},
                  {"upscaler_mode", s.upscaler_mode},
                  {"upscaler_sharpness", int64_t(s.upscaler_sharpness)},
                  {"deadzone", int64_t(s.deadzone)},
                  {"game_path", s.game_path},
                  {"keyboard", s.keyboard},
                  {"keyboard_port", int64_t(s.keyboard_port)},
                  {"mouse", s.mouse},
                  {"mouse_sensitivity", int64_t(s.mouse_sensitivity)},
                  {"join_ip", s.join_ip}};
    for (const Option& o : kGame.options) {
        if (o.flag) t.insert(o.key, *o.flag);
        else t.insert(o.key, int64_t(*o.value));
    }
    if (kGame.save) kGame.save(&t);
    return t;
}

}  // namespace

void Save() {
    std::ofstream f(File());
    f << Table() << "\n";
}

namespace {

// Update only the requested keys, preserving controls, mods and unknown keys.
bool SaveKeys(std::initializer_list<const char*> keys) {
    auto path = File(), tmp = path;
    tmp += L".video.tmp";
    try {
        toml::table t;
        if (std::filesystem::exists(path)) {
            std::vector<std::string> bad;
            t = ParseSettings(text::Read(path).value(), bad);
            if (!bad.empty()) std::filesystem::copy_file(path, BrokenFile(), std::filesystem::copy_options::overwrite_existing);
        }
        auto values = Table();
        for (auto key : keys)
            t.insert_or_assign(key, *values.get(key));
        std::ofstream f(tmp,std::ios::trunc);
        f << t << "\n";
        f.close();
        if (f && MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    } catch (...) {}
    DeleteFileW(tmp.c_str());
    LOGR("Could not save settings");
    return false;
}

}  // namespace

bool SaveGamePath() { return SaveKeys({"game_path"}); }

bool SaveVideo() {
    return SaveKeys({"display_mode","width","height","render_percent","fps_cap","vsync","vrr",
                     "anisotropic_filtering","frame_interpolation","anti_aliasing","upscaler","upscaler_mode","upscaler_sharpness"});
}

void LogSettings() {
    auto settings = Table();
    if (!Get().join_ip.empty()) settings.insert_or_assign("join_ip", "(set)");  // another player's address
    std::ostringstream text;
    text << settings;
    std::istringstream lines(text.str());
    LOGR("Settings:");
    for (std::string line; std::getline(lines, line);)
        if (!line.empty()) LOGR("  %s", line.c_str());
}

Mode Desktop() {
    HMONITOR mon = MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm))
        return {dm.dmPelsWidth, dm.dmPelsHeight};
    return {uint32_t(GetSystemMetrics(SM_CXSCREEN)), uint32_t(GetSystemMetrics(SM_CYSCREEN))};
}

Mode Output() {
    const Settings& s = Get();
    if (!s.width || !s.height) return Desktop();
    if (s.display_mode != DisplayMode::Borderless) return {s.width, s.height};

    // Fit the saved mode to the current monitor before applying intentional render scaling.
    // Reuse Desktop() so monitor changes and resolution changes on the same screen both work.
    const Mode desktop = Desktop();
    if (!desktop.width || !desktop.height || (s.width <= desktop.width && s.height <= desktop.height))
        return {s.width, s.height};
    const double fit = std::min(double(desktop.width) / s.width, double(desktop.height) / s.height);
    Mode result{std::max(1u, uint32_t(s.width * fit + 0.5)), std::max(1u, uint32_t(s.height * fit + 0.5))};
    LOG_FIRST(1, "display: borderless %ux%u adjusted to %ux%u for %ux%u desktop",
              s.width, s.height, result.width, result.height, desktop.width, desktop.height);
    return result;
}

bool Widescreen() {
    std::lock_guard lock(UiLock());
    // asked per frame and per HUD quad: the desktop mode lookup only runs when the resolution setting changes
    static std::atomic<uint64_t> key{~0ull};
    static std::atomic<bool> wide{true};
    const Settings& s = Get();
    uint64_t k = uint64_t(s.width) << 32 | s.height;
    if (key.exchange(k) != k) {
        Mode m = Output();
        wide = m.width * 2 >= m.height * 3;  // 3:2 or wider
    }
    return wide;
}

float RenderScale(uint32_t guest_height) {
    const auto height = Output().height;
    float h = height * (Get().render_percent / 100.0f);
    // with temporal anti-aliasing the mode sets the render size: the output's times its ratio
    const std::string& up = Get().upscaler;
    if (!up.empty() && up != "off") {
        const std::string& m = Get().upscaler_mode;
        float ratio = m == "quality" ? 1 / 1.5f : m == "balanced" ? 1 / 1.7f : m == "performance" ? 0.5f : 1.0f;
        h = height * ratio;
    }
    return guest_height ? std::max(h / guest_height, 0.1f) : 1.0f;
}

}  // namespace app
