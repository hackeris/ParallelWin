// Exercise Windows reparse points in a new, private directory on C:.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

namespace {
using Path = std::wstring;
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

bool write_byte(const Path& path, char c)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, share, nullptr, CREATE_NEW, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(h, &c, 1, &n, nullptr) && n == 1;
    CloseHandle(h);
    return ok;
}

bool has_byte(const Path& path, char expected)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    char c = 0;
    bool ok = ReadFile(h, &c, 1, &n, nullptr) && n == 1 && c == expected;
    CloseHandle(h);
    return ok;
}

HANDLE open_link(const Path& path)
{
    return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr, OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

bool inspect(const Path& name, DWORD tag, bool directory, bool relative = false)
{
    WIN32_FIND_DATAW entry{};
    auto find = FindFirstFileW(name.c_str(), &entry);
    if (find == INVALID_HANDLE_VALUE) return false;
    FindClose(find);
    constexpr DWORD mask = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
    DWORD expected = FILE_ATTRIBUTE_REPARSE_POINT | (directory ? FILE_ATTRIBUTE_DIRECTORY : 0);
    if ((entry.dwFileAttributes & mask) != expected || entry.dwReserved0 != tag ||
        (GetFileAttributesW(name.c_str()) & mask) != expected) return false;
    HANDLE h = open_link(name);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD data[MAXIMUM_REPARSE_DATA_BUFFER_SIZE / sizeof(DWORD)]{}, bytes = 0;
    bool ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, data, sizeof(data), &bytes, nullptr)
           && bytes >= 16 && data[0] == tag && (data[1] & 0xffff) + 8 == bytes
           && (tag != IO_REPARSE_TAG_SYMLINK || (bytes >= 20 && data[4] == DWORD(relative)));
    CloseHandle(h);
    return ok;
}

// A junction uses a mount-point buffer with two UTF-16 strings, each terminated separately.
bool create_junction(const Path& path, const Path& target)
{
    if (!CreateDirectoryW(path.c_str(), nullptr)) return false;
    HANDLE h = open_link(path);
    if (h == INVALID_HANDLE_VALUE) return false;
    const auto dest = L"\\??\\" + target;
    WORD a = WORD(dest.size() * sizeof(wchar_t)), b = WORD(target.size() * sizeof(wchar_t));
    struct Header { DWORD tag; WORD length, reserved, offset, size, print_offset, print_size; };
    Header header{IO_REPARSE_TAG_MOUNT_POINT, WORD(12 + a + b), 0, 0, a, WORD(a + 2), b};
    std::vector<BYTE> bytes(8 + header.length);
    std::memcpy(bytes.data(), &header, sizeof header);
    std::memcpy(bytes.data() + sizeof header, dest.c_str(), a);
    std::memcpy(bytes.data() + sizeof header + a + 2, target.c_str(), b);
    DWORD n = 0;
    bool ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, bytes.data(), DWORD(bytes.size()), nullptr, 0, &n, nullptr);
    CloseHandle(h);
    return ok;
}

bool detach(const Path& path)
{
    HANDLE h = open_link(path);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD tag[2]{IO_REPARSE_TAG_MOUNT_POINT, 0}, n = 0;
    bool ok = !DeviceIoControl(h, FSCTL_DELETE_REPARSE_POINT, tag, sizeof tag, nullptr, 0, &n, nullptr);
    tag[0] = IO_REPARSE_TAG_SYMLINK;
    ok = ok && DeviceIoControl(h, FSCTL_DELETE_REPARSE_POINT, tag, sizeof tag, nullptr, 0, &n, nullptr);
    CloseHandle(h);
    return ok && !(GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT);
}

// A concurrent mapping change must not turn a valid reparse buffer into ERROR_NOACCESS.
bool concurrent_links(const Path& root)
{
    std::atomic<bool> done{false};
    std::atomic<DWORD> error{0};
    std::thread allocator([&] {
        for (unsigned i = 0; i < 10000 && !done; ++i) {
            void* p = VirtualAlloc(nullptr, 16384, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!p || !VirtualFree(p, 0, MEM_RELEASE)) {
                error = GetLastError();
                break;
            }
            if (!(i % 16)) Sleep(1);
        }
    });
    std::vector<std::thread> writers;
    for (unsigned i = 0; i < 4; ++i) {
        writers.emplace_back([&, i] {
            const Path path = root + L"\\worker" + std::to_wstring(i);
            for (unsigned n = 0; n < 128; ++n) {
                if (!CreateSymbolicLinkW(path.c_str(), L"target", 0) || !DeleteFileW(path.c_str())) {
                    error = GetLastError();
                    break;
                }
            }
        });
    }
    for (auto& writer : writers) writer.join();
    done = true;
    allocator.join();
    SetLastError(error);
    return !error;
}

int run(const Path& root)
{
    if (!CreateDirectoryW(root.c_str(), nullptr)) return 1;
    const Path dir = root + L"\\Data", target = dir + L"\\目标.dll", alias = root + L"\\Alias.dll";
    const Path moved = root + L"\\Moved.dll", nested = root + L"\\Nested", junction = root + L"\\Junction";
    if (!CreateDirectoryW(dir.c_str(), nullptr) || !write_byte(target, 'A')) return 2;
    if (!CreateSymbolicLinkW(alias.c_str(), target.c_str(), 0) ||
        !inspect(alias, IO_REPARSE_TAG_SYMLINK, false) || !has_byte(alias, 'A')) return 3;
    if (!MoveFileW(alias.c_str(), moved.c_str()) || !has_byte(moved, 'A') ||
        !DeleteFileW(target.c_str()) || !inspect(moved, IO_REPARSE_TAG_SYMLINK, false) ||
        has_byte(moved, 'A') ||
        !write_byte(target, 'B') || !has_byte(moved, 'B')) return 4;
    if (!CreateSymbolicLinkW(alias.c_str(), L"moved.DLL", 0) ||
        !inspect(alias, IO_REPARSE_TAG_SYMLINK, false, true) || !has_byte(alias, 'B')) return 5;
    if (!detach(alias) || !DeleteFileW(alias.c_str()) || !DeleteFileW(moved.c_str()) || !has_byte(target, 'B')) return 6;
    if (!CreateSymbolicLinkW(nested.c_str(), L"data", SYMBOLIC_LINK_FLAG_DIRECTORY) ||
        !inspect(nested, IO_REPARSE_TAG_SYMLINK, true, true) || !has_byte(nested + L"\\目标.DLL", 'B')) return 7;
    if (!write_byte(nested + L"\\new", 'C') || !RemoveDirectoryW(nested.c_str()) || !has_byte(dir + L"\\new", 'C')) return 8;
    if (!create_junction(junction, dir) || !inspect(junction, IO_REPARSE_TAG_MOUNT_POINT, true) ||
        !has_byte(junction + L"\\new", 'C') || !RemoveDirectoryW(junction.c_str())) return 9;
    if (!CreateSymbolicLinkW(alias.c_str(), moved.c_str(), 0) ||
        !CreateSymbolicLinkW(moved.c_str(), alias.c_str(), 0)) return 10;
    HANDLE loop = CreateFileW(alias.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
    if (loop != INVALID_HANDLE_VALUE) { CloseHandle(loop); return 11; }
    if (!DeleteFileW(alias.c_str()) || !DeleteFileW(moved.c_str())) return 12;
    // The private volume must not grant access through a link to a shared drive.
    if (CreateSymbolicLinkW(alias.c_str(), L"D:\\", SYMBOLIC_LINK_FLAG_DIRECTORY) ||
        GetFileAttributesW(alias.c_str()) != INVALID_FILE_ATTRIBUTES) return 13;
    if (!concurrent_links(root)) return 14;
    if (!DeleteFileW((dir + L"\\new").c_str()) || !DeleteFileW(target.c_str()) ||
        !RemoveDirectoryW(dir.c_str()) || !RemoveDirectoryW(root.c_str())) return 15;
    return 0;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2 || _wcsnicmp(argv[1], L"C:\\", 3)) return 16;
    int result = run(argv[1]);
    if (result) std::printf("FILE_REPARSE failed at step %d, error %lu\n", result, GetLastError());
    else std::puts("FILE_REPARSE_OK");
    return result;
}
