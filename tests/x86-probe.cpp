// Build with Zig for x86-windows-gnu.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cwchar>

static_assert(sizeof(void*) == 4);

namespace {
constexpr UINT probe_message = WM_APP + 1;

DWORD WINAPI worker(void* argument)
{
    return *static_cast<const DWORD*>(argument) * 3 + 7;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM first, LPARAM second)
{
    if (message == probe_message) return static_cast<LRESULT>(first) + second;
    return DefWindowProcW(window, message, first, second);
}

bool run_child()
{
    wchar_t image[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, image, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return false;
    wchar_t command[MAX_PATH + 12]{};
    std::swprintf(command, sizeof(command) / sizeof(command[0]), L"\"%ls\" child", image);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(image, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child)) return false;
    DWORD result = 0;
    const bool passed = WaitForSingleObject(child.hProcess, 10000) == WAIT_OBJECT_0 &&
                        GetExitCodeProcess(child.hProcess, &result) && result == 73;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return passed;
}
}

int main(int argc, char**)
{
    if (argc == 2) return 73;
    std::puts("Hondows x86 entered main");
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    if (info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_INTEL) return 1;

    DWORD input = 11, result = 0;
    const HANDLE thread = CreateThread(nullptr, 0, worker, &input, 0, nullptr);
    if (!thread) return 2;
    const bool thread_passed = WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0 &&
                               GetExitCodeThread(thread, &result) && result == 40;
    CloseHandle(thread);
    if (!thread_passed) return 3;

    WNDCLASSW cls{};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"ParallelWinX86Probe";
    if (!RegisterClassW(&cls)) return 4;
    const HWND window = CreateWindowExW(0, cls.lpszClassName, L"ParallelWin x86", WS_OVERLAPPEDWINDOW,
                                        0, 0, 240, 120, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 5;
    const bool callback_passed = SendMessageW(window, probe_message, 19, 23) == 42;
    DestroyWindow(window);
    if (!callback_passed) return 6;

    if (!run_child()) {
        std::printf("Hondows x86 child failed (%lu)\n", GetLastError());
        return 7;
    }
    std::puts("Hondows x86 system information, thread, window callback and child passed");
    return 0;
}
