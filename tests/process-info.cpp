// The 64-bit caller queries its own metadata and a suspended Win32 child.
// All queries use information already reported by the guest process manager.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>

#include <cstdio>
#include <cwchar>

#ifndef _WIN64
int main() { return 0; }
#else
namespace {
using Query = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
struct Extended {
    SIZE_T size;
    PROCESS_BASIC_INFORMATION basic;
    ULONG flags;
};
static_assert(sizeof(Extended) == 64);

bool matches(Query query, HANDLE process, DWORD pid, bool child)
{
    Extended ext{};
    ext.size = sizeof(ext);
    ULONG length{};
    PROCESS_BASIC_INFORMATION basic{};
    ULONG_PTR wow{};
    BYTE protection{};
    if (query(process, 0, &basic, sizeof(basic), &length) || length != sizeof(basic) ||
        query(process, 0, &ext, sizeof(ext), &length) || length != sizeof(ext) ||
        query(process, 26, &wow, sizeof(wow), &length) || length != sizeof(wow) ||
        query(process, 61, &protection, sizeof(protection), &length) || length != sizeof(protection)) {
        std::puts("Query failed");
        return false;
    }
    const BYTE type = protection & 7;
    const ULONG expected = (type == 1 || type == 2 ? 1u : 0u) | (wow ? 2u : 0u);
    std::printf("%s flags=%lx expected=%lx\n", child ? "child" : "self", ext.flags, expected);
    return (ext.flags & 3u) == expected && (wow != 0) == child && ext.size == sizeof(ext) &&
        basic.UniqueProcessId == pid && ext.basic.UniqueProcessId == pid && ext.basic.PebBaseAddress == basic.PebBaseAddress;
}
}

int main()
{
    const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (!query || !matches(query, GetCurrentProcess(), GetCurrentProcessId(), false)) return 1;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION child{};
    wchar_t command[] = L"ProcessInfo-x86.exe";
    if (!CreateProcessW(L".\\ProcessInfo-x86.exe", command, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &child)) {
        std::printf("CreateProcessW failed %lu\n", GetLastError());
        return 2;
    }
    bool ok = matches(query, child.hProcess, child.dwProcessId, true);
    DWORD status{};
    if (ResumeThread(child.hThread) == DWORD(-1) || WaitForSingleObject(child.hProcess, 15000) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child.hProcess, &status) || status != 0) ok = false;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    if (!ok) return 3;
    std::puts("PROCESS_INFO_OK");
    return 0;
}
#endif
