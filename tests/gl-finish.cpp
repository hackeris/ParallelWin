// C++20, link opengl32 gdi32 user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <cstdio>

namespace {
struct Window {
    HWND window{};
    HDC dc{};
    HGLRC context{};
    ~Window() {
        if (context) {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(context);
        }
        if (dc) ReleaseDC(window, dc);
        if (window) DestroyWindow(window);
    }
    bool create(bool twice) {
        window = CreateWindowW(L"STATIC", L"GL completion", WS_POPUP | WS_VISIBLE, 80, 110, 640, 384, nullptr,
                               nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window || !(dc = GetDC(window))) return false;
        PIXELFORMATDESCRIPTOR fmt{};
        fmt.nSize = sizeof(fmt);
        fmt.nVersion = 1;
        fmt.cColorBits = 32;
        fmt.cAlphaBits = 8;
        fmt.iPixelType = PFD_TYPE_RGBA;
        fmt.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | (twice ? PFD_DOUBLEBUFFER : 0);
        int best = ChoosePixelFormat(dc, &fmt);
        if (!best || !DescribePixelFormat(dc, best, sizeof(fmt), &fmt) ||
            !!(fmt.dwFlags & PFD_DOUBLEBUFFER) != twice || !SetPixelFormat(dc, best, &fmt) ||
            !(context = wglCreateContext(dc)) || !wglMakeCurrent(dc, context))
            return false;
        auto interval = reinterpret_cast<PFNWGLSWAPINTERVALEXTPROC>(wglGetProcAddress("wglSwapIntervalEXT"));
        if (interval) interval(0);
        return true;
    }
};

bool run(bool twice) {
    Window w;
    if (!w.create(twice)) {
        std::printf("double=%d failed to create a matching pixel format, error=%lu\n", twice, GetLastError());
        return false;
    }
    const auto create = reinterpret_cast<PFNGLFENCESYNCPROC>(wglGetProcAddress("glFenceSync"));
    const auto status = reinterpret_cast<PFNGLGETSYNCIVPROC>(wglGetProcAddress("glGetSynciv"));
    const auto wait = reinterpret_cast<PFNGLCLIENTWAITSYNCPROC>(wglGetProcAddress("glClientWaitSync"));
    const auto remove = reinterpret_cast<PFNGLDELETESYNCPROC>(wglGetProcAddress("glDeleteSync"));
    if (!create || !status || !wait || !remove) return false;
    unsigned finishes = 0, flushes = 0, notReady = 0, unreported = 0, pending = 0, errors = 0, readback = 0;
    for (unsigned i = 0; i < 2; i++) {
        glBegin(GL_POINTS);
        if (i) glFinish();
        else glFlush();
        glEnd();
        if (glGetError() != GL_INVALID_OPERATION) ++errors;
    }
    for (unsigned i = 0; i < 80; ++i) {
        unsigned r = 17 + (i * 39) % 217, g = 21 + (i * 53) % 211, b = 39 + (i * 17) % 199;
        glClearColor(r / 255.f, g / 255.f, b / 255.f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        auto fence = create(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (!fence) return false;
        if (i % 5) {
            ++finishes;
            glFinish();
            // No implicit flush bit, no timeout and no other GL call after Finish.
            GLenum result = wait(fence, 0, 0);
            if (result != GL_ALREADY_SIGNALED) ++notReady;
            GLsizei size = 0;
            GLint value = 0;
            status(fence, GL_SYNC_STATUS, 1, &size, &value);
            if (size != 1 || value != GL_SIGNALED) ++unreported;
        } else {
            ++flushes;
            glFlush();
            auto result = wait(fence, 0, 0);
            if (result == GL_TIMEOUT_EXPIRED) {
                // Flush may return early. It must still make progress.
                ++pending;
                result = wait(fence, 0, 2000000000ull);
            }
            if (result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED) ++errors;
        }
        remove(fence);
        if (i % 16 == 15) {
            unsigned char px[4]{};
            glReadPixels(43, 29, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
            if (px[0] != r || px[1] != g || px[2] != b || px[3] != 255) ++readback;
        }
        if (glGetError() != GL_NO_ERROR) ++errors;
    }
    std::printf("double=%d finish=%u notReady=%u unreported=%u flush=%u pending=%u errors=%u readback=%u\n", twice,
                finishes, notReady, unreported, flushes, pending, errors, readback);
    return !(notReady || unreported || errors || readback);
}
} // namespace
int main() {
    SetProcessDPIAware();
    bool a = run(true), b = run(false);
    puts(a && b ? "GL_FINISH_OK" : "GL_FINISH_FAIL");
    return !(a && b);
}
