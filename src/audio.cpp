// Sound keeps playing when the game is not focused (optional).
//
// The engine creates its DirectSound buffers without DSBCAPS_GLOBALFOCUS, so DirectSound silences
// them whenever another application has focus. EAX (eax.dll) goes through the same dsound.dll entry.
#include "common.h"

#include <MinHook.h>

namespace rf {

namespace {

constexpr DWORD kPrimaryBuffer = 0x00000001;  // DSBCAPS_PRIMARYBUFFER
constexpr DWORD kGlobalFocus = 0x00008000;    // DSBCAPS_GLOBALFOCUS
constexpr int kSlotCreateSoundBuffer = 3;     // IDirectSound(8)::CreateSoundBuffer

struct BufferDesc {  // DSBUFFERDESC
    DWORD size, flags, bufferBytes, reserved;
    void* format;
    GUID algorithm;  // DirectX 7+ only; present when size >= sizeof(BufferDesc)
};

using CreateFn = HRESULT(WINAPI*)(const GUID*, void**, void*);
using CreateBufferFn = HRESULT(STDMETHODCALLTYPE*)(void*, const BufferDesc*, void**, void*);

CreateFn o_DirectSoundCreate8, o_DirectSoundCreate;
CreateBufferFn o_CreateSoundBuffer;

HRESULT STDMETHODCALLTYPE hk_CreateSoundBuffer(void* self, const BufferDesc* desc, void** buffer, void* outer) {
    if (!desc || (desc->flags & kPrimaryBuffer) || desc->size > sizeof(BufferDesc)) return o_CreateSoundBuffer(self, desc, buffer, outer);
    BufferDesc copy = {};
    memcpy(&copy, desc, desc->size);
    copy.flags |= kGlobalFocus;
    return o_CreateSoundBuffer(self, &copy, buffer, outer);
}

void PatchDevice(void* ds) {
    void** vtbl = *reinterpret_cast<void***>(ds);
    if (vtbl[kSlotCreateSoundBuffer] == reinterpret_cast<void*>(hk_CreateSoundBuffer)) return;
    o_CreateSoundBuffer = reinterpret_cast<CreateBufferFn>(vtbl[kSlotCreateSoundBuffer]);
    DWORD old;
    VirtualProtect(&vtbl[kSlotCreateSoundBuffer], sizeof(void*), PAGE_READWRITE, &old);
    vtbl[kSlotCreateSoundBuffer] = reinterpret_cast<void*>(hk_CreateSoundBuffer);
    VirtualProtect(&vtbl[kSlotCreateSoundBuffer], sizeof(void*), old, &old);
    Log("Audio: sound keeps playing when unfocused");
}

HRESULT WINAPI hk_DirectSoundCreate8(const GUID* dev, void** ds, void* outer) {
    HRESULT hr = o_DirectSoundCreate8(dev, ds, outer);
    if (SUCCEEDED(hr) && ds && *ds) PatchDevice(*ds);
    return hr;
}

HRESULT WINAPI hk_DirectSoundCreate(const GUID* dev, void** ds, void* outer) {
    HRESULT hr = o_DirectSoundCreate(dev, ds, outer);
    if (SUCCEEDED(hr) && ds && *ds) PatchDevice(*ds);
    return hr;
}

}  // namespace

void Audio_OnDSoundLoaded(HMODULE dsound) {
    if (g_cfg.muteWhenUnfocused) return;
    struct {
        const char* name;
        void* hook;
        void** orig;
    } hooks[] = {
        {"DirectSoundCreate8", (void*)hk_DirectSoundCreate8, (void**)&o_DirectSoundCreate8},
        {"DirectSoundCreate", (void*)hk_DirectSoundCreate, (void**)&o_DirectSoundCreate},
    };
    for (const auto& h : hooks) {
        void* target = reinterpret_cast<void*>(GetProcAddress(dsound, h.name));
        if (!target || MH_CreateHook(target, h.hook, h.orig) != MH_OK || MH_EnableHook(target) != MH_OK)
            Log("Audio: could not hook %s", h.name);
    }
}

}  // namespace rf
