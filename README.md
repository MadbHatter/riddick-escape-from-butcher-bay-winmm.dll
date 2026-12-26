# RiddickFix

A drop-in `winmm.dll` for *The Chronicles of Riddick: Escape from Butcher Bay* (patch 1.1) that makes the game run properly on modern PCs. It replaces [TCoRFix](https://github.com/Nezarn/TCoRFix) and doesn't need an ASI loader.

## What it fixes

| Problem | Fix |
|---|---|
| Crashes on modern GPUs (e.g. compressed textures on RTX cards) | The renderer only sees the OpenGL extensions it was written for |
| Shader mode 2.0++ only available on old NVIDIA cards | The NVIDIA-only shaders are translated for any GPU, and occlusion queries are emulated |
| 2.0++ shadows flicker, especially with eyeshine | The soft shadows get a real depth texture instead of NVIDIA's depth-to-colour copy, which leaves garbage on other drivers. No shadows are removed. |
| Jumpy aiming with 500–8000 Hz mice | The DirectInput buffer is enlarged, input is no longer discarded when it overflows, and motion is merged |
| High resolutions missing or showing only the top-left of the screen | The display mode list is de-duplicated (the game only reads 512 modes) and the 2048-pixel texture limit is removed |
| Exclusive fullscreen | Borderless window at desktop resolution (optional) |
| Stretched HUD, menus and text on widescreen | 2D elements stay 4:3 and centred; fades and flashes still cover the whole screen |

The 3D view is already Hor+ (widescreen shows more), so it isn't changed.

## Install

1. Download `RiddickFix.zip` from [Releases](../../releases).
2. Extract it into the game folder, so the files land in `System\Win64_AMD64\` and the `System\Win32_x86*\` folders.
3. Remove TCoRFix (`TCoRFix.asi`/`.ini`) and any ASI loader `winmm.dll` you added for it.
4. Start the game as usual.

Every fix can be turned off in `RiddickFix.ini`, next to each `winmm.dll`. Problems are logged to `RiddickFix.log` in the same folder.

## Build

Requires [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) and CMake.

```sh
git clone --recursive https://github.com/MadbHatter/riddick-escape-from-butcher-bay-winmm.dll
cmake -S . -B build-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER=x86_64-w64-mingw32-clang -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-clang++ \
  -DCMAKE_ASM_COMPILER=x86_64-w64-mingw32-clang
cmake --build build-x64
```

For the 32-bit DLL, use the `i686-w64-mingw32-*` compilers.
