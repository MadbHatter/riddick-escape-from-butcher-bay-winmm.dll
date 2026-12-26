// RiddickFix tests: mouse coalescing, fragment program translation (compiled on the real driver)
// and the depth-map copy/sample path used by the 2.0++ fix.
// Usage: rf_tests <game>\Gl
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "mouse_coalesce.h"
#include "shader.h"

static int g_failures = 0;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            ++g_failures;                                 \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

// ---------------------------------------------------------------------------------------------
static void TestCoalescer() {
    using rf::DIObjectData;
    rf::MouseCoalescer q;
    // 1000 Hz worth of motion in one frame plus a click in the middle
    for (int i = 0; i < 40; ++i) {
        q.Push({0, (uint32_t)2, (uint32_t)i, (uint32_t)i});          // X +2
        q.Push({4, (uint32_t)-1, (uint32_t)i, (uint32_t)(i + 1000)}); // Y -1
        if (i == 19) q.Push({12, 0x80, 99, 5000});                     // left button down
    }
    DIObjectData out[100];
    size_t n = q.Pop(out, 100);
    CHECK(n == 5, "expected 5 events, got %zu", n);
    CHECK(out[0].ofs == 0 && (int32_t)out[0].data == 40, "first X sum %d", (int32_t)out[0].data);
    CHECK(out[1].ofs == 4 && (int32_t)out[1].data == -20, "first Y sum %d", (int32_t)out[1].data);
    CHECK(out[2].ofs == 12 && out[2].data == 0x80, "button kept in order");
    CHECK(out[3].ofs == 0 && (int32_t)out[3].data == 40 && out[3].timeStamp == 39, "second X sum %d ts %u", (int32_t)out[3].data, out[3].timeStamp);
    CHECK(out[4].ofs == 4 && (int32_t)out[4].data == -20, "second Y sum %d", (int32_t)out[4].data);
    CHECK(q.Size() == 0, "queue drained");

    // Caller buffer smaller than the queue: remainder is kept, order preserved, later motion merges into it.
    q.Push({12, 0x80, 1, 1});
    q.Push({0, 5, 2, 2});
    q.Push({13, 0x80, 3, 3});
    q.Push({0, 7, 4, 4});
    n = q.Pop(out, 2);
    CHECK(n == 2 && out[0].ofs == 12 && out[1].ofs == 0 && out[1].data == 5, "partial pop");
    q.Push({0, 1, 5, 5});
    n = q.Pop(out, 100);
    CHECK(n == 2 && out[0].ofs == 13 && out[1].ofs == 0 && out[1].data == 8, "remainder merged: n=%zu data=%u", n, n > 1 ? out[1].data : 0);
    printf("coalescer: done\n");
}

// ---------------------------------------------------------------------------------------------
typedef void(WINAPI* PFNPROGRAMSTRING)(GLenum, GLenum, GLsizei, const void*);
typedef void(WINAPI* PFNBINDPROGRAM)(GLenum, GLuint);
typedef void(WINAPI* PFNGENPROGRAMS)(GLsizei, GLuint*);
typedef void(WINAPI* PFNACTIVETEXTURE)(GLenum);
static PFNPROGRAMSTRING glProgramStringARB;
static PFNBINDPROGRAM glBindProgramARB;
static PFNGENPROGRAMS glGenProgramsARB;
static PFNACTIVETEXTURE glActiveTextureARB;

static bool CreateContext() {
    WNDCLASSA wc = {};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "rf_tests";
    RegisterClassA(&wc);
    HWND wnd = CreateWindowA("rf_tests", "rf_tests", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(wnd, SW_SHOWNOACTIVATE);
    HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC rc = wglCreateContext(dc);
    if (!rc || !wglMakeCurrent(dc, rc)) return false;
    glProgramStringARB = (PFNPROGRAMSTRING)wglGetProcAddress("glProgramStringARB");
    glBindProgramARB = (PFNBINDPROGRAM)wglGetProcAddress("glBindProgramARB");
    glGenProgramsARB = (PFNGENPROGRAMS)wglGetProcAddress("glGenProgramsARB");
    glActiveTextureARB = (PFNACTIVETEXTURE)wglGetProcAddress("glActiveTextureARB");
    printf("GL: %s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    return glProgramStringARB && glBindProgramARB && glGenProgramsARB && glActiveTextureARB;
}

static bool Compile(const std::string& text, std::string& err) {
    GLuint id = 0;
    glGenProgramsARB(1, &id);
    glBindProgramARB(0x8804, id);
    glProgramStringARB(0x8804, 0x8875, (GLsizei)text.size(), text.data());
    GLint pos = -1;
    glGetIntegerv(0x864B, &pos);
    if (pos != -1) err = std::to_string(pos) + ": " + (const char*)glGetString(0x8874);
    return pos == -1;
}

static std::string ReadFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void TestShaders(const std::string& glDir) {
    const char* dirs[] = {"NV_Fragment_Program", "NV_Fragment_Program2"};
    int tested = 0;
    for (const char* d : dirs) {
        WIN32_FIND_DATAA fd;
        std::string pattern = glDir + "\\" + d + "\\*.fp";
        HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
        CHECK(h != INVALID_HANDLE_VALUE, "no shaders in %s", pattern.c_str());
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            std::string path = glDir + "\\" + d + "\\" + fd.cFileName;
            std::string src = ReadFile(path), out, err;
            rf::ShaderPatchOptions opt;
            opt.translateNV = true;
            opt.depthUnit = 15;
            bool changed = rf::PatchFragmentProgram(src, opt, out, err);
            CHECK(changed && err.empty(), "%s: not translated (%s)", path.c_str(), err.c_str());
            if (!changed) continue;
            CHECK(out.find("OPTION NV") == std::string::npos && out.find('|') == std::string::npos && out.find("SHORT") == std::string::npos,
                  "%s: NV syntax left", path.c_str());
            if (src.find("texture[6]") != std::string::npos)
                CHECK(out.find("texture[6]") == std::string::npos && out.find("texture[15]") != std::string::npos, "%s: depth unit not redirected",
                      path.c_str());
            std::string cerr;
            bool ok = Compile(out, cerr);
            CHECK(ok, "%s: driver rejected translated program: %s", path.c_str(), cerr.c_str());
            ++tested;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    // Plain ARB programs must pass through untouched.
    std::string arb = ReadFile(glDir + "\\ARB_Fragment_Program\\XRShader_SinglePass_Dst2_SpecNormal.fp"), out, err;
    rf::ShaderPatchOptions opt;
    opt.translateNV = true;
    opt.depthUnit = 15;
    CHECK(!rf::PatchFragmentProgram(arb, opt, out, err) && err.empty(), "ARB program modified");
    printf("shaders: %d translated programs compiled\n", tested);
}

// Depth copied from the framebuffer into a NEAREST depth texture on unit 15 must read back as
// d in .r/.g so that the game's "r*256+g" reconstruction yields 257*d.
static void TestDepthMap() {
    const float depth = 0.3125f;
    glViewport(0, 0, 64, 64);
    glClearDepth(depth);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glFinish();

    glActiveTextureARB(0x84C0 + 15);
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
    glTexParameteri(GL_TEXTURE_2D, 0x884C, GL_NONE);
    glTexParameteri(GL_TEXTURE_2D, 0x884B, GL_LUMINANCE);
    glTexImage2D(GL_TEXTURE_2D, 0, 0x88F0, 128, 64, 0, 0x84F9, 0x84FA, nullptr);  // pow2-sized like the game's texture
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 64, 64);
    GLenum copyErr = glGetError();
    CHECK(copyErr == GL_NO_ERROR, "depth copy error 0x%X", copyErr);
    glActiveTextureARB(0x84C0);

    const char* fp =
        "!!ARBfp1.0\n"
        "TEMP d, r;\n"
        "TEX d, fragment.texcoord[0], texture[15], 2D;\n"
        "MAD r.x, d.r, 256, d.g;\n"
        "MUL result.color, r.x, 0.0038910505;\n"  // 1/257
        "END\n";
    std::string err;
    CHECK(Compile(fp, err), "probe program: %s", err.c_str());
    glEnable(0x8804);
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1);
    glTexCoord2f(0.5f, 0), glVertex2f(1, -1);
    glTexCoord2f(0.5f, 1), glVertex2f(1, 1);
    glTexCoord2f(0, 1), glVertex2f(-1, 1);
    glEnd();
    glDisable(0x8804);
    unsigned char px[4] = {};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    const float expected = depth * 255.0f;
    CHECK(std::fabs(px[0] - expected) <= 1.5f, "depth map sample %u, expected %.1f", px[0], expected);
    printf("depth map: sampled %u (expected %.1f)\n", px[0], expected);
}

int main(int argc, char** argv) {
    TestCoalescer();
    if (argc < 2) {
        printf("usage: rf_tests <game>\\Gl\n");
        return 2;
    }
    if (!CreateContext()) {
        printf("FAIL: no GL context\n");
        return 1;
    }
    TestShaders(argv[1]);
    TestDepthMap();
    printf(g_failures ? "%d FAILURES\n" : "all tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
