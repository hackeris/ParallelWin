// C++20, link gdi32 and user32. A system caret is XORed on the composed
// desktop only. Keep it in the gap between two simultaneous damage regions.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
namespace {
constexpr COLORREF back = RGB(48, 65, 79);
constexpr POINT positions[] = {{27, 32}, {681, 392}, {323, 210}};
LRESULT CALLBACK window_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(w, &ps);
        auto brush = CreateSolidBrush(back);
        FillRect(dc, &ps.rcPaint, brush);
        DeleteObject(brush);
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
struct App {
    HWND window{};
    HDC client{}, desktop{};
    unsigned samples = 0;
    ~App() {
        if (client) ReleaseDC(window, client);
        if (desktop) ReleaseDC(nullptr, desktop);
        if (window) DestroyWindow(window);
    }
    bool check(int show) {
        POINT at{};
        pump();
        if (!ClientToScreen(window, &at)) return false;
        GdiFlush();
        auto deadline = GetTickCount64() + 350;
        int mismatch = 0;
        do {
            mismatch = 0;
            for (int i = 0; i < 3; ++i) {
                const POINT p = positions[i];
                const int x = at.x + p.x, y = at.y + p.y;
                const auto want = i == show ? back ^ 0xffffff : back;
                if (GetPixel(client, p.x, p.y) != back || GetPixel(desktop, x, y) != want ||
                    GetPixel(desktop, x + 2, y + 16) != want || GetPixel(desktop, x + 3, y + 16) != back)
                    mismatch |= 1 << i;
            }
            if (!mismatch) {
                ++samples;
                return true;
            }
            Sleep(12);
            pump();
        } while (GetTickCount64() < deadline);
        std::printf("failed check=%u show=%d mismatch=%x\n", samples, show, mismatch);
        return false;
    }
    bool run() {
        auto app = GetModuleHandleW(nullptr);
        WNDCLASSW cls{};
        cls.hInstance = app;
        cls.style = CS_OWNDC;
        cls.lpfnWndProc = window_proc;
        cls.lpszClassName = L"Desktop damage";
        if (!RegisterClassW(&cls)) return false;
        window = CreateWindowW(cls.lpszClassName, L"Caret", WS_POPUP | WS_VISIBLE, 47, 92, 725, 445,
                               nullptr, nullptr, app, nullptr);
        if (!window || !(client = GetDC(window)) || !(desktop = GetDC(nullptr))) return false;
        SetForegroundWindow(window);
        SetFocus(window);
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        if (!check(-1) || !CreateCaret(window, nullptr, 3, 17)) return false;
        if (!SetCaretPos(positions[2].x, positions[2].y) || !ShowCaret(window) || !check(2)) return false;
        for (int i = 0; i < 12; ++i) {
            const POINT p = positions[i % 3];
            if (!SetCaretPos(p.x, p.y) || !check(i % 3)) return false;
        }
        if (!HideCaret(window) || !HideCaret(window) || !check(-1) || !ShowCaret(window) ||
            !check(-1) || !ShowCaret(window) || !check(2)) return false;
        for (int i = 0; i < 48; ++i) {
            const COLORREF c = RGB(52 + i, 77, 95);
            HBRUSH brush = CreateSolidBrush(c);
            RECT a{14, 10, 18, 16}, b{708, 420, 715, 429};
            if (!FillRect(client, &a, brush) || !FillRect(client, &b, brush)) return false;
            DeleteObject(brush);
            if (!check(2)) return false;
            POINT origin{};
            if (!ClientToScreen(window, &origin) || GetPixel(desktop, origin.x + a.left, origin.y + a.top) != c ||
                GetPixel(desktop, origin.x + b.left, origin.y + b.top) != c) return false;
        }
        if (!SetWindowPos(window, nullptr, 113, 123, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE)) return false;
        return check(2) && DestroyCaret() && check(-1);
    }
};
}
int main() {
    SetProcessDPIAware();
    App app;
    bool ok = app.run();
    std::printf("GDI_CARET_%s checks=%u\n", ok ? "OK" : "FAIL", app.samples);
    return ok ? 0 : 1;
}
