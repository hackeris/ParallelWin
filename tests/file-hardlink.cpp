// Use a fresh directory on the private Windows volume.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string>

namespace {
using Path = std::wstring;
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

bool same_file(HANDLE a, HANDLE b, DWORD links)
{
    BY_HANDLE_FILE_INFORMATION x{}, y{};
    return GetFileInformationByHandle(a, &x) && GetFileInformationByHandle(b, &y) &&
           x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh &&
           x.nFileIndexLow == y.nFileIndexLow && x.nNumberOfLinks == links && y.nNumberOfLinks == links;
}

int run(const Path& dir)
{
    if (!CreateDirectoryW(dir.c_str(), nullptr)) return 1;
    const auto src = dir + L"\\原件", dest = dir + L"\\alias", moved = dir + L"\\moved";
    const auto neighbor = dest + L".pnt-link";
    HANDLE sentinel = CreateFileW(neighbor.c_str(), GENERIC_WRITE, share, nullptr, CREATE_NEW, 0, nullptr);
    if (sentinel == INVALID_HANDLE_VALUE) return 2;
    CloseHandle(sentinel);
    HANDLE a = CreateFileW(src.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr, CREATE_NEW, 0, nullptr);
    if (a == INVALID_HANDLE_VALUE || !CreateHardLinkW(dest.c_str(), src.c_str(), nullptr)) return 3;
    HANDLE b = CreateFileW(dest.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr, OPEN_EXISTING, 0, nullptr);
    if (b == INVALID_HANDLE_VALUE || !same_file(a, b, 2) || !DeleteFileW(neighbor.c_str())) return 4;
    DWORD n = 0;
    char bytes[2]{};
    if (!WriteFile(a, "AB", 2, &n, nullptr) || n != 2 || !ReadFile(b, bytes, 2, &n, nullptr) ||
        n != 2 || bytes[0] != 'A' || bytes[1] != 'B') return 5;
    if (!WriteFile(b, "C", 1, &n, nullptr) || n != 1 || !ReadFile(a, bytes, 1, &n, nullptr) ||
        n != 1 || bytes[0] != 'C') return 6;
    if (!MoveFileW(dest.c_str(), moved.c_str()) || !DeleteFileW(src.c_str()) || !same_file(a, b, 1)) return 7;
    CloseHandle(a);
    CloseHandle(b);
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(moved.c_str(), GetFileExInfoStandard, &attr) || attr.nFileSizeLow != 3 ||
        (attr.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || !DeleteFileW(moved.c_str())) return 8;

    // An installed application must also start from a second name after its
    // staging name disappears.
    const auto entry = dir + L"\\installed.exe";
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH) || !CopyFileW(path, src.c_str(), TRUE) ||
        !CreateHardLinkW(entry.c_str(), src.c_str(), nullptr) || !DeleteFileW(src.c_str())) return 9;
    Path command = L"\"" + entry + L"\" --child";
    STARTUPINFOW start{};
    start.cb = sizeof start;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(entry.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &start, &child)) return 10;
    DWORD code = 0;
    bool ok = WaitForSingleObject(child.hProcess, 30000) == WAIT_OBJECT_0 &&
              GetExitCodeProcess(child.hProcess, &code) && code == 37;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    if (!ok) return 11;
    if (!DeleteFileW(entry.c_str()) || !RemoveDirectoryW(dir.c_str())) return 12;
    return 0;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) return 13;
    if (!std::wcscmp(argv[1], L"--child")) return 37;
    if (_wcsnicmp(argv[1], L"C:\\", 3)) return 14;
    int rc = run(argv[1]);
    if (rc) std::printf("FILE_HARDLINK failed at step %d, error %lu\n", rc, GetLastError());
    else std::puts("FILE_HARDLINK_OK");
    return rc;
}
