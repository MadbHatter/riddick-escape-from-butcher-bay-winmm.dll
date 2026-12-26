// Optional frame rate cap ([Display] FpsLimit=N): paces the renderer's SwapBuffers.
// With logging on, also writes frame-time statistics to the log every 10 seconds.
#include "common.h"

#include <algorithm>
#include <vector>

namespace rf {
namespace {

BOOL(WINAPI* o_SwapBuffers)(HDC);
LONGLONG g_freq, g_period, g_next;
HANDLE g_timer;
LONGLONG g_lastFrame, g_windowStart;
std::vector<float> g_frameMs;

LONGLONG Now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void WaitUntil(LONGLONG deadline) {
    // Sleep on the high-resolution timer until ~1 ms before the deadline, then spin the rest.
    const LONGLONG spin = g_freq / 1000;
    LONGLONG left = deadline - Now();
    if (g_timer && left > spin) {
        LARGE_INTEGER due;
        due.QuadPart = -((left - spin) * 10000000 / g_freq);  // relative, 100 ns units
        if (SetWaitableTimer(g_timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(g_timer, INFINITE);
    }
    while (Now() < deadline) YieldProcessor();
}

void RecordFrame() {
    const LONGLONG now = Now();
    if (g_lastFrame) g_frameMs.push_back(static_cast<float>((now - g_lastFrame) * 1000.0 / g_freq));
    else g_windowStart = now;
    g_lastFrame = now;
    if (now - g_windowStart < 10 * g_freq || g_frameMs.empty()) return;
    const double seconds = static_cast<double>(now - g_windowStart) / g_freq;
    const size_t n = g_frameMs.size();
    std::sort(g_frameMs.begin(), g_frameMs.end());
    const float p99 = g_frameMs[std::min(n - 1, n * 99 / 100)];
    Log("FPS: %.1f avg, 1%% low %.1f, worst frame %.1f ms (%zu frames)", n / seconds, 1000.0f / p99, g_frameMs.back(), n);
    g_frameMs.clear();
    g_windowStart = now;
}

BOOL WINAPI hk_SwapBuffers(HDC dc) {
    if (g_period) {
        const LONGLONG now = Now();
        // After a hitch (loading, alt-tab) start over instead of rendering a burst of frames to catch up.
        if (g_next == 0 || now - g_next > g_period) g_next = now;
        else WaitUntil(g_next);
        g_next += g_period;
    }
    const BOOL ok = o_SwapBuffers(dc);
    if (g_cfg.log) RecordFrame();
    return ok;
}

}  // namespace

void Fps_OnRendererLoaded(HMODULE rndrgl) {
    if (g_cfg.fpsLimit <= 0 && !g_cfg.log) return;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_freq = f.QuadPart;
    g_frameMs.reserve(4096);
    if (g_cfg.fpsLimit <= 0) {
        if (!PatchImport(rndrgl, "GDI32.dll", "SwapBuffers", (void*)hk_SwapBuffers, (void**)&o_SwapBuffers)) Log("FPS: import SwapBuffers not found");
        return;
    }
    g_period = g_freq / g_cfg.fpsLimit;
    g_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!g_timer) {
        // Before Windows 10 1803: a plain timer, which needs the system timer period at 1 ms. Ask the
        // real winmm.dll (this DLL only forwards to it).
        g_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        wchar_t path[MAX_PATH];
        GetSystemDirectoryW(path, MAX_PATH);
        wcscat_s(path, L"\\winmm.dll");
        if (HMODULE winmm = GetModuleHandleW(path))
            if (auto begin = reinterpret_cast<UINT(WINAPI*)(UINT)>(GetProcAddress(winmm, "timeBeginPeriod"))) begin(1);
    }
    if (!PatchImport(rndrgl, "GDI32.dll", "SwapBuffers", (void*)hk_SwapBuffers, (void**)&o_SwapBuffers)) {
        Log("FPS: import SwapBuffers not found");
        return;
    }
    Log("FPS: capped at %d", g_cfg.fpsLimit);
}

}  // namespace rf
