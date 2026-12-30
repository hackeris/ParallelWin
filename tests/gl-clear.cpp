// zig c++ -target aarch64-windows-gnu -O2 tests/gl-clear.cpp -o gl-clear.exe -lgdi32 -lopengl32 -luser32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

bool pixel(int x, int y, int red, int green, int blue, int alpha, float depth, unsigned stencil)
{
    unsigned char rgba[4]{};
    float z = 0;
    unsigned char s = 0;
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glReadPixels(x, y, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
    glReadPixels(x, y, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &s);
    const auto err = glGetError();
    bool ok = std::abs(int(rgba[0]) - red) <= 1 && std::abs(int(rgba[1]) - green) <= 1 &&
              std::abs(int(rgba[2]) - blue) <= 1 && std::abs(int(rgba[3]) - alpha) <= 1 &&
              std::fabs(z - depth) < 1e-5f && s == stencil && err == GL_NO_ERROR;
    if (!ok) std::printf("x=%d y=%d rgba=%u,%u,%u,%u z=%.3f s=%02x err=%04x expected=%d,%d,%d,%d %.3f %02x\n",
                         x, y, rgba[0], rgba[1], rgba[2], rgba[3], double(z), s, err,
                         red, green, blue, alpha, double(depth), stencil);
    return ok;
}

bool exercise()
{
    constexpr GLbitfield all = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
    const auto clearfv = reinterpret_cast<PFNGLCLEARBUFFERFVPROC>(wglGetProcAddress("glClearBufferfv"));
    const auto clearfi = reinterpret_cast<PFNGLCLEARBUFFERFIPROC>(wglGetProcAddress("glClearBufferfi"));
    glClearColor(.2f, .4f, .6f, .8f);
    glClearDepth(.75);
    glClearStencil(0xac);
    glClear(all);
    if (!pixel(1, 1, 51, 102, 153, 204, .75f, 0xac)) return false;
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 1, 1);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
    glStencilMask(0x0f);
    glClearColor(.8f, .6f, .4f, .2f);
    glClearDepth(.25);
    glClearStencil(0x55);
    glClear(all);
    bool ok = pixel(1, 1, 204, 102, 102, 204, .25f, 0xa5);
    ok &= pixel(0, 0, 51, 102, 153, 204, .75f, 0xac);
    glScissor(0, 0, 0, 0);
    glClearDepth(.5);
    glClearStencil(0);
    glClear(all);
    ok &= pixel(1, 1, 204, 102, 102, 204, .25f, 0xa5);
    if (!clearfv || !clearfi) return false;
    glScissor(-1, -1, 2, 2);
    glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glStencilMask(0xf0);
    const float colors[4] = {1, .2f, 1, .4f};
    clearfv(GL_COLOR, 0, colors);
    clearfi(GL_DEPTH_STENCIL, 0, .125f, 0x38);
    ok &= pixel(0, 0, 51, 51, 153, 102, .75f, 0x3c);
    ok &= pixel(1, 1, 204, 102, 102, 204, .25f, 0xa5);
    glDisable(GL_SCISSOR_TEST);
    glStencilMask(0xff);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClear(all);
    ok &= pixel(0, 0, 204, 153, 102, 51, .5f, 0);
    return ok;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"GL clear", WS_OVERLAPPEDWINDOW,
                                       0, 0, 300, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    format.cDepthBits = 24;
    format.cStencilBits = 8;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &format), &format)) return 4;
    const auto context = wglCreateContext(dc);
    if (!context || !wglMakeCurrent(dc, context)) return 5;
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    const bool ok = exercise();
    std::puts(ok ? "GL_CLEAR_MASK_OK" : "GL_CLEAR_MASK_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
