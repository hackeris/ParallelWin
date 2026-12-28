#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace {
using Flush = NTSTATUS (NTAPI*)(HANDLE, IO_STATUS_BLOCK*);
using FlushEx = NTSTATUS (NTAPI*)(HANDLE, ULONG, void*, ULONG, IO_STATUS_BLOCK*);

constexpr auto invalid_handle = static_cast<NTSTATUS>(0xc0000008u);
constexpr auto invalid_parameter = static_cast<NTSTATUS>(0xc000000du);
constexpr auto access_violation = static_cast<NTSTATUS>(0xc0000005u);
constexpr auto access_denied = static_cast<NTSTATUS>(0xc0000022u);
constexpr auto type_mismatch = static_cast<NTSTATUS>(0xc0000024u);
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

bool check(const char* label, NTSTATUS got, NTSTATUS expected)
{
    if (got == expected) return true;
    std::printf("FILE_FLUSH_FAIL %s got=%08lx expected=%08lx\n", label,
                static_cast<ULONG>(got), static_cast<ULONG>(expected));
    return false;
}

int fail(const char* label)
{
    std::printf("FILE_FLUSH_FAIL %s win32=%lu\n", label, GetLastError());
    return 1;
}

int expect_row(void* expected, int count, char** values, char**)
{
    auto& value = *static_cast<const char**>(expected);
    if (!value || count != 1 || !values[0] || std::strcmp(value, values[0]) != 0) return 1;
    value = nullptr;
    return 0;
}

int expect_checkpoint(void* expected, int count, char** values, char** columns)
{
    if (count != 3 || !values[1] || !values[2] || std::strcmp(values[1], "0") || std::strcmp(values[2], "0")) return 1;
    return expect_row(expected, 1, values, columns);
}

int sqlite_flush(const wchar_t* path)
{
    HMODULE sqlite = LoadLibraryW(L"winsqlite3.dll");
    if (!sqlite) return fail("load Windows SQLite");
    using Open = int (*)(const void*, void**);
    using Close = int (*)(void*);
    using Exec = int (*)(void*, const char*, decltype(&expect_row), void*, char**);
    using Error = const char* (*)(void*);
    const auto open = reinterpret_cast<Open>(GetProcAddress(sqlite, "sqlite3_open16"));
    const auto close = reinterpret_cast<Close>(GetProcAddress(sqlite, "sqlite3_close"));
    const auto exec = reinterpret_cast<Exec>(GetProcAddress(sqlite, "sqlite3_exec"));
    const auto error = reinterpret_cast<Error>(GetProcAddress(sqlite, "sqlite3_errmsg"));
    if (!open || !close || !exec || !error) return fail("resolve Windows SQLite functions");

    HANDLE empty = CreateFileW(path, GENERIC_WRITE, share, nullptr, CREATE_NEW, 0, nullptr);
    if (empty == INVALID_HANDLE_VALUE) return fail("create test database");
    CloseHandle(empty);
    void* db = nullptr;
    if (open(path, &db)) return fail("open test database");
    const auto run = [&](const char* sql, const char* expected = nullptr, decltype(&expect_row) verify = expect_row) {
        const int result = exec(db, sql, expected ? verify : nullptr, &expected, nullptr);
        if (!result && !expected) return true;
        std::printf("SQLITE_FLUSH_FAIL %s (%d: %s)\n", sql, result, error(db));
        return false;
    };
    if (!run("PRAGMA encoding='UTF-8'") || !run("PRAGMA encoding", "UTF-8") ||
        !run("PRAGMA journal_mode=WAL", "wal") || !run("PRAGMA synchronous=FULL") ||
        !run("PRAGMA synchronous", "2") ||
        !run("BEGIN; CREATE TABLE documents(id INTEGER PRIMARY KEY, content TEXT); "
             "WITH RECURSIVE rows(id) AS (VALUES(1) UNION ALL SELECT id+1 FROM rows WHERE id<128) "
             "INSERT INTO documents SELECT id, CAST(X'E5B9B3E8A18CE7AA97' AS TEXT) FROM rows; COMMIT;") ||
        !run("BEGIN; DELETE FROM documents; ROLLBACK;") ||
        !run("PRAGMA wal_checkpoint(TRUNCATE)", "0", expect_checkpoint) || close(db)) return 1;
    db = nullptr;
    if (open(path, &db)) return fail("reopen test database");
    if (!run("PRAGMA integrity_check", "ok") ||
        !run("SELECT count(*) FROM documents WHERE hex(content)='E5B9B3E8A18CE7AA97'", "128") || close(db)) return 1;
    std::puts("SQLITE_FLUSH_OK 128 UTF-8 records after commit, checkpoint and reopen");
    return 0;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) return fail("expected a new file path");
    if (std::wstring_view(argv[1]).ends_with(L".db")) return sqlite_flush(argv[1]);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto flush = reinterpret_cast<Flush>(GetProcAddress(ntdll, "NtFlushBuffersFile"));
    const auto flush_ex = reinterpret_cast<FlushEx>(GetProcAddress(ntdll, "NtFlushBuffersFileEx"));
    if (!flush || !flush_ex) return fail("resolve native flush functions");

    HANDLE file = CreateFileW(argv[1], GENERIC_READ | GENERIC_WRITE, share, nullptr, CREATE_NEW, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fail("create file");
    // A separate write precedes each flush so the tests include dirty pages.
    std::array<unsigned char, 4096> block{};
    DWORD done = 0;
    if (!WriteFile(file, block.data(), block.size(), &done, nullptr) || done != block.size() || !FlushFileBuffers(file))
        return fail("write and FlushFileBuffers");

    IO_STATUS_BLOCK io{};
    const std::array<ULONG, 4> flags{0, 1, 2, 4};
    for (ULONG flag : flags) {
        block.fill(static_cast<unsigned char>(flag + 1));
        if (!WriteFile(file, block.data(), block.size(), &done, nullptr) || done != block.size()) return fail("write block");
        io.Status = static_cast<NTSTATUS>(0xdead);
        io.Information = 0xbeef;
        const auto status = flush_ex(file, flag, nullptr, 0, &io);
        std::printf("FILE_FLUSH flags=%lu status=%08lx iosb=%08lx bytes=%llu\n", flag, static_cast<ULONG>(status),
                    static_cast<ULONG>(io.Status), static_cast<unsigned long long>(io.Information));
        if (!check("NtFlushBuffersFileEx", status, 0) || io.Status != 0 || io.Information != 0) return 1;
    }

    bool ok = check("invalid handle", flush_ex(INVALID_HANDLE_VALUE, 0, nullptr, 0, &io), invalid_handle);
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return fail("create event");
    ok &= check("event handle", flush_ex(event, 0, nullptr, 0, &io), type_mismatch);
    CloseHandle(event);
    ok &= check("invalid flags", flush_ex(file, 0x80000000u, nullptr, 0, &io), invalid_parameter);
    ok &= check("reserved arguments", flush_ex(file, 0, &io, sizeof(io), &io), invalid_parameter);
    ok &= check("missing status block", flush_ex(file, 0, nullptr, 0, nullptr), access_violation);

    HANDLE reduced = nullptr;
    HANDLE self = GetCurrentProcess();
    if (!DuplicateHandle(self, file, self, &reduced, GENERIC_READ, FALSE, 0)) return fail("duplicate read-only handle");
    ok &= check("read-only duplicate", flush_ex(reduced, 0, nullptr, 0, &io), access_denied);
    CloseHandle(reduced);
    CloseHandle(file);

    file = CreateFileW(argv[1], FILE_APPEND_DATA, share, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fail("open for append");
    block.fill(0xa5);
    if (!WriteFile(file, block.data(), block.size(), &done, nullptr) || done != block.size()) return fail("append block");
    ok &= check("append-only flush", flush_ex(file, 0, nullptr, 0, &io), 0);
    CloseHandle(file);

    file = CreateFileW(argv[1], GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fail("reopen file");
    ok &= check("read-only handle", flush(file, &io), access_denied);
    if (!ReadFile(file, block.data(), block.size(), &done, nullptr) || done != block.size()) return fail("read initial block");
    for (auto value : block) if (value != 0) return fail("initial block contents");
    for (ULONG flag : flags) {
        if (!ReadFile(file, block.data(), block.size(), &done, nullptr) || done != block.size()) return fail("read flush block");
        for (auto value : block) if (value != flag + 1) return fail("flush block contents");
    }
    if (!ReadFile(file, block.data(), block.size(), &done, nullptr) || done != block.size()) return fail("read append block");
    for (auto value : block) if (value != 0xa5) return fail("append block contents");
    CloseHandle(file);
    if (!ok) return 1;
    std::puts("FILE_FLUSH_OK");
    return 0;
}
