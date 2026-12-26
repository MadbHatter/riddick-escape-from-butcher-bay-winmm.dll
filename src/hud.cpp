// 4:3 HUD on widescreen displays.
//
// The engine's 2D layer (CRC_Util2D, statically linked into SbzEngine.exe and GameWorld_*.dll) lays
// out the HUD, menus and text in a 640x480 virtual space. SetCoordinateScale(w/640, h/480) stores the
// scale at +0xFC/+0x100 and the builder at the start of this file's patterns turns it into a 4x4
// matrix at +0xBC that every 2D vertex goes through, so on a 16:9 screen everything is stretched by
// a third. After the builder runs we make the matrix uniform and center it (4:3 pillarbox). Untextured
// rects spanning the whole virtual width (fades, flashes, letterbox bars) go through the CPU transform
// helper; for those we restore the stretched mapping so they still cover the screen.
// The 3D camera is already Hor+ (CRC_Viewport derives the focal length from the view height), so it
// is left alone.
#include "common.h"

#include <MinHook.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace rf {

namespace {

#if defined(_WIN64)
// CRC_Util2D layout (x64)
constexpr size_t kMatrix = 0xBC;     // TMatrix4<float>, row-major, translation in row 3
constexpr size_t kCoordScale = 0xFC; // float x, y
constexpr size_t kViewRect = 0x150;  // int x0, y0, x1, y1 (embedded viewport rect)
constexpr size_t kTexSize = 0xB4;    // int w, h of the current texture; 1x1 when drawing untextured

// void CRC_Util2D::UpdateTransform()   -- sub rsp,78h / ... / mov eax,[rdi+150h]
const char* const kBuilderPattern = "48 83 EC 78 48 89 5C 24 70 48 89 7C 24 68 48 8B F9 8B 87 50 01 00 00";
constexpr int kBuilderCallOffset = -1;  // pattern is the builder itself
// static void TransformVerts(const CVec3* src, CVec3* dst, const CMat4* m, int n)
const char* const kTransformPatterns[] = {"45 85 C9 4D 63 D1 0F 8E ?? 00 00 00 48 8D 41 08 48 83 C2 08"};
#else
// CRC_Util2D layout (x86: same in the x87, SSE and SSE2 builds)
constexpr size_t kMatrix = 0x78;
constexpr size_t kCoordScale = 0xB8;
constexpr size_t kViewRect = 0x10C;
constexpr size_t kTexSize = 0x70;

// CRC_Util2D::SetCoordinateScale(const CVec2&): stores +B8/+BC, then calls UpdateTransform.
// The builder's own code differs per build (x87/SSE), so it is reached through this call.
const char* const kBuilderPattern = "55 8B EC 8B 45 08 8B 10 89 91 B8 00 00 00 8B 40 04 89 81 BC 00 00 00 E8";
constexpr int kBuilderCallOffset = 23;  // E8 rel32
// static void __cdecl TransformVerts(src, dst, m, n): SSE builds use a long jle, the x87 build a short one
const char* const kTransformPatterns[] = {
    "55 8B EC 56 8B 75 14 85 F6 0F 8E ?? ?? ?? ?? 8B 4D 08 8B 55 0C 8B 45 10 83 C1 04 83 C2 08",
    "55 8B EC 56 8B 75 14 85 F6 7E ?? 8B 4D 08 8B 55 0C 8B 45 10 83 C1 04 83 C2 08",
};
#endif

struct Pillarbox {
    uintptr_t util;
    float m00, tx;   // matrix values we wrote (to detect a later Clear())
    float f;         // horizontal squeeze (sy / sx)
    float center;    // output-space x of the virtual center
    float width;     // virtual width (640 for the HUD)
};
std::vector<Pillarbox> g_boxes;

// x86: the builder is __thiscall (this in ECX); a __fastcall with an unused EDX slot is ABI-identical.
using BuilderFn = void(__fastcall*)(void* util, void* unused);
using TransformFn = void(__cdecl*)(const float* src, float* dst, const float* m, int n);

struct ModuleHooks {
    BuilderFn builder = nullptr;
    TransformFn transform = nullptr;
};
ModuleHooks g_sbz, g_gw;

template <class T>
T& At(void* base, size_t off) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + off);
}

Pillarbox* Find(uintptr_t util) {
    for (Pillarbox& b : g_boxes)
        if (b.util == util) return &b;
    return nullptr;
}

void AfterBuild(void* util) {
    const float sx = At<float>(util, kCoordScale), sy = At<float>(util, kCoordScale + 4);
    float* m = &At<float>(util, kMatrix);
    Pillarbox* box = Find(reinterpret_cast<uintptr_t>(util));
    if (!(sx > 0.0f && sy > 0.0f && sx > sy * 1.01f)) {  // not stretched wider than 4:3
        if (box) box->util = 0;
        return;
    }
    const int viewW = At<int>(util, kViewRect + 8) - At<int>(util, kViewRect);
    const float width = viewW / sx;
    const float f = sy / sx;
    const float center = m[0] * width * 0.5f + m[12];
    m[0] *= f;
    m[12] = center - m[0] * width * 0.5f;
    if (!box) {
        for (Pillarbox& b : g_boxes)
            if (!b.util) box = &b;
        if (!box) box = &g_boxes.emplace_back();
    }
    *box = {reinterpret_cast<uintptr_t>(util), m[0], m[12], f, center, width};
}

void __fastcall hk_BuilderSbz(void* util, void* unused) {
    g_sbz.builder(util, unused);
    AfterBuild(util);
}
void __fastcall hk_BuilderGw(void* util, void* unused) {
    g_gw.builder(util, unused);
    AfterBuild(util);
}

void Restretch(const float* src, float* dst, const float* m, int n) {
    if (n <= 0) return;
    const Pillarbox* box = Find(reinterpret_cast<uintptr_t>(m) - kMatrix);
    if (!box || box->m00 != m[0] || box->tx != m[12]) return;  // matrix was reset since we squeezed it
    float lo = src[0], hi = src[0];
    for (int i = 1; i < n; ++i) {
        lo = std::min(lo, src[i * 3]);
        hi = std::max(hi, src[i * 3]);
    }
    if (lo > 0.5f || hi < box->width - 0.5f) return;  // not a full-width element: keep it 4:3
    // Textured full-screen images (videos, loading screens, the mech visor with its gauges baked in)
    // are 4:3 artwork and stay 4:3. Untextured fills (fades, flashes, letterbox bars) and grabs of the
    // rendered frame (shown behind the loading icon between levels) must cover the screen; a grab's
    // texture is at least as large as the screen, which the artwork never is.
    void* util = reinterpret_cast<void*>(box->util);
    const int texW = At<int>(util, kTexSize), texH = At<int>(util, kTexSize + 4);
    const int viewW = At<int>(util, kViewRect + 8) - At<int>(util, kViewRect);
    const int viewH = At<int>(util, kViewRect + 12) - At<int>(util, kViewRect + 4);
    const bool screenGrab = texW >= viewW && texH >= viewH;
    if ((texW > 1 || texH > 1) && !screenGrab) return;
    for (int i = 0; i < n; ++i) dst[i * 3] = box->center + (dst[i * 3] - box->center) / box->f;
}

void __cdecl hk_TransformSbz(const float* src, float* dst, const float* m, int n) {
    // src may alias dst; keep the virtual x range before transforming.
    float tmp[3 * 64];
    const bool copy = src == dst && n <= 64;
    if (copy) memcpy(tmp, src, sizeof(float) * 3 * n);
    g_sbz.transform(src, dst, m, n);
    if (src != dst || copy) Restretch(copy ? tmp : src, dst, m, n);
}
void __cdecl hk_TransformGw(const float* src, float* dst, const float* m, int n) {
    float tmp[3 * 64];
    const bool copy = src == dst && n <= 64;
    if (copy) memcpy(tmp, src, sizeof(float) * 3 * n);
    g_gw.transform(src, dst, m, n);
    if (src != dst || copy) Restretch(copy ? tmp : src, dst, m, n);
}

uint8_t* FindUnique(HMODULE mod, const char* pattern) {
    std::vector<int> pat;
    for (const char* s = pattern; *s;) {
        while (*s == ' ') ++s;
        if (!*s) break;
        pat.push_back(s[0] == '?' ? -1 : (int)strtol(std::string(s, 2).c_str(), nullptr, 16));
        s += 2;
    }
    auto base = reinterpret_cast<uint8_t*>(mod);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    uint8_t* hit = nullptr;
    int hits = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t* p = base + sec->VirtualAddress;
        uint8_t* end = p + sec->Misc.VirtualSize - pat.size();
        for (; p < end; ++p) {
            size_t k = 0;
            while (k < pat.size() && (pat[k] < 0 || p[k] == pat[k])) ++k;
            if (k == pat.size()) hit = p, ++hits;
        }
    }
    return hits == 1 ? hit : nullptr;
}

void Install(HMODULE mod, const char* name, ModuleHooks& hooks, void* builderHook, void* transformHook) {
    uint8_t* builder = FindUnique(mod, kBuilderPattern);
    if (builder && kBuilderCallOffset >= 0) {
        int32_t rel;
        memcpy(&rel, builder + kBuilderCallOffset + 1, sizeof(rel));
        builder = builder + kBuilderCallOffset + 5 + rel;
    }
    uint8_t* transform = nullptr;
    for (const char* p : kTransformPatterns)
        if (!transform) transform = FindUnique(mod, p);
    if (!builder || !transform) {
        Log("HUD: %s: 2D layer not found (builder %p, transform %p), HUD stays stretched", name, (void*)builder, (void*)transform);
        return;
    }
    if (MH_CreateHook(builder, builderHook, (void**)&hooks.builder) != MH_OK ||
        MH_CreateHook(transform, transformHook, (void**)&hooks.transform) != MH_OK || MH_EnableHook(builder) != MH_OK ||
        MH_EnableHook(transform) != MH_OK) {
        Log("HUD: %s: hooking failed", name);
        return;
    }
    auto base = reinterpret_cast<uint8_t*>(mod);
    Log("HUD: %s: 4:3 HUD enabled (builder +0x%X, transform +0x%X)", name, (unsigned)(builder - base), (unsigned)(transform - base));
}

}  // namespace

void Hud_OnEngineModule(HMODULE mod, bool isGameWorld) {
    if (!g_cfg.hudFix) return;
    if (isGameWorld) Install(mod, "GameWorld", g_gw, (void*)hk_BuilderGw, (void*)hk_TransformGw);
    else Install(mod, "SbzEngine", g_sbz, (void*)hk_BuilderSbz, (void*)hk_TransformSbz);
}

}  // namespace rf
