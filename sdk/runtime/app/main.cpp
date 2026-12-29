// the host: window, message loop, crash dumps; the game is described by app::kGame
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstdio>
#include <clocale>
#include <cstdlib>
#include <fstream>
#include <windows.h>
#include <dbghelp.h>
#include <shellapi.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cwchar>
#include <mutex>
#include <thread>

#include <imgui.h>
#include <backends/imgui_impl_win32.h>

#include "app/app.h"
#include "app/crash_place.h"
#include "app/maintenance.h"
#include "core/input.h"
#include "core/log.h"
#include "core/health.h"
#include "core/text_file.h"
#include "gpu/backend.h"
#include "image_symbols.h"
#include "kernel/game_heap.h"
#include "kernel/kernel.h"
#include "xdk/d3d8.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace app {

namespace {

HWND g_hwnd = nullptr;
constexpr UINT kApplyDisplay = WM_APP + 1, kOpenWindow = WM_APP + 2;
bool g_mode_changed = false;
bool g_apply_posted = false;  // a display apply is waiting in the queue or running

// "FIFAStreet2.exe +1A2B3C": the module and offset of a code address, to look up in that module's map
void LogCodeAddress(const char* what, const void* a) {
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH] = {};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(a), &mod))
        GetModuleFileNameW(mod, path, MAX_PATH);
    const wchar_t* name = std::wcsrchr(path, L'\\') ? std::wcsrchr(path, L'\\') + 1 : path;
    LOGE("  %s %ls +%llX", what, mod ? name : L"?",
         (unsigned long long)(reinterpret_cast<uintptr_t>(a) - reinterpret_cast<uintptr_t>(mod)));
}

// A dump would hold the variables of every module in the process, those of Windows and of other programs too. Ours are
// enough to look into a crash.
BOOL CALLBACK OnlyOurData(void*, MINIDUMP_CALLBACK_INPUT* in, MINIDUMP_CALLBACK_OUTPUT* out) {
    switch (in->CallbackType) {
        case ModuleCallback: {
            const wchar_t* name = std::wcsrchr(in->Module.FullPath, L'\\');
            name = name ? name + 1 : in->Module.FullPath;
            const size_t own = std::wcslen(kGame.name);
            const bool ours = (!_wcsnicmp(name, kGame.name, own) && name[own] == L'.') || !_wcsicmp(name, L"LaunchVideo.dll") ||
                              !_wcsicmp(name, L"Decoder.dll");
            if (!ours) out->ModuleWriteFlags &= ~ULONG(ModuleWriteDataSeg);
            return TRUE;
        }
        case IncludeModuleCallback:
        case IncludeThreadCallback:
        case ThreadCallback:
        case ThreadExCallback: return TRUE;
        default: return FALSE;
    }
}

// crash dump in CrashDumps beside the exe
LONG WINAPI WriteCrashDump(EXCEPTION_POINTERS* e) {
    if (e && crash::Repeated(GetCurrentThreadId(), e->ExceptionRecord->ExceptionAddress)) return EXCEPTION_CONTINUE_SEARCH;
    auto dir = DataDir() / "CrashDumps";
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"%ls.%04u.%02u.%02u_%02u.%02u.%02u_%lu.dmp", kGame.name, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond, GetCurrentProcessId());
    auto summary = dir / name;
    summary.replace_extension(".txt");
    if (auto* out = _wfopen(summary.c_str(), L"wb")) {
        kernel::Thread* guest = kernel::Current();
        char place[512], access[96] = {};
        if (e) {
            auto at = crash::Locate(e->ExceptionRecord->ExceptionAddress);
            crash::Access(access, sizeof(access), *e->ExceptionRecord, kernel::g_base);
            std::snprintf(place, sizeof(place), "In %s +%llX, on %s\n%s%s", at.module, (unsigned long long)at.offset,
                          guest ? "a game thread" : "a thread of the port", access, *access ? "\n" : "");
        } else std::snprintf(place, sizeof(place), "On %s\n", guest ? "a game thread" : "a thread of the port");
        health::Summary(out, e ? e->ExceptionRecord->ExceptionCode : 0,
                        e ? e->ExceptionRecord->ExceptionAddress : nullptr, GetCurrentThreadId(), !e, place);
        game_heap::Use heap;
        const bool known = game_heap::Read(kernel::g_base, heap);
        std::fprintf(out, "Game memory KiB: %s%u, free %u, largest %u, loads without room %u (last %u)\n",
                     known ? "" : "not readable, ", heap.total >> 10, heap.free >> 10, heap.largest >> 10,
                     game_heap::refused.load(), game_heap::refused_bytes.load() >> 10);
        std::fflush(out);  // what follows reads a stack that the crash may have damaged
        CONTEXT here{};
        if (e) here = *e->ContextRecord;
        else RtlCaptureContext(&here);
        const void* calls[24];
        int n = crash::Callers(here, calls, 24);
        std::fputs("Calls, the crash first:\n", out);
        for (int i = 0; i < n; i++) {
            auto at = crash::Locate(calls[i]);
            std::fprintf(out, "  %s +%llX\n", at.module, (unsigned long long)at.offset);
        }
        std::fflush(out);
        uint32_t game[16];
        if (int found = guest && guest->ctx ? kernel::GuestCalls(*guest->ctx, game, 16) : 0) {
            std::fputs("In the game's own code:", out);
            for (int i = 0; i < found; i++) std::fprintf(out, " %08X", game[i]);
            std::fputc('\n', out);
        }
        health::SummaryEnd(out);
        std::fclose(out);
    }
    // the dump holds no guest memory: the guest registers and return addresses go to the log, from any thread (the
    // game's, or the port's own: the renderer, the audio)
    if (e) {
        auto* r = e->ExceptionRecord;
        kernel::Thread* t = kernel::Current();
        if (t) LOGE("exception %08lX at %p on guest thread %X", r->ExceptionCode, r->ExceptionAddress, t->id);
        else LOGE("exception %08lX at %p on host thread %lu", r->ExceptionCode, r->ExceptionAddress, GetCurrentThreadId());
        LogCodeAddress("in", r->ExceptionAddress);
        if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
            uint64_t va = r->ExceptionInformation[1], g = uint64_t(reinterpret_cast<uintptr_t>(kernel::g_base));
            LOGE("  %s %llX, guest %08llX", r->ExceptionInformation[0] ? "write" : "read", (unsigned long long)va,
                 (unsigned long long)(va - g));
        }
        // the host calls that led here (this filter runs on the faulting thread, below the exception dispatcher)
        void* frames[48];
        USHORT n = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
        for (USHORT i = 0; i < n; i++) LogCodeAddress("from", frames[i]);
        if (t && t->ctx) {
            kernel::LogGuestStack(*t->ctx, 256);
            kernel::LogGuestMemory(*t->ctx);
        }
        d3d::LogPush();
    } else {
        LOGE("abort on thread %lu", GetCurrentThreadId());  // the lines before it tell why
    }
    HANDLE f = CreateFileW((dir / name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return EXCEPTION_CONTINUE_SEARCH;
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), e, FALSE};
    MINIDUMP_CALLBACK_INFORMATION filter{OnlyOurData, nullptr};
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                      MINIDUMP_TYPE(MiniDumpWithDataSegs | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
                                    MiniDumpWithIndirectlyReferencedMemory | MiniDumpFilterModulePaths),
                      e ? &info : nullptr, nullptr, &filter);
    CloseHandle(f);
    logx::Flush();
    return EXCEPTION_CONTINUE_SEARCH;
}

void DumpThreads() {
    gpu::g_capture = true;
    for (auto& t : kernel::Threads())
        if (t->ctx) {
            LOGI("thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 32);
        }
}

// window thread only
void ApplyNow() {
    Settings s;
    { std::lock_guard lock(UiLock()); s = Get(); }
    HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    if (g_mode_changed) {
        ChangeDisplaySettingsExW(mi.szDevice, nullptr, nullptr, 0, nullptr);
        g_mode_changed = false;
    }
    Mode out = s.width && s.height ? Mode{s.width,s.height} : Desktop();
    LONG_PTR visible = IsWindowVisible(g_hwnd) ? WS_VISIBLE : 0;  // a window held back for a splash or handover stays so
    UINT activate = TestWindow() ? SWP_NOACTIVATE : 0;
    DEVMODEW desktop{};
    desktop.dmSize = sizeof(desktop);
    EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &desktop);
    // the desktop's own size is no mode change: switching to it anyway blanks the screen for nothing
    if (s.display_mode == DisplayMode::Fullscreen && s.width && s.height &&
        (s.width != desktop.dmPelsWidth || s.height != desktop.dmPelsHeight)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        dm.dmPelsWidth = s.width;
        dm.dmPelsHeight = s.height;
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        auto change = [&] { return ChangeDisplaySettingsExW(mi.szDevice, &dm, nullptr, CDS_FULLSCREEN, nullptr) == DISP_CHANGE_SUCCESSFUL; };
        // Without a rate Windows can fall back to 60 Hz. Keep the desktop's, or the nearest one below it.
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        for (DWORD i = 0; EnumDisplaySettingsW(mi.szDevice, i, &mode); ++i)
            if (mode.dmPelsWidth == s.width && mode.dmPelsHeight == s.height && mode.dmBitsPerPel == 32 &&
                !(mode.dmDisplayFlags & DM_INTERLACED) && mode.dmDisplayFrequency <= desktop.dmDisplayFrequency + 1)  // 143.98 reads as 143 or 144
                dm.dmDisplayFrequency = std::max(dm.dmDisplayFrequency, mode.dmDisplayFrequency);
        if (dm.dmDisplayFrequency > 1) {
            dm.dmFields |= DM_DISPLAYFREQUENCY;
            g_mode_changed = change();
            dm.dmFields &= ~DM_DISPLAYFREQUENCY;
        }
        if (!g_mode_changed) g_mode_changed = change();
        if (!g_mode_changed) VideoDisplayFailed();
        GetMonitorInfoW(mon, &mi);
    }
    if (s.display_mode == DisplayMode::Windowed) {
        RECT r{0, 0, LONG(out.width), LONG(out.height)};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        int w = r.right - r.left, h = r.bottom - r.top;
        const RECT& a = mi.rcWork;
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | visible);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, a.left + (a.right - a.left - w) / 2, a.top + (a.bottom - a.top - h) / 2, w, h,
                     SWP_FRAMECHANGED | activate);
    } else {
        const RECT& m = mi.rcMonitor;
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, WS_POPUP | visible);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | activate);
    }
}

// The cursor is hidden over the game's picture while the game has the keyboard: nothing in it is pointed at. It stays on
// the title bar, other windows and other screens, and on the picture of a game in the background.
bool g_focused = false;

// Windows asks for the cursor when the mouse moves. It may stand still when the focus changes, so ask in its place.
void RefreshCursor(HWND hwnd) {
    POINT p;
    if (!GetCursorPos(&p) || WindowFromPoint(p) != hwnd) return;
    LRESULT part = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y));
    SendMessageW(hwnd, WM_SETCURSOR, reinterpret_cast<WPARAM>(hwnd), MAKELPARAM(part, WM_MOUSEMOVE));
}

// Keyboard and mouse as a controller: the keys and buttons held and the mouse's movement go to input, and while the
// mouse plays it stays inside the window. true takes the message.
constexpr UINT kTestMouse = WM_APP + 3;  // development: a mouse movement posted to a test window, x in wp, y in lp
bool g_clipped = false;

void ClipToWindow(HWND hwnd) {
    RECT r;
    GetClientRect(hwnd, &r);
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&r), 2);
    g_clipped = ClipCursor(&r) != 0;
}

bool InputMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
    constexpr WPARAM kButtons = MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
    int button = 0;
    bool down = false;
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP:
            // the keys come raw (WM_INPUT), as these messages lose a held Shift when a numpad key goes down with
            // Num Lock on; a test window, which never has the keyboard, takes them from the messages posted to it
            if (!TestWindow()) return false;
            input::Key(uint32_t(lp >> 16) & 0xFF, (lp >> 24) & 1, msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
            break;
        case WM_LBUTTONDOWN: button = 1, down = true; break;
        case WM_LBUTTONUP: button = 1; break;
        case WM_RBUTTONDOWN: button = 2, down = true; break;
        case WM_RBUTTONUP: button = 2; break;
        case WM_MBUTTONDOWN: button = 3, down = true; break;
        case WM_MBUTTONUP: button = 3; break;
        case WM_XBUTTONDOWN: button = HIWORD(wp) == XBUTTON1 ? 4 : 5, down = true; break;
        case WM_XBUTTONUP: button = HIWORD(wp) == XBUTTON1 ? 4 : 5; break;
        case WM_INPUT: {
            RAWINPUT raw;
            UINT size = sizeof(raw);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1))
                return false;
            if (raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                input::MouseMove(raw.data.mouse.lLastX, raw.data.mouse.lLastY);
                return false;
            }
            const RAWKEYBOARD& key = raw.data.keyboard;
            if (raw.header.dwType != RIM_TYPEKEYBOARD || (key.Flags & RI_KEY_E1) || TestWindow()) return false;
            input::Key(key.MakeCode, (key.Flags & RI_KEY_E0) != 0, !(key.Flags & RI_KEY_BREAK));
            break;
        }
        case kTestMouse:
            if (TestWindow()) input::MouseMove(int(wp), int(lp));
            return true;
        case WM_SETFOCUS:
            g_focused = true;
            RefreshCursor(hwnd);
            return false;
        case WM_KILLFOCUS:
            input::ReleaseAll();
            if (g_clipped) ClipCursor(nullptr);
            g_clipped = false;
            g_focused = false;
            RefreshCursor(hwnd);
            return false;
        case WM_WINDOWPOSCHANGED:
            if (g_clipped) ClipToWindow(hwnd);
            return false;
        case WM_SETCURSOR:
            if (!g_focused || LOWORD(lp) != HTCLIENT) return false;
            SetCursor(nullptr);
            result = TRUE;
            return true;
        case WM_SYSCOMMAND:
            // Alt on its own would open the window menu, which a game window does not have, and hold the keys back
            if ((wp & 0xFFF0) != SC_KEYMENU || lp != 0) return false;
            result = 0;
            return true;
        default:
            return false;
    }
    if (button) {
        input::MouseButton(button, down);
        // every release reaches the window, also outside it
        if (down) SetCapture(hwnd);
        else if (!(wp & kButtons)) ReleaseCapture();
    }
    if (input::MouseTaken() && !g_clipped && !TestWindow() && GetForegroundWindow() == hwnd) ClipToWindow(hwnd);
    return false;
}

static bool WantsFullscreen() {
    std::lock_guard lock(UiLock());
    const auto& s=Get();
    return s.display_mode==DisplayMode::Fullscreen && s.width && s.height;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (LRESULT result = 0; InputMessage(hwnd, msg, wp, lp, result)) return result;
    {
        std::lock_guard lock(UiLock());
        if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    }
    if (intptr_t result = 0; kGame.message && kGame.message(hwnd, msg, wp, lp, &result)) return result;
    switch (msg) {
        case WM_KEYDOWN:
            if (wp == VK_F11 && !(lp & (1LL<<30))) OpenVideo();
            if (wp == VK_F3) DumpThreads();
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) {
                // a changed display mode steps aside for the desktop, minimized, and comes back on return; not while
                // handing over to the next instance, which runs in the same mode
                if (g_mode_changed && !kernel::g_relaunching) {
                    MONITORINFOEXW mi{};
                    mi.cbSize = sizeof(mi);
                    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
                    ChangeDisplaySettingsExW(mi.szDevice, nullptr, nullptr, 0, nullptr);
                    g_mode_changed = false;
                    ShowWindow(hwnd, SW_MINIMIZE);
                }
            } else if (WantsFullscreen() && !g_mode_changed &&
                       IsWindowVisible(hwnd) && !g_apply_posted) {
                // once: restoring the window activates it again from inside the apply, and a second apply switched
                // the mode back and forth, after which presents were not taken for a while (the game stood still
                // until the next alt-tab)
                g_apply_posted = true;
                PostMessageW(hwnd, kApplyDisplay, 0, 0);
            }
            break;
        case kApplyDisplay:
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            ApplyNow();
            g_apply_posted = false;
            return 0;
        case kOpenWindow:
            CloseSplash();
            if (wp) ApplyNow();
            ShowWindow(hwnd, TestWindow() ? SW_SHOWNOACTIVATE : SW_SHOW);
            if (!TestWindow()) SetForegroundWindow(hwnd);
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool TestWindow(int* x, int* y) {
    static int px = 0, py = 0;
    static const bool on = [] {
        const char* v = std::getenv("FS2_TEST_WINDOW");
        return v && std::sscanf(v, "%d,%d", &px, &py) == 2;
    }();
    if (on && x) *x = px;
    if (on && y) *y = py;
    return on;
}

std::filesystem::path ExeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return std::filesystem::path(p).parent_path();
}

int Instance() {
    static const int n = [] {
        const wchar_t* p = std::wcsstr(GetCommandLineW(), L"--instance");
        return p ? std::max(0, std::min(8, _wtoi(p + 10))) : 0;
    }();
    return n;
}

void* Window() { return g_hwnd; }

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void ApplyDisplay() { PostMessageW(g_hwnd, kApplyDisplay, 0, 0); }
void OpenGameWindow(bool apply) { SendMessageW(g_hwnd, kOpenWindow, apply, 0); }

// The rate Windows drives a monitor at, exact: EnumDisplaySettings says 59 for 59.94 and 143 for 143.86.
static double ExactRate(const wchar_t* device) {
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr) != ERROR_SUCCESS)
        return 0;
    for (UINT32 i = 0; i < paths; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), path[i].sourceInfo.adapterId, path[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS || std::wcscmp(name.viewGdiDeviceName, device)) continue;
        const auto& rate = path[i].targetInfo.refreshRate;
        return rate.Denominator ? double(rate.Numerator) / rate.Denominator : 0;
    }
    return 0;
}

// the game window's monitor's refresh rate, read again each second (a mode change, a move to another monitor); 0
// when unreadable
double RefreshHz() {
    static std::atomic<double> rate{0};
    static std::atomic<ULONGLONG> next{0};
    if (ULONGLONG now = GetTickCount64(); now >= next) {
        next = now + 1000;
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        double hz = 0;
        if (GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi) &&
            EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1) {
            hz = ExactRate(mi.szDevice);
            // an interlaced or virtual mode can report something else there
            if (std::fabs(hz - mode.dmDisplayFrequency) > 1.5) hz = mode.dmDisplayFrequency;
        }
#ifdef FS2_STABILITY_TESTS
        if (std::getenv("FS2_TEST_SCREEN")) hz = std::atof(std::getenv("FS2_TEST_SCREEN"));
#endif
        rate = hz;
    }
    return rate;
}
uint32_t RefreshRate() { return uint32_t(std::lround(RefreshHz())); }

static double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static std::mutex g_screen_lock;
static ScreenClock g_screen;
static std::atomic<double> g_steer{0};

// Where the screen is in its refresh, read from the graphics driver. Waiting for the refresh instead
// (IDXGIOutput::WaitForVBlank) went with an uneven refresh rate on a G-SYNC screen in fullscreen.
class ScanReader {
public:
    ScanReader() {
        HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
        if (!gdi) return;
        open_ = reinterpret_cast<Call>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc"));
        close_ = reinterpret_cast<Call>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
        scan_ = reinterpret_cast<Call>(GetProcAddress(gdi, "D3DKMTGetScanLine"));
    }
    void Open(const MONITORINFOEXW& mi) {
        Close();
        if (!open_ || !close_ || !scan_) return;
        HDC dc = CreateDCW(nullptr, mi.szDevice, nullptr, nullptr);
        if (!dc) return;
        OpenArgs a{};
        a.dc = dc;
        if (open_(&a) == 0) adapter_ = a.adapter, source_ = a.source;
        DeleteDC(dc);
    }
    void Close() {
        if (adapter_) close_(&adapter_);
        adapter_ = lines_ = reads_ = 0;
    }
    bool IsOpen() const { return adapter_ != 0; }
    // when the refresh now on its way began, in the time of NowMs; 0 when it cannot be told
    double Began(double period) {
        if (!adapter_) return 0;
        ScanArgs a{adapter_, source_, FALSE, 0};
        const double before = NowMs();
        if (scan_(&a) != 0) return Close(), 0;
        const double after = NowMs();
        lines_ = std::max(lines_, a.line + 1);
        // between two pictures the line says nothing, and an interrupted reading is late
        if (a.blank || after - before > 0.1 || ++reads_ < 50) return 0;
        return (before + after) / 2 - period * a.line / lines_;
    }

private:
    // from d3dkmthk.h, which the build does not have
    struct OpenArgs { HDC dc; UINT adapter; LUID luid; UINT source; };
    struct ScanArgs { UINT adapter; UINT source; BOOLEAN blank; UINT line; };
    using Call = LONG(APIENTRY*)(void*);
    Call open_ = nullptr, close_ = nullptr, scan_ = nullptr;
    UINT adapter_ = 0, source_ = 0, lines_ = 0, reads_ = 0;
};

static std::atomic<ULONGLONG> g_screen_wanted{0};

// Follows the refreshes while a picture has to meet one.
static void WatchScreen() {
    ScanReader scan;
    HMONITOR on = nullptr;
    double at = 0, opened = 0;
    for (;;) {
        Sleep(3);
        if (GetTickCount64() - g_screen_wanted > 500) {
            scan.Close();
            on = nullptr;
            Sleep(50);
            continue;
        }
        const double hz = RefreshHz();
        if (hz <= 0) continue;
        HMONITOR monitor = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY);
        // also after a mode change, and again when the driver stopped answering (the screen slept)
        if (monitor != on || hz != at || (!scan.IsOpen() && NowMs() - opened > 1000)) {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(monitor, &mi)) scan.Open(mi);
            on = monitor;
            at = hz;
            opened = NowMs();
        }
        double began = scan.Began(1000 / hz);
#ifdef FS2_STABILITY_TESTS
        static const bool simulated = std::getenv("FS2_TEST_SCREEN") != nullptr;
        if (simulated) began = 0;
#endif
        std::lock_guard lock(g_screen_lock);
        if (began > 0) Track(g_screen, 1000 / hz, began);
        else if (std::fabs(g_screen.period * hz - 1000) > 1) g_screen = {1000 / hz, NowMs(), 0};
    }
}

ScreenClock Screen(bool follow) {
    if (!follow) return {RefreshHz() > 0 ? 1000 / RefreshHz() : 0, NowMs(), 0};
    g_screen_wanted = GetTickCount64();
    static std::once_flag once;
    std::call_once(once, [] { std::thread(WatchScreen).detach(); });
    std::lock_guard lock(g_screen_lock);
    return g_screen;
}

double GamePeriod() {
    const Settings& s = Get();
    if (s.fps_cap <= kFpsCapRefresh) return 0;
    const double hz = RefreshHz();
    if (s.fps_cap == 60 && Multiple(hz) && (s.interp ? Interpolated(SyncOf(s), hz) : SyncOf(s)) == Sync::VSync)
        return 1000 / hz * Multiple(hz);
    return 1000.0 / s.fps_cap;
}
void SteerGame(double ms) { g_steer = ms; }

namespace {
// Sleeps up to just before `end` and spins the rest, as a sleep can end late: by up to half a millisecond with the
// exact timer, by one or two without it (Windows before 10 1803 has none).
void WaitUntil(std::chrono::steady_clock::time_point end) {
    using namespace std::chrono;
    static const HANDLE timer =
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const auto spin = microseconds(timer ? 500 : 2000);
    for (;;) {
        const auto left = duration_cast<nanoseconds>(end - spin - steady_clock::now()).count();
        if (left < 100000) break;
        LARGE_INTEGER due;
        due.QuadPart = -left / 100;
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 50);
        else Sleep(1);
    }
    while (steady_clock::now() < end) YieldProcessor();
}
}  // namespace

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    double ms = GamePeriod();
    // a few under the refresh rate, so a variable refresh display stays in its range and vsync never waits a whole
    // refresh
    constexpr double kRefreshMargin = 3;
    if (Get().fps_cap == kFpsCapRefresh && RefreshHz() > kRefreshMargin) ms = 1000 / (RefreshHz() - kRefreshMargin);
    auto now = clock::now();
    if (ms <= 0) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(int64_t(ms * 1e6));
    next += period + std::chrono::nanoseconds(int64_t(g_steer.exchange(0) * 1e6));
    // Recover from a missed deadline without a burst of catch-up frames.
    if (next < now - period / 2) next = now;
    WaitUntil(next);
}

namespace {

// a window of that process the player can see
HWND WindowOf(DWORD process) {
    struct Search {
        DWORD process;
        HWND found;
    } search{process, nullptr};
    EnumWindows([](HWND hwnd, LPARAM to) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(to);
        DWORD owner = 0;
        GetWindowThreadProcessId(hwnd, &owner);
        if (owner == s.process && IsWindowVisible(hwnd)) s.found = hwnd;
        return !s.found;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

// Two games on one data folder would write the same saves and logs. When one runs already, its window comes to the front
// and this start ends: false. One that is closing gets the time for it, and one that hangs keeps nobody from playing.
bool OnlyGame(bool relaunched) {
    std::error_code ec;
    auto folder = std::filesystem::weakly_canonical(DataDir(), ec).wstring();
    CharLowerBuffW(folder.data(), DWORD(folder.size()));
    uint64_t id = 14695981039346656037ull;  // FNV-1a
    for (wchar_t c : folder) id = (id ^ c) * 1099511628211ull;
    const std::wstring name = L"Local\\" + std::wstring(kGame.name) + L"-" + std::to_wstring(id) + L"-" +
                              std::to_wstring(std::max(1, Instance()));
    const ULONGLONG began = GetTickCount64();
    for (;;) {
        // It holds the number of the process that runs and is there as long as that one is: its handle stays open.
        HANDLE shared = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(DWORD), name.c_str());
        const bool taken = GetLastError() == ERROR_ALREADY_EXISTS;
        auto* running = shared ? static_cast<DWORD*>(MapViewOfFile(shared, FILE_MAP_WRITE, 0, 0, sizeof(DWORD))) : nullptr;
        if (!running) return true;
        bool start = !taken || relaunched;  // a restart takes over while the game before it still shows its picture
        if (!start) {
            const HWND window = WindowOf(*running);
            if (window && SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 2000, nullptr)) {  // it answers
                if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
                if (!TestWindow()) SetForegroundWindow(window);
                return false;
            }
            if (GetTickCount64() - began > 8000) {
                start = MessageBoxW(nullptr, L"The game is still running, but it does not answer. Start it again anyway?",
                                    kGame.short_title, MB_ICONQUESTION | MB_YESNO) == IDYES;
                if (!start) return false;
            }
        }
        if (start) {
            *running = GetCurrentProcessId();
            return true;
        }
        UnmapViewOfFile(running);
        CloseHandle(shared);
        Sleep(100);
    }
}

}  // namespace

}  // namespace app

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetUnhandledExceptionFilter(app::WriteCrashDump);
    std::signal(SIGABRT, [](int) { app::WriteCrashDump(nullptr); });
    timeBeginPeriod(1);
    // Match the manifest, so wide paths reach the log. Older Windows keeps its own code page for both.
    if (GetACP() == CP_UTF8) std::setlocale(LC_CTYPE, ".UTF-8");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool prepareOnly = false, explicitGame = false;
    std::filesystem::path selected;
    int argc = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!args) return 1;
    for (int i = 1; i < argc; ++i) {
        if (!std::wcscmp(args[i], L"--prepare")) prepareOnly = true;
        else if (!std::wcscmp(args[i], L"--game")) {
            explicitGame = true;
            selected = ++i < argc ? args[i] : L"";
        }
    }
    LocalFree(args);
    if ((prepareOnly || explicitGame) && selected.empty()) {
        std::puts("wrong-input game Choose your USA Xbox ISO.");
        return 2;
    }
    if (auto data = _wgetenv(L"RECOMPLAUNCHER_DATA"); data && *data) {
        app::launcherData = data;
        if (!app::launcherData.is_absolute()) return 1;
        std::error_code ec;
        std::filesystem::create_directories(app::CacheDir(), ec);
        if (!ec) std::filesystem::copy_file(app::ExeDir() / app::kGame.settings,
            app::DataDir() / app::kGame.settings, std::filesystem::copy_options::skip_existing, ec);
        if (ec) {
            std::puts("Cannot initialize the launcher data folder. Check permissions and free space.");
            return 1;
        }
    }
    // one log a session: a relaunch into another image carries on its predecessor's
    bool relaunched = std::wcsstr(GetCommandLineW(), L"--relaunched") != nullptr;
    if (!prepareOnly && !app::OnlyGame(relaunched)) return 0;
    std::string log = app::kGame.log;
    if (app::Instance() > 1) log += "-" + std::to_string(app::Instance());
    logx::Init((app::DataDir() / "logs").string(), log, relaunched);
    const std::wstring settings = app::Load();
    if (app::kGame.init) app::kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else {
        app::LogSystem();
        if (!prepareOnly && !logx::kVerbose) {
            try {
                for (auto& line : maintenance::LastCrash(app::DataDir() / "logs", log, app::DataDir() / "CrashDumps"))
                    LOGR("%s", line.c_str());
                maintenance::PruneCrashes(app::DataDir() / "CrashDumps", app::kGame.name, 5);
            } catch (...) { LOGE("crash: could not read the earlier logs"); }
            logx::Flush();
        }
    }
    if (!settings.empty() && !prepareOnly) MessageBoxW(nullptr, settings.c_str(), app::kGame.short_title, MB_ICONWARNING);

    app::GameFiles game;
    if (!app::FindGame(game, selected)) {
        if (explicitGame) std::puts("wrong-input game Choose the USA FIFA Street 2 original Xbox ISO.");
        return 2;
    }
    if (!prepareOnly) app::MakeWindowIcons(game.xbe);
    if (auto code = app::PrepareGameCode(game, prepareOnly); code != app::GameCode::Loaded) {
        if (prepareOnly) std::puts("Build failed. Check free space and logs/compile.log in the data folder.");
        return code == app::GameCode::Left ? 0 : 1;  // a player who stops it did not hit an error
    }
    if (prepareOnly) return 0;

    bool splash = app::OpenSplash(), handover = app::StartHandover();

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = app::WndProc;
    wc.hInstance = inst;
    wc.hIcon = static_cast<HICON>(app::WindowIcon(false));
    wc.hIconSm = static_cast<HICON>(app::WindowIcon(true));
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW, wherever the game does not hide it
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = app::kGame.name;
    RegisterClassExW(&wc);
    int at_x = 640, at_y = 360;  // the window's centre
    app::TestWindow(&at_x, &at_y);
    app::g_hwnd = CreateWindowExW(0, wc.lpszClassName, app::kGame.title, WS_POPUP, at_x - 640, at_y - 360, 1280, 720,
                                  nullptr, nullptr, inst, nullptr);
    // behind a splash the window stays hidden until the game's first frame; handed over, it is set up hidden
    if (handover) {
        app::ApplyNow();
    } else if (!splash) {
        app::ApplyNow();
        ShowWindow(app::g_hwnd, app::TestWindow() ? SW_SHOWNOACTIVATE : SW_SHOW);
    }

    // the keys as the keyboard sends them and the mouse's movement in counts, while the window has the keyboard
    if (app::Get().keyboard) {
        RAWINPUTDEVICE devices[2] = {{0x01, 0x06, 0, app::g_hwnd}, {0x01, 0x02, 0, app::g_hwnd}};  // keyboard, mouse
        RegisterRawInputDevices(devices, app::Get().mouse ? 2 : 1, sizeof(RAWINPUTDEVICE));
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    char winDir[MAX_PATH]{};
    if (GetWindowsDirectoryA(winDir, MAX_PATH)) {
        const auto font = std::string(winDir) + "\\Fonts\\bahnschrift.ttf";
        if (GetFileAttributesA(font.c_str()) != INVALID_FILE_ATTRIBUTES)
            io.Fonts->AddFontFromFileTTF(font.c_str(), 52.f);
    }
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;  // the window decides, see WM_SETCURSOR
    ImGui_ImplWin32_Init(app::g_hwnd);

    input::Init();
    if (app::kGame.window) app::kGame.window(app::g_hwnd);
    std::wstring hdd = app::Instance() > 1 ? L"hdd" + std::to_wstring(app::Instance()) : L"hdd";
    if (app::Instance())
        SetWindowTextW(app::g_hwnd, (std::wstring(app::kGame.title) + L" [" + std::to_wstring(app::Instance()) + L"]").c_str());
    // mods: the folders listed in mods/active.txt, first wins; FS2_MODS=0 starts the game without them
    {
        std::vector<std::string> mods, skipped;
        const char* off = std::getenv("FS2_MODS");
        const auto folder = app::ExeDir() / "mods";
        auto list_path = folder / "active.txt";
        std::error_code list_error;
        if (!std::filesystem::exists(list_path, list_error) && !list_error)
            list_path = folder / "ativos.txt";  // Compatibility with existing installations.
        try {
            if (!(off && std::string(off) == "0")) mods = maintenance::ActiveMods(folder, text::Read(list_path).value_or(""), skipped);
        } catch (...) { LOGE("mods: could not read the list"); }
        for (auto& line : skipped) LOGR("WARNING: mods: left out %s", line.c_str());
        kernel::MountMods(mods);
        try {
            auto file = app::Instance() > 1 ? "mod-conflicts-" + std::to_string(app::Instance()) + ".txt"
                                            : std::string("mod-conflicts.txt");
            std::ofstream report(app::DataDir() / "logs" / file);
            auto count = maintenance::Conflicts(mods, report);
            health::conflicts = count;
            std::string names;
            for (auto& mod : mods) names += (names.empty() ? "" : ", ") + maintenance::Utf8(std::filesystem::u8path(mod).filename());
            health::Note(health::mods, "%s", mods.empty() ? "none" : names.c_str());
            if (auto warnings = maintenance::CheckSources(mods, report))
                LOGR("WARNING: %u mod compatibility issues. See logs/%s", warnings, file.c_str());
            LOGR("mods: %zu active, %u files in more than one of them, see logs/%s", mods.size(), count, file.c_str());
            if (!report) LOGE("mods: could not write report");
        } catch (...) { LOGE("mods: conflict scan incomplete"); }
    }
    if (!relaunched) {
        try {
            maintenance::Snapshot(app::DataDir() / hdd, app::DataDir() / "SaveBackups" / hdd);
        } catch (...) { LOGE("saves: backup failed, check free space and permissions"); }
    }
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::DataDir() / hdd).string())) {
        MessageBoxW(app::g_hwnd, L"The game failed to start, see the log in the logs folder.", app::kGame.short_title,
                    MB_ICONERROR);
        return 1;
    }

    // FS2_DUMP=N: every guest thread's stack in the log every N seconds (development)
    if (const char* d = std::getenv("FS2_DUMP"); d && std::atoi(d) > 0) {
        int secs = std::atoi(d);
        std::thread([secs] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(secs));
                LOGE("thread dump");
                app::DumpThreads();
                logx::Flush();
            }
        }).detach();
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (app::g_mode_changed) ChangeDisplaySettingsW(nullptr, 0);
    logx::Flush();
    kernel::Shutdown(0);
}
