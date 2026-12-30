// A renderer may present on each WM_PAINT until it validates its window.
// Ordinary applications must still be able to drain the queue in one paint.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

namespace {
enum class Mode { Default, Render, Validate, Reinvalidate, Paint };
Mode mode;
unsigned paints;
constexpr RECT dirty{5, 6, 21, 28};

LRESULT CALLBACK procedure(HWND window, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_PAINT) {
        ++paints;
        if (mode == Mode::Render) return 0;
        if (mode == Mode::Validate) {
            ValidateRect(window, nullptr);
            return 0;
        }
        if (mode == Mode::Paint || mode == Mode::Reinvalidate) {
            PAINTSTRUCT ps{};
            BeginPaint(window, &ps);
            EndPaint(window, &ps);
            if (mode == Mode::Reinvalidate) InvalidateRect(window, &dirty, FALSE);
            return 0;
        }
    }
    return DefWindowProcW(window, msg, w, l);
}

bool next(HWND window)
{
    MSG msg{};
    if (!PeekMessageW(&msg, window, WM_PAINT, WM_PAINT, PM_REMOVE)) return false;
    DispatchMessageW(&msg);
    return true;
}

#define EXPECT(condition) do { if (!(condition)) { \
    std::printf("PAINT_FAIL line %d: %s (paints=%u)\n", __LINE__, #condition, paints); \
    return 1; \
} } while (0)
}

int main()
{
    WNDCLASSW klass{};
    klass.hInstance = GetModuleHandleW(nullptr);
    klass.lpszClassName = L"PaintTest";
    klass.lpfnWndProc = procedure;
    EXPECT(RegisterClassW(&klass));
    HWND window = CreateWindowW(klass.lpszClassName, L"Paint", WS_POPUP | WS_VISIBLE,
                                20, 20, 240, 130, nullptr, nullptr, klass.hInstance, nullptr);
    EXPECT(window);
    UpdateWindow(window);
    ValidateRect(window, nullptr);
    paints = 0;
    mode = Mode::Render;
    EXPECT(InvalidateRect(window, &dirty, FALSE));
    for (unsigned i = 1; i <= 8; ++i) {
        EXPECT(next(window) && paints == i);
        EXPECT(GetUpdateRect(window, nullptr, FALSE));
    }
    mode = Mode::Validate;
    EXPECT(next(window) && !GetUpdateRect(window, nullptr, FALSE) && !next(window));
    mode = Mode::Reinvalidate;
    EXPECT(InvalidateRect(window, nullptr, FALSE) && next(window));
    RECT damage{};
    EXPECT(GetUpdateRect(window, &damage, FALSE) && EqualRect(&damage, &dirty));
    mode = Mode::Paint;
    EXPECT(next(window) && !GetUpdateRect(window, nullptr, FALSE) && !next(window));
    mode = Mode::Default;
    EXPECT(InvalidateRect(window, &dirty, TRUE) && next(window));
    EXPECT(!GetUpdateRect(window, nullptr, FALSE) && !next(window));
    mode = Mode::Render;
    EXPECT(RedrawWindow(window, nullptr, nullptr, RDW_INTERNALPAINT));
    EXPECT(next(window) && !next(window));
    EXPECT(DestroyWindow(window));
    std::printf("WINDOW_PAINT_OK %u messages\n", paints);
    return 0;
}
