// 64-bit colour conversion fix ("heavy bloom" in the opening space flight, white particle clouds).
//
// MCCDyn.dll!SIMD_ConvertRGBA packs float RGBA (0..255) into A8R8G8B8. The 32-bit builds saturate to
// 0..255 (packuswb); the 64-bit build only clamps the top and truncates, so a slightly negative
// channel wraps to ~255. Particle colour noise produces such values all the time, which turns faint
// additive nebula particles into opaque white ones. Replace it with the 32-bit behaviour.
#include "common.h"

#if defined(_WIN64)
#include <MinHook.h>

#include <emmintrin.h>

#include <cstdint>

namespace rf {
namespace {

void hk_SIMD_ConvertRGBA(const float* src, uint32_t* dst, int count) {
    for (int i = 0; i < count; ++i, src += 4) {
        __m128i v = _mm_cvtps_epi32(_mm_loadu_ps(src));  // round to nearest, like cvtps2pi
        v = _mm_packus_epi16(_mm_packs_epi32(v, v), v);
        uint32_t rgba = (uint32_t)_mm_cvtsi128_si32(v);  // bytes R,G,B,A
        dst[i] = (rgba & 0xFF00FF00u) | ((rgba & 0xFFu) << 16) | ((rgba >> 16) & 0xFFu);
    }
}

}  // namespace

void Color_OnMCCDynLoaded(HMODULE mod) {
    if (!g_cfg.fixParticleColors) return;
    void* target = (void*)GetProcAddress(mod, "?SIMD_ConvertRGBA@@YAXPEBV?$TVector4@MV?$TMatrix4@MH@@H@@PEAKH@Z");
    if (!target || MH_CreateHook(target, (void*)hk_SIMD_ConvertRGBA, nullptr) != MH_OK || MH_EnableHook(target) != MH_OK) {
        Log("Color: could not hook SIMD_ConvertRGBA");
        return;
    }
    Log("Color: SIMD_ConvertRGBA clamps negative channels");
}

}  // namespace rf
#endif
