// zig c++ -target aarch64-windows-gnu -O2 gl-clear-layer.cpp -o gl-clear-layer.exe -lgdi32 -lopengl32 -luser32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>

template<typename T> T entry(const char* name)
{
    auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!address || address == -1 || (address >= 1 && address <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(address);
}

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
    const auto gen = entry<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers");
    const auto bind = entry<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    const auto attach = entry<PFNGLFRAMEBUFFERTEXTUREPROC>("glFramebufferTexture");
    const auto layer = entry<PFNGLFRAMEBUFFERTEXTURELAYERPROC>("glFramebufferTextureLayer");
    const auto status = entry<PFNGLCHECKFRAMEBUFFERSTATUSPROC>("glCheckFramebufferStatus");
    const auto remove = entry<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers");
    const auto image = entry<PFNGLTEXIMAGE3DPROC>("glTexImage3D");
    GLuint ff, textures[2];
    gen(1, &ff);
    bind(GL_FRAMEBUFFER, ff);
    glGenTextures(2, textures);
    glBindTexture(GL_TEXTURE_2D_ARRAY, textures[0]);
    image(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 4, 4, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textures[0], 0);
    glBindTexture(GL_TEXTURE_2D_ARRAY, textures[1]);
    image(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH24_STENCIL8, 4, 4, 3, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
    attach(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, textures[1], 0);
    GLenum state = status(GL_FRAMEBUFFER), error = glGetError();
    std::printf("layered state=%04x error=%04x\n", state, error);
    if (state != GL_FRAMEBUFFER_COMPLETE || error) return false;
    constexpr GLbitfield all = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
    glClearColor(.2f, .4f, .6f, .8f);
    glClearDepth(.75);
    glClearStencil(0xac);
    glClear(all);
    glScissor(1, 1, 2, 2);
    glEnable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
    glStencilMask(0x0f);
    glClearColor(1.f, 0.f, .2f, 0.f);
    glClearDepth(.25);
    glClearStencil(0x55);
    glClear(all);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilMask(0xff);
    glDisable(GL_SCISSOR_TEST);
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        layer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textures[0], 0, i);
        layer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, textures[1], 0, i);
        if (status(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE || glGetError()!=GL_NO_ERROR) return false;
        const bool outside = pixel(0, 0, 51, 102, 153, 204, .75f, 0xac);
        const bool inside = pixel(1, 1, 255, 102, 51, 204, .25f, 0xa5);
        std::printf("layer=%d outside=%d inside=%d\n", i, outside, inside);
        ok &= outside && inside;
    }
    bind(GL_FRAMEBUFFER,0);
    remove(1,&ff);
    glDeleteTextures(2,textures);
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
    std::puts(ok ? "GL_CLEAR_LAYER_OK" : "GL_CLEAR_LAYER_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
