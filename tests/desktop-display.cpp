// Build for the ARM64 Windows guest. Reports the guest's desktop geometry and pointer input.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>

#include <cstdio>

namespace {
POINT last_move{};
WPARAM last_move_keys = 0;
bool saw_move = false;

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_DISPLAYCHANGE: {
        const int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
        std::printf("WM_DISPLAYCHANGE: %u x %u, guest metrics %d x %d\n", LOWORD(lp), HIWORD(lp), width, height);
        std::fflush(stdout);
        return 0;
    }
    case WM_MOUSEMOVE:
        last_move = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        last_move_keys = wp;
        saw_move = true;
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP: {
        POINT position{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        const bool press = message == WM_LBUTTONDOWN;
        const bool moved_to_click = saw_move && position.x == last_move.x && position.y == last_move.y;
        std::printf("Desktop %s (%ld, %ld), flags %#x, preceding move %s, move flags %#x\n",
                    press ? "press" : "release", position.x, position.y, static_cast<unsigned>(wp),
                    moved_to_click ? "matched" : "different", static_cast<unsigned>(last_move_keys));
        if (press) {
            std::fflush(stdout);
            return 0;
        }
        if (!ClientToScreen(hwnd, &position)) return 0;
        std::printf("Desktop pointer (%ld, %ld) in %d x %d\n", position.x, position.y,
                    GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        std::fflush(stdout);
        return 0;
    }
    case WM_CHAR:
        std::printf("Desktop text U+%04X\n", static_cast<unsigned>(wp));
        std::fflush(stdout);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        static constexpr wchar_t prompt[] = L"Tap here after switching display modes. Send text from the toolbar.";
        TextOutW(dc, 20, 20, prompt, ARRAYSIZE(prompt) - 1);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}
}

int main()
{
    SetProcessDPIAware();
    WNDCLASSW cls{};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    cls.lpszClassName = L"HondowsDisplayProbe";
    if (!RegisterClassW(&cls)) return 1;
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"ParallelWin Display Probe", WS_OVERLAPPEDWINDOW,
                                  100, 120, 960, 600, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 2;
    ShowWindow(window, SW_SHOWMAXIMIZED);
    std::printf("Desktop initial: %d x %d at %u DPI\n", GetSystemMetrics(SM_CXSCREEN),
                GetSystemMetrics(SM_CYSCREEN), GetDpiForWindow(window));
    std::fflush(stdout);
    MSG msg{};
    int result;
    while ((result = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return result < 0 ? 3 : 0;
}
