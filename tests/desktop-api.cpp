// Exercise the Win32 desktop interfaces used by Office without requiring Office.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imm.h>
#include <cstdio>

namespace {
bool inputs(HWND window)
{
    // This guest currently receives translated mouse events, not digitizer contacts.
    UINT32 attached = 123;
    const BOOL counted = GetPointerDevices(&attached, nullptr);
    const int digits = GetSystemMetrics(SM_DIGITIZER);
    const int touches = GetSystemMetrics(SM_MAXIMUMTOUCHES);
    // WOW64 may initialize an output slot while translating the call even
    // if the returned count is zero. Only bytes outside the array are guards.
    struct {
        POINTER_DEVICE_INFO device{};
        DWORD guard = 0x461178ae;
    } out;
    UINT32 capacity = 1;
    const BOOL listed = GetPointerDevices(&capacity, &out.device);
    const BOOL subscribed = RegisterPointerDeviceNotifications(window, FALSE);
    const BOOL range = RegisterPointerDeviceNotifications(window, TRUE);
    AR_STATE state = AR_ENABLED;
    const BOOL rotation = GetAutoRotationState(&state);
    std::printf("digitizer=%d contacts=%d count=%d/%u array=%d/%u subscribe=%d/%d rotation=%d/%u\n",
                digits, touches, counted, attached, listed, capacity, subscribed, range, rotation, unsigned(state));
    return !digits && !touches && counted && !attached && listed && !capacity &&
           out.guard == 0x461178ae && subscribed && range && rotation && (state & AR_NOSENSOR);
}

bool words(HWND window)
{
    SetWindowLongW(window, 0, 0x19082c3d);
    SetWindowLongW(window, 4, 0x30619634);
    const WORD old = SetWindowWord(window, 2, 0x3512);
    const LONG lo = GetWindowLongW(window, 0), hi = GetWindowLongW(window, 4);
    const WORD again = SetWindowWord(window, 2, 0x1908);
    const WORD odd = SetWindowWord(window, 1, 0x0123);
    const LONG merged = GetWindowLongW(window, 0);
    SetLastError(0);
    const WORD past = SetWindowWord(window, 7, 0xabcd);
    const DWORD error = GetLastError();
    std::printf("word=%04x lo=%08lx hi=%08lx again=%04x past=%04x error=%lu\n",
                old, lo, hi, again, past, error);
    return old == 0x1908 && lo == 0x35122c3d && hi == 0x30619634 && again == 0x3512 &&
           odd == 0x082c && merged == 0x1901233d && !past && error == ERROR_INVALID_INDEX && GetWindowLongW(window, 4) == 0x30619634;
}
}

int main()
{
    const BOOL disable = ImmDisableIME(GetCurrentThreadId());
    const BOOL current = ImmDisableIME(0);
    const BOOL process = ImmDisableIME(DWORD(-1));
    std::printf("ime=%d/%d/%d\n", disable, current, process);
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = DefWindowProcW;
    cls.lpszClassName = L"ParallelWinDesktopChecks";
    cls.cbWndExtra = 8;
    if (!RegisterClassW(&cls)) return 2;
    const HWND window = CreateWindowW(cls.lpszClassName, L"Desktop checks", WS_OVERLAPPEDWINDOW,
                                      CW_USEDEFAULT, CW_USEDEFAULT, 320, 200, nullptr, nullptr, instance, nullptr);
    if (!window) return 3;
    const bool devices = inputs(window);
    const bool bytes = words(window);
    DestroyWindow(window);
    const BOOL stale = RegisterPointerDeviceNotifications(window, FALSE);
    const BOOL cleanup = UnregisterClassW(cls.lpszClassName, instance);
    std::printf("stale=%d cleanup=%d\n", stale, cleanup);
    if (!disable || !current || !process || !devices || !bytes || stale || !cleanup) return 1;
    std::puts("DESKTOP_API_OK");
    return 0;
}
