#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

namespace {
volatile BYTE* page;
DWORD code, flags, hits;

LONG WINAPI observe(EXCEPTION_POINTERS* info)
{
    const auto& record = *info->ExceptionRecord;
    if (record.NumberParameters != 2 || record.ExceptionInformation[0] != 0 ||
        record.ExceptionInformation[1] != reinterpret_cast<ULONG_PTR>(page)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    code = record.ExceptionCode;
    flags = record.ExceptionFlags;
    ++hits;
    return EXCEPTION_CONTINUE_EXECUTION;
}
}

int main()
{
    if (!std::freopen("C:\\GuardPageProbe.txt", "w", stdout)) return 2;
    void* memory = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!memory) return 3;
    page = static_cast<volatile BYTE*>(memory);
    *page = 42;
    auto handler = AddVectoredExceptionHandler(1, observe);
    DWORD before = 0;
    if (!handler || !VirtualProtect(memory, 4096, PAGE_READWRITE | PAGE_GUARD, &before)) return 4;
    // The first read consumes the guard. The second must not raise it again.
    const int first = *page;
    const int second = *page;
    RemoveVectoredExceptionHandler(handler);
    VirtualFree(memory, 0, MEM_RELEASE);
    std::printf("code=%08lx flags=%lx hits=%lu reads=%d,%d\n", code, flags, hits, first, second);
    if (code != STATUS_GUARD_PAGE_VIOLATION || flags || hits != 1 || first != 42 || second != 42) return 5;
    std::puts("GUARD_PAGE_OK");
    return 0;
}
