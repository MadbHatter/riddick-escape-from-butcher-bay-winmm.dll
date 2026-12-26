// Mouse fix for MSystem's DirectInput mouse (CDI_Device_Mouse).
//
// The engine reads the buffered mouse with GetDeviceData into a 100-entry array (buffer size 100)
// and, when DirectInput reports DI_BUFFEROVERFLOW, throws the whole batch away. Each axis sample also
// becomes a separate engine input event. High polling rate mice overflow the buffer every frame,
// which makes aiming jump. We enlarge the device buffer, drain it completely, merge motion
// samples and always report success.
#include "common.h"
#include "mouse_coalesce.h"

#include <MinHook.h>

#include <algorithm>

namespace rf {

namespace {

constexpr GUID kGuidSysMouse = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
constexpr uintptr_t kDipropBufferSize = 1;  // MAKEDIPROP(1)
constexpr HRESULT kDiBufferOverflow = 1;

struct DIPropDword {
    DWORD size, headerSize, obj, how;
    DWORD data;
};

// COM vtable slots (IDirectInputA / IDirectInputDeviceA)
constexpr int kSlotRelease = 2;
constexpr int kSlotCreateDevice = 3;
constexpr int kSlotSetProperty = 6;
constexpr int kSlotGetDeviceData = 10;

using CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, void**, void*);
using CreateDeviceFn = HRESULT(STDMETHODCALLTYPE*)(void*, const GUID&, void**, void*);
using ReleaseFn = ULONG(STDMETHODCALLTYPE*)(void*);
using SetPropertyFn = HRESULT(STDMETHODCALLTYPE*)(void*, const GUID*, const DIPropDword*);
using GetDeviceDataFn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, DIObjectData*, DWORD*, DWORD);

CreateFn o_DirectInputCreateA;
CreateDeviceFn o_CreateDevice;
ReleaseFn o_Release;
SetPropertyFn o_SetProperty;
GetDeviceDataFn o_GetDeviceData;

void* g_mouse = nullptr;
MouseCoalescer g_queue;
uint32_t g_reads = 0, g_merged = 0, g_overflows = 0;

template <class T>
void PatchSlot(void* obj, int slot, T hook, T& original) {
    void** vtbl = *reinterpret_cast<void***>(obj);
    if (vtbl[slot] == reinterpret_cast<void*>(hook)) return;  // vtables are shared between instances
    original = reinterpret_cast<T>(vtbl[slot]);
    DWORD old;
    VirtualProtect(&vtbl[slot], sizeof(void*), PAGE_READWRITE, &old);
    vtbl[slot] = reinterpret_cast<void*>(hook);
    VirtualProtect(&vtbl[slot], sizeof(void*), old, &old);
}

HRESULT STDMETHODCALLTYPE hk_GetDeviceData(void* self, DWORD cb, DIObjectData* out, DWORD* inOut, DWORD flags) {
    if (self != g_mouse || cb != sizeof(DIObjectData) || !out || !inOut || flags != 0)
        return o_GetDeviceData(self, cb, out, inOut, flags);

    DIObjectData chunk[256];
    HRESULT last = S_OK;
    for (;;) {
        DWORD n = 256;
        last = o_GetDeviceData(self, cb, chunk, &n, 0);
        if (FAILED(last)) break;
        if (last == kDiBufferOverflow) ++g_overflows;
        g_reads += n;
        for (DWORD i = 0; i < n; ++i) g_queue.Push(chunk[i]);
        if (n < 256) break;
    }
    if (FAILED(last)) {
        // Device lost / not acquired: let the engine reacquire; stale motion is useless afterwards.
        g_queue.Clear();
        *inOut = 0;
        return last;
    }
    *inOut = (DWORD)g_queue.Pop(out, *inOut);
    g_merged += *inOut;
    if (g_reads >= 200000) {
        Log("Mouse: %u samples -> %u events (%u DirectInput overflows absorbed)", g_reads, g_merged, g_overflows);
        g_reads = g_merged = g_overflows = 0;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE hk_SetProperty(void* self, const GUID* prop, const DIPropDword* value) {
    if (self == g_mouse && reinterpret_cast<uintptr_t>(prop) == kDipropBufferSize && value) {
        DIPropDword v = *value;
        v.data = std::max<DWORD>(v.data, (DWORD)g_cfg.mouseBufferSize);
        HRESULT hr = o_SetProperty(self, prop, &v);
        Log("Mouse: buffer size %lu -> %lu (hr 0x%08lX)", value->data, v.data, (unsigned long)hr);
        if (SUCCEEDED(hr)) return hr;
    }
    return o_SetProperty(self, prop, value);
}

ULONG STDMETHODCALLTYPE hk_Release(void* self) {
    ULONG refs = o_Release(self);
    if (refs == 0 && self == g_mouse) {
        g_mouse = nullptr;  // the address may be reused by another device (e.g. the keyboard)
        g_queue.Clear();
    }
    return refs;
}

HRESULT STDMETHODCALLTYPE hk_CreateDevice(void* self, const GUID& guid, void** device, void* outer) {
    HRESULT hr = o_CreateDevice(self, guid, device, outer);
    if (SUCCEEDED(hr) && device && *device && IsEqualGUID(guid, kGuidSysMouse)) {
        g_mouse = *device;
        g_queue.Clear();
        PatchSlot(g_mouse, kSlotGetDeviceData, &hk_GetDeviceData, o_GetDeviceData);
        PatchSlot(g_mouse, kSlotSetProperty, &hk_SetProperty, o_SetProperty);
        PatchSlot(g_mouse, kSlotRelease, &hk_Release, o_Release);
        Log("Mouse: DirectInput mouse device %p hooked", g_mouse);
    }
    return hr;
}

HRESULT WINAPI hk_DirectInputCreateA(HINSTANCE inst, DWORD version, void** di, void* outer) {
    HRESULT hr = o_DirectInputCreateA(inst, version, di, outer);
    Log("Mouse: DirectInputCreateA(version 0x%lX) -> 0x%08lX", version, (unsigned long)hr);
    if (SUCCEEDED(hr) && di && *di) PatchSlot(*di, kSlotCreateDevice, &hk_CreateDevice, o_CreateDevice);
    return hr;
}

}  // namespace

void Input_OnDInputLoaded(HMODULE dinput) {
    if (!g_cfg.mouseFix) return;
    void* target = reinterpret_cast<void*>(GetProcAddress(dinput, "DirectInputCreateA"));
    if (!target || MH_CreateHook(target, (void*)hk_DirectInputCreateA, (void**)&o_DirectInputCreateA) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        Log("Mouse: could not hook DirectInputCreateA");
        return;
    }
    Log("Mouse: DirectInputCreateA hooked");
}

}  // namespace rf
