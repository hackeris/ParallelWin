// Build with Zig for x86_64-windows-gnu.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>

#if !defined(__x86_64__) && !defined(_M_X64)
#error This test must run as an x64 Windows program
#endif

namespace {
DWORD WINAPI worker(void* argument)
{
    const auto value = *static_cast<const DWORD*>(argument);
    return value * 3 + 7;
}
}

int main()
{
    std::puts("Hondows x64 entered main");
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    if (info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64) {
        std::printf("Unexpected Windows processor architecture %u\n", info.wProcessorArchitecture);
        return 1;
    }

    DWORD input = 11, result = 0;
    const HANDLE thread = CreateThread(nullptr, 0, worker, &input, 0, nullptr);
    if (!thread) {
        std::printf("CreateThread failed: %lu\n", GetLastError());
        return 2;
    }
    const bool passed = WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0 &&
                        GetExitCodeThread(thread, &result) && result == 40;
    CloseHandle(thread);
    if (!passed) {
        std::printf("x64 thread returned %lu\n", result);
        return 3;
    }
    std::puts("Hondows x64 system information and translated thread passed");
    return 0;
}
