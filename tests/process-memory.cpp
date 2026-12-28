#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <cstdio>
#include <cstring>

namespace {
using MemoryCall = LONG(NTAPI*)(HANDLE, void*, void*, SIZE_T, SIZE_T*);

struct Child {
    PROCESS_INFORMATION info{};
    ~Child()
    {
        if (!info.hProcess) return;
        if (WaitForSingleObject(info.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(info.hProcess, 1);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    }
};
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "child") == 0) return 42;
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto read = reinterpret_cast<MemoryCall>(GetProcAddress(ntdll, "NtReadVirtualMemory"));
    const auto write = reinterpret_cast<MemoryCall>(GetProcAddress(ntdll, "NtWriteVirtualMemory"));
    if (!read || !write) return 1;

    wchar_t executable[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH) return 2;
    Child child;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    wchar_t command[] = L"ParallelWin-Process-Memory.exe child";
    if (!CreateProcessW(executable, command, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr,
                        &startup, &child.info)) {
        std::printf("Process memory test: CreateProcessW failed (%lu)\n", GetLastError());
        return 3;
    }

    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto page = system.dwPageSize;
    auto* base = static_cast<char*>(VirtualAllocEx(child.info.hProcess, nullptr, page * 2,
                                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!base) return 4;
    auto* across = base + page - 16;
    std::array<char, 32> sent{}, got{};
    sent.fill('A');
    SIZE_T done = 0;
    if (write(child.info.hProcess, across, sent.data(), sent.size(), &done) || done != sent.size()) return 5;
    if (read(child.info.hProcess, across, got.data(), got.size(), &done) || done != got.size() || sent != got) return 6;

    const HANDLE restricted = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, child.info.dwProcessId);
    if (!restricted) return 7;
    const auto denied = read(restricted, across, got.data(), got.size(), nullptr);
    CloseHandle(restricted);
    if (static_cast<unsigned long>(denied) != 0xc0000022) return 8;

    DWORD original = 0;
    if (!VirtualProtectEx(child.info.hProcess, base + page, page, PAGE_READONLY, &original)) return 9;
    sent.fill('B');
    const auto partial = write(child.info.hProcess, across, sent.data(), sent.size(), &done);
    if (static_cast<unsigned long>(partial) != 0x8000000d || done != 16) return 10;
    if (read(child.info.hProcess, across, got.data(), got.size(), &done) || done != got.size() ||
        std::memcmp(got.data(), "BBBBBBBBBBBBBBBBAAAAAAAAAAAAAAAA", got.size()) != 0) return 11;
    if (!VirtualFreeEx(child.info.hProcess, base, 0, MEM_RELEASE)) return 12;

    DWORD exit_code = 0;
    if (ResumeThread(child.info.hThread) == DWORD(-1) || WaitForSingleObject(child.info.hProcess, 5000) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child.info.hProcess, &exit_code) || exit_code != 42) return 13;
    std::puts("Process memory test: suspended child, page boundaries and handle access verified");
    return 0;
}
