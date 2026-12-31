// C++20, link opengl32 gdi32 user32. With USE_SDL link SDL3 instead of creating a WGL window.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#ifdef USE_SDL
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#endif

namespace {
struct Window {
    HWND hwnd{};
    HDC dc{};
#ifdef USE_SDL
    SDL_Window* win{};
    SDL_GLContext context{};
    bool init(int w, int h) {
        SDL_SetMainReady();
        if (!SDL_Init(SDL_INIT_VIDEO)) return false;
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
        win = SDL_CreateWindow("SDL GL presentation", w, h, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
        if (!win || !(context = SDL_GL_CreateContext(win))) return false;
        hwnd = static_cast<HWND>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        if (!hwnd) return false;
        dc = GetDC(hwnd);
        SDL_GL_SetSwapInterval(0);
        return dc;
    }
    bool resize(int w, int h) { return SDL_SetWindowSize(win, w, h) && SDL_SyncWindow(win); }
    void pump() { SDL_PumpEvents(); }
    bool swap() { return SDL_GL_SwapWindow(win); }
    ~Window() {
        if (dc) ReleaseDC(hwnd, dc);
        if (context) SDL_GL_DestroyContext(context);
        if (win) SDL_DestroyWindow(win);
        SDL_Quit();
    }
#else
    HGLRC context{};
    bool init(int w, int h) {
        hwnd = CreateWindowW(L"STATIC", L"WGL presentation", WS_POPUP | WS_VISIBLE, 88, 160, w, h, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
        if (!hwnd || !(dc = GetDC(hwnd))) return false;
        PIXELFORMATDESCRIPTOR p{};
        p.nSize = sizeof(p);
        p.nVersion = 1;
        p.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        p.iPixelType = PFD_TYPE_RGBA;
        p.cColorBits = 32;
        p.cAlphaBits = 8;
        if (!SetPixelFormat(dc, ChoosePixelFormat(dc, &p), &p)) return false;
        context = wglCreateContext(dc);
        if (!context || !wglMakeCurrent(dc, context)) return false;
        auto interval = reinterpret_cast<PFNWGLSWAPINTERVALEXTPROC>(wglGetProcAddress("wglSwapIntervalEXT"));
        if (interval) interval(0);
        return true;
    }
    bool resize(int w, int h) { return SetWindowPos(hwnd, HWND_TOP, 88, 160, w, h, SWP_SHOWWINDOW); }
    void pump() {
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    bool swap() { return SwapBuffers(dc); }
    ~Window() {
        if (context) {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(context);
        }
        if (dc) ReleaseDC(hwnd, dc);
        if (hwnd) DestroyWindow(hwnd);
    }
#endif
};
struct Color {
    BYTE r, g, b, a;
    DWORD argb() const { return DWORD(a) << 24 | DWORD(r) << 16 | DWORD(g) << 8 | b; }
    COLORREF rgb() const { return RGB(r, g, b); }
};
constexpr Color palette[]{{230, 18, 41, 0}, {17, 201, 63, 79}, {45, 57, 221, 193}, {247, 189, 16, 255}};

void quad(Color c) {
    glColor4ub(c.r, c.g, c.b, c.a);
    glBegin(GL_TRIANGLE_STRIP);
    glVertex2f(-1, -1);
    glVertex2f(1, -1);
    glVertex2f(-1, 1);
    glVertex2f(1, 1);
    glEnd();
}
template <typename T> T proc(const char* name) {
#ifdef USE_SDL
    const auto address = reinterpret_cast<INT_PTR>(SDL_GL_GetProcAddress(name));
#else
    const auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
#endif
    if (address == -1 || (address >= 0 && address < 4)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(address);
}
BYTE linear(BYTE c) {
    const auto value = c / 255.;
    const auto decoded = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    return static_cast<BYTE>(std::round(decoded * 255));
}

// The default drawable is linear RGBA8. Keep sRGB decoding separate from
// the final copy to the presentation target, and never convert alpha.
bool blit(int frame, int width, int height) {
    auto gen = proc<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers");
    auto bind = proc<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    auto attach = proc<PFNGLFRAMEBUFFERTEXTURE2DPROC>("glFramebufferTexture2D");
    auto status = proc<PFNGLCHECKFRAMEBUFFERSTATUSPROC>("glCheckFramebufferStatus");
    auto copy = proc<PFNGLBLITFRAMEBUFFERPROC>("glBlitFramebuffer");
    auto remove = proc<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers");
    GLuint source{}, fbo{};
    Color pixels[4]{};
    for (int i = 0; i < 4; ++i) pixels[i] = palette[(frame + i) % 4];
    glGenTextures(1, &source);
    glBindTexture(GL_TEXTURE_2D, source);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
    gen(1, &fbo);
    bind(GL_READ_FRAMEBUFFER, fbo);
    attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    const bool complete = status(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (frame == 3) glEnable(GL_FRAMEBUFFER_SRGB);
    // Blit reverses Y. The per-channel color mask must not affect it.
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    if (complete) copy(0, 0, 2, 2, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_FRAMEBUFFER_SRGB);
    bind(GL_READ_FRAMEBUFFER, 0);
    remove(1, &fbo);
    glDeleteTextures(1, &source);
    return complete && glGetError() == GL_NO_ERROR;
}

bool check(Window& window, int frame) {
    RECT client{};
    if (!GetClientRect(window.hwnd, &client)) return false;
    int width = client.right, height = client.bottom;
    if (width < 32 || height < 32) return false;
    glViewport(0, 0, width, height);
    glDisable(GL_DITHER);
    glEnable(GL_SCISSOR_TEST);
    struct Point {
        int x, y;
        Color want;
    } points[4];
    for (int i = 0; i < 4; ++i) {
        const int left = i & 1 ? width / 2 : 0, right = i & 1 ? width : width / 2;
        const int top = i & 2 ? height / 2 : 0, bottom = i & 2 ? height : height / 2;
        auto c = palette[(i + frame) % 4];
        if (frame == 3) c = {linear(c.r), linear(c.g), linear(c.b), c.a};
        points[i] = {(left + right) / 2, (top + bottom) / 2, c};
        if (frame < 2) {
            glScissor(left, height - bottom, right - left, bottom - top);
            glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
            quad({c.r, 0, 0, c.a});
            glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_FALSE);
            quad({0, c.g, c.b, 0});
        }
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
    if (frame >= 2 && !blit(frame, width, height)) return false;
    glReadBuffer(GL_BACK);
    for (auto& p : points) {
        Color rgba{};
        DWORD argb = 0;
        glReadPixels(p.x, height - 1 - p.y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &rgba);
        glReadPixels(p.x, height - 1 - p.y, 1, 1, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, &argb);
        const int tolerance = frame == 3 ? 1 : 0;
        if (rgba.argb() != argb || rgba.a != p.want.a || std::abs(rgba.r - p.want.r) > tolerance ||
            std::abs(rgba.g - p.want.g) > tolerance || std::abs(rgba.b - p.want.b) > tolerance) {
            std::printf("GL readback frame=%d at=%d,%d got=%08lx/%08lx wanted=%08lx error=%04x\n", frame, p.x, p.y,
                        rgba.argb(), argb, p.want.argb(), glGetError());
            return false;
        }
        p.want = rgba;  // The desktop must still match the GL samples byte for byte.
    }
    if (glGetError() != GL_NO_ERROR || !window.swap()) return false;
    window.pump();
    POINT origin{};
    if (!ClientToScreen(window.hwnd, &origin)) return false;
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    auto& h = info.bmiHeader;
    h.biSize = sizeof(h);
    h.biWidth = width;
    h.biHeight = -height;
    h.biPlanes = 1;
    h.biBitCount = 32;
    h.biCompression = BI_RGB;
    void* bits = nullptr;
    auto dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !mem || !bits) return false;
    HGDIOBJ old = SelectObject(mem, dib);
    bool good = false;
    const auto deadline = GetTickCount64() + 500;
    do {
        window.pump();
        good = BitBlt(mem, 0, 0, width, height, screen, origin.x, origin.y, SRCCOPY);
        GdiFlush();
        for (const auto& p : points) {
            const auto color = GetPixel(window.dc, p.x, p.y);
            const auto desktop = static_cast<const DWORD*>(bits)[p.y * width + p.x] & 0xFFFFFF;
            if (color != p.want.rgb() || desktop != (p.want.argb() & 0xFFFFFF)) {
                good = false;
                if (GetTickCount64() >= deadline)
                    std::printf("present frame=%d at=%d,%d origin=%ld,%ld window RGB=%06lx expected=%06lx "
                                "desktop=%06lx wanted=%06lx\n",
                                frame, p.x, p.y, origin.x, origin.y, color, p.want.rgb(), desktop,
                                p.want.argb() & 0xFFFFFF);
            }
        }
        if (!good) Sleep(8);
    } while (!good && GetTickCount64() < deadline);
    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    if (good) std::printf("frame=%d size=%dx%d RGBA/ARGB/window/capture OK\n", frame, width, height);
    return good;
}

bool exercise(bool bench) {
    Window w;
    if (!w.init(bench ? 1280 : 384, bench ? 720 : 256)) return false;
    w.pump();
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    if (!check(w, 0) || !check(w, 1)) return false;
    if (bench) {
        const auto start = GetTickCount64();
        constexpr int frames = 480;
        for (int i = 0; i < frames; ++i) {
            glClearColor((i % 7) / 7.f, 0.6f, (i % 11) / 11.f, 1.f);
            glClear(GL_COLOR_BUFFER_BIT);
            if (!w.swap()) return false;
            w.pump();
        }
        std::printf("swap frames=%d elapsed_ms=%llu\n", frames, GetTickCount64() - start);
    }
    if (!w.resize(511, 327)) return false;
    w.pump();
    if (!w.swap()) return false;
    return check(w, 2) && check(w, 3);
}
} // namespace
int main(int argc, char** argv) {
    SetProcessDPIAware();
    const bool ok = exercise(argc > 1 && !std::strcmp(argv[1], "bench"));
#ifdef USE_SDL
    std::puts(ok ? "GL_SDL_PRESENT_OK" : "GL_SDL_PRESENT_FAIL");
#else
    std::puts(ok ? "GL_PRESENT_OK" : "GL_PRESENT_FAIL");
#endif
    return ok ? 0 : 1;
}
