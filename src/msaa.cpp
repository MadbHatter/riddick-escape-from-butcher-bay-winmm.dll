// Anti-aliasing from the ini ([Graphics] Antialiasing=2/4/8).
//
// The renderer's own MSAA needs GL_ADVPIXELFORMAT=1 (crashes during init on current drivers) plus the
// console command vmultisampletaps on every launch. Instead, swap the pixel format the renderer sets
// on its window for the same format with multisampling; GL_MULTISAMPLE is on by default and the
// renderer only touches it when vmultisampletaps changes.
#include "common.h"

namespace rf {
namespace {

using ChooseFn = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*);

constexpr int kDrawToWindow = 0x2001, kSupportOpenGL = 0x2010, kDoubleBuffer = 0x2011, kPixelType = 0x2013,
              kTypeRgba = 0x202B, kColorBits = 0x2014, kAlphaBits = 0x201B, kDepthBits = 0x2022,
              kStencilBits = 0x2023, kAcceleration = 0x2003, kFullAcceleration = 0x2027, kSampleBuffers = 0x2041,
              kSamples = 0x2042;

BOOL(WINAPI* o_SetPixelFormat)(HDC, int, const PIXELFORMATDESCRIPTOR*);
ChooseFn g_choose;
bool g_lookedUp;

// wglChoosePixelFormatARB is only reachable through a current context, which needs a window with a
// pixel format of its own: use a throwaway hidden one.
ChooseFn LookUpChoose() {
    HWND wnd = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
    if (!wnd) return nullptr;
    ChooseFn fn = nullptr;
    HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    int fmt = ChoosePixelFormat(dc, &pfd);
    if (fmt && SetPixelFormat(dc, fmt, &pfd)) {
        HGLRC prevCtx = wglGetCurrentContext();
        HDC prevDc = wglGetCurrentDC();
        if (HGLRC ctx = wglCreateContext(dc)) {
            if (wglMakeCurrent(dc, ctx)) fn = reinterpret_cast<ChooseFn>(wglGetProcAddress("wglChoosePixelFormatARB"));
            wglMakeCurrent(prevDc, prevCtx);
            wglDeleteContext(ctx);
        }
    }
    ReleaseDC(wnd, dc);
    DestroyWindow(wnd);
    return fn;
}

int ChooseMultisampled(HDC dc, int fmt) {
    PIXELFORMATDESCRIPTOR cur = {};
    if (!DescribePixelFormat(dc, fmt, sizeof(cur), &cur) || !(cur.dwFlags & PFD_SUPPORT_OPENGL)) return 0;
    if (!g_lookedUp) {
        g_lookedUp = true;
        g_choose = LookUpChoose();
        if (!g_choose) Log("AA: wglChoosePixelFormatARB unavailable, anti-aliasing off");
    }
    if (!g_choose) return 0;
    for (int samples = g_cfg.antialiasing; samples >= 2; samples /= 2) {
        const int attribs[] = {kDrawToWindow, 1, kSupportOpenGL, 1, kAcceleration, kFullAcceleration,
                               kDoubleBuffer, (cur.dwFlags & PFD_DOUBLEBUFFER) ? 1 : 0, kPixelType, kTypeRgba,
                               kColorBits, cur.cColorBits, kAlphaBits, cur.cAlphaBits, kDepthBits, cur.cDepthBits,
                               kStencilBits, cur.cStencilBits, kSampleBuffers, 1, kSamples, samples, 0};
        int out = 0;
        UINT n = 0;
        if (g_choose(dc, attribs, nullptr, 1, &out, &n) && n > 0) {
            Log("AA: %dx MSAA (pixel format %d instead of %d; color %d alpha %d depth %d stencil %d)", samples, out, fmt,
                cur.cColorBits, cur.cAlphaBits, cur.cDepthBits, cur.cStencilBits);
            return out;
        }
    }
    Log("AA: no multisampled pixel format matches format %d, anti-aliasing off", fmt);
    return 0;
}

BOOL WINAPI hk_SetPixelFormat(HDC dc, int fmt, const PIXELFORMATDESCRIPTOR* pfd) {
    if (int ms = ChooseMultisampled(dc, fmt)) {
        PIXELFORMATDESCRIPTOR desc = {};
        DescribePixelFormat(dc, ms, sizeof(desc), &desc);
        if (o_SetPixelFormat(dc, ms, &desc)) return TRUE;
        Log("AA: SetPixelFormat(%d) failed (%lu), using the renderer's format", ms, GetLastError());
    }
    return o_SetPixelFormat(dc, fmt, pfd);
}

}  // namespace

void Msaa_OnRendererLoaded(HMODULE rndrgl) {
    if (g_cfg.antialiasing < 2) return;
    if (!PatchImport(rndrgl, "GDI32.dll", "SetPixelFormat", (void*)hk_SetPixelFormat, (void**)&o_SetPixelFormat))
        Log("AA: import SetPixelFormat not found");
}

}  // namespace rf
