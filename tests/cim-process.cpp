// Query our own process through the management provider in a separate Windows process.
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>
#include <mi.h>
#include <cstdio>
#include <cstring>
#include <cwchar>

static int query_self()
{
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return 1;
    const auto* slash = std::wcsrchr(path, L'\\');
    const auto* expected = slash ? slash + 1 : path;
    const auto dll = LoadLibraryW(L"mi.dll");
    const auto init = dll ? reinterpret_cast<decltype(&MI_Application_Initialize)>(GetProcAddress(dll, "MI_Application_InitializeV1")) : nullptr;
    if (!init) return 1;
    MI_Application app{};
    auto result = init(0, L"ParallelWin CIM", nullptr, &app);
    std::printf("init=%u pid=%lu\n", unsigned(result), GetCurrentProcessId());
    if (result != MI_RESULT_OK) return 2;
    MI_Session session{};
    result = MI_Application_NewSession(&app, nullptr, nullptr, nullptr, nullptr, nullptr, &session);
    std::printf("session=%u\n", unsigned(result));
    if (result != MI_RESULT_OK) {
        MI_Application_Close(&app);
        return 3;
    }
    wchar_t query[128]{};
    std::swprintf(query, 128, L"SELECT Name, ProcessId FROM Win32_Process WHERE ProcessId=%lu", GetCurrentProcessId());
    MI_Operation op{};
    MI_Session_QueryInstances(&session, 0, nullptr, L"root\\cimv2", L"WQL", query, nullptr, &op);
    unsigned rows = 0;
    bool found = false;
    MI_Boolean more = MI_TRUE;
    while (more) {
        const MI_Instance* row = nullptr;
        const MI_Char* error = nullptr;
        const MI_Instance* details = nullptr;
        auto read = MI_Operation_GetInstance(&op, &row, &more, &result, &error, &details);
        std::printf("read=%u result=%u row=%u more=%u\n", unsigned(read), unsigned(result), unsigned(!!row), unsigned(more));
        if (read != MI_RESULT_OK || result != MI_RESULT_OK) {
            found = false;
            break;
        }
        if (row) {
            ++rows;
            MI_Value name{}, pid{};
            MI_Type type{};
            MI_Uint32 flags = 0;
            if (MI_Instance_GetElement(row, L"ProcessId", &pid, &type, &flags, nullptr) == MI_RESULT_OK &&
                type == MI_UINT32 && !(flags & MI_FLAG_NULL) && pid.uint32 == GetCurrentProcessId() &&
                MI_Instance_GetElement(row, L"Name", &name, &type, &flags, nullptr) == MI_RESULT_OK &&
                type == MI_STRING && !(flags & MI_FLAG_NULL) && name.string) {
                std::printf("self pid=%u name=%ls\n", unsigned(pid.uint32), name.string);
                found = _wcsicmp(name.string, expected) == 0;
            }
        }
    }
    const auto op_close = MI_Operation_Close(&op);
    const auto session_close = MI_Session_Close(&session, nullptr, nullptr);
    const auto app_close = MI_Application_Close(&app);
    const bool ok = found && rows == 1 && op_close == MI_RESULT_OK &&
                    session_close == MI_RESULT_OK && app_close == MI_RESULT_OK;
    std::puts(ok ? "CIM_OK" : "CIM_FAIL");
    FreeLibrary(dll);
    return ok ? 0 : 4;
}

namespace {
struct Service {
    SC_HANDLE handle;
    ~Service() { if (handle) CloseServiceHandle(handle); }

    DWORD running_pid() const {
        SERVICE_STATUS_PROCESS status{};
        DWORD bytes = 0;
        if (!QueryServiceStatusEx(handle, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes))
            return 0;
        return status.dwCurrentState == SERVICE_RUNNING ? status.dwProcessId : 0;
    }
};

// A new query can silently start another service host. Monitor the original
// process through the WMI maintenance and user manager startup timeouts.
int watch_services()
{
    Service scm{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!scm.handle) return 5;
    Service wmi{OpenServiceW(scm.handle, L"Winmgmt", SERVICE_QUERY_STATUS)};
    Service profile{OpenServiceW(scm.handle, L"ProfSvc", SERVICE_QUERY_STATUS)};
    Service user{OpenServiceW(scm.handle, L"UserManager", SERVICE_QUERY_STATUS | SERVICE_START)};
    if (!wmi.handle || !profile.handle || !user.handle) return 6;
    if (!StartServiceW(user.handle, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) return 7;
    const auto start = GetTickCount64();
    while (!user.running_pid() && GetTickCount64() - start < 30000) Sleep(100);
    const auto u = user.running_pid(), w = wmi.running_pid(), p = profile.running_pid();
    std::printf("UserManager=%lu Winmgmt=%lu ProfSvc=%lu\n", u, w, p);
    if (!u || !w || !p || u == w || u == p) return 8;
    for (unsigned sec = 1; sec <= 315; ++sec) {
        Sleep(1000);
        const auto wm = wmi.running_pid(), prof = profile.running_pid();
        if (sec % 60 == 0 || sec == 315 || wm != w || prof != p)
            std::printf("t=%us UserManager=%lu Winmgmt=%lu ProfSvc=%lu\n", sec, user.running_pid(), wm, prof);
        if (wm != w || prof != p) return 9;
    }
    return query_self();
}
}  // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 2 || (argc == 2 && std::strcmp(argv[1], "--watch-services"))) return 10;
    const int result = query_self();
    return result || argc == 1 ? result : watch_services();
}
