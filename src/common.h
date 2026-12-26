#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdint>
#include <string>

namespace rf {

struct Config {
    // [Graphics]
    bool extensionFilter = true;   // expose only the extensions the renderer knows (fixes crashes on modern drivers)
    bool enable20PlusPlus = true;  // emulate the NV extensions needed for shader mode 2.0++ when the driver lacks them
    bool depthCopyFix = true;      // replace NV_copy_depth_to_color with a real depth texture (2.0++ shadow flicker)
    bool fixTextureLimit = true;   // remove the renderer's 2048 texture size clamp (needed above 2048 px)
    bool fixTextureUnits = true;   // answer GL_MAX_TEXTURE_UNITS sanely on modern drivers
    bool fixParticleColors = true; // x64: saturate float->RGBA conversion like the x86 builds
    int antialiasing = 0;          // MSAA samples: 0 (off), 2, 4 or 8
    // [Display]
    bool borderless = true;        // fullscreen becomes a borderless window at desktop resolution
    int fpsLimit = 0;              // frame rate cap, 0 = off
    int fov = 0;                   // player camera FOV in degrees (game: 90 across 4:3), 0 = unchanged
    bool fovKeepHands = true;      // with Fov set: draw Riddick's own body as with the default FOV
    bool hudFix = true;            // keep the 640x480 HUD/menus at 4:3 instead of stretching them
    bool runInBackground = false;  // keep running at full speed when another window has focus
    // [Audio]
    bool muteWhenUnfocused = true; // original behaviour: DirectSound silences the game without focus
    // [Mouse]
    bool mouseFix = true;          // coalesce buffered DirectInput mouse data, never drop it on overflow
    int mouseBufferSize = 4096;    // DirectInput buffer size forced on the mouse device
    // [Debug]
    bool log = true;
};

extern Config g_cfg;
extern HMODULE g_self;
extern wchar_t g_selfDir[MAX_PATH];

void Log(const char* fmt, ...);

// IAT helpers (src/iat.cpp)
bool PatchImport(HMODULE module, const char* dll, const char* func, void* hook, void** original);
void WritePointer(void** slot, void* value);  // writes a pointer into read-only memory (IAT, vtable)

// Subsystems
void Gl_OnRendererLoaded(HMODULE rndrgl);
void Display_OnRendererLoaded(HMODULE rndrgl);
void Msaa_OnRendererLoaded(HMODULE rndrgl);
void Fps_OnRendererLoaded(HMODULE rndrgl);
void Fov_OnGameClassesLoaded(HMODULE gameClasses);
void Viewmodel_OnPlayerCamera(uint8_t* cameraSite);
void Input_OnDInputLoaded(HMODULE dinput);
void Hud_OnEngineModule(HMODULE mod, bool isGameWorld);
void Audio_OnDSoundLoaded(HMODULE dsound);
#if defined(_WIN64)
void Color_OnMCCDynLoaded(HMODULE mccdyn);
void FindFile_OnMCCDynLoaded(HMODULE mccdyn);
#endif

}  // namespace rf
