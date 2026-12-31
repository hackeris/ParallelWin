// Reports the Win32 events that arrive from the desktop's host pointer.
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>
#include <windowsx.h>

#include <cstdio>

namespace {
bool tracking = false;
bool saw_drag = false;
unsigned physical_buttons = 0;

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_CREATE:
        SetTimer(window, 1, 100, nullptr);
        return 0;
    case WM_TIMER: {
        constexpr int buttons[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
        unsigned state = 0;
        for (unsigned i = 0; i < ARRAYSIZE(buttons); ++i)
            if (GetAsyncKeyState(buttons[i]) & 0x8000) state |= 1u << i;
        if (state != physical_buttons) {
            physical_buttons = state;
            std::printf("DESKTOP_POINTER buttons %#x\n", state);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if ((wp & MK_LBUTTON) && !saw_drag) {
            saw_drag = true;
            std::printf("DESKTOP_POINTER drag %d,%d state=%#x\n",
                        GET_X_LPARAM(lp), GET_Y_LPARAM(lp), GET_KEYSTATE_WPARAM(wp));
        }
        if (!tracking) {
            TRACKMOUSEEVENT track{sizeof(track), TME_HOVER | TME_LEAVE, window, 200};
            tracking = TrackMouseEvent(&track) != 0;
            std::printf("DESKTOP_POINTER entered %d,%d\n", GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        }
        return 0;
    case WM_MOUSEHOVER:
        std::printf("DESKTOP_POINTER hover %d,%d\n", GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSELEAVE:
        tracking = false;
        std::puts("DESKTOP_POINTER left");
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP:
        std::printf("DESKTOP_POINTER mouse %#x state=%#x at %d,%d\n", message,
                    GET_KEYSTATE_WPARAM(wp), GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (message == WM_LBUTTONUP) saw_drag = false;
        break;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
    case WM_NCXBUTTONDOWN: case WM_NCXBUTTONUP: case WM_NCXBUTTONDBLCLK:
        std::printf("DESKTOP_POINTER extra %#x button=%u state=%#x at %d,%d\n", message,
                    GET_XBUTTON_WPARAM(wp), GET_KEYSTATE_WPARAM(wp), GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        break;
    case WM_CONTEXTMENU:
        std::printf("DESKTOP_POINTER context menu %d,%d\n", GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_APPCOMMAND:
        std::printf("DESKTOP_POINTER app command %d device=%#x keys=%#x\n",
                    GET_APPCOMMAND_LPARAM(lp), GET_DEVICE_LPARAM(lp), GET_KEYSTATE_LPARAM(lp));
        return TRUE;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        std::printf("DESKTOP_POINTER wheel %#x delta=%d state=%#x at %d,%d\n", message,
                    GET_WHEEL_DELTA_WPARAM(wp), GET_KEYSTATE_WPARAM(wp), GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    WNDCLASSW cls{};
    cls.style = CS_DBLCLKS;
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    cls.lpszClassName = L"ParallelWinDesktopPointer";
    if (!RegisterClassW(&cls)) return 1;
    const HWND window = CreateWindowExW(0, cls.lpszClassName, L"ParallelWin mouse input", WS_OVERLAPPEDWINDOW,
                                        390, 390, 860, 540, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 2;
    ShowWindow(window, SW_SHOWNORMAL);
    RECT client{};
    POINT origin{};
    GetClientRect(window, &client);
    ClientToScreen(window, &origin);
    std::printf("DESKTOP_POINTER ready client %ld,%ld %ld x %ld\n",
                origin.x, origin.y, client.right, client.bottom);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
}
