// Display mode / window fixes for RndrGL.dll (import-table hooks).
//
// CDisplayContextGL::ModeList_Init calls EnumDisplaySettingsA for mode indices 0..511 only. Modern
// drivers list far more modes (every refresh rate, scaling and bit depth), so the high resolutions,
// which come last, are cut off. We hand the renderer a short, deduplicated list instead.
// In borderless mode the list is just the desktop mode, mode switches become no-ops and the
// fullscreen window is made a borderless popup covering the monitor.
#include "common.h"

#include <algorithm>
#include <vector>

namespace rf {

namespace {

BOOL(WINAPI* o_EnumDisplaySettingsA)(LPCSTR, DWORD, DEVMODEA*);
LONG(WINAPI* o_ChangeDisplaySettingsA)(DEVMODEA*, DWORD);
HWND(WINAPI* o_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
BOOL(WINAPI* o_SetWindowPos)(HWND, HWND, int, int, int, int, UINT);
HWND(WINAPI* o_GetForegroundWindow)();

std::vector<DEVMODEA> g_modes;
bool g_modesBuilt = false;
HWND g_fullscreenWnd = nullptr;
std::vector<std::pair<HWND, WNDPROC>> g_wndProcs;  // game windows we subclassed

RECT PrimaryMonitorRect() {
    MONITORINFO mi = {sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    return mi.rcMonitor;
}

void BuildModes() {
    if (g_modesBuilt) return;
    g_modesBuilt = true;

    DEVMODEA cur = {};
    cur.dmSize = sizeof(cur);
    o_EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &cur);
    cur.dmBitsPerPel = 32;
    cur.dmFields |= DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;

    if (g_cfg.borderless) {
        g_modes.push_back(cur);
    } else {
        DEVMODEA dm = {};
        dm.dmSize = sizeof(dm);
        for (DWORD i = 0; o_EnumDisplaySettingsA(nullptr, i, &dm); ++i) {
            if (dm.dmBitsPerPel != 32) continue;
            auto same = [&](const DEVMODEA& m) {
                return m.dmPelsWidth == dm.dmPelsWidth && m.dmPelsHeight == dm.dmPelsHeight && m.dmDisplayFrequency == dm.dmDisplayFrequency;
            };
            if (std::none_of(g_modes.begin(), g_modes.end(), same)) g_modes.push_back(dm);
            dm.dmSize = sizeof(dm);
        }
        auto same = [&](const DEVMODEA& m) {
            return m.dmPelsWidth == cur.dmPelsWidth && m.dmPelsHeight == cur.dmPelsHeight && m.dmDisplayFrequency == cur.dmDisplayFrequency;
        };
        if (std::none_of(g_modes.begin(), g_modes.end(), same)) g_modes.push_back(cur);
        std::sort(g_modes.begin(), g_modes.end(), [](const DEVMODEA& a, const DEVMODEA& b) {
            if (a.dmPelsWidth != b.dmPelsWidth) return a.dmPelsWidth < b.dmPelsWidth;
            if (a.dmPelsHeight != b.dmPelsHeight) return a.dmPelsHeight < b.dmPelsHeight;
            return a.dmDisplayFrequency < b.dmDisplayFrequency;
        });
        if (g_modes.size() > 500) g_modes.erase(g_modes.begin(), g_modes.end() - 500);  // renderer stops at 512
    }
    Log("Display: %zu modes offered to the renderer (desktop %lux%lu@%lu, borderless=%d)", g_modes.size(), cur.dmPelsWidth,
        cur.dmPelsHeight, cur.dmDisplayFrequency, g_cfg.borderless);
    for (const DEVMODEA& m : g_modes) Log("Display:   %lux%lu@%lu", m.dmPelsWidth, m.dmPelsHeight, m.dmDisplayFrequency);
}

BOOL WINAPI hk_EnumDisplaySettingsA(LPCSTR device, DWORD index, DEVMODEA* dm) {
    if (device || index == ENUM_CURRENT_SETTINGS || index == ENUM_REGISTRY_SETTINGS) return o_EnumDisplaySettingsA(device, index, dm);
    BuildModes();
    if (index >= g_modes.size()) return FALSE;
    *dm = g_modes[index];
    dm->dmSize = sizeof(DEVMODEA);
    dm->dmDriverExtra = 0;
    return TRUE;
}

LONG WINAPI hk_ChangeDisplaySettingsA(DEVMODEA* dm, DWORD flags) {
    if (g_cfg.borderless) {
        if (dm) Log("Display: mode change to %lux%lu ignored (borderless)", dm->dmPelsWidth, dm->dmPelsHeight);
        return DISP_CHANGE_SUCCESSFUL;
    }
    LONG r = o_ChangeDisplaySettingsA(dm, flags);
    if (r != DISP_CHANGE_SUCCESSFUL && dm && (dm->dmFields & DM_DISPLAYFREQUENCY)) {
        // Refresh rates are reported rounded (e.g. 120 for 119.88); let the driver pick the closest.
        DEVMODEA copy = *dm;
        copy.dmFields &= ~DM_DISPLAYFREQUENCY;
        r = o_ChangeDisplaySettingsA(&copy, flags);
    }
    if (dm) Log("Display: ChangeDisplaySettings %lux%lu@%lu -> %ld", dm->dmPelsWidth, dm->dmPelsHeight, dm->dmDisplayFrequency, r);
    return r;
}

bool IsGameWindow(HWND wnd) {
    for (const auto& p : g_wndProcs)
        if (p.first == wnd) return true;
    return false;
}

// The renderer's window procedure minimizes a fullscreen window on WM_KILLFOCUS and, with the
// mouse not going through DirectInput, re-centres the cursor on every WM_MOUSEMOVE.
LRESULT CALLBACK SubclassProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC orig = nullptr;
    for (const auto& p : g_wndProcs)
        if (p.first == wnd) orig = p.second;
    if (!orig) return DefWindowProcA(wnd, msg, wp, lp);

    // Borderless is a window: alt-tab should leave it in place instead of minimizing it. In background
    // mode the game must not react to losing focus at all. WM_SETFOCUS only undoes what WM_KILLFOCUS
    // did, so it can still go through.
    if (msg == WM_KILLFOCUS && (g_cfg.runInBackground || (g_cfg.borderless && wnd == g_fullscreenWnd)))
        return DefWindowProcA(wnd, msg, wp, lp);
    // Never let a game running behind other windows move or hide the user's cursor.
    if (g_cfg.runInBackground && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && o_GetForegroundWindow() != wnd)
        return DefWindowProcA(wnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        for (auto it = g_wndProcs.begin(); it != g_wndProcs.end(); ++it)
            if (it->first == wnd) {
                g_wndProcs.erase(it);
                break;
            }
        SetWindowLongPtrA(wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
    }
    return CallWindowProcA(orig, wnd, msg, wp, lp);
}

// After each frame the renderer sleeps 100 ms when another process owns the foreground window,
// which throttles the game to ~10 fps in the background. In background mode it always looks focused.
HWND WINAPI hk_GetForegroundWindow() {
    HWND fg = o_GetForegroundWindow();
    if (g_cfg.runInBackground && !g_wndProcs.empty() && !IsGameWindow(fg)) return g_wndProcs.back().first;
    return fg;
}

HWND WINAPI hk_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu,
                               HINSTANCE inst, LPVOID param) {
    // Windowed modes ("VID_MODE=desktop") have a caption; leave those alone.
    const bool fullscreen = g_cfg.borderless && !parent && !(style & WS_CAPTION);
    if (fullscreen) {
        RECT r = PrimaryMonitorRect();
        x = r.left, y = r.top, w = r.right - r.left, h = r.bottom - r.top;
        style = (style & ~(WS_THICKFRAME | WS_BORDER | WS_DLGFRAME)) | WS_POPUP;
        ex &= ~(WS_EX_TOPMOST | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME);
    }
    HWND wnd = o_CreateWindowExA(ex, cls, title, style, x, y, w, h, parent, menu, inst, param);
    if (fullscreen) {
        g_fullscreenWnd = wnd;
        Log("Display: borderless window %p at %d,%d %dx%d", (void*)wnd, x, y, w, h);
    }
    if (wnd && !parent) {
        auto orig = reinterpret_cast<WNDPROC>(SetWindowLongPtrA(wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SubclassProc)));
        if (orig) g_wndProcs.emplace_back(wnd, orig);
    }
    return wnd;
}

BOOL WINAPI hk_SetWindowPos(HWND wnd, HWND after, int x, int y, int w, int h, UINT flags) {
    if (wnd && wnd == g_fullscreenWnd && g_cfg.borderless) {
        RECT r = PrimaryMonitorRect();
        x = r.left, y = r.top, w = r.right - r.left, h = r.bottom - r.top;
        if (after == HWND_TOPMOST) after = HWND_TOP;
    }
    return o_SetWindowPos(wnd, after, x, y, w, h, flags);
}

}  // namespace

void Display_OnRendererLoaded(HMODULE mod) {
    struct Hook {
        const char* name;
        void* fn;
        void** orig;
    } hooks[] = {
        {"EnumDisplaySettingsA", (void*)hk_EnumDisplaySettingsA, (void**)&o_EnumDisplaySettingsA},
        {"ChangeDisplaySettingsA", (void*)hk_ChangeDisplaySettingsA, (void**)&o_ChangeDisplaySettingsA},
        {"CreateWindowExA", (void*)hk_CreateWindowExA, (void**)&o_CreateWindowExA},
        {"SetWindowPos", (void*)hk_SetWindowPos, (void**)&o_SetWindowPos},
        {"GetForegroundWindow", (void*)hk_GetForegroundWindow, (void**)&o_GetForegroundWindow},
    };
    for (const Hook& h : hooks)
        if (!PatchImport(mod, "USER32.dll", h.name, h.fn, h.orig)) Log("Display: import %s not found", h.name);
}

}  // namespace rf
