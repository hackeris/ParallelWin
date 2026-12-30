// Confine writes to new temporary files on C: and, when --shared is used,
// the current directory on another drive. Never reset or delete a USN journal.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <winioctl.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <cstddef>
#include <string>

namespace {
using U64 = ULONGLONG;
struct Handle {
    HANDLE h;
    explicit Handle(HANDLE value) : h(value) {}
    ~Handle() { close(); }
    void close() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    Handle(const Handle&) = delete;
};
struct Temp {
    std::wstring name;
    bool ours = false;
    ~Temp() { if (ours) DeleteFileW(name.c_str()); }
};

using Query = LONG (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, void*, ULONG, ULONG);
struct Object { BYTE id[16], volume[16], birth[16], domain[16]; };
static_assert(sizeof(Object) == 64);
struct Volume { BYTE id[16], extra[48]; };

bool queryVolume(HANDLE h, Volume& v)
{
    const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryVolumeInformationFile"));
    if (!query) return false;
    IO_STATUS_BLOCK status{};
    alignas(8) BYTE out[72];
    std::memset(out, 0xcd, sizeof out);
    const auto shortStatus = query(h, &status, out, 63, 8);
    const bool untouched = out[0] == 0xcd && out[62] == 0xcd && out[63] == 0xcd;
    const auto result = query(h, &status, out, sizeof out, 8);
    std::printf("volume short=%08lx status=%08lx bytes=%lu\n",
                ULONG(shortStatus), ULONG(result), ULONG(status.Information));
    if (ULONG(shortStatus) != 0xc0000004 || !untouched || result || status.Information != 64 || out[64] != 0xcd) return false;
    std::memcpy(&v, out, sizeof v);
    Volume empty{};
    return std::memcmp(v.id, empty.id, 16) != 0 && !(v.id[0] & 1);
}

bool object(HANDLE h, const Volume& v, Object& o, DWORD code)
{
    DWORD n{};
    if (!DeviceIoControl(h, code, nullptr, 0, &o, sizeof o, &n, nullptr) || n != sizeof o) return false;
    Object empty{};
    return std::memcmp(o.id, empty.id, 16) != 0 && !std::memcmp(v.id, o.volume, 16) && !std::memcmp(o.id, o.birth, 16);
}

struct Record {
    DWORD length;
    WORD major, minor;
    U64 file, parent, usn, time;
    DWORD reason, source, security, attributes;
    WORD bytes, at;
};
static_assert(offsetof(Record, reason) == 40);
U64 last(HANDLE h)
{
    alignas(8) BYTE data[1024]{};
    DWORD n{};
    if (!DeviceIoControl(h, FSCTL_READ_FILE_USN_DATA, nullptr, 0, data, sizeof data, &n, nullptr) || n < 60) return 0;
    Record r{};
    std::memcpy(&r, data, 60);
    return r.major == 2 ? r.usn : 0;
}

bool hasRecord(HANDLE drive, U64 journal, U64 file, U64 usn, bool changed)
{
    struct Reading { U64 start; DWORD reasons, closed; U64 timeout, wait, journal; };
    Reading in{usn, USN_REASON_CLOSE, 1, 0, 0, journal};
    alignas(8) BYTE data[4096]{};
    DWORD n{};
    // An output buffer containing only the cursor must not consume a record.
    U64 cursor{};
    if (!DeviceIoControl(drive, FSCTL_READ_USN_JOURNAL, &in, sizeof in, &cursor, sizeof cursor, &n, nullptr) ||
        n != 8 || cursor != usn) return false;
    if (!DeviceIoControl(drive, FSCTL_READ_USN_JOURNAL, &in, sizeof in, data, sizeof data, &n, nullptr) || n < 68)
        return false;
    Record r{};
    std::memcpy(&r, data + 8, 60);
    return r.major == 2 && r.file == file && r.usn == usn && r.length <= n - 8 &&
           (r.reason & USN_REASON_CLOSE) && !!(r.reason & USN_REASON_DATA_OVERWRITE) == changed;
}

bool checkJournal(HANDLE h, const wchar_t* path, U64& saved)
{
    Handle drive(CreateFileW(L"\\\\.\\C:", GENERIC_READ, 7, nullptr, OPEN_EXISTING, 0, nullptr));
    DWORD n{};
    USN_JOURNAL_DATA journal{};
    BY_HANDLE_FILE_INFORMATION i{};
    if (!drive || !DeviceIoControl(drive.h, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &journal, sizeof journal, &n, nullptr) ||
        !GetFileInformationByHandle(h, &i)) return false;
    const auto file = U64(i.nFileIndexHigh) << 32 | i.nFileIndexLow;
    if (!WriteFile(h, "pw", 2, &n, nullptr) || n != 2) return false;
    U64 seq = 0x5555555555555555ull;
    if (DeviceIoControl(h, FSCTL_WRITE_USN_CLOSE_RECORD, nullptr, 0, &seq, 7, &n, nullptr) ||
        GetLastError() != ERROR_INVALID_PARAMETER || seq != 0x5555555555555555ull) return false;
    U64 prev = 0;
    for (int k = 0; k < 2; ++k) {
        const bool ok = DeviceIoControl(h, FSCTL_WRITE_USN_CLOSE_RECORD, nullptr, 0, &seq, sizeof seq, &n, nullptr);
        const bool match = ok && n == 8 && seq > prev && hasRecord(drive.h, journal.UsnJournalID, file, seq, !k);
        const auto start = GetTickCount64();
        const bool latest = match && last(h) == seq;
        std::printf("last-ms=%llu ", GetTickCount64() - start);
        std::printf("forced=%d journal=%d latest=%d\n", ok, match, latest);
        if (!latest) return false;
        prev = seq;
    }
    Handle reopen(CreateFileW(path, GENERIC_READ, 7, nullptr, OPEN_EXISTING, 0, nullptr));
    saved = seq;
    return reopen && last(reopen.h) == seq;
}

bool check(const std::wstring& dir, bool system, Volume& volume)
{
    wchar_t name[84]{};
    std::swprintf(name, 84, L"pw-vol-%lu-%llu.tmp", GetCurrentProcessId(), GetTickCount64());
    Temp file{dir + name}, link{file.name + L".link"};
    Handle h(CreateFileW(file.name.c_str(), GENERIC_READ | GENERIC_WRITE, 7, nullptr, CREATE_NEW, 0, nullptr));
    if (!h) return false;
    file.ours = true;
    Handle folder(CreateFileW(dir.c_str(), 0, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    Object a{}, b{};
    Volume parent{};
    const bool ids = folder && queryVolume(h.h, volume) && queryVolume(folder.h, parent) &&
        !std::memcmp(volume.id, parent.id, 16) && object(h.h, volume, a, FSCTL_CREATE_OR_GET_OBJECT_ID);
    U64 saved{};
    bool changes = !system || checkJournal(h.h, file.name.c_str(), saved);
    h.close();
    if (system) {
        Handle again(CreateFileW(file.name.c_str(), GENERIC_READ, 7, nullptr, OPEN_EXISTING, 0, nullptr));
        changes &= again && last(again.h) == saved;
        again.close();
        if (!CreateHardLinkW(link.name.c_str(), file.name.c_str(), nullptr)) return false;
        link.ours = true;
    }
    Handle other(CreateFileW(system ? link.name.c_str() : file.name.c_str(), GENERIC_READ, 7, nullptr, OPEN_EXISTING, 0, nullptr));
    const bool same = ids && other && object(other.h, volume, b, FSCTL_GET_OBJECT_ID) && !std::memcmp(a.id, b.id, 16);
    std::printf("system=%d ids=%d stable=%d changes=%d\n", system, ids, same, changes);
    return same && changes;
}
}

int main(int argc, char** argv)
{
    wchar_t dir[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, dir);
    if (!n || n >= MAX_PATH || std::towupper(dir[0]) != L'C') return 2;
    Volume c{}, shared{};
    bool ok = check(dir, true, c);
    if (argc == 2 && !std::strcmp(argv[1], "--shared")) {
        n = GetCurrentDirectoryW(MAX_PATH, dir);
        if (!n || n >= MAX_PATH || dir[1] != L':' || std::towupper(dir[0]) == L'C') return 3;
        std::wstring path(dir);
        if (path.back() != L'\\') path += L'\\';
        const bool distinct = check(path, false, shared) && std::memcmp(shared.id, c.id, 16) != 0;
        std::printf("distinct=%d\n", distinct);
        ok &= distinct;
    } else if (argc != 1) return 4;
    if (ok) std::puts("VOLUME_ID_USN_OK");
    return ok ? 0 : 1;
}
