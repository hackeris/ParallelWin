// Public GL queries before the first state change and after indexed updates.
// Link opengl32, gdi32 and user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cstdio>
#include <cstdlib>

template<typename T> static T entry(const char* name) {
    auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (p == -1 || (p >= 0 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

static unsigned checks, errors;
static void check(GLenum what, int slot, unsigned actual, bool expected) {
    ++checks;
    GLenum error = glGetError();
    if (error == GL_NO_ERROR && actual == unsigned(expected)) return;
    if (++errors < 12) std::printf("case=%u cap=%04x slot=%d got=%u expected=%d error=%04x\n",
        checks, what, slot, actual, expected, error);
}

static void query(GLenum what, bool expected) {
    GLboolean b=2;
    GLint i=-1;
    check(what, -1, glIsEnabled(what), expected);
    glGetBooleanv(what, &b);
    check(what, -1, b, expected);
    glGetIntegerv(what, &i);
    check(what, -1, i, expected);
}

static void exercise() {
    const auto enable = entry<PFNGLENABLEIPROC>("glEnablei");
    const auto disable = entry<PFNGLDISABLEIPROC>("glDisablei");
    const auto isEnabled = entry<PFNGLISENABLEDIPROC>("glIsEnabledi");
    const auto getBool = entry<PFNGLGETBOOLEANI_VPROC>("glGetBooleani_v");
    const auto getInt = entry<PFNGLGETINTEGERI_VPROC>("glGetIntegeri_v");
    const GLenum caps[] = {GL_BLEND, GL_CULL_FACE, GL_DEPTH_CLAMP, GL_DEPTH_TEST, GL_DITHER, GL_FRAMEBUFFER_SRGB,
        GL_MULTISAMPLE, GL_POLYGON_OFFSET_FILL, GL_PRIMITIVE_RESTART, GL_PROGRAM_POINT_SIZE,
        GL_RASTERIZER_DISCARD, GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_MASK, GL_SCISSOR_TEST, GL_STENCIL_TEST,
        GL_CLIP_DISTANCE0, GL_CLIP_DISTANCE1, GL_CLIP_DISTANCE2, GL_CLIP_DISTANCE3,
        GL_CLIP_DISTANCE4, GL_CLIP_DISTANCE5, GL_CLIP_DISTANCE6, GL_CLIP_DISTANCE7};
    for (GLenum cap : caps) query(cap, cap == GL_DITHER || cap == GL_MULTISAMPLE);
    std::printf("defaults=%u errors=%u\n",checks,errors);
    glPushAttrib(GL_ENABLE_BIT);
    for (GLenum cap : caps) {
        glEnable(cap);
        query(cap, true);
        glDisable(cap);
        query(cap, false);
    }
    glPopAttrib();
    for (GLenum cap : caps) query(cap, cap == GL_DITHER || cap == GL_MULTISAMPLE);
    const auto indexed = [&](unsigned mask) {
        query(GL_BLEND, (mask & 1) != 0);
        for (int i = 0; i < 8; ++i) {
            const bool expected = mask & (1u << i);
            check(GL_BLEND, i, isEnabled(GL_BLEND, i), expected);
            GLboolean b = 2;
            getBool(GL_BLEND, i, &b);
            check(GL_BLEND, i, b, expected);
            GLint v = -1;
            getInt(GL_BLEND, i, &v);
            check(GL_BLEND, i, v, expected);
        }
    };
    enable(GL_BLEND, 3);
    indexed(8);
    glPushAttrib(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    disable(GL_BLEND, 0);
    indexed(254);
    glPopAttrib();
    indexed(8);
    glPushAttrib(GL_ENABLE_BIT);
    glDisable(GL_BLEND);
    indexed(0);
    glPopAttrib();
    indexed(8);
    enable(GL_BLEND, 0);
    indexed(9);
    glEnable(GL_BLEND);
    indexed(255);
    glDisable(GL_BLEND);
    indexed(0);
}

int main() {
    auto window=CreateWindowW(L"STATIC", L"GL state", WS_POPUP, 0, 0, 96, 48,
                             nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    auto dc=window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR f{};
    f.nSize = sizeof f;
    f.nVersion = 1;
    f.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    f.iPixelType = PFD_TYPE_RGBA;
    f.cColorBits = 32;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &f), &f)) return 2;
    auto ctx=wglCreateContext(dc);
    if (!ctx || !wglMakeCurrent(dc, ctx)) return 3;
    exercise();
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(ctx);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::printf("checks=%u errors=%u\n", checks, errors);
    std::puts(errors ? "GL_ENABLE_STATE_FAIL" : "GL_ENABLE_STATE_OK");
    return errors != 0;
}
