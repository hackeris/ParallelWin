// Read-only checks for FSCTL_IS_VOLUME_MOUNTED. Run the executable on a
// mapped drive to cover that drive as well as the Windows system volume.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <cstdio>
#include <string>

namespace {
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

bool sync_check(const wchar_t* path, bool mounted) {
    HANDLE h = CreateFileW(path, 0, share, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        std::printf("open %ls failed, error %lu\n", path, GetLastError());
        return false;
    }
    DWORD bytes = 0xdeadbeef;
    BOOL result = DeviceIoControl(h, FSCTL_IS_VOLUME_MOUNTED, nullptr, 0, nullptr, 0, &bytes, nullptr);
    DWORD error = result ? ERROR_SUCCESS : GetLastError();
    CloseHandle(h);
    bool ok = mounted ? result && !bytes : !result && error == ERROR_INVALID_FUNCTION;
    if (!ok) std::printf("query %ls failed, error %lu bytes %lu\n", path, error, bytes);
    return ok;
}

bool async_check(const wchar_t* path) {
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, share, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    HANDLE port = CreateIoCompletionPort(h, nullptr, 7, 1);
    OVERLAPPED io{};
    io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = port && io.hEvent;
    if (ok) {
        BOOL issued = DeviceIoControl(h, FSCTL_IS_VOLUME_MOUNTED, nullptr, 0, nullptr, 0, nullptr, &io);
        ok = issued || GetLastError() == ERROR_IO_PENDING;
        if (ok) {
            DWORD bytes = 0xdeadbeef;
            OVERLAPPED* returned = nullptr;
            ULONG_PTR key = 0;
            ok = GetOverlappedResult(h, &io, &bytes, TRUE) && !bytes &&
                 WaitForSingleObject(io.hEvent, 0) == WAIT_OBJECT_0;
            bytes = 0xdeadbeef;
            ok = ok && GetQueuedCompletionStatus(port, &bytes, &key, &returned, 3000) &&
                 !bytes && key == 7 && returned == &io;
        }
    }
    if (!ok) std::printf("overlapped query %ls failed, error %lu\n", path, GetLastError());
    if (io.hEvent) CloseHandle(io.hEvent);
    if (port) CloseHandle(port);
    CloseHandle(h);
    return ok;
}
} // namespace

int main() {
    wchar_t module[MAX_PATH], system[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, module, MAX_PATH);
    UINT m = GetSystemDirectoryW(system, MAX_PATH);
    if (!n || n >= MAX_PATH || !m || m >= MAX_PATH) return 2;
    std::wstring file(module), dir(system);
    std::wstring root = dir.substr(0, 3);
    std::wstring volume = L"\\\\.\\" + dir.substr(0, 2);
    std::wstring dll = dir + L"\\ntdll.dll";
    std::wstring parent = file.substr(0, file.find_last_of(L'\\'));
    bool ok = sync_check(volume.c_str(), true);
    for (const auto* name : {&root, &dir, &dll, &parent, &file}) {
        ok = sync_check(name->c_str(), true) && ok;
        ok = async_check(name->c_str()) && ok;
    }
    ok = sync_check(L"NUL", false) && ok;
    if (!ok) return 1;
    std::puts("FILE_VOLUME_OK");
    return 0;
}
