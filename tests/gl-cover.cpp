// C++20, link opengl32 gdi32 user32. Compare actual window, desktop, and GL values.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <cstdio>
#include <cstdint>

namespace {
constexpr DWORD colors[] = {0x1853ec, 0xd05e11, 0x53e338, 0xaf15a4};
constexpr DWORD popup_color = 0xfa9b19;
constexpr RECT hole{57, 43, 175, 133};
constexpr COLORREF rgb(DWORD v) { return RGB(v >> 16, v >> 8, v); }

LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(w, &ps);
        if (GetWindowLongW(w, GWL_STYLE) & WS_POPUP) {
            auto brush = CreateSolidBrush(rgb(popup_color));
            FillRect(dc, &ps.rcPaint, brush);
            DeleteObject(brush);
        }
        EndPaint(w, &ps);
        return 0;
    }
    return DefWindowProcW(w, m, a, b);
}
void pump() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}
struct Scene {
    HWND window{}, popup{};
    HDC dc{};
    HGLRC context{};
    int width{}, height{}, index = 0;
    bool shaped = false;

    ~Scene() {
        if (context) {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(context);
        }
        if (dc) ReleaseDC(window, dc);
        if (popup) DestroyWindow(popup);
        if (window) DestroyWindow(window);
    }
    bool init() {
        HINSTANCE app = GetModuleHandleW(nullptr);
        WNDCLASSW cls{};
        cls.hInstance = app;
        cls.style = CS_OWNDC;
        cls.lpfnWndProc = proc;
        cls.lpszClassName = L"GL Overlay Test";
        RECT box{0, 0, 521, 287};
        if (!RegisterClassW(&cls) || !AdjustWindowRect(&box, WS_OVERLAPPEDWINDOW, FALSE)) return false;
        window = CreateWindowW(cls.lpszClassName, L"OpenGL", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               77, 87, box.right - box.left, box.bottom - box.top, nullptr, nullptr, app, nullptr);
        popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, cls.lpszClassName, L"",
                                WS_POPUP, 0, 0, 249, 185, nullptr, nullptr, app, nullptr);
        if (!window || !popup || !GetClientRect(window, &box) || !(dc = GetDC(window))) return false;
        width = box.right;
        height = box.bottom;
        if (width < 360 || height < 200) return false;
        PIXELFORMATDESCRIPTOR p{};
        p.nSize = sizeof(p);
        p.nVersion = 1;
        p.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        p.iPixelType = PFD_TYPE_RGBA;
        p.cColorBits = 32;
        p.cAlphaBits = 8;
        if (!SetPixelFormat(dc, ChoosePixelFormat(dc, &p), &p)) return false;
        if (!(context = wglCreateContext(dc)) || !wglMakeCurrent(dc, context)) return false;
        pump();
        std::printf("renderer=%s size=%dx%d\n", glGetString(GL_RENDERER), width, height);
        return true;
    }
    bool cover(int x, int y) {
        POINT at{x, y};
        if (!ClientToScreen(window, &at)) return false;
        if (!SetWindowPos(popup, HWND_TOPMOST, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW)) return false;
        InvalidateRect(popup, nullptr, FALSE);
        UpdateWindow(popup);
        pump();
        return true;
    }
    bool punch() {
        auto a = CreateRectRgn(0, 0, 249, 185), b = CreateRectRgnIndirect(&hole);
        if (!a || !b || CombineRgn(a, a, b, RGN_DIFF) == ERROR) return false;
        DeleteObject(b);
        if (!SetWindowRgn(popup, a, TRUE)) return false;
        return shaped = true;
    }
    DWORD color(int quadrant) const { return colors[(index + quadrant) & 3]; }
    bool draw() {
        ++index;
        glViewport(0, 0, width, height);
        glDisable(GL_DITHER);
        glEnable(GL_SCISSOR_TEST);
        for (int i = 0; i < 4; ++i) {
            int x = i & 1 ? width / 2 : 0, y = i & 2 ? height / 2 : 0;
            int w = i & 1 ? width - x : width / 2, h = i & 2 ? height - y : height / 2;
            glScissor(x, height - y - h, w, h);
            DWORD c = color(i);
            glColor4ub(BYTE(c >> 16), BYTE(c >> 8), BYTE(c), BYTE(73 * i));
            glBegin(GL_TRIANGLE_STRIP);
            glVertex2i(-1, -1);
            glVertex2i(1, -1);
            glVertex2i(-1, 1);
            glVertex2i(1, 1);
            glEnd();
        }
        glDisable(GL_SCISSOR_TEST);
        for (int i = 0; i < 4; ++i) {
            BYTE got[4]{};
            int x = (i & 1 ? 3 : 1) * width / 4, y = (i & 2 ? 3 : 1) * height / 4;
            glReadPixels(x, height - 1 - y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
            if (RGB(got[0], got[1], got[2]) != rgb(color(i)) || got[3] != 73 * i) return false;
        }
        return glGetError() == GL_NO_ERROR && SwapBuffers(dc);
    }
    bool check(const char *stage) {
        POINT at{};
        RECT cover{};
        bool visible = IsWindowVisible(popup);
        if (!ClientToScreen(window, &at) || (visible && !GetWindowRect(popup, &cover))) return false;
        HDC desktop = GetDC(nullptr), mem = CreateCompatibleDC(desktop);
        BITMAPINFO info{};
        auto& header = info.bmiHeader;
        header.biSize = sizeof(header);
        header.biWidth = width;
        header.biHeight = -height;
        header.biBitCount = 32;
        header.biPlanes = 1;
        header.biCompression = BI_RGB;
        void *bits = nullptr;
        auto dib = CreateDIBSection(desktop, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!desktop || !mem || !dib || !bits) return false;
        auto old = SelectObject(mem, dib);
        const auto deadline = GetTickCount64() + 850;
        unsigned errors = 0, samples = 0;
        int ex = 0, ey = 0;
        DWORD actual = 0, expected = 0;
        do {
            pump();
            if (!BitBlt(mem, 0, 0, width, height, desktop, at.x, at.y, SRCCOPY)) return false;
            GdiFlush();
            errors = samples = 0;
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) {
                    if ((x < 32 || x >= width - 32) && (y < 32 || y >= height - 32)) continue;
                    POINT p{x + at.x, y + at.y}, local{p.x - cover.left, p.y - cover.top};
                    bool covered = visible && PtInRect(&cover, p) && !(shaped && PtInRect(&hole, local));
                    DWORD base = color((x >= width / 2 ? 1 : 0) | (y >= height / 2 ? 2 : 0));
                    DWORD want = covered ? popup_color : base;
                    DWORD got = static_cast<const DWORD*>(bits)[y * width + x] & 0xffffff;
                    ++samples;
                    if (want != got || (!covered && x % 89 == 31 && y % 73 == 21 && GetPixel(dc, x, y) != rgb(base))) {
                        if (!errors) {
                            ex = x; ey = y; expected = want; actual = got;
                        }
                        ++errors;
                    }
                }
            if (!errors || GetTickCount64() > deadline) break;
            Sleep(8);
        } while (true);
        SelectObject(mem, old);
        DeleteObject(dib);
        DeleteDC(mem);
        ReleaseDC(nullptr, desktop);
        std::printf("stage=%s samples=%u errors=%u", stage, samples, errors);
        if (errors) std::printf(" position=%d,%d got=%06lx want=%06lx", ex, ey, actual, expected);
        std::puts("");
        return !errors;
    }
    bool run() {
        if (!init() || !draw() || !check("initial")) return false;
        if (!cover(195, 59) || !check("overlap") || !draw() || !check("covered-present")) return false;
        if (!punch() || !check("hole") || !draw() || !check("shaped-present")) return false;
        if (!cover(width - 167, height - 89) || !check("reveal") || !draw() || !check("edge")) return false;
        ShowWindow(popup, SW_HIDE);
        pump();
        if (!check("uncover")) return false;
        if (!SetWindowPos(window, nullptr, 177, 117, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE)) return false;
        pump();
        return check("move") && draw() && check("redraw");
    }
};
}
int main() {
    SetProcessDPIAware();
    Scene s;
    bool ok = s.run();
    std::puts(ok ? "GL_OCCLUSION_OK" : "GL_OCCLUSION_FAIL");
    return ok ? 0 : 1;
}
