// Check the guest's built-in service profiles. Never overwrite an existing key.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string>

namespace {
bool directory(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool profile(const wchar_t* sid, const wchar_t* name)
{
    std::wstring key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\";
    key += sid;
    wchar_t value[MAX_PATH]{}, system[MAX_PATH]{};
    DWORD bytes = sizeof(value);
    const LONG read = RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"ProfileImagePath",
                                   RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, value, &bytes);
    GetWindowsDirectoryW(system, MAX_PATH);
    const std::wstring expected = std::wstring(system) + L"\\ServiceProfiles\\" + name;
    const bool path = !read && !_wcsicmp(value, expected.c_str());
    const bool local = directory(expected + L"\\AppData\\Local\\Temp");
    const bool roaming = directory(expected + L"\\AppData\\Roaming");
    HKEY classes{};
    const LONG cls = RegOpenKeyExW(HKEY_USERS, (std::wstring(sid) + L"_Classes").c_str(), 0, KEY_QUERY_VALUE, &classes);
    if (classes) RegCloseKey(classes);
    std::printf("profile=%ls read=%ld path=%d local=%d roaming=%d classes=%ld\n", name, read, path, local, roaming, cls);
    return path && local && roaming && !cls;
}

bool isolated(const wchar_t* sid, const wchar_t* other, const wchar_t* probe)
{
    std::wstring path = std::wstring(sid) + L"\\" + probe;
    HKEY key{};
    DWORD disposition{};
    const LONG create = RegCreateKeyExW(HKEY_USERS, path.c_str(), 0, nullptr, REG_OPTION_VOLATILE,
                                        KEY_SET_VALUE, nullptr, &key, &disposition);
    if (create || disposition != REG_CREATED_NEW_KEY) {
        if (key) RegCloseKey(key);
        std::printf("temporary key failed %ls code=%ld disposition=%lu\n", sid, create, disposition);
        return false;
    }
    const DWORD marker = 29;
    const LONG written = RegSetValueExW(key, L"Probe", 0, REG_DWORD,
                                        reinterpret_cast<const BYTE*>(&marker), sizeof(marker));
    RegCloseKey(key);
    auto read = [&](const wchar_t* account) {
        DWORD value{}, size = sizeof(value);
        const auto subkey = std::wstring(account) + L"\\" + probe;
        return RegGetValueW(HKEY_USERS, subkey.c_str(), L"Probe", RRF_RT_REG_DWORD, nullptr, &value, &size);
    };
    const LONG self = read(sid), sibling = read(other), localSystem = read(L"S-1-5-18"), system = read(L".DEFAULT");
    const LONG removed = RegDeleteKeyW(HKEY_USERS, path.c_str());
    std::printf("sid=%ls written=%ld self=%ld other=%ld localSystem=%ld default=%ld cleanup=%ld\n", sid,
                written, self, sibling, localSystem, system, removed);
    return !written && !self && sibling == ERROR_FILE_NOT_FOUND && localSystem == ERROR_FILE_NOT_FOUND &&
           system == ERROR_FILE_NOT_FOUND && !removed;
}
}

int main()
{
    wchar_t probe[80]{};
    std::swprintf(probe, 80, L"ParallelWinProfile-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    bool ok = profile(L"S-1-5-19", L"LocalService");
    ok &= profile(L"S-1-5-20", L"NetworkService");
    ok &= isolated(L"S-1-5-19", L"S-1-5-20", probe);
    ok &= isolated(L"S-1-5-20", L"S-1-5-19", probe);
    if (!ok) return 1;
    std::puts("SERVICE_PROFILES_OK");
    return 0;
}
