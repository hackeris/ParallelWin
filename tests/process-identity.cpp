// Local consistency test for PROCESS_TELEMETRY_ID_INFORMATION. Only the
// current test and its own child are queried. No command lines or SIDs are logged.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <vector>
#include <string>

namespace {
// The public header supplied by some cross compilers ends at class 50.
// Pin the extended Windows PROCESSINFOCLASS ordinals independently of the guest.
constexpr ULONG telemetryId = 64;
constexpr ULONG sequenceNumber = 92;
static_assert(ProcessSessionInformation == 24);
using Query = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
struct Info {
    ULONG size, pid;
    ULONGLONG key, created, interrupt, unbiased, sequence, sessionCreated;
    ULONG session, boot, checksum, stamp, sid, path, package, app, command;
};
static_assert(sizeof(Info) == 96);

bool read_info(Query query, HANDLE process, DWORD expected, Info& info, bool& sequenceSupported)
{
    ULONG n{};
    const LONG status = query(process, telemetryId, nullptr, 0, &n);
    if (static_cast<ULONG>(status) != 0xc0000004u || n < sizeof(Info) || n > 1024u * 1024) {
        std::printf("size status=%08lx bytes=%lu\n", static_cast<ULONG>(status), n);
        return false;
    }
    std::vector<BYTE> data(n + 8, 0xa5);
    ULONG returned{};
    if (static_cast<ULONG>(query(process, telemetryId, data.data(), n - 1, &returned)) != 0xc0000004u ||
        returned != n || data[n - 1] != 0xa5) return false;
    if (query(process, telemetryId, data.data(), n, &returned) || returned != n || data[n] != 0xa5) return false;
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
    const auto seqStatus = query(process, sequenceNumber, &sequence, sizeof(sequence), &returned);
    // Some WoW64 builds reject class 92 before it enters the kernel. A
    // native parent can still check the child's sequence against class 64.
    if (sizeof(void*) == 4 && static_cast<ULONG>(seqStatus) == 0xc0000003u) {
        sequenceSupported = false;
    } else if (seqStatus || returned != sizeof(sequence) || sequence != info.sequence) {
        return false;
    }
    if (query(process, ProcessSessionInformation, &session, sizeof(session), &returned) || returned != sizeof(session) ||
        !GetProcessTimes(process, &created, &exited, &kernel, &user)) return false;
    return session == info.session && info.created != 0 &&
        info.created == (ULONGLONG(created.dwHighDateTime) << 32 | created.dwLowDateTime) &&
        info.unbiased <= info.interrupt && info.sessionCreated <= info.interrupt;
}
}

int main(int argc, char** argv)
{
    const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    bool sequenceSupported = true;
    Info self{}, other{};
    if (!query || !read_info(query, GetCurrentProcess(), GetCurrentProcessId(), self, sequenceSupported)) return 1;
    struct Report { ULONGLONG sequence; DWORD bits; };
    if (argc == 4) {
        const DWORD pid = std::strtoul(argv[1], nullptr, 10);
        const auto parent = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!parent) return 2;
        const bool ok = read_info(query, parent, pid, other, sequenceSupported);
        CloseHandle(parent);
        if (!ok || other.sequence != std::strtoull(argv[2], nullptr, 10) || self.sequence <= other.sequence) return 3;
        const auto mapping = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(std::strtoull(argv[3], nullptr, 10)));
        auto* report = static_cast<Report*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Report)));
        if (!report) return 7;
        *report = {self.sequence, 8 * sizeof(void*)};
        UnmapViewOfFile(report);
        CloseHandle(mapping);
        return 0;
    }
    const bool cross = argc == 2 && !std::strcmp(argv[1], "--x86-child") && sizeof(void*) == 8;
    if (argc != 1 && !cross) return 4;
    wchar_t file[MAX_PATH]{}, command[128]{};
    const DWORD length = GetModuleFileNameW(nullptr, file, MAX_PATH);
    if (!length || length >= MAX_PATH) return 4;
    std::wstring path(file);
    if (cross) {
        const auto suffix = path.find_last_of(L"-\\/");
        if (suffix == std::wstring::npos || path[suffix] != L'-') return 4;
        path.replace(suffix, std::wstring::npos, L"-x86.exe");
    }
    SECURITY_ATTRIBUTES attrs{sizeof(attrs), nullptr, TRUE};
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &attrs, PAGE_READWRITE, 0, sizeof(Report), nullptr);
    if (!mapping) return 5;
    if (std::swprintf(command, 128, L"process-identity.exe %lu %llu %llu", GetCurrentProcessId(),
            self.sequence, static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(mapping))) < 0) {
        CloseHandle(mapping);
        return 4;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(path.c_str(), command, nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &startup, &child)) {
        CloseHandle(mapping);
        return 5;
    }
    const bool ok = read_info(query, child.hProcess, child.dwProcessId, other, sequenceSupported);
    const bool resumed = ResumeThread(child.hThread) != DWORD(-1);
    DWORD exit = STILL_ACTIVE;
    if (resumed && WaitForSingleObject(child.hProcess, 20000) == WAIT_OBJECT_0) GetExitCodeProcess(child.hProcess, &exit);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    const auto* report = static_cast<const Report*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(Report)));
    const bool same = report && report->sequence == other.sequence && report->bits == (cross ? 32 : 8 * sizeof(void*));
    if (report) UnmapViewOfFile(report);
    CloseHandle(mapping);
    if (!ok || exit != 0 || !same || other.sequence <= self.sequence || other.boot != self.boot ||
        other.sessionCreated != self.sessionCreated) {
        std::printf("child metadata=%d exit=%lu shared=%d\n", ok, exit, same);
        return 6;
    }
    if (cross) std::puts("X86_CHILD_IDENTITY_OK");
    std::puts(sequenceSupported ? "PROCESS_IDENTITY_OK" : "PROCESS_TELEMETRY_OK class92 unavailable");
    return 0;
}
