// OpenGL fixes for RndrGL.dll, applied through its import table so only the renderer's calls are affected.
#include "common.h"
#include "shader.h"

#include <GL/gl.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <unordered_map>
#include <string>
#include <vector>

namespace rf {

namespace {

constexpr GLenum kMaxTextureUnits = 0x84E2;          // GL_MAX_TEXTURE_UNITS
constexpr GLenum kMaxTextureImageUnits = 0x8872;     // GL_MAX_TEXTURE_IMAGE_UNITS
constexpr GLenum kActiveTexture = 0x84E0;            // GL_ACTIVE_TEXTURE
constexpr GLenum kTexture0 = 0x84C0;                 // GL_TEXTURE0
constexpr GLenum kFragmentProgram = 0x8804;          // GL_FRAGMENT_PROGRAM_ARB
constexpr GLenum kProgramFormatAscii = 0x8875;       // GL_PROGRAM_FORMAT_ASCII_ARB
constexpr GLenum kProgramErrorPosition = 0x864B;     // GL_PROGRAM_ERROR_POSITION_ARB
constexpr GLenum kProgramErrorString = 0x8874;       // GL_PROGRAM_ERROR_STRING_ARB
constexpr GLenum kSamplesPassed = 0x8914;            // GL_SAMPLES_PASSED
constexpr GLenum kPixelCounterBitsNV = 0x8864;       // == GL_QUERY_COUNTER_BITS
constexpr GLenum kCurrentOcclusionQueryNV = 0x8865;  // == GL_CURRENT_QUERY
constexpr GLenum kDepthStencilToRgbaNV = 0x886E;
constexpr GLenum kDepthStencilToBgraNV = 0x886F;
constexpr GLenum kDepthComponent24 = 0x81A6;
constexpr GLenum kDepthComponent32 = 0x81A7;
constexpr GLenum kDepthStencil = 0x84F9;
constexpr GLenum kUnsignedInt248 = 0x84FA;
constexpr GLenum kDepth24Stencil8 = 0x88F0;
constexpr GLenum kClampToEdge = 0x812F;
constexpr GLenum kTextureCompareMode = 0x884C;
constexpr GLenum kDepthTextureMode = 0x884B;

// ---- originals (import-table values of RndrGL.dll)
const GLubyte*(WINAPI* o_glGetString)(GLenum);
void(WINAPI* o_glGetIntegerv)(GLenum, GLint*);
void(WINAPI* o_glColor4f)(GLfloat, GLfloat, GLfloat, GLfloat);
void(WINAPI* o_glCopyPixels)(GLint, GLint, GLsizei, GLsizei, GLenum);
void(WINAPI* o_glCopyTexSubImage2D)(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
void(WINAPI* o_glCopyTexImage2D)(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint);
void(WINAPI* o_glBindTexture)(GLenum, GLuint);
PROC(WINAPI* o_wglGetProcAddress)(LPCSTR);
BOOL(WINAPI* o_wglDeleteContext)(HGLRC);

// ---- extension entry points we call ourselves
void(WINAPI* p_glProgramStringARB)(GLenum, GLenum, GLsizei, const void*);
void(WINAPI* p_glVertexAttrib4fARB)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat);
void(WINAPI* p_glActiveTextureARB)(GLenum);
void(WINAPI* p_glGenQueries)(GLsizei, GLuint*);
void(WINAPI* p_glDeleteQueries)(GLsizei, const GLuint*);
GLboolean(WINAPI* p_glIsQuery)(GLuint);
void(WINAPI* p_glBeginQuery)(GLenum, GLuint);
void(WINAPI* p_glEndQuery)(GLenum);
void(WINAPI* p_glGetQueryiv)(GLenum, GLenum, GLint*);
void(WINAPI* p_glGetQueryObjectiv)(GLuint, GLenum, GLint*);
void(WINAPI* p_glGetQueryObjectuiv)(GLuint, GLenum, GLuint*);

// Extensions the renderer knows how to use. Anything else is hidden: the 2005 renderer
// misbehaves when it sees newer extensions (e.g. the compressed-texture crash on RTX cards).
const char* const kKnownExtensions[] = {
    "GL_ARB_fragment_program", "GL_ARB_multitexture", "GL_ARB_texture_compression", "GL_ARB_texture_cube_map",
    "GL_ARB_texture_env_combine", "GL_ARB_texture_env_dot3", "GL_ARB_vertex_buffer_object", "GL_ARB_vertex_program",
    "GL_EXT_bgra", "GL_EXT_secondary_color", "GL_EXT_stencil_two_side", "GL_EXT_stencil_wrap",
    "GL_EXT_texture_compression_s3tc", "GL_EXT_texture_filter_anisotropic", "GL_EXT_texture_lod_bias",
    "GL_NV_copy_depth_to_color", "GL_NV_fence", "GL_NV_fragment_program", "GL_NV_fragment_program_option",
    "GL_NV_fragment_program2", "GL_NV_occlusion_query", "GL_NV_register_combiners", "GL_NV_register_combiners2",
    "GL_NV_texture_shader", "GL_NV_vertex_array_range", "GL_NV_vertex_program",
};

struct State {
    HGLRC ctx = nullptr;
    std::string extensions;  // what glGetString(GL_EXTENSIONS) returns to the game
    bool translateNV = false;
    bool emulateOQ = false;
    bool depthEmu = false;
    int depthUnit = -1;
    GLuint depthTex = 0;
    GLint depthTexW = 0, depthTexH = 0;
    GLenum depthInternal = 0, depthFormat = 0, depthType = 0;
    bool depthPending = false;
    bool depthChecked = false;
    GLuint noShadowTex = 0;
    std::unordered_map<GLuint, GLuint> queries;  // renderer's NV query name -> ARB query object
    GLuint nextQueryName = 0x10000;              // names handed out by glGenOcclusionQueriesNV
    int programs = 0, programsPatched = 0;
};
State g;

template <class T>
void GetProc(T& fn, const char* name) {
    fn = reinterpret_cast<T>(o_wglGetProcAddress(name));
}

// Probe once per GL context; requires a current context.
State& Ctx() {
    HGLRC cur = wglGetCurrentContext();
    if (!cur || cur == g.ctx) return g;
    g = State();
    g.ctx = cur;

    const char* drv = reinterpret_cast<const char*>(o_glGetString(GL_EXTENSIONS));
    std::set<std::string> have;
    if (drv) {
        const char* p = drv;
        while (*p) {
            while (*p == ' ') ++p;
            const char* e = p;
            while (*e && *e != ' ') ++e;
            if (e > p) have.emplace(p, e);
            p = e;
        }
    }
    auto has = [&](const char* n) { return have.count(n) != 0; };
    int major = 0, minor = 0;
    if (const char* v = reinterpret_cast<const char*>(o_glGetString(GL_VERSION))) sscanf(v, "%d.%d", &major, &minor);
    const int version = major * 10 + minor;

    GetProc(p_glActiveTextureARB, "glActiveTextureARB");
    GetProc(p_glVertexAttrib4fARB, "glVertexAttrib4fARB");
    GLint imageUnits = 0;
    o_glGetIntegerv(kMaxTextureImageUnits, &imageUnits);

    g.translateNV = g_cfg.enable20PlusPlus && has("GL_ARB_fragment_program") && !has("GL_NV_fragment_program2");
    g.emulateOQ = g_cfg.enable20PlusPlus && !has("GL_NV_occlusion_query") && (has("GL_ARB_occlusion_query") || version >= 15);
    if (g.emulateOQ) {
        GetProc(p_glGenQueries, "glGenQueriesARB");
        GetProc(p_glDeleteQueries, "glDeleteQueriesARB");
        GetProc(p_glIsQuery, "glIsQueryARB");
        GetProc(p_glBeginQuery, "glBeginQueryARB");
        GetProc(p_glEndQuery, "glEndQueryARB");
        GetProc(p_glGetQueryiv, "glGetQueryivARB");
        GetProc(p_glGetQueryObjectiv, "glGetQueryObjectivARB");
        GetProc(p_glGetQueryObjectuiv, "glGetQueryObjectuivARB");
        g.emulateOQ = p_glGenQueries && p_glDeleteQueries && p_glIsQuery && p_glBeginQuery && p_glEndQuery &&
                      p_glGetQueryiv && p_glGetQueryObjectiv && p_glGetQueryObjectuiv;
    }
    // The game never touches units >= 8 (GL_MAX_TEXTURE_UNITS is clamped to 8 below), so the
    // depth map gets a private unit that survives all of the renderer's texture state changes.
    g.depthEmu = g_cfg.depthCopyFix && p_glActiveTextureARB && imageUnits >= 9 && (version >= 14 || has("GL_ARB_depth_texture"));
    if (g.depthEmu) {
        g.depthUnit = std::min<GLint>(imageUnits, 16) - 1;
        GLint depthBits = 0, stencilBits = 0;
        o_glGetIntegerv(GL_DEPTH_BITS, &depthBits);
        o_glGetIntegerv(GL_STENCIL_BITS, &stencilBits);
        if (stencilBits > 0) {
            g.depthInternal = kDepth24Stencil8, g.depthFormat = kDepthStencil, g.depthType = kUnsignedInt248;
        } else {
            g.depthInternal = depthBits > 24 ? kDepthComponent32 : kDepthComponent24;
            g.depthFormat = GL_DEPTH_COMPONENT, g.depthType = GL_UNSIGNED_INT;
        }
    }

    std::string& ext = g.extensions;
    if (g_cfg.extensionFilter) {
        for (const char* e : kKnownExtensions)
            if (has(e)) ext += std::string(e) + " ";
    } else if (drv) {
        ext = std::string(drv) + " ";
    }
    auto add = [&](const char* e) {
        if (ext.find(std::string(e) + " ") == std::string::npos) ext += std::string(e) + " ";
    };
    if (g.translateNV) {
        add("GL_NV_fragment_program");
        add("GL_NV_fragment_program_option");
        add("GL_NV_fragment_program2");
    }
    if (g.emulateOQ) add("GL_NV_occlusion_query");
    if (g.depthEmu && g_cfg.enable20PlusPlus) add("GL_NV_copy_depth_to_color");

    Log("GL context %p: %s | %s | %s", (void*)cur, (const char*)o_glGetString(GL_VENDOR), (const char*)o_glGetString(GL_RENDERER),
        (const char*)o_glGetString(GL_VERSION));
    Log("GL: translateNV=%d emulateOcclusion=%d depthCopyFix=%d (unit %d, format 0x%X) imageUnits=%d", g.translateNV, g.emulateOQ,
        g.depthEmu, g.depthUnit, g.depthInternal, imageUnits);
    Log("GL: extensions exposed: %s", ext.c_str());
    return g;
}

// ---------------------------------------------------------------------------------------------

const GLubyte* WINAPI hk_glGetString(GLenum name) {
    if (name == GL_EXTENSIONS) {
        State& s = Ctx();
        if (s.ctx) return reinterpret_cast<const GLubyte*>(s.extensions.c_str());
    }
    return o_glGetString(name);
}

void WINAPI hk_glGetIntegerv(GLenum pname, GLint* data) {
    if (pname == kMaxTextureUnits && g_cfg.fixTextureUnits) {
        // Modern drivers report 4 or raise GL_INVALID_VALUE here. Use the programmable limit,
        // capped at 8 to match the renderer's texture coordinate set count.
        GLint units = 0;
        o_glGetIntegerv(kMaxTextureImageUnits, &units);
        *data = std::max(1, std::min(units, 8));
        return;
    }
    if (g.emulateOQ && (pname == kPixelCounterBitsNV || pname == kCurrentOcclusionQueryNV)) {
        p_glGetQueryiv(kSamplesPassed, pname, data);  // NV and ARB enums are identical
        return;
    }
    o_glGetIntegerv(pname, data);
}

void WINAPI hk_glColor4f(GLfloat r, GLfloat gg, GLfloat b, GLfloat a) {
    o_glColor4f(r, gg, b, a);
    // NVIDIA aliases generic attribute 3 with the primary color; the NV code path relies on it.
    if (g.translateNV && p_glVertexAttrib4fARB) p_glVertexAttrib4fARB(3, r, gg, b, a);
}

// ---- NV_occlusion_query on top of ARB_occlusion_query
// The renderer numbers its queries itself (bank * 128 + index), so the first query of a frame is
// name 0, which is never a valid query object (the NVIDIA drivers of the time accepted it). Lights
// culled through that query read as invisible every other frame and strobed. Map each name the
// renderer uses to a query object generated on first use.
GLuint QueryFor(GLuint id, bool create) {
    auto it = g.queries.find(id);
    if (it != g.queries.end()) return it->second;
    if (!create) return 0;
    GLuint q = 0;
    p_glGenQueries(1, &q);
    g.queries.emplace(id, q);
    return q;
}
void WINAPI hk_glGenOcclusionQueriesNV(GLsizei n, GLuint* ids) {
    for (GLsizei i = 0; i < n; ++i) ids[i] = g.nextQueryName++;  // objects are created on first Begin
}
void WINAPI hk_glDeleteOcclusionQueriesNV(GLsizei n, const GLuint* ids) {
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g.queries.find(ids[i]);
        if (it == g.queries.end()) continue;
        p_glDeleteQueries(1, &it->second);
        g.queries.erase(it);
    }
}
GLboolean WINAPI hk_glIsOcclusionQueryNV(GLuint id) {
    const GLuint q = QueryFor(id, false);
    return q && p_glIsQuery(q);
}
void WINAPI hk_glBeginOcclusionQueryNV(GLuint id) { p_glBeginQuery(kSamplesPassed, QueryFor(id, true)); }
void WINAPI hk_glEndOcclusionQueryNV() { p_glEndQuery(kSamplesPassed); }
// A name without an object (never begun) reads as an available result of 0 pixels: the renderer
// spins on PIXEL_COUNT_AVAILABLE until it turns true.
constexpr GLenum kPixelCountAvailableNV = 0x8867;
void WINAPI hk_glGetOcclusionQueryivNV(GLuint id, GLenum pname, GLint* v) {
    if (const GLuint q = QueryFor(id, false)) p_glGetQueryObjectiv(q, pname, v);
    else *v = pname == kPixelCountAvailableNV;
}
void WINAPI hk_glGetOcclusionQueryuivNV(GLuint id, GLenum pname, GLuint* v) {
    if (const GLuint q = QueryFor(id, false)) p_glGetQueryObjectuiv(q, pname, v);
    else *v = pname == kPixelCountAvailableNV;
}

// ---- fragment programs
std::string ProgramName(const std::string& src) {
    size_t p = src.find("Program for ");
    if (p == std::string::npos) return "<unnamed>";
    size_t e = src.find_first_of("\r\n", p);
    return src.substr(p + 12, e == std::string::npos ? std::string::npos : e - p - 12);
}

void WINAPI hk_glProgramStringARB(GLenum target, GLenum format, GLsizei len, const void* string) {
    if (target != kFragmentProgram || format != kProgramFormatAscii || !string || len <= 0) {
        p_glProgramStringARB(target, format, len, string);
        return;
    }
    State& s = Ctx();
    std::string src(static_cast<const char*>(string), static_cast<size_t>(len));
    ShaderPatchOptions opt;
    opt.translateNV = s.translateNV;
    opt.depthUnit = s.depthEmu ? s.depthUnit : -1;
    std::string patched, error;
    const bool changed = PatchFragmentProgram(src, opt, patched, error);
    if (!error.empty()) Log("GL: cannot translate fragment program %s: %s", ProgramName(src).c_str(), error.c_str());
    const std::string& use = changed ? patched : src;
    p_glProgramStringARB(target, format, (GLsizei)use.size(), use.data());

    ++s.programs;
    s.programsPatched += changed;
    GLint errPos = -1;
    o_glGetIntegerv(kProgramErrorPosition, &errPos);
    if (errPos != -1) {
        Log("GL: fragment program %s failed to compile at %d: %s", ProgramName(src).c_str(), errPos,
            (const char*)o_glGetString(kProgramErrorString));
        Log("GL: program text:\n%s", use.c_str());
    } else if (changed) {
        Log("GL: fragment program %s patched (%d/%d)", ProgramName(src).c_str(), s.programsPatched, s.programs);
    }
}

// ---- NV_copy_depth_to_color replacement
// The 2.0++ soft-shadow path copies the depth buffer into the color buffer as packed RGBA8, copies
// that into a texture and unpacks depth in the shader (r*256+g). Drivers without the extension leave
// whatever color was in the back buffer there, so shadows test against garbage that changes every
// frame (the eyeshine flicker). Even with the extension the packed value only has 16 bits and gets
// bilinearly blended across depth edges. Instead, copy real depth into a NEAREST-filtered depth texture
// on a private unit; the patched shader samples it there, and r*256+g == 257*depth keeps the scale.
void WINAPI hk_glCopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type) {
    if (type == kDepthStencilToRgbaNV || type == kDepthStencilToBgraNV) {
        State& s = Ctx();
        if (s.depthEmu) {
            s.depthPending = true;  // consumed by the renderer's next copy into the depth-map texture
            return;
        }
    }
    o_glCopyPixels(x, y, w, h, type);
}

void CopyDepth(GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h, GLint texW, GLint texH) {
    State& s = g;
    GLint prevUnit = kTexture0;
    o_glGetIntegerv(kActiveTexture, &prevUnit);
    p_glActiveTextureARB(kTexture0 + s.depthUnit);
    if (!s.depthTex) {
        glGenTextures(1, &s.depthTex);
        glBindTexture(GL_TEXTURE_2D, s.depthTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kClampToEdge);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kClampToEdge);
        glTexParameteri(GL_TEXTURE_2D, kTextureCompareMode, GL_NONE);
        glTexParameteri(GL_TEXTURE_2D, kDepthTextureMode, GL_LUMINANCE);
    } else {
        glBindTexture(GL_TEXTURE_2D, s.depthTex);
    }
    if (texW != s.depthTexW || texH != s.depthTexH) {
        glTexImage2D(GL_TEXTURE_2D, 0, s.depthInternal, texW, texH, 0, s.depthFormat, s.depthType, nullptr);
        s.depthTexW = texW, s.depthTexH = texH;
        Log("GL: depth map texture %dx%d (copy %dx%d from %d,%d)", texW, texH, w, h, x, y);
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, xoff, yoff, x, y, w, h);
    if (!s.depthChecked) {
        s.depthChecked = true;
        GLenum err = glGetError();
        Log("GL: first depth copy %s (0x%X)", err == GL_NO_ERROR ? "ok" : "FAILED", err);
    }
    p_glActiveTextureARB(prevUnit);
}

void WINAPI hk_glCopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h) {
    o_glCopyTexSubImage2D(target, level, xoff, yoff, x, y, w, h);
    if (g.depthPending && target == GL_TEXTURE_2D && level == 0) {
        g.depthPending = false;
        GLint tw = 0, th = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tw);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &th);
        if (tw > 0 && th > 0) CopyDepth(xoff, yoff, x, y, w, h, tw, th);
    }
}

void WINAPI hk_glCopyTexImage2D(GLenum target, GLint level, GLenum ifmt, GLint x, GLint y, GLsizei w, GLsizei h, GLint border) {
    o_glCopyTexImage2D(target, level, ifmt, x, y, w, h, border);
    if (g.depthPending && target == GL_TEXTURE_2D && level == 0) {
        g.depthPending = false;
        CopyDepth(0, 0, x, y, w, h, w, h);
    }
}

// ---- lights without a shadow mask
// The 2.0++ soft-shadow light program always samples the shadow mask on unit 5, but for lights that
// have none (eyeshine, for one) the renderer leaves the unit empty. An empty unit reads as alpha 1
// ("fully shadowed") per the ARB spec and on current drivers, so those lights went black; the
// NVIDIA drivers the game shipped for returned 0 there. Bind a transparent 1x1 mask instead.
constexpr GLint kShadowMaskUnit = 5;

void WINAPI hk_glBindTexture(GLenum target, GLuint tex) {
    if (tex == 0 && target == GL_TEXTURE_2D && g.depthEmu) {
        GLint unit = kTexture0;
        o_glGetIntegerv(kActiveTexture, &unit);
        if (unit == kTexture0 + kShadowMaskUnit) {
            if (!g.noShadowTex) {
                const GLubyte clear[4] = {0, 0, 0, 0};
                glGenTextures(1, &g.noShadowTex);
                o_glBindTexture(GL_TEXTURE_2D, g.noShadowTex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, clear);
            }
            tex = g.noShadowTex;
        }
    }
    o_glBindTexture(target, tex);
}

// ---- entry point lookup
PROC WINAPI hk_wglGetProcAddress(LPCSTR name) {
    if (!name || reinterpret_cast<uintptr_t>(name) < 0x10000) return o_wglGetProcAddress(name);
    if (strcmp(name, "glProgramStringARB") == 0) {
        p_glProgramStringARB = reinterpret_cast<decltype(p_glProgramStringARB)>(o_wglGetProcAddress(name));
        return p_glProgramStringARB ? reinterpret_cast<PROC>(hk_glProgramStringARB) : nullptr;
    }
    if (strncmp(name, "gl", 2) == 0 && strstr(name, "OcclusionQuer") && Ctx().emulateOQ) {
        static const struct {
            const char* name;
            PROC fn;
        } kOQ[] = {
            {"glGenOcclusionQueriesNV", (PROC)hk_glGenOcclusionQueriesNV},
            {"glDeleteOcclusionQueriesNV", (PROC)hk_glDeleteOcclusionQueriesNV},
            {"glIsOcclusionQueryNV", (PROC)hk_glIsOcclusionQueryNV},
            {"glBeginOcclusionQueryNV", (PROC)hk_glBeginOcclusionQueryNV},
            {"glEndOcclusionQueryNV", (PROC)hk_glEndOcclusionQueryNV},
            {"glGetOcclusionQueryivNV", (PROC)hk_glGetOcclusionQueryivNV},
            {"glGetOcclusionQueryuivNV", (PROC)hk_glGetOcclusionQueryuivNV},
        };
        for (const auto& e : kOQ)
            if (strcmp(name, e.name) == 0) return e.fn;
    }
    return o_wglGetProcAddress(name);
}

BOOL WINAPI hk_wglDeleteContext(HGLRC ctx) {
    if (ctx == g.ctx) g = State();
    return o_wglDeleteContext(ctx);
}

// ---------------------------------------------------------------------------------------------
// The renderer clamps GL_MAX_TEXTURE_SIZE to 2048, which breaks render targets above 2048 px:
//   x64: cmp eax,800h / jle +n / mov [rbp+disp32],800h
//   x86: cmp eax,800h / mov [esi+disp32],eax / jle +n / mov [edi],800h
// Turning the jle into jmp keeps the driver's value. Located by pattern so all builds work.
struct Pattern {
    const char* bytes;  // hex bytes, ?? = wildcard
    int patchOffset;
};

bool MatchAt(const uint8_t* p, const std::vector<int>& pat) {
    for (size_t i = 0; i < pat.size(); ++i)
        if (pat[i] >= 0 && p[i] != pat[i]) return false;
    return true;
}

std::vector<int> ParsePattern(const char* s) {
    std::vector<int> out;
    while (*s) {
        while (*s == ' ') ++s;
        if (!*s) break;
        if (s[0] == '?') out.push_back(-1);
        else out.push_back((int)strtol(std::string(s, 2).c_str(), nullptr, 16));
        s += 2;
    }
    return out;
}

void PatchTextureLimit(HMODULE mod) {
#if defined(_WIN64)
    const Pattern pat = {"3D 00 08 00 00 7E ?? C7 85 ?? ?? ?? ?? 00 08 00 00", 5};
#else
    const Pattern pat = {"3D 00 08 00 00 89 86 ?? ?? ?? ?? 7E ?? C7 07 00 08 00 00", 11};
#endif
    const std::vector<int> bytes = ParsePattern(pat.bytes);
    auto base = reinterpret_cast<uint8_t*>(mod);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    uint8_t* hit = nullptr;
    int hits = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t* p = base + sec->VirtualAddress;
        uint8_t* end = p + sec->Misc.VirtualSize - bytes.size();
        for (; p < end; ++p)
            if (MatchAt(p, bytes)) hit = p, ++hits;
    }
    if (hits != 1) {
        Log("Texture limit: pattern matched %d times, not patching", hits);
        return;
    }
    uint8_t* at = hit + pat.patchOffset;
    DWORD old;
    VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old);
    *at = 0xEB;
    VirtualProtect(at, 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 1);
    Log("Texture limit: removed 2048 clamp at RndrGL+0x%X", (unsigned)(at - base));
}

}  // namespace

void Gl_OnRendererLoaded(HMODULE mod) {
    struct Hook {
        const char* name;
        void* fn;
        void** orig;
    } hooks[] = {
        {"glGetString", (void*)hk_glGetString, (void**)&o_glGetString},
        {"glGetIntegerv", (void*)hk_glGetIntegerv, (void**)&o_glGetIntegerv},
        {"glColor4f", (void*)hk_glColor4f, (void**)&o_glColor4f},
        {"glCopyPixels", (void*)hk_glCopyPixels, (void**)&o_glCopyPixels},
        {"glCopyTexSubImage2D", (void*)hk_glCopyTexSubImage2D, (void**)&o_glCopyTexSubImage2D},
        {"glCopyTexImage2D", (void*)hk_glCopyTexImage2D, (void**)&o_glCopyTexImage2D},
        {"glBindTexture", (void*)hk_glBindTexture, (void**)&o_glBindTexture},
        {"wglGetProcAddress", (void*)hk_wglGetProcAddress, (void**)&o_wglGetProcAddress},
        {"wglDeleteContext", (void*)hk_wglDeleteContext, (void**)&o_wglDeleteContext},
    };
    for (const Hook& h : hooks)
        if (!PatchImport(mod, "OPENGL32.dll", h.name, h.fn, h.orig)) Log("GL: import %s not found", h.name);
    if (g_cfg.fixTextureLimit) PatchTextureLimit(mod);
}

}  // namespace rf
