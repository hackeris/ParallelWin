// Test the profile as seen by a demand-start service in a disposable Windows guest.
// A unique service is registered for this executable only and deleted at the end.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <userenv.h>
#include <cstdio>
#include <cwchar>
#include <string>

namespace {
struct Profile {
    const wchar_t *name, *sid, *path;
    WELL_KNOWN_SID_TYPE type;
};
const Profile profiles[]{
    {L"NT AUTHORITY\\LocalService", L"S-1-5-19", L"\\ServiceProfiles\\LocalService", WinLocalServiceSid},
    {L"NT AUTHORITY\\NetworkService", L"S-1-5-20", L"\\ServiceProfiles\\NetworkService", WinNetworkServiceSid}
};
const Profile* current;
wchar_t* serviceName;
bool minimal;

DWORD inspect()
{
    const auto& p = *current;
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return 0x100;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD used{};
    DWORD errors = 0;
    if (!GetTokenInformation(token, TokenUser, user, sizeof(user), &used) ||
        !IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, p.type)) errors |= 1;
    wchar_t windows[MAX_PATH]{};
    GetWindowsDirectoryW(windows, MAX_PATH);
    const std::wstring expected = std::wstring(windows) + p.path;
    wchar_t dir[MAX_PATH]{};
    DWORD chars = MAX_PATH;
    if (!GetUserProfileDirectoryW(token, dir, &chars) || _wcsicmp(dir, expected.c_str())) errors |= 2;
    if (minimal) {
        TOKEN_PRIVILEGES rights{};
        LUID notify{};
        if (!LookupPrivilegeValueW(nullptr, L"SeChangeNotifyPrivilege", &notify) ||
            !GetTokenInformation(token, TokenPrivileges, &rights, sizeof(rights), &used) ||
            rights.PrivilegeCount != 1 || rights.Privileges[0].Luid.LowPart != notify.LowPart ||
            rights.Privileges[0].Luid.HighPart != notify.HighPart) errors |= 1024;
    }
    CloseHandle(token);
    auto matches = [&](const wchar_t* name, const wchar_t* suffix) {
        wchar_t value[MAX_PATH]{};
        const DWORD len = GetEnvironmentVariableW(name, value, MAX_PATH);
        return len && len < MAX_PATH && !_wcsicmp(value, (expected + suffix).c_str());
    };
    if (!matches(L"USERPROFILE", L"")) errors |= 4;
    if (!matches(L"LOCALAPPDATA", L"\\AppData\\Local")) errors |= 8;
    if (!matches(L"APPDATA", L"\\AppData\\Roaming")) errors |= 16;
    HKEY self{}, temp{};
    const std::wstring key = std::wstring(L"Software\\") + serviceName;
    const std::wstring path = std::wstring(p.sid) + L"\\" + key;
    DWORD how{};
    if (RegOpenCurrentUser(KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &self) ||
        RegCreateKeyExW(self, key.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &temp, &how) ||
        how != REG_CREATED_NEW_KEY) {
        errors |= 32;
    } else {
        DWORD marker = GetCurrentProcessId();
        if (RegSetValueExW(temp, L"Value", 0, REG_DWORD, reinterpret_cast<BYTE*>(&marker), sizeof(marker))) errors |= 32;
        auto check = [&](HKEY root, const std::wstring& subkey) {
            DWORD got{}, cb = sizeof(got);
            return !RegGetValueW(root, subkey.c_str(), L"Value", RRF_RT_REG_DWORD, nullptr, &got, &cb) && got == marker;
        };
        if (!check(HKEY_USERS, path)) errors |= 64;
        if (!check(HKEY_CURRENT_USER, key)) errors |= 128;
        if (RegDeleteKeyW(self, key.c_str())) errors |= 512;
    }
    if (temp) RegCloseKey(temp);
    if (self) RegCloseKey(self);
    return errors;
}

DWORD WINAPI control(DWORD, DWORD, void*, void*) { return NO_ERROR; }
void WINAPI run(DWORD, wchar_t**)
{
    const auto handle = RegisterServiceCtrlHandlerExW(serviceName, control, nullptr);
    if (!handle) return;
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = SERVICE_RUNNING;
    SetServiceStatus(handle, &status);
    const DWORD errors = inspect();
    status.dwCurrentState = SERVICE_STOPPED;
    status.dwWin32ExitCode = errors ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    status.dwServiceSpecificExitCode = errors;
    SetServiceStatus(handle, &status);
}

bool launch(SC_HANDLE manager, const std::wstring& image, unsigned index, bool restrictPrivileges)
{
    const auto& p = profiles[index];
    const auto id = L"PWTestProfile" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                    std::to_wstring(GetTickCount64()) + L"_" + std::to_wstring(index);
    const auto cmd = L"\"" + image + L"\" " + id + L" " + std::to_wstring(index) +
                     (restrictPrivileges ? L" minimal" : L"");
    DWORD access = SERVICE_START | DELETE | SERVICE_QUERY_STATUS;
    if (restrictPrivileges) access |= SERVICE_CHANGE_CONFIG;
    SC_HANDLE service = CreateServiceW(manager, id.c_str(), id.c_str(), access,
                                        SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                        cmd.c_str(), nullptr, nullptr, nullptr, p.name, nullptr);
    if (!service) {
        std::printf("create=%lu\n", GetLastError());
        return false;
    }
    if (restrictPrivileges) {
        wchar_t required[] = L"SeChangeNotifyPrivilege\0";
        SERVICE_REQUIRED_PRIVILEGES_INFOW config{required};
        if (!ChangeServiceConfig2W(service, SERVICE_CONFIG_REQUIRED_PRIVILEGES_INFO, &config)) {
            const DWORD failure = GetLastError();
            const DWORD cleanup = DeleteService(service) ? 0 : GetLastError();
            CloseServiceHandle(service);
            std::printf("configure=%lu cleanup=%lu\n", failure, cleanup);
            return false;
        }
    }
    const DWORD start = StartServiceW(service, 0, nullptr) ? 0 : GetLastError();
    SERVICE_STATUS state{};
    bool stopped = false;
    for (int i = 0; i < 200; ++i) {
        if (!QueryServiceStatus(service, &state)) break;
        if (state.dwCurrentState == SERVICE_STOPPED) {
            stopped = true;
            break;
        }
        Sleep(50);
    }
    const DWORD cleanup = DeleteService(service) ? 0 : GetLastError();
    CloseServiceHandle(service);
    std::printf("account=%ls start=%lu stopped=%d win32=%lu failures=%lx cleanup=%lu minimal=%d\n",
                p.name, start, stopped, state.dwWin32ExitCode, state.dwServiceSpecificExitCode, cleanup, restrictPrivileges);
    return !start && stopped && !state.dwWin32ExitCode && !state.dwServiceSpecificExitCode && !cleanup;
}
}

int wmain(int argc, wchar_t** argv)
{
    if ((argc == 3 || (argc == 4 && !wcscmp(argv[3], L"minimal"))) &&
        (!wcscmp(argv[2], L"0") || !wcscmp(argv[2], L"1"))) {
        minimal = argc == 4;
        current = &profiles[argv[2][0] - L'0'];
        serviceName = argv[1];
        SERVICE_TABLE_ENTRYW table[]{{serviceName, run}, {}};
        return StartServiceCtrlDispatcherW(table) ? 0 : 1;
    }
    if (argc != 1) return 2;
    wchar_t file[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, file, MAX_PATH);
    if (!length || length >= MAX_PATH) return 3;
    const auto manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT);
    if (!manager) return 4;
    bool ok = true;
    for (unsigned i = 0; i < 2; ++i) {
        ok &= launch(manager, file, i, false);
        ok &= launch(manager, file, i, true);
    }
    CloseServiceHandle(manager);
    if (ok) std::puts("SERVICE_ENVIRONMENT_OK");
    return ok ? 0 : 1;
}
