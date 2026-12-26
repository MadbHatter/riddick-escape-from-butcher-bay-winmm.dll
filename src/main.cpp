#include "common.h"

#include <MinHook.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace rf {

Config g_cfg;
HMODULE g_self = nullptr;
wchar_t g_selfDir[MAX_PATH] = {};

static CRITICAL_SECTION g_logLock;
static FILE* g_logFile = nullptr;

void Log(const char* fmt, ...) {
    if (!g_logFile) return;
    EnterCriticalSection(&g_logLock);
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_logFile, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_logFile, fmt, ap);
    va_end(ap);
    fputc('\n', g_logFile);
    fflush(g_logFile);
    LeaveCriticalSection(&g_logLock);
}

static void LoadConfig() {
    wchar_t ini[MAX_PATH];
    swprintf(ini, MAX_PATH, L"%lsRiddickFix.ini", g_selfDir);
    auto get = [&](const wchar_t* sec, const wchar_t* key, int def) { return (int)GetPrivateProfileIntW(sec, key, def, ini); };
    g_cfg.extensionFilter = get(L"Graphics", L"ExtensionFilter", 1) != 0;
    g_cfg.enable20PlusPlus = get(L"Graphics", L"Enable20PlusPlus", 1) != 0;
    g_cfg.depthCopyFix = get(L"Graphics", L"DepthCopyFix", 1) != 0;
    g_cfg.fixTextureLimit = get(L"Graphics", L"FixTextureLimit", 1) != 0;
    g_cfg.fixTextureUnits = get(L"Graphics", L"FixTextureUnits", 1) != 0;
    g_cfg.fixParticleColors = get(L"Graphics", L"FixParticleColors", 1) != 0;
    const int aa = get(L"Graphics", L"Antialiasing", 0);
    g_cfg.antialiasing = aa >= 8 ? 8 : aa >= 4 ? 4 : aa >= 2 ? 2 : 0;
    g_cfg.borderless = get(L"Display", L"Borderless", 1) != 0;
    g_cfg.hudFix = get(L"Display", L"CenterHud", 1) != 0;
    g_cfg.fpsLimit = std::max(0, get(L"Display", L"FpsLimit", 0));
    g_cfg.fov = std::clamp(get(L"Display", L"Fov", 0), 0, 150);
    g_cfg.fovKeepHands = get(L"Display", L"FovKeepHands", 1) != 0;
    g_cfg.runInBackground = get(L"Display", L"RunInBackground", 0) != 0;
    g_cfg.muteWhenUnfocused = get(L"Audio", L"MuteWhenUnfocused", 1) != 0;
    g_cfg.mouseFix = get(L"Mouse", L"Fix", 1) != 0;
    g_cfg.mouseBufferSize = get(L"Mouse", L"BufferSize", 4096);
    if (g_cfg.mouseBufferSize < 128) g_cfg.mouseBufferSize = 128;
    g_cfg.log = get(L"Debug", L"Log", 1) != 0;
}

// ---------------------------------------------------------------------------------------------
// Module load tracking: the engine loads RndrGL.dll and dinput.dll with LoadLibraryA at runtime.

static HMODULE(WINAPI* o_LoadLibraryA)(LPCSTR) = nullptr;
static HMODULE g_rndrgl = nullptr;
static HMODULE g_dinput = nullptr;
static HMODULE g_gameWorld = nullptr;
static HMODULE g_dsound = nullptr;
static HMODULE g_mccdyn = nullptr;
static HMODULE g_gameClasses = nullptr;

static void OnModule(HMODULE mod) {
    if (!mod) return;
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(mod, path, MAX_PATH)) return;
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    if (!g_rndrgl && _wcsicmp(name, L"RndrGL.dll") == 0) {
        g_rndrgl = mod;
        Log("RndrGL.dll loaded at %p", (void*)mod);
        Gl_OnRendererLoaded(mod);
        Display_OnRendererLoaded(mod);
        Msaa_OnRendererLoaded(mod);
        Fps_OnRendererLoaded(mod);
    } else if (!g_dinput && _wcsicmp(name, L"dinput.dll") == 0) {
        g_dinput = mod;
        Log("dinput.dll loaded at %p", (void*)mod);
        Input_OnDInputLoaded(mod);
    } else if (!g_dsound && _wcsicmp(name, L"dsound.dll") == 0) {
        g_dsound = mod;
        Audio_OnDSoundLoaded(mod);
#if defined(_WIN64)
    } else if (!g_mccdyn && _wcsicmp(name, L"MCCDyn.dll") == 0) {
        g_mccdyn = mod;
        Color_OnMCCDynLoaded(mod);
        FindFile_OnMCCDynLoaded(mod);
#endif
    } else if (!g_gameClasses && _wcsnicmp(name, L"GameClasses_", 12) == 0) {
        g_gameClasses = mod;
        Fov_OnGameClassesLoaded(mod);
    } else if (!g_gameWorld && _wcsnicmp(name, L"GameWorld_", 10) == 0) {
        g_gameWorld = mod;
        Log("%ls loaded at %p", name, (void*)mod);
        Hud_OnEngineModule(mod, true);
    }
}

static HMODULE WINAPI hk_LoadLibraryA(LPCSTR name) {
    HMODULE mod = o_LoadLibraryA(name);
    OnModule(mod);
    return mod;
}

// ---------------------------------------------------------------------------------------------
// winmm.dll proxy: every export jumps through rf_winmm_procs, resolved from the system winmm.dll.

struct ProxyExport {
    WORD ordinal;
    const char* name;
};

#if defined(_WIN64)
static const ProxyExport kWinmmExports[] = {
#include "proxy/winmm_exports_x64.inc"
};
#else
static const ProxyExport kWinmmExports[] = {
#include "proxy/winmm_exports_x86.inc"
};
#endif

}  // namespace rf

extern "C" void* rf_winmm_procs[sizeof(rf::kWinmmExports) / sizeof(rf::kWinmmExports[0])];
void* rf_winmm_procs[sizeof(rf::kWinmmExports) / sizeof(rf::kWinmmExports[0])];

namespace rf {

static bool InitProxy() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(g_self, self, MAX_PATH);
    const wchar_t* name = wcsrchr(self, L'\\');
    name = name ? name + 1 : self;
    if (_wcsicmp(name, L"winmm.dll") != 0) return true;  // loaded as an .asi plugin: nothing to forward

    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);  // WOW64 redirects System32 to SysWOW64 for 32-bit processes
    wcscat_s(sys, L"\\winmm.dll");
    HMODULE real = LoadLibraryW(sys);
    if (!real) return false;
    for (size_t i = 0; i < sizeof(kWinmmExports) / sizeof(kWinmmExports[0]); ++i) {
        const ProxyExport& e = kWinmmExports[i];
        rf_winmm_procs[i] = (void*)GetProcAddress(real, e.name ? e.name : MAKEINTRESOURCEA(e.ordinal));
    }
    return true;
}

static void Init() {
    GetModuleFileNameW(g_self, g_selfDir, MAX_PATH);
    if (wchar_t* slash = wcsrchr(g_selfDir, L'\\')) slash[1] = 0;

    LoadConfig();
    InitializeCriticalSection(&g_logLock);
    if (g_cfg.log) {
        wchar_t logPath[MAX_PATH];
        swprintf(logPath, MAX_PATH, L"%lsRiddickFix.log", g_selfDir);
        g_logFile = _wfopen(logPath, L"w");
    }
#if defined(_WIN64)
    Log("RiddickFix x64 starting");
#else
    Log("RiddickFix x86 starting");
#endif
    Log("config: ExtensionFilter=%d Enable20PlusPlus=%d DepthCopyFix=%d FixTextureLimit=%d FixTextureUnits=%d FixParticleColors=%d "
        "Antialiasing=%d Borderless=%d CenterHud=%d FpsLimit=%d Fov=%d FovKeepHands=%d RunInBackground=%d MuteWhenUnfocused=%d MouseFix=%d BufferSize=%d",
        g_cfg.extensionFilter, g_cfg.enable20PlusPlus, g_cfg.depthCopyFix, g_cfg.fixTextureLimit, g_cfg.fixTextureUnits, g_cfg.fixParticleColors,
        g_cfg.antialiasing, g_cfg.borderless, g_cfg.hudFix, g_cfg.fpsLimit, g_cfg.fov, g_cfg.fovKeepHands, g_cfg.runInBackground, g_cfg.muteWhenUnfocused,
        g_cfg.mouseFix, g_cfg.mouseBufferSize);

    if (!InitProxy()) Log("ERROR: could not load the system winmm.dll");

    // Without this, Windows scales the window on high-DPI desktops and mouse/cursor math goes wrong.
    SetProcessDPIAware();

    if (MH_Initialize() != MH_OK) {
        Log("ERROR: MinHook init failed");
        return;
    }
    if (MH_CreateHookApi(L"kernel32", "LoadLibraryA", (void*)hk_LoadLibraryA, (void**)&o_LoadLibraryA) != MH_OK ||
        MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        Log("ERROR: could not hook LoadLibraryA");
        return;
    }
    // The engine executable's own 2D layer (console, loading screens).
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (const wchar_t* exeName = wcsrchr(exe, L'\\'); exeName && _wcsicmp(exeName + 1, L"SbzEngine.exe") == 0)
        Hud_OnEngineModule(GetModuleHandleW(nullptr), false);

    // Plugin-loader case: the engine may already have loaded these.
    OnModule(GetModuleHandleW(L"RndrGL.dll"));
    OnModule(GetModuleHandleW(L"dinput.dll"));
    OnModule(GetModuleHandleW(L"dsound.dll"));
    OnModule(GetModuleHandleW(L"MCCDyn.dll"));
    for (const wchar_t* arch : {L"Win64_AMD64", L"Win32_x86", L"Win32_x86_SSE", L"Win32_x86_SSE2"}) {
        wchar_t dll[64];
        swprintf(dll, 64, L"GameWorld_%ls.dll", arch);
        OnModule(GetModuleHandleW(dll));
        swprintf(dll, 64, L"GameClasses_%ls.dll", arch);
        OnModule(GetModuleHandleW(dll));
    }
}

}  // namespace rf

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        rf::g_self = inst;
        rf::Init();
    }
    return TRUE;
}
