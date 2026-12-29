// Query our own process through the management provider in a separate Windows process.
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>
#include <mi.h>
#include <cstdio>
#include <cwchar>

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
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
    return ok ? 0 : 4;
}
