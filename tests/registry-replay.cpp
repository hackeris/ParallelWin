#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>

namespace {
bool put(HKEY key, const wchar_t* name, DWORD value) {
    return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

bool expect(HKEY key, const wchar_t* name, DWORD value) {
    DWORD type = 0, actual = 0, size = sizeof(actual);
    return RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&actual), &size) == ERROR_SUCCESS &&
           type == REG_DWORD && actual == value;
}

bool absent(HKEY key, const wchar_t* name) {
    return RegQueryValueExW(key, name, nullptr, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND;
}

bool verify(const std::wstring& path, bool moved) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    const bool success = moved
        ? expect(key, L"B", 72) && expect(key, L"C", 73) && absent(key, L"A")
        : expect(key, L"A", 11) && expect(key, L"C", 33) && absent(key, L"B");
    RegCloseKey(key);
    return success;
}
}

int wmain(int argc, wchar_t** argv) {
    const bool console = argc == 2 && !std::wcscmp(argv[1], L"--stdout");
    const bool is_child = argc == 2 && !console;
    const std::wstring id = is_child ? argv[1] : std::to_wstring(GetCurrentProcessId());
    const std::wstring path = L"Software\\ParallelWinReplayProbe-" + id;
    const std::wstring renamed = L"ParallelWinReplayProbeMoved-" + id;
    const std::wstring ready_name = L"Local\\ParallelWinReplayProbeReady-" + id;
    const std::wstring update_name = L"Local\\ParallelWinReplayProbeUpdate-" + id;
    if (is_child) {
        HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_name.c_str());
        HANDLE update = OpenEventW(SYNCHRONIZE, FALSE, update_name.c_str());
        if (!ready || !update || !verify(path, false)) return 11;
        if (!SetEvent(ready) || WaitForSingleObject(update, 10000) != WAIT_OBJECT_0) return 12;
        if (!verify(path, true) || !verify(L"Software\\" + renamed, false)) return 13;
        return 0;
    }
    if (!console && !std::freopen("C:\\RegistryReplayProbe.txt", "w", stdout)) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, ready_name.c_str());
    HANDLE update = CreateEventW(nullptr, FALSE, FALSE, update_name.c_str());
    HKEY key = nullptr;
    if (!ready || !update ||
        RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS,
                        nullptr, &key, nullptr) != ERROR_SUCCESS) return 3;
    if (!put(key, L"A", 11) || !put(key, L"B", 22) || RegDeleteValueW(key, L"B") != ERROR_SUCCESS ||
        !put(key, L"C", 33)) return 4;
    wchar_t executable[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, executable, MAX_PATH)) return 5;
    std::wstring command = L"\"" + std::wstring(executable) + L"\" " + id;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child)) return 6;
    if (WaitForSingleObject(ready, 10000) != WAIT_OBJECT_0) return 7;
    using Rename = LONG(WINAPI*)(HKEY, LPCWSTR, LPCWSTR);
    const auto rename = reinterpret_cast<Rename>(GetProcAddress(GetModuleHandleW(L"advapi32.dll"), "RegRenameKey"));
    if (!rename || rename(HKEY_CURRENT_USER, path.c_str(), renamed.c_str()) != ERROR_SUCCESS) return 8;
    RegCloseKey(key);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS,
                        nullptr, &key, nullptr) != ERROR_SUCCESS || !put(key, L"A", 71) || !put(key, L"B", 72) ||
        RegDeleteValueW(key, L"A") != ERROR_SUCCESS || !put(key, L"C", 73)) return 9;
    if (!SetEvent(update) || WaitForSingleObject(child.hProcess, 10000) != WAIT_OBJECT_0) return 10;
    DWORD status = 0;
    if (!GetExitCodeProcess(child.hProcess, &status) || status) {
        std::printf("REGISTRY_REPLAY child status %lu\n", static_cast<unsigned long>(status));
        return 14;
    }
    RegCloseKey(key);
    RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, (L"Software\\" + renamed).c_str());
    CloseHandle(ready);
    CloseHandle(update);
    CloseHandle(child.hProcess);
    CloseHandle(child.hThread);
    std::puts("REGISTRY_REPLAY PASS");
    return 0;
}
