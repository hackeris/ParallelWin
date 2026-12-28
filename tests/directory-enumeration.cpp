#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

std::vector<std::wstring> matching(const std::wstring& mask)
{
    WIN32_FIND_DATAW data{};
    const HANDLE search = FindFirstFileW(mask.c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return {};
    std::vector<std::wstring> names;
    do {
        names.emplace_back(data.cFileName);
    } while (FindNextFileW(search, &data));
    if (GetLastError() != ERROR_NO_MORE_FILES) names.clear();
    FindClose(search);
    return names;
}

bool create(const std::wstring& path)
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    return file != INVALID_HANDLE_VALUE && CloseHandle(file);
}

} // namespace

int main()
{
    wchar_t temp[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, temp);
    if (!length || length >= MAX_PATH) return 1;
    const std::wstring folder = std::wstring(temp, length) + L"ParallelWinDirectory-" + std::to_wstring(GetCurrentProcessId());
    if (!CreateDirectoryW(folder.c_str(), nullptr)) return 2;
    const std::wstring prefix = folder + L"\\";

    // These names exceed one 64 KiB batch even before directory entry metadata.
    constexpr int count = 1500;
    std::vector<std::wstring> fixtures;
    fixtures.reserve(count);
    for (int i = 0; i < count; ++i) {
        fixtures.push_back(L"entry-" + std::to_wstring(10000 + i) + L"-long-filename-for-directory-enumeration.txt");
    }
    fixtures.push_back(L"入口-settings.txt");

    bool ok = true;
    for (const auto& name : fixtures) ok &= create(prefix + name);
    Sleep(100);
    ok &= matching(prefix + L"*.TXT") == fixtures;
    ok &= matching(prefix + L"*.TXT") == fixtures;

    const std::wstring renamed = L"after-rename.txt", added = L"before-entries.txt";
    ok &= MoveFileW((prefix + fixtures[1]).c_str(), (prefix + renamed).c_str()) != 0;
    ok &= DeleteFileW((prefix + fixtures[2]).c_str()) != 0;
    ok &= create(prefix + added);
    auto expected = fixtures;
    expected.erase(expected.begin() + 1, expected.begin() + 3);
    expected.insert(expected.begin(), {renamed, added});
    ok &= matching(prefix + L"*.TXT") == expected;
    ok &= GetFileAttributesW((prefix + L"AFTER-RENAME.TXT").c_str()) != INVALID_FILE_ATTRIBUTES;
    ok &= GetFileAttributesW((prefix + L"入口-SETTINGS.TXT").c_str()) != INVALID_FILE_ATTRIBUTES;

    for (const auto& name : fixtures) DeleteFileW((prefix + name).c_str());
    DeleteFileW((prefix + renamed).c_str());
    DeleteFileW((prefix + added).c_str());
    ok &= RemoveDirectoryW(folder.c_str()) != 0;
    auto* report = std::fopen("C:\\DirectoryEnumeration.txt", "wb");
    if (!report) return 3;
    std::fprintf(report, "DIRECTORY_ENUMERATION %s entries=%zu\n", ok ? "PASS" : "FAIL", fixtures.size());
    std::fclose(report);
    return ok ? 0 : 4;
}
