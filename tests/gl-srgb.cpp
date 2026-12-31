// zig c++ -target aarch64-windows-gnu -O2 tests/gl-srgb.cpp -o gl-srgb.exe -lgdi32 -lopengl32 -luser32
// Exercise a post-processing pass that blits an sRGB color attachment to a
// linear output. Use independent read and draw targets. Check alpha too.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
template<typename F> F procedure(const char* name)
{
    const auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (p == 0 || p == -1 || p == 1 || p == 2 || p == 3) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<F>(p);
}

int expected(unsigned char sample, bool decode, bool encode)
{
    double v = sample / 255.0;
    if (decode) v = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    if (encode) v = v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
    return int(std::round(v * 255.0));
}

int exercise()
{
    const auto gen = procedure<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers");
    const auto bind = procedure<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    const auto attach = procedure<PFNGLFRAMEBUFFERTEXTURE2DPROC>("glFramebufferTexture2D");
    const auto status = procedure<PFNGLCHECKFRAMEBUFFERSTATUSPROC>("glCheckFramebufferStatus");
    const auto remove = procedure<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers");
    const auto blit = procedure<PFNGLBLITFRAMEBUFFERPROC>("glBlitFramebuffer");
    const GLubyte source[4] = {128, 64, 191, 85};
    int failed = 0;
    for (bool src : {false, true}) {
        for (bool dst : {false, true}) {
            GLuint textures[2], fb[2];
            glGenTextures(2, textures);
            gen(2, fb);
            for (int i = 0; i < 2; ++i) {
                bind(GL_FRAMEBUFFER, fb[i]);
                glBindTexture(GL_TEXTURE_2D, textures[i]);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexImage2D(GL_TEXTURE_2D, 0, (i ? dst : src) ? GL_SRGB8_ALPHA8 : GL_RGBA8,
                             i ? 4 : 1, i ? 4 : 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, i ? nullptr : source);
                attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i], 0);
                if (status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError() != GL_NO_ERROR)
                    return 3;
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            for (bool convert : {false, true, false}) {
                if (convert) glEnable(GL_FRAMEBUFFER_SRGB);
                else glDisable(GL_FRAMEBUFFER_SRGB);
                for (GLenum filter : {GL_NEAREST, GL_LINEAR}) {
                    bind(GL_READ_FRAMEBUFFER, fb[0]);
                    bind(GL_DRAW_FRAMEBUFFER, fb[1]);
                    glClearColor(1, 0, 1, 1);
                    glClear(GL_COLOR_BUFFER_BIT);
                    blit(0, 0, 1, 1, 0, 0, 4, 4, GL_COLOR_BUFFER_BIT, filter);
                    bind(GL_READ_FRAMEBUFFER, fb[1]);
                    GLubyte value[4]{};
                    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, value);
                    const auto error = glGetError();
                    bool ok = error == GL_NO_ERROR;
                    int want[4];
                    for (int i = 0; i < 4; ++i) {
                        want[i] = expected(source[i], src && convert && i != 3, dst && convert && i != 3);
                        if (std::abs(int(value[i]) - want[i]) > 1) ok = false;
                    }
                    if (!ok) {
                        ++failed;
                        std::printf("blit %s -> %s srgb=%d %s pixel=%u,%u,%u,%u expected=%d,%d,%d,%d err=%04x\n",
                                    src ? "sRGB" : "RGBA", dst ? "sRGB" : "RGBA", convert,
                                    filter == GL_NEAREST ? "nearest" : "linear",
                                    value[0], value[1], value[2], value[3], want[0], want[1], want[2], want[3], error);
                    }
                }
            }
            bind(GL_FRAMEBUFFER, 0);
            remove(2, fb);
            glDeleteTextures(2, textures);
        }
    }
    std::printf("GL_SRGB_BLIT_%s %d/24 failed\n", failed ? "FAIL" : "OK", failed);
    return failed ? 1 : 0;
}
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"sRGB blit", WS_OVERLAPPEDWINDOW,
                                       0, 0, 300, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &format), &format)) return 4;
    const auto context = wglCreateContext(dc);
    if (!context || !wglMakeCurrent(dc, context)) return 5;
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    const int result = exercise();
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return result;
}
