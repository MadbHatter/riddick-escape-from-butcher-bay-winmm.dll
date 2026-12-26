#pragma once

#include <string>

namespace rf {

struct ShaderPatchOptions {
    bool translateNV = false;  // lower NV_fragment_program{,2} OPTION syntax to plain ARB_fragment_program
    int depthUnit = -1;        // >= 0: redirect the 2.0++ depth map (texture[6]) to this texture unit
};

// Rewrites an ARB fragment program. Returns false (and leaves `out` empty) when nothing applies;
// on a construct it cannot lower, returns false and fills `error`.
bool PatchFragmentProgram(const std::string& src, const ShaderPatchOptions& opt, std::string& out, std::string& error);

}  // namespace rf
