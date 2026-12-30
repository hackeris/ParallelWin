// Local consistency test for PROCESS_TELEMETRY_ID_INFORMATION. Only the
// current test and its own child are queried. No command lines or SIDs are logged.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <vector>

namespace {
using Query = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
struct Info {
    ULONG size, pid;
    ULONGLONG key, created, interrupt, unbiased, sequence, sessionCreated;
    ULONG session, boot, checksum, stamp, sid, path, package, app, command;
};
static_assert(sizeof(Info) == 96);

bool read_info(Query query, HANDLE process, DWORD expected, Info& info)
{
    ULONG n{};
    const LONG status = query(process, 86, nullptr, 0, &n);
    if (static_cast<ULONG>(status) != 0xc0000004u || n < sizeof(Info) || n > 1024u * 1024) {
        std::printf("size status=%08lx bytes=%lu\n", static_cast<ULONG>(status), n);
        return false;
    }
    std::vector<BYTE> data(n + 8, 0xa5);
    ULONG returned{};
    if (query(process, 86, data.data(), n, &returned) || returned != n || data[n] != 0xa5) return false;
    std::memcpy(&info, data.data(), sizeof(info));
    if (info.size != sizeof(info) || info.pid != expected || info.sid < info.size ||
        info.sid > n - 8 || !info.sequence || info.key != ((ULONGLONG(info.boot) << 48) | info.sequence)) return false;

    const auto text = [&](ULONG offset) {
        if (offset < info.size || offset >= n || offset % 2) return false;
        const auto p = reinterpret_cast<const wchar_t*>(data.data() + offset);
        return *p && std::wmemchr(p, 0, (n - offset) / 2);
    };
    const ULONG sidSize = 8 + 4 * data[info.sid + 1];
    if (sidSize > n - info.sid || !IsValidSid(data.data() + info.sid) || !text(info.path) || !text(info.command)) return false;

    ULONGLONG sequence{};
    ULONG session{};
    FILETIME created{}, exited{}, kernel{}, user{};
    if (query(process, 92, &sequence, sizeof(sequence), &returned) || returned != sizeof(sequence) ||
        query(process, 24, &session, sizeof(session), &returned) || returned != sizeof(session) ||
        !GetProcessTimes(process, &created, &exited, &kernel, &user)) return false;
    return sequence == info.sequence && session == info.session && info.created != 0 &&
        info.created == (ULONGLONG(created.dwHighDateTime) << 32 | created.dwLowDateTime) &&
        info.unbiased <= info.interrupt && info.sessionCreated <= info.interrupt;
}
}

int main(int argc, char** argv)
{
    const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    Info self{}, other{};
    if (!query || !read_info(query, GetCurrentProcess(), GetCurrentProcessId(), self)) return 1;
    if (argc == 3) {
        DWORD pid = std::strtoul(argv[1], nullptr, 10);
        const auto parent = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!parent) return 2;
        const bool ok = read_info(query, parent, pid, other);
        CloseHandle(parent);
        return ok && other.sequence == std::strtoull(argv[2], nullptr, 10) && self.sequence > other.sequence ? 0 : 3;
    }
    wchar_t file[MAX_PATH]{}, command[96]{};
    DWORD length = GetModuleFileNameW(nullptr, file, MAX_PATH);
    if (!length || length >= MAX_PATH || std::swprintf(command, 96, L"process-identity.exe %lu %llu",
            GetCurrentProcessId(), self.sequence) < 0) return 4;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(file, command, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &startup, &child)) return 5;
    const bool ok = read_info(query, child.hProcess, child.dwProcessId, other);
    const bool resumed = ResumeThread(child.hThread) != DWORD(-1);
    DWORD exit = STILL_ACTIVE;
    if (resumed && WaitForSingleObject(child.hProcess, 20000) == WAIT_OBJECT_0) GetExitCodeProcess(child.hProcess, &exit);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    if (!ok || exit != 0 || other.sequence <= self.sequence || other.boot != self.boot ||
        other.sessionCreated != self.sessionCreated) {
        std::printf("child metadata=%d exit=%lu\n", ok, exit);
        return 6;
    }
    std::puts("PROCESS_IDENTITY_OK");
    return 0;
}
