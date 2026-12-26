// Keeps Riddick's own body (hands, weapon, legs) looking like the game's default FOV when Fov= widens
// the world ([Display] FovKeepHands=1).
//
// The first-person "view model" is Riddick's full body, drawn with the world camera. A wider FOV
// shrinks things on screen by k = tan(fov/2) / tan(stock/2), so the local player's models are
// enlarged by k across and up/down in camera space before they are queued for rendering: then
// they project exactly as with the stock FOV. Skinned models take their pose from world-space
// bone matrices that are already evaluated at that point, so those are adjusted too.
#include "common.h"

#include <MinHook.h>

#include <cmath>
#include <cstdint>
#include <cstring>

namespace rf {
namespace {

struct Layout {
    int addModelSlot;     // CXR_EngineImpl::Render_AddModel(model, const CMat4Dfp32&, const CXR_AnimState&, mode, flags)
    int viewContextSlot;  // CXR_EngineImpl: returns the current CXR_ViewContextImpl
    size_t camera;        // CXR_ViewContextImpl: camera matrix (rows right, down, forward, position)
    size_t skeleton;      // CXR_AnimState: CXR_SkeletonInstance*
    size_t worldBones;    // CXR_SkeletonInstance: list data of world-space bone matrices (CMat43fp32)
    size_t listCount;     // list data: element count
    size_t listItems;     // list data: element pointer
};
#if defined(_WIN64)
constexpr Layout kLayout = {16, 37, 0x700, 0x58, 0x28, 0x08, 0x20};
constexpr const char kSetFovExport[] = "?SetFOV@CRC_Viewport@@QEAAXM@Z";
#else
constexpr Layout kLayout = {16, 37, 0x674, 0x3C, 0x14, 0x04, 0x18};
constexpr const char kSetFovExport[] = "?SetFOV@CRC_Viewport@@QAEXM@Z";
#endif

constexpr int kLocalPlayer = 0x4;           // Render_AddModel flag GameClasses sets on the local player's models
constexpr float kFirstPersonRadius = 48.0f;  // camera within this horizontal distance of the model origin

uint8_t* g_cameraSite;    // return address of the player camera's SetFOV call
float g_cameraFov = 0;    // last FOV the player camera set
float g_fovDelta = 0;     // configured Fov - 90

// The engine's methods are __thiscall; on x86 a __fastcall with an unused EDX argument is the same ABI.
#if defined(_WIN64)
#define RF_THIS(t) t
#define RF_THIS_ARG(t) t
#else
#define RF_THIS(t) t, void*
#define RF_THIS_ARG(t) t, nullptr
#endif

// ---- the player camera's FOV, frame by frame (zoom changes it)
using SetFovFn = void(__fastcall*)(RF_THIS(void*), float);
SetFovFn o_SetFOV;
void __fastcall hk_SetFOV(RF_THIS(void* vp), float fov) {
    if (static_cast<uint8_t*>(__builtin_return_address(0)) == g_cameraSite) g_cameraFov = fov;
    o_SetFOV(RF_THIS_ARG(vp), fov);
}

float Scale() {
    const float stock = g_cameraFov - g_fovDelta;  // what the game would have used: zoom stays relative
    if (!(g_cameraFov > 1.0f && stock > 1.0f && g_cameraFov < 179.0f && stock < 179.0f)) return 1.0f;
    constexpr float kHalfDegToRad = 3.14159265f / 360.0f;
    return std::tan(g_cameraFov * kHalfDegToRad) / std::tan(stock * kHalfDegToRad);
}

// Camera space: x along c[0..2], y along c[4..6], z along c[8..10]; position c[12..14].
// v is a direction, or a point when it is given relative to the camera position.
void ScaleAcross(const float* c, float k, float* v) {
    const float x = (v[0] * c[0] + v[1] * c[1] + v[2] * c[2]) * k;
    const float y = (v[0] * c[4] + v[1] * c[5] + v[2] * c[6]) * k;
    const float z = v[0] * c[8] + v[1] * c[9] + v[2] * c[10];
    for (int i = 0; i < 3; ++i) v[i] = x * c[i] + y * c[4 + i] + z * c[8 + i];
}

void ScaleRow(const float* c, float k, float* r, bool point) {
    if (!point) return ScaleAcross(c, k, r);
    float v[3] = {r[0] - c[12], r[1] - c[13], r[2] - c[14]};
    ScaleAcross(c, k, v);
    for (int i = 0; i < 3; ++i) r[i] = v[i] + c[12 + i];
}

// A skeleton is evaluated once per frame but may be queued with several models (body, head, arms).
// Remember the first bone as written; the same values again mean "already adjusted".
struct Done {
    const void* skeleton;
    float firstBone[12];
};
Done g_done[16];
int g_doneNext;

void ScaleSkeleton(const char* as, const float* c, float k) {
    char* skel = *reinterpret_cast<char* const*>(as + kLayout.skeleton);
    if (!skel) return;
    char* list = *reinterpret_cast<char**>(skel + kLayout.worldBones);
    if (!list) return;
    const int count = *reinterpret_cast<int*>(list + kLayout.listCount);
    float* bones = *reinterpret_cast<float**>(list + kLayout.listItems);
    if (!bones || count <= 0 || count > 512) return;
    for (const Done& d : g_done)
        if (d.skeleton == skel && memcmp(d.firstBone, bones, sizeof(d.firstBone)) == 0) return;
    for (int b = 0; b < count; ++b) {
        float* m = bones + b * 12;  // CMat43fp32: three axis rows, then the position
        for (int row = 0; row < 4; ++row) ScaleRow(c, k, m + row * 3, row == 3);
    }
    Done& d = g_done[g_doneNext++ % 16];
    d.skeleton = skel;
    memcpy(d.firstBone, bones, sizeof(d.firstBone));
}

// The camera rows must be unit axes; anything else means the layout is not what we expect.
bool PlausibleCamera(const float* c) {
    for (int row = 0; row < 3; ++row) {
        const float* r = c + row * 4;
        const float len = r[0] * r[0] + r[1] * r[1] + r[2] * r[2];
        if (!(len > 0.98f && len < 1.02f)) return false;
    }
    return true;
}

// ---- Render_AddModel
using AddModelFn = char(__fastcall*)(RF_THIS(void*), void*, const float*, const char*, int, int);
AddModelFn o_AddModel;

char __fastcall hk_AddModel(RF_THIS(void* eng), void* model, const float* m, const char* as, int mode, int flags) {
    if (!(flags & kLocalPlayer) || mode != 0 || !as) return o_AddModel(RF_THIS_ARG(eng), model, m, as, mode, flags);
    const float k = Scale();
    if (k == 1.0f) return o_AddModel(RF_THIS_ARG(eng), model, m, as, mode, flags);
    using ViewContextFn = char*(__fastcall*)(RF_THIS(void*));
    char* vc = (*reinterpret_cast<ViewContextFn**>(eng))[kLayout.viewContextSlot](RF_THIS_ARG(eng));
    const float* c = vc ? reinterpret_cast<const float*>(vc + kLayout.camera) : nullptr;
    if (!c || !PlausibleCamera(c)) return o_AddModel(RF_THIS_ARG(eng), model, m, as, mode, flags);
    const float dx = m[12] - c[12], dy = m[13] - c[13];
    if (dx * dx + dy * dy > kFirstPersonRadius * kFirstPersonRadius)  // cutscene camera
        return o_AddModel(RF_THIS_ARG(eng), model, m, as, mode, flags);
    static bool logged;
    if (!logged) {
        logged = true;
        Log("FOV: first-person body drawn at the default FOV (scale %.3f)", k);
    }
    float out[16];
    memcpy(out, m, sizeof(out));
    for (int row = 0; row < 4; ++row) ScaleRow(c, k, out + row * 4, row == 3);
    ScaleSkeleton(as, c, k);
    return o_AddModel(RF_THIS_ARG(eng), model, out, as, mode, flags);
}

// ---- finding CXR_EngineImpl's vtable through its RTTI
void* const* FindVtable(HMODULE mod, const char* rttiName) {
    auto base = reinterpret_cast<uint8_t*>(mod);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const size_t size = nt->OptionalHeader.SizeOfImage;
    const size_t nameLen = strlen(rttiName) + 1;
    uint8_t* name = nullptr;
    for (size_t i = 0; i + nameLen <= size; ++i)
        if (memcmp(base + i, rttiName, nameLen) == 0) {
            name = base + i;
            break;
        }
    if (!name) return nullptr;
    uint8_t* typeDesc = name - 2 * sizeof(void*);  // { vftable, spare, name }
    // Complete object locator { signature, offset, cdOffset, type descriptor, class hierarchy, ... }:
    // x64 stores RVAs, x86 pointers; offset 0 is the primary vtable.
#if defined(_WIN64)
    const uint32_t want = static_cast<uint32_t>(typeDesc - base);
#else
    const uint32_t want = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(typeDesc));
#endif
    for (size_t i = 12; i + 4 <= size; i += 4) {
        uint32_t td;
        memcpy(&td, base + i, 4);
        if (td != want) continue;
        uint8_t* col = base + i - 12;
        uint32_t offset;
        memcpy(&offset, col + 4, 4);
        if (offset != 0) continue;
        const uintptr_t colAddr = reinterpret_cast<uintptr_t>(col);
        for (size_t j = 0; j + 2 * sizeof(void*) <= size; j += sizeof(void*)) {
            uintptr_t v;
            memcpy(&v, base + j, sizeof(v));
            if (v == colAddr) return reinterpret_cast<void* const*>(base + j + sizeof(void*));
        }
    }
    return nullptr;
}

}  // namespace

void Viewmodel_OnPlayerCamera(uint8_t* cameraSite) {
    if (!g_cfg.fovKeepHands) return;
    HMODULE mxr = GetModuleHandleW(L"MXR.dll");
    HMODULE msys = GetModuleHandleW(L"MSystem.dll");
    void* setFov = msys ? reinterpret_cast<void*>(GetProcAddress(msys, kSetFovExport)) : nullptr;
    void* const* vtbl = mxr ? FindVtable(mxr, ".?AVCXR_EngineImpl@@") : nullptr;
    if (!setFov || !vtbl) {
        Log("FOV: renderer entry points not found, hands use the wide FOV");
        return;
    }
    g_cameraSite = cameraSite;
    g_fovDelta = static_cast<float>(g_cfg.fov - 90);
    if (MH_CreateHook(setFov, reinterpret_cast<void*>(hk_SetFOV), reinterpret_cast<void**>(&o_SetFOV)) != MH_OK ||
        MH_EnableHook(setFov) != MH_OK) {
        Log("FOV: could not hook SetFOV, hands use the wide FOV");
        return;
    }
    void** slot = const_cast<void**>(vtbl + kLayout.addModelSlot);
    o_AddModel = reinterpret_cast<AddModelFn>(*slot);
    WritePointer(slot, reinterpret_cast<void*>(hk_AddModel));
    Log("FOV: hands and weapon keep the default FOV look");
}

}  // namespace rf
