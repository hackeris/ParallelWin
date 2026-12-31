// An open file keeps its sparse mark through a rename and a basic attribute change.
// Build as a Windows guest executable and run in a writable NTFS test directory.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <cstdio>
#include <string>

namespace {
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

struct File {
    HANDLE fd;
    ~File() { if (fd != INVALID_HANDLE_VALUE) CloseHandle(fd); }
};

struct TestPaths {
    std::wstring source, moved;
    bool ownsSource = true, ownsMoved = false;
    ~TestPaths() {
        if (ownsSource) DeleteFileW(source.c_str());
        if (ownsMoved) DeleteFileW(moved.c_str());
    }
};

bool sparse(HANDLE file) {
    DWORD bytes{};
    return DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytes, nullptr);
}
}

int main() {
    wchar_t directory[MAX_PATH], path[MAX_PATH];
    const DWORD n = GetTempPathW(MAX_PATH, directory);
    if (!n || n >= MAX_PATH || !GetTempFileNameW(directory, L"PWS", 0, path)) return 2;
    TestPaths names{path, std::wstring(path) + L".moved"};
    File original{CreateFileW(path, GENERIC_READ | GENERIC_WRITE, share, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (original.fd == INVALID_HANDLE_VALUE || !MoveFileExW(path, names.moved.c_str(), 0)) return 3;
    names.ownsSource = false;
    names.ownsMoved = true;
    File replacement{CreateFileW(path, GENERIC_READ | GENERIC_WRITE, share, nullptr, CREATE_NEW, 0, nullptr)};
    if (replacement.fd == INVALID_HANDLE_VALUE) return 4;
    names.ownsSource = true;
    if (!sparse(original.fd)) {
        std::printf("FSCTL_SET_SPARSE after rename error=%lu\n", GetLastError());
        return 5;
    }

    FILE_BASIC_INFO info{};
    info.FileAttributes = FILE_ATTRIBUTE_HIDDEN;
    if (!SetFileInformationByHandle(original.fd, FileBasicInfo, &info, sizeof info)) return 6;
    const DWORD moved = GetFileAttributesW(names.moved.c_str());
    const DWORD current = GetFileAttributesW(path);
    if (moved == INVALID_FILE_ATTRIBUTES || current == INVALID_FILE_ATTRIBUTES) return 7;
    std::printf("renamed sparse=%d hidden=%d replacement sparse=%d\n",
                !!(moved & FILE_ATTRIBUTE_SPARSE_FILE), !!(moved & FILE_ATTRIBUTE_HIDDEN),
                !!(current & FILE_ATTRIBUTE_SPARSE_FILE));
    return (moved & FILE_ATTRIBUTE_SPARSE_FILE) && (moved & FILE_ATTRIBUTE_HIDDEN) &&
           !(current & FILE_ATTRIBUTE_SPARSE_FILE) ? 0 : 8;
}
