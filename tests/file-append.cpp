#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>

#include <array>
#include <cstdio>
#include <cwchar>
#include <string>

namespace {
constexpr unsigned writers = 4;
constexpr unsigned records = 1024;
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD timeout = 60000;
struct Record {
    unsigned writer;
    unsigned index;
    std::array<char, 56> payload;
    bool operator==(const Record&) const = default;
};

Record record(unsigned writer, unsigned index)
{
    Record value{writer, index, {}};
    value.payload.fill(static_cast<char>('A' + (writer + index) % 26));
    return value;
}

int fail(const char* step, unsigned long detail)
{
    std::printf("FILE_APPEND_FAIL %s (%lu)\n", step, detail);
    return 1;
}

bool write_at_end(HANDLE file, Record& value)
{
    using NtWrite = NTSTATUS (NTAPI*)(HANDLE, HANDLE, void*, void*, IO_STATUS_BLOCK*, void*, ULONG,
                                    LARGE_INTEGER*, ULONG*);
    static const auto nt_write = reinterpret_cast<NtWrite>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtWriteFile"));
    if (!nt_write) {
        fail("resolve NtWriteFile", GetLastError());
        return false;
    }
    IO_STATUS_BLOCK io{};
    LARGE_INTEGER end{};
    end.QuadPart = -1;
    const NTSTATUS status = nt_write(file, nullptr, nullptr, nullptr, &io, &value, sizeof(value), &end, nullptr);
    if (status || io.Information != sizeof(value)) {
        fail("NtWriteFile at end", static_cast<ULONG>(status));
        return false;
    }
    return true;
}

int append(const wchar_t* path, const std::wstring& prefix, unsigned writer)
{
    if (writer >= writers) return fail("invalid writer number", writer);
    const bool use_end_offset = writer % 2;
    HANDLE file = CreateFileW(path, use_end_offset ? GENERIC_WRITE : FILE_APPEND_DATA,
                              share, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE start = OpenEventW(SYNCHRONIZE, FALSE, prefix.c_str());
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, (prefix + L"-" + std::to_wstring(writer)).c_str());
    if (file == INVALID_HANDLE_VALUE || !start || !ready || !SetEvent(ready)) return fail("prepare writer", GetLastError());
    if (WaitForSingleObject(start, timeout) != WAIT_OBJECT_0) return fail("wait to start", writer);

    for (unsigned index = 0; index < records; ++index) {
        auto value = record(writer, index);
        if (use_end_offset) {
            if (!write_at_end(file, value)) return 1;
        } else {
            DWORD done = 0;
            if (!WriteFile(file, &value, sizeof(value), &done, nullptr) || done != sizeof(value))
                return fail("WriteFile with FILE_APPEND_DATA", GetLastError());
        }
    }
    CloseHandle(file);
    return 0;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc == 4) return append(argv[1], argv[2], std::wcstoul(argv[3], nullptr, 10));
    if (argc != 2) return fail("expected a new test file path", 0);
    const wchar_t* path = argv[1];
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, share, nullptr, CREATE_NEW, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fail("create file", GetLastError());
    auto marker = record(writers, 0);
    DWORD done = 0;
    if (!write_at_end(file, marker)) return 1;
    LARGE_INTEGER zero{}, position{};
    if (!SetFilePointerEx(file, zero, &position, FILE_CURRENT) || position.QuadPart != sizeof(marker))
        return fail("current position after explicit append", GetLastError());

    const auto prefix = L"Local\\ParallelWinAppend-" + std::to_wstring(GetCurrentProcessId());
    HANDLE start = CreateEventW(nullptr, TRUE, FALSE, prefix.c_str());
    if (!start) return fail("create start event", GetLastError());
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH) return fail("locate executable", GetLastError());
    std::array<HANDLE, writers> children{}, ready{};
    for (unsigned i = 0; i < writers; ++i) {
        const auto number = std::to_wstring(i);
        ready[i] = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-" + number).c_str());
        if (!ready[i]) return fail("create writer event", GetLastError());
        auto command = std::wstring(L"\"") + executable + L"\" \"" + path + L"\" " + prefix + L" " + number;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child))
            return fail("launch writer", GetLastError());
        CloseHandle(child.hThread);
        children[i] = child.hProcess;
    }
    for (HANDLE event : ready) {
        if (WaitForSingleObject(event, timeout) != WAIT_OBJECT_0) return fail("wait for writer readiness", GetLastError());
        CloseHandle(event);
    }
    if (!SetEvent(start)) return fail("release writers", GetLastError());
    for (HANDLE child : children) {
        DWORD code = 0;
        if (WaitForSingleObject(child, timeout) != WAIT_OBJECT_0 || !GetExitCodeProcess(child, &code))
            return fail("wait for writer exit", GetLastError());
        if (code) return fail("writer exit code", code);
        CloseHandle(child);
    }
    CloseHandle(start);

    // The handle that performed a positional overwrite must still be able to write at offset zero.
    marker = record(writers, 1);
    if (!SetFilePointerEx(file, zero, nullptr, FILE_BEGIN) ||
        !WriteFile(file, &marker, sizeof(marker), &done, nullptr) || done != sizeof(marker) ||
        !SetFilePointerEx(file, zero, nullptr, FILE_BEGIN)) return fail("overwrite initial marker", GetLastError());
    Record value{};
    if (!ReadFile(file, &value, sizeof(value), &done, nullptr) || done != sizeof(value) || value != marker)
        return fail("verify positional overwrite", GetLastError());
    std::array<unsigned, writers> next{};
    unsigned count = 0;
    unsigned damaged = 0;
    for (;;) {
        if (!ReadFile(file, &value, sizeof(value), &done, nullptr)) return fail("read append records", GetLastError());
        if (!done) break;
        if (done != sizeof(value) || value.writer >= writers || value.index >= records ||
            value != record(value.writer, value.index)) {
            ++damaged;
            continue;
        }
        if (value.index != next[value.writer]) ++damaged;
        next[value.writer] = value.index + 1;
        ++count;
    }
    CloseHandle(file);
    std::printf("FILE_APPEND %u complete records of %u, %u damaged or out of sequence\n", count, writers * records, damaged);
    if (count != writers * records || damaged) return fail("verify append records", count);
    std::puts("FILE_APPEND_OK");
    return 0;
}
