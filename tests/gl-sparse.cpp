// Two independently changing top-level surfaces separated by unchanged desktop pixels.
// Build with C++20 and link opengl32, gdi32, user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <cstdio>
namespace {
constexpr unsigned count = 480;
constexpr COLORREF colors[] = {RGB(0, 255, 0), RGB(255, 0, 0), RGB(0, 0, 255), RGB(255, 255, 0)};
void pump() {
    MSG m{};
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}
bool run() {
    HINSTANCE app = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = app;
    cls.style = CS_OWNDC;
    cls.lpfnWndProc = DefWindowProcW;
    cls.lpszClassName = L"GL and GDI";
    if (!RegisterClassW(&cls)) return false;
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    int x = w - 244, y = h - 271;
    if (x < 764 && y < 500) return false;
    auto a = CreateWindowW(cls.lpszClassName, L"GL", WS_POPUP | WS_VISIBLE, 85, 96, 640, 360, nullptr, nullptr, app, nullptr);
    auto b = CreateWindowW(cls.lpszClassName, L"GDI", WS_POPUP | WS_VISIBLE, x, y, 101, 71, nullptr, nullptr, app, nullptr);
    auto screen = GetDC(nullptr), first = GetDC(a), second = GetDC(b);
    if (!a || !b || !first || !second || !screen) return false;
    POINT main_point{263, 170}, side_point{19, 33};
    if (!ClientToScreen(a, &main_point) || !ClientToScreen(b, &side_point)) return false;
    PIXELFORMATDESCRIPTOR p{};
    p.nSize = sizeof(p);
    p.nVersion = 1;
    p.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    p.iPixelType = PFD_TYPE_RGBA;
    p.cColorBits = 32;
    if (!SetPixelFormat(first, ChoosePixelFormat(first, &p), &p)) return false;
    auto rc = wglCreateContext(first);
    if (!rc || !wglMakeCurrent(first, rc)) return false;
    using Interval = BOOL(WINAPI*)(int);
    auto interval = reinterpret_cast<Interval>(wglGetProcAddress("wglSwapIntervalEXT"));
    if (interval) interval(0);
    glDrawBuffer(GL_BACK);
    glDisable(GL_DITHER);
    HBRUSH brush[4]{};
    for (int i = 0; i < 4; ++i) brush[i] = CreateSolidBrush(colors[i]);
    RECT status{};
    GetClientRect(b, &status);
    UpdateWindow(a);
    UpdateWindow(b);
    pump();
    std::printf("windows at %ld,%ld and %ld,%ld, desktop %dx%d\n", main_point.x, main_point.y, side_point.x, side_point.y, w, h);
    auto start = GetTickCount64();
    unsigned checks = 0;
    for (unsigned i = 0; i < count; ++i) {
        pump();
        auto main = colors[i % 4], side = colors[(i + 1) % 4];
        glClearColor(GetRValue(main) / 255.f, GetGValue(main) / 255.f, GetBValue(main) / 255.f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (!SwapBuffers(first) || !FillRect(second, &status, brush[(i + 1) % 4])) return false;
        GdiFlush();
        Sleep(5);
        if (i % 41 != 0 && i != count - 1) continue;
        auto deadline = GetTickCount64() + 600;
        while (GetPixel(screen, main_point.x, main_point.y) != main || GetPixel(screen, side_point.x, side_point.y) != side) {
            if (GetTickCount64() > deadline) {
                std::printf("source=%06lx,%06lx rect=%ldx%ld valid=%d\n", GetPixel(first,263,170), GetPixel(second,19,33),status.right,status.bottom, (int) IsWindowVisible(b));
                std::printf("frame=%u screen=%06lx/%06lx expected=%06lx/%06lx\n", i,
                            GetPixel(screen, main_point.x, main_point.y), GetPixel(screen, side_point.x, side_point.y), main, side);
                return false;
            }
            pump();
            Sleep(10);
        }
        ++checks;
    }
    std::printf("frames=%u checks=%u elapsed_ms=%llu\n", count, checks, GetTickCount64() - start);
    for (auto b : brush) DeleteObject(b);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(rc);
    ReleaseDC(a, first);
    ReleaseDC(b, second);
    ReleaseDC(nullptr, screen);
    DestroyWindow(a);
    DestroyWindow(b);
    return true;
}
}
int main() {
    SetProcessDPIAware();
    bool ok = run();
    puts(ok ? "GL_SPARSE_OK" : "GL_SPARSE_FAIL");
    return ok ? 0 : 1;
}
