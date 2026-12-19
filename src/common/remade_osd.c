// Remade overlay. A dedicated thread draws UTF-8 text over the game at native display resolution.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "remade_osd.h"

#define OSD_FONT_1080   16
#define OSD_MARGIN_1080  10
#define OSD_PADDING_1080   6
#define OSD_BACKGROUND_ALPHA   140

static CRITICAL_SECTION s_cs;
static wchar_t s_text[256];
static LONG s_revision;
static LONG s_started;

void remade_osd_text(const char *line)
{
    wchar_t w[256];
    w[0] = 0;
    if (line && *line)
        if (!MultiByteToWideChar(CP_UTF8, 0, line, -1, w, 256)) w[0] = 0;
    if (!InterlockedCompareExchange(&s_started, 0, 0)) return;
    EnterCriticalSection(&s_cs);
    if (wcscmp(w, s_text) != 0) {
        wcscpy(s_text, w);
        InterlockedIncrement(&s_revision);
    }
    LeaveCriticalSection(&s_cs);
}


typedef struct { HWND best; LONG area; } Search;
static const wchar_t OVERLAY_CLASS[] = L"RemadeOSD";

static BOOL CALLBACK find_window(HWND h, LPARAM lp)
{
    Search *b = (Search *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    wchar_t cls[32];
    if (GetClassNameW(h, cls, 32) && wcscmp(cls, OVERLAY_CLASS) == 0) return TRUE;
    RECT r;
    if (!GetClientRect(h, &r)) return TRUE;
    const LONG a = (r.right - r.left) * (r.bottom - r.top);
    if (a > b->area) { b->area = a; b->best = h; }
    return TRUE;
}

// Find the largest visible game window in this process.
static HWND game_window(void)
{
    Search b = { NULL, 64 * 64 };
    EnumWindows(find_window, (LPARAM)&b);
    return b.best;
}


// Return a top-down bitmap with premultiplied alpha for UpdateLayeredWindow.
static HBITMAP draw_text(HDC mem, const wchar_t *txt, int px, int padding, int *w, int *h)
{
    HFONT f = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                          CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS,
                          L"Segoe UI");
    HGDIOBJ f0 = SelectObject(mem, f);
    RECT r = { 0, 0, 0, 0 };
    DrawTextW(mem, txt, -1, &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    *w = (r.right - r.left) + 2 * padding;
    *h = (r.bottom - r.top) + 2 * padding;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = *w;
    bi.bmiHeader.biHeight = -*h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) {
        SelectObject(mem, f0);
        DeleteObject(f);
        if (bmp) DeleteObject(bmp);
        return NULL;
    }
    SelectObject(mem, bmp);
    memset(bits, 0, (size_t)*w * (size_t)*h * 4);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(255, 255, 255));
    RECT t = { padding, padding, *w - padding, *h - padding };
    DrawTextW(mem, txt, -1, &t, DT_SINGLELINE | DT_NOPREFIX);

    uint32_t *p = (uint32_t *)bits;
    for (int i = 0, n = *w * *h; i < n; i++) {
        const uint32_t c = p[i];
        uint32_t cob = c & 0xFF;
        if (((c >> 8) & 0xFF) > cob) cob = (c >> 8) & 0xFF;
        if (((c >> 16) & 0xFF) > cob) cob = (c >> 16) & 0xFF;
        const uint32_t a = cob + OSD_BACKGROUND_ALPHA * (255 - cob) / 255;
        p[i] = (a << 24) | (cob << 16) | (cob << 8) | cob;
    }
    SelectObject(mem, f0);
    DeleteObject(f);
    return bmp;
}

static DWORD WINAPI thread_osd(LPVOID arg)
{
    (void)arg;

    typedef void *(WINAPI *SetCtx)(void *);
    SetCtx set = (SetCtx)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"),
                                                "SetThreadDpiAwarenessContext");
    if (set) set((void *)(intptr_t)-4);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = OVERLAY_CLASS;
    RegisterClassExW(&wc);

    HWND game = NULL, osd = NULL;
    HDC screen = GetDC(NULL);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = NULL;
    LONG last_revision = -1;
    int last_px = 0, bw = 0, bh = 0, visible = 0;
    POINT last_pos = { -99999, -99999 };

    for (;;) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);

        wchar_t txt[256];
        EnterCriticalSection(&s_cs);
        wcscpy(txt, s_text);
        const LONG revision = s_revision;
        LeaveCriticalSection(&s_cs);

        if (!game || !IsWindow(game)) {
            if (osd) { DestroyWindow(osd); osd = NULL; visible = 0; }
            game = txt[0] ? game_window() : NULL;
            last_revision = -1;
        }
        RECT cr;
        if (!txt[0] || !game || IsIconic(game) || !GetClientRect(game, &cr) || cr.bottom < 16) {
            if (osd && visible) { ShowWindow(osd, SW_HIDE); visible = 0; }
            continue;
        }
        if (!osd) {
            osd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                  OVERLAY_CLASS, L"", WS_POPUP, 0, 0, 1, 1, game, NULL, wc.hInstance, NULL);
            if (!osd) { game = NULL; continue; }
            last_revision = -1;
        }
        const double esc = cr.bottom / 1080.0;
        int px = (int)lround(OSD_FONT_1080 * esc);
        if (px < 11) px = 11;
        const int padding = (int)lround(OSD_PADDING_1080 * esc) > 2 ? (int)lround(OSD_PADDING_1080 * esc) : 2;
        const int margin = (int)lround(OSD_MARGIN_1080 * esc);
        POINT pos = { margin, margin };
        ClientToScreen(game, &pos);

        if (revision != last_revision || px != last_px) {
            HBITMAP replacement = draw_text(mem, txt, px, padding, &bw, &bh);
            if (!replacement) continue;
            if (bmp) DeleteObject(bmp);
            bmp = replacement;
            last_revision = revision;
            last_px = px;
            last_pos.x = -99999;
        }
        if (pos.x != last_pos.x || pos.y != last_pos.y || !visible) {
            SIZE sz = { bw, bh };
            POINT zero = { 0, 0 };
            BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
            SelectObject(mem, bmp);
            UpdateLayeredWindow(osd, screen, &pos, &sz, mem, &zero, 0, &bf, ULW_ALPHA);
            last_pos = pos;
            if (!visible) {
                ShowWindow(osd, SW_SHOWNOACTIVATE);
                visible = 1;
            }
        }
    }
    return 0;
}

void remade_osd_start(void)
{
    static LONG once;
    if (InterlockedExchange(&once, 1)) return;
    InitializeCriticalSection(&s_cs);
    s_text[0] = 0;
    InterlockedExchange(&s_started, 1);
    HANDLE t = CreateThread(NULL, 0, thread_osd, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
