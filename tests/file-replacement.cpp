// Exercises replacing a shared document while Windows still holds the old file.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr DWORD share_all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr char old_bytes[] = "old document\r\n";
constexpr char saved_bytes[] = "saved as UTF-8\r\n\xe5\xb9\xb3\xe8\xa1\x8c\xe7\xaa\x97\r\n";
constexpr char host_bytes[] = "new host document\n";

struct Handle {
    HANDLE file;
    explicit Handle(HANDLE value) : file(value) {}
    Handle(const Handle&) = delete;
    ~Handle() { close(); }
    explicit operator bool() const { return file != INVALID_HANDLE_VALUE; }
    void close()
    {
        if (*this) CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
    }
};

bool create_file(const std::wstring& name, const char* text)
{
    const Handle file(CreateFileW(name.c_str(), GENERIC_WRITE, share_all, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD bytes = 0;
    return file && WriteFile(file.file, text, static_cast<DWORD>(std::strlen(text)), &bytes, nullptr) &&
           bytes == std::strlen(text) && FlushFileBuffers(file.file);
}

bool matches(HANDLE file, const char* text)
{
    char data[128];
    DWORD bytes = 0;
    return ReadFile(file, data, sizeof(data), &bytes, nullptr) &&
           bytes == std::strlen(text) && std::memcmp(data, text, bytes) == 0;
}

bool matches(const std::wstring& name, const char* text)
{
    const Handle file(CreateFileW(name.c_str(), GENERIC_READ, share_all, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    return file && matches(file.file, text);
}

bool rename_file(HANDLE file, const std::wstring& name)
{
    const auto name_bytes = static_cast<DWORD>(name.size() * sizeof(wchar_t));
    const auto length = static_cast<DWORD>(offsetof(FILE_RENAME_INFO, FileName)) + name_bytes;
    std::vector<std::byte> storage(length);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
    info->FileNameLength = name_bytes;
    std::memcpy(info->FileName, name.data(), name_bytes);
    return SetFileInformationByHandle(file, FileRenameInfo, info, length) != FALSE;
}

int run(const std::wstring& folder)
{
    if (!CreateDirectoryW(folder.c_str(), nullptr)) return 1;

    const auto target = folder + L"\\共享文档.txt";
    const auto temporary = folder + L"\\save.tmp";
    if (!create_file(target, old_bytes) || !create_file(temporary, saved_bytes)) return 2;
    if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ||
        !matches(target, saved_bytes) || GetFileAttributesW(temporary.c_str()) != INVALID_FILE_ATTRIBUTES) return 3;
    std::puts("FILE_REPLACEMENT atomic save passed");

    const auto close_name = folder + L"\\close.txt";
    const auto rename_name = folder + L"\\rename.txt";
    const auto moved = folder + L"\\unexpected.txt";
    const auto marker = folder + L"\\host.ready";
    if (!create_file(close_name, old_bytes) || !create_file(rename_name, old_bytes)) return 4;
    Handle closing(CreateFileW(close_name.c_str(), GENERIC_READ | DELETE, share_all, nullptr,
                               OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    Handle renaming(CreateFileW(rename_name.c_str(), GENERIC_READ | DELETE, share_all, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!closing || !renaming) return 5;
    const auto close_old = folder + L"\\close-old.txt";
    const auto rename_old = folder + L"\\rename-old.txt";
    if (!MoveFileExW(close_name.c_str(), close_old.c_str(), 0) ||
        !MoveFileExW(rename_name.c_str(), rename_old.c_str(), 0)) return 6;
    std::puts("FILE_REPLACEMENT waiting for host save");
    for (unsigned i = 0; GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES; ++i) {
        if (i == 300) return 7;
        Sleep(100);
    }
    if (!matches(closing.file, old_bytes) || !matches(renaming.file, old_bytes)) return 8;
    const bool renamed = rename_file(renaming.file, moved);
    const DWORD rename_error = GetLastError();
    closing.close();
    const bool close_kept_new_file = matches(close_name, host_bytes);
    const bool rename_kept_new_file = matches(rename_name, host_bytes);
    if (renamed || !close_kept_new_file || !rename_kept_new_file ||
        GetFileAttributesW(moved.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::printf("FILE_REPLACEMENT stale handle renamed=%d rename_error=%lu close_kept=%d rename_kept=%d\n",
                    renamed, rename_error, close_kept_new_file, rename_kept_new_file);
        return 9;
    }
    std::puts("FILE_REPLACEMENT newer host saves survived close and rename");
    return 0;
}
}

int wmain(int argc, wchar_t** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 2) return 10;
    const int status = run(argv[1]);
    if (status) std::printf("FILE_REPLACEMENT failed at step %d, error %lu\n", status, GetLastError());
    else std::puts("FILE_REPLACEMENT_OK");
    return status;
}
