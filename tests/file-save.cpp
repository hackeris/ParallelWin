// Checks the Win32 file-replacement and rename operations used by document editors.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>
#include <string_view>

namespace {
constexpr DWORD share_all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr std::string_view original = "original document\r\n";
constexpr std::string_view edited = "edited document\r\n\xe5\xb9\xb3\xe8\xa1\x8c\xe7\xaa\x97\r\n";

bool create(const std::wstring& name, std::string_view contents)
{
    const HANDLE file = CreateFileW(name.c_str(), GENERIC_WRITE, share_all, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD bytes = 0;
    const bool ok = WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &bytes, nullptr) &&
                    bytes == contents.size();
    CloseHandle(file);
    return ok;
}

bool contains(const std::wstring& name, std::string_view expected)
{
    const HANDLE file = CreateFileW(name.c_str(), GENERIC_READ, share_all, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char contents[128];
    DWORD bytes = 0;
    const bool ok = ReadFile(file, contents, sizeof(contents), &bytes, nullptr) &&
                    std::string_view(contents, bytes) == expected;
    CloseHandle(file);
    return ok;
}

bool spelled_as(const std::wstring& name, const wchar_t* expected)
{
    WIN32_FIND_DATAW entry{};
    const HANDLE find = FindFirstFileW(name.c_str(), &entry);
    if (find == INVALID_HANDLE_VALUE) return false;
    FindClose(find);
    return std::wcscmp(entry.cFileName, expected) == 0;
}

bool default_stream(const std::wstring& name)
{
    WIN32_FIND_STREAM_DATA data{};
    const HANDLE find = FindFirstStreamW(name.c_str(), FindStreamInfoStandard, &data, 0);
    if (find == INVALID_HANDLE_VALUE) return false;
    const bool first = data.StreamSize.QuadPart == static_cast<LONGLONG>(edited.size()) &&
                       std::wcscmp(data.cStreamName, L"::$DATA") == 0;
    const bool last = !FindNextStreamW(find, &data) && GetLastError() == ERROR_HANDLE_EOF;
    FindClose(find);
    return first && last;
}

int run(const std::wstring& folder)
{
    if (!CreateDirectoryW(folder.c_str(), nullptr)) return 1;
    const auto target = folder + L"\\Report.txt";
    const auto backup = folder + L"\\Report.bak";
    const auto temporary = folder + L"\\save.tmp";
    if (!create(target, original) || !create(temporary, edited)) return 2;
    if (!ReplaceFileW(target.c_str(), temporary.c_str(), backup.c_str(), 0, nullptr, nullptr) ||
        !contains(target, edited) || !contains(backup, original) ||
        GetFileAttributesW(temporary.c_str()) != INVALID_FILE_ATTRIBUTES) return 3;
    if (!default_stream(target)) return 4;
    std::puts("FILE_SAVE replacement, original backup and default stream passed");

    const auto lower = folder + L"\\report.txt";
    if (!MoveFileExW(target.c_str(), lower.c_str(), 0) ||
        !spelled_as(target, L"report.txt") || !contains(lower, edited)) return 5;
    const auto upper_dir = folder + L"\\SUBDIR";
    const auto lower_dir = folder + L"\\subdir";
    if (!CreateDirectoryW(upper_dir.c_str(), nullptr) || !MoveFileExW(upper_dir.c_str(), lower_dir.c_str(), 0) ||
        !spelled_as(upper_dir, L"subdir")) return 6;
    if (MoveFileExW(backup.c_str(), target.c_str(), 0) ||
        !contains(target, edited) || !contains(backup, original)) return 7;
    std::puts("FILE_SAVE case-only file and directory renames passed");

    if (!SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY)) {
        std::printf("FILE_SAVE selected volume cannot set read-only attributes, error %lu\n", GetLastError());
        return 0;
    }
    const BOOL overwritten = MoveFileExW(backup.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
    const DWORD error = GetLastError();
    if (overwritten || error != ERROR_ACCESS_DENIED ||
        !contains(target, edited) || !contains(backup, original)) return 8;
    std::puts("FILE_SAVE read-only destination protected");
    return 0;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) return 9;
    const int status = run(argv[1]);
    if (status) std::printf("FILE_SAVE failed at step %d, error %lu\n", status, GetLastError());
    else std::puts("FILE_SAVE_OK");
    return status;
}
