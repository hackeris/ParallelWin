// Exercise both sources of a Win32 message wait and consumption of a wait-all event.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>

constexpr UINT kMessage = WM_APP + 7;

struct Wake {
    DWORD thread;
    HANDLE event;
    bool post;
    bool signal;
};

DWORD WINAPI wake(LPVOID parameter)
{
    const auto& action = *static_cast<Wake*>(parameter);
    Sleep(25);
    if (action.signal && !SetEvent(action.event)) return 1;
    if (action.post && !PostThreadMessageW(action.thread, kMessage, 0, 0)) return 2;
    return 0;
}

int main()
{
    if (!std::freopen("C:\\MessageWaitProbe.txt", "w", stdout)) return 1;
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return 2;
    if (MsgWaitForMultipleObjectsEx(0, nullptr, 0, QS_POSTMESSAGE, 0) != WAIT_TIMEOUT ||
        MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_POSTMESSAGE, 0) != WAIT_TIMEOUT)
        return 3;

    auto wait = [&](DWORD count, DWORD flags, bool post, bool signal, DWORD expected) {
        Wake action{GetCurrentThreadId(), event, post, signal};
        HANDLE worker = CreateThread(nullptr, 0, wake, &action, 0, nullptr);
        if (!worker) return false;
        const DWORD result = MsgWaitForMultipleObjectsEx(count, count ? &event : nullptr, 2000, QS_POSTMESSAGE, flags);
        DWORD exit_code = 1;
        WaitForSingleObject(worker, INFINITE);
        GetExitCodeThread(worker, &exit_code);
        CloseHandle(worker);
        std::printf("handles=%lu flags=%lu result=%lu expected=%lu worker=%lu\n",
                    static_cast<unsigned long>(count), static_cast<unsigned long>(flags),
                    static_cast<unsigned long>(result), static_cast<unsigned long>(expected),
                    static_cast<unsigned long>(exit_code));
        return result == expected && exit_code == 0 &&
               (!post || PeekMessageW(&message, nullptr, kMessage, kMessage, PM_REMOVE));
    };

    if (!wait(0, 0, true, false, WAIT_OBJECT_0)) return 4;
    if (!wait(1, 0, false, true, WAIT_OBJECT_0)) return 5;
    if (!wait(1, 0, true, false, WAIT_OBJECT_0 + 1)) return 6;
    if (!wait(1, MWMO_WAITALL, true, true, WAIT_OBJECT_0)) return 7;
    if (WaitForSingleObject(event, 0) != WAIT_TIMEOUT) return 8;
    CloseHandle(event);
    std::puts("MESSAGE_WAIT PASS");
}
