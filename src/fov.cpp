// Field of view ([Display] Fov=N, degrees).
//
// The player camera (GameClasses) starts from a 90 degree constant, subtracts zoom and calls
// CRC_Viewport::SetFOV followed by SetBackPlane. Cutscene and scripted cameras supply their own value
// on other branches. Point the camera's reads of that constant at our own value, so gameplay FOV and
// zoom change while cutscenes keep their framing. 90 is measured across a 4:3 area; the 3D view is
// Hor+, so widescreen shows more.
#include "common.h"

#include <cstdint>
#include <cstring>
#include <vector>

namespace rf {
namespace {

float* g_fov;  // within +-2 GB of GameClasses (x64 code addresses it RIP-relative)

struct Range {
    uint8_t* begin;
    uint8_t* end;
};

Range CodeRange(HMODULE mod) {
    auto base = reinterpret_cast<uint8_t*>(mod);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
        if (sec->Characteristics & IMAGE_SCN_CNT_CODE) return {base + sec->VirtualAddress, base + sec->VirtualAddress + sec->Misc.VirtualSize};
    return {nullptr, nullptr};
}

bool InModule(HMODULE mod, const void* p) {
    auto base = reinterpret_cast<uint8_t*>(mod);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    return p >= base && p < base + nt->OptionalHeader.SizeOfImage;
}

// IAT slot of the MSystem.dll import whose decorated name contains `part`.
void** ImportSlot(HMODULE mod, const char* part) {
    auto base = reinterpret_cast<uint8_t*>(mod);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); dir.VirtualAddress && desc->Name; ++desc) {
        if (lstrcmpiA(reinterpret_cast<const char*>(base + desc->Name), "MSystem.dll") != 0) continue;
        auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
        auto slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots)
            if (!IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) &&
                strstr(reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name, part))
                return reinterpret_cast<void**>(&slots->u1.Function);
    }
    return nullptr;
}

// Target slot of an indirect jmp/call (FF 25 / FF 15) at p.
void** IndirectSlot(const uint8_t* p) {
    int32_t d;
    memcpy(&d, p + 2, 4);
#if defined(_WIN64)
    return reinterpret_cast<void**>(const_cast<uint8_t*>(p) + 6 + d);
#else
    return reinterpret_cast<void**>(static_cast<uintptr_t>(static_cast<uint32_t>(d)));
#endif
}

// Return addresses of every call that reaches `slot`, directly or through a jmp thunk.
std::vector<uint8_t*> CallsTo(Range code, void** slot) {
    std::vector<uint8_t*> thunks, out;
    for (uint8_t* p = code.begin; p + 6 <= code.end; ++p)
        if (p[0] == 0xFF && p[1] == 0x25 && IndirectSlot(p) == slot) thunks.push_back(p);
    for (uint8_t* p = code.begin; p + 6 <= code.end; ++p) {
        if (p[0] == 0xFF && p[1] == 0x15 && IndirectSlot(p) == slot) out.push_back(p + 6);
        if (p[0] == 0xE8) {
            int32_t d;
            memcpy(&d, p + 1, 4);
            for (uint8_t* t : thunks)
                if (p + 5 + d == t) out.push_back(p + 5);
        }
    }
    return out;
}

float* AllocNear(HMODULE mod) {
#if defined(_WIN64)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    uintptr_t addr = (reinterpret_cast<uintptr_t>(mod) & ~(gran - 1)) - gran;
    for (int i = 0; i < 0x4000; ++i, addr -= gran)  // up to 1 GB below the module
        if (void* p = VirtualAlloc(reinterpret_cast<void*>(addr), gran, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) return static_cast<float*>(p);
    return nullptr;
#else
    (void)mod;
    static float value;
    return &value;
#endif
}

}  // namespace

void Fov_OnGameClassesLoaded(HMODULE mod) {
    if (g_cfg.fov <= 0 || g_cfg.fov == 90) return;
    const Range code = CodeRange(mod);
    void** fovSlot = ImportSlot(mod, "SetFOV@CRC_Viewport");
    void** backSlot = ImportSlot(mod, "SetBackPlane@CRC_Viewport");
    if (!code.begin || !fovSlot || !backSlot) {
        Log("FOV: SetFOV/SetBackPlane imports not found");
        return;
    }
    uint8_t* site = nullptr;
    int sites = 0;
    const std::vector<uint8_t*> backCalls = CallsTo(code, backSlot);
    for (uint8_t* f : CallsTo(code, fovSlot))
        for (uint8_t* b : backCalls)
            if (b > f && b - f <= 0x18) site = f, ++sites;
    if (sites != 1) {
        Log("FOV: player camera not found (%d candidates)", sites);
        return;
    }
    if (!g_fov && !(g_fov = AllocNear(mod))) {
        Log("FOV: no memory near GameClasses");
        return;
    }
    *g_fov = static_cast<float>(g_cfg.fov);

    // Redirect memory operands in the camera code that read the 90 degree constant.
    int patched = 0;
    for (uint8_t* p = site - 0x200; p + 4 <= site; ++p) {
        uint32_t raw;
        memcpy(&raw, p, 4);
#if defined(_WIN64)
        // RIP-relative operand (ModRM mod=00 rm=101) at the end of an SSE load: target = next ip + disp.
        if ((p[-1] & 0xC7) != 0x05) continue;
        const float* target = reinterpret_cast<const float*>(p + 4 + static_cast<int32_t>(raw));
        if (!InModule(mod, target) || *target != 90.0f) continue;
        const int64_t disp = reinterpret_cast<uint8_t*>(g_fov) - (p + 4);
        if (disp != static_cast<int32_t>(disp)) continue;
        const int32_t value = static_cast<int32_t>(disp);
#else
        const float* target = reinterpret_cast<const float*>(static_cast<uintptr_t>(raw));
        if (!InModule(mod, target) || *target != 90.0f) continue;
        const uint32_t value = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_fov));
#endif
        DWORD old;
        VirtualProtect(p, 4, PAGE_EXECUTE_READWRITE, &old);
        memcpy(p, &value, 4);
        VirtualProtect(p, 4, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, 4);
        ++patched;
        p += 3;
    }
    if (!patched) {
        Log("FOV: 90 degree constant not found near the player camera");
        return;
    }
    Log("FOV: player camera at %d degrees (%d reads redirected at +0x%X)", g_cfg.fov, patched,
        static_cast<unsigned>(site - reinterpret_cast<uint8_t*>(mod)));
    Viewmodel_OnPlayerCamera(site);
}

}  // namespace rf
