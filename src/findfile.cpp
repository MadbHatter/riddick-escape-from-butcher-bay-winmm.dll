// 64-bit crash when saving: MCCDyn stores _findfirst() handles in a 32-bit long. Windows allocates
// find handles on the process heap, so once that grows past 2 GB the handle is truncated and
// sign-extended, and the next FindNextFileA (save folder scan during autosave) crashes inside
// RtlEnterCriticalSection. Give MCCDyn small handle numbers that survive the truncation.
#include "common.h"

#if defined(_WIN64)
namespace rf {
namespace {

constexpr uintptr_t kFirst = 0x1000;  // well below 2^31, never INVALID_HANDLE_VALUE
constexpr int kSlots = 256;

SRWLOCK g_lock = SRWLOCK_INIT;
HANDLE g_real[kSlots];

HANDLE(WINAPI* o_FindFirstFileA)(LPCSTR, LPWIN32_FIND_DATAA);
BOOL(WINAPI* o_FindNextFileA)(HANDLE, LPWIN32_FIND_DATAA);
BOOL(WINAPI* o_FindClose)(HANDLE);

int SlotOf(HANDLE h) {
    const uintptr_t v = reinterpret_cast<uintptr_t>(h);
    return v >= kFirst && v < kFirst + kSlots ? static_cast<int>(v - kFirst) : -1;
}

HANDLE Real(HANDLE h) {
    const int s = SlotOf(h);
    if (s < 0) return h;
    AcquireSRWLockShared(&g_lock);
    HANDLE r = g_real[s];
    ReleaseSRWLockShared(&g_lock);
    return r ? r : INVALID_HANDLE_VALUE;
}

HANDLE WINAPI hk_FindFirstFileA(LPCSTR name, LPWIN32_FIND_DATAA data) {
    HANDLE h = o_FindFirstFileA(name, data);
    if (h == INVALID_HANDLE_VALUE) return h;
    AcquireSRWLockExclusive(&g_lock);
    for (int s = 0; s < kSlots; ++s)
        if (!g_real[s]) {
            g_real[s] = h;
            ReleaseSRWLockExclusive(&g_lock);
            return reinterpret_cast<HANDLE>(kFirst + s);
        }
    ReleaseSRWLockExclusive(&g_lock);
    return h;  // table full: hand out the real handle (original behaviour)
}

BOOL WINAPI hk_FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA data) { return o_FindNextFileA(Real(h), data); }

BOOL WINAPI hk_FindClose(HANDLE h) {
    const int s = SlotOf(h);
    if (s < 0) return o_FindClose(h);
    AcquireSRWLockExclusive(&g_lock);
    HANDLE r = g_real[s];
    g_real[s] = nullptr;
    ReleaseSRWLockExclusive(&g_lock);
    if (!r) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return o_FindClose(r);
}

}  // namespace

void FindFile_OnMCCDynLoaded(HMODULE mod) {
    const bool ok = PatchImport(mod, "KERNEL32.dll", "FindFirstFileA", (void*)hk_FindFirstFileA, (void**)&o_FindFirstFileA) &&
                    PatchImport(mod, "KERNEL32.dll", "FindNextFileA", (void*)hk_FindNextFileA, (void**)&o_FindNextFileA) &&
                    PatchImport(mod, "KERNEL32.dll", "FindClose", (void*)hk_FindClose, (void**)&o_FindClose);
    Log(ok ? "Save fix: find handles kept below 2 GB" : "Save fix: FindFirstFileA/FindNextFileA/FindClose imports not found");
}

}  // namespace rf
#endif
