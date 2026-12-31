// Test the profile as seen by a demand-start service in a disposable Windows guest.
// A unique service is registered for this executable only and deleted at the end.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <userenv.h>
#include <cstdio>
#include <cstdlib>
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

std::wstring pipePath(const wchar_t* name)
{
    return std::wstring(L"\\\\.\\pipe\\") + name;
}

bool ownerMatches(HANDLE pipe, WELL_KNOWN_SID_TYPE expected)
{
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto rc = GetSecurityInfo(pipe, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                                   &owner, nullptr, nullptr, nullptr, &descriptor);
    const bool match = !rc && owner && IsWellKnownSid(owner, expected);
    if (descriptor) LocalFree(descriptor);
    return match;
}

DWORD checkServerPipe()
{
    const auto path = pipePath(serviceName);
    HANDLE server = CreateNamedPipeW(path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                                     PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
    if (server == INVALID_HANDLE_VALUE) return 0x800;
    DWORD errors = ownerMatches(server, current->type) ? 0 : 0x1000;
    OVERLAPPED connect{};
    connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool connected = false;
    if (connect.hEvent) {
        connected = ConnectNamedPipe(server, &connect) != FALSE;
        if (!connected) {
            const DWORD error = GetLastError();
            connected = error == ERROR_PIPE_CONNECTED;
            if (error == ERROR_IO_PENDING) {
                DWORD transferred = 0;
                connected = WaitForSingleObject(connect.hEvent, 6000) == WAIT_OBJECT_0 &&
                            GetOverlappedResult(server, &connect, &transferred, FALSE);
                if (!connected) {
                    CancelIo(server);
                    GetOverlappedResult(server, &connect, &transferred, TRUE);
                }
            }
        }
        CloseHandle(connect.hEvent);
    }
    CloseHandle(server);
    return errors | (connected ? 0 : 0x2000);
}

bool checkClientPipe(const std::wstring& image, const std::wstring& id, unsigned index)
{
    const auto path = pipePath(id.c_str());
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 120; ++attempt) {
        pipe = CreateFileW(path.c_str(), GENERIC_READ, 0, &inherit, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) break;
        Sleep(50);
    }
    if (pipe == INVALID_HANDLE_VALUE) return false;
    const bool client = ownerMatches(pipe, profiles[index].type);

    auto command = L"\"" + image + L"\" --check-pipe-owner " +
                   std::to_wstring(reinterpret_cast<UINT_PTR>(pipe)) + L" " + std::to_wstring(index);
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION child{};
    bool inherited = false;
    if (CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &child)) {
        DWORD status = 1;
        inherited = WaitForSingleObject(child.hProcess, 6000) == WAIT_OBJECT_0 &&
                    GetExitCodeProcess(child.hProcess, &status) && !status;
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }
    CloseHandle(pipe);
    std::printf("pipe client-owner=%d inherited-owner=%d\n", client, inherited);
    return client && inherited;
}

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
    const DWORD errors = inspect() | checkServerPipe();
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
    const bool pipe = !start && checkClientPipe(image, id, index);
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
    return !start && pipe && stopped && !state.dwWin32ExitCode && !state.dwServiceSpecificExitCode && !cleanup;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc == 4 && !wcscmp(argv[1], L"--check-pipe-owner") &&
        (!wcscmp(argv[3], L"0") || !wcscmp(argv[3], L"1"))) {
        const auto pipe = reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(std::wcstoull(argv[2], nullptr, 10)));
        const bool ok = ownerMatches(pipe, profiles[argv[3][0] - L'0'].type);
        CloseHandle(pipe);
        return ok ? 0 : 1;
    }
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
