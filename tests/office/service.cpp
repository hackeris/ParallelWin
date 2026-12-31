// Exercise the public client connection without Office or any product keys.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

static void report_service(bool wait_for_stop = false)
{
    const auto manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        std::printf("OpenSCManager failed %lu\n", GetLastError());
        return;
    }
    const auto service = OpenServiceW(manager, L"sppsvc", SERVICE_QUERY_STATUS);
    // SLOpen can fail while the service is still reporting RUNNING or
    // STOP_PENDING. Capture its final exit code without starting or stopping it.
    const auto start = GetTickCount64();
    DWORD previous = 0;
    for (;;) {
        SERVICE_STATUS status{};
        if (!service || !QueryServiceStatus(service, &status)) {
            std::printf("sppsvc status unavailable %lu\n", GetLastError());
            break;
        }
        if (previous != status.dwCurrentState) {
            std::printf("sppsvc state=%lu win32=%lu service=%lu\n",
                        status.dwCurrentState, status.dwWin32ExitCode, status.dwServiceSpecificExitCode);
            previous = status.dwCurrentState;
        }
        if (!wait_for_stop || status.dwCurrentState == SERVICE_STOPPED || GetTickCount64() - start >= 2000) break;
        Sleep(50);
    }
    if (service) CloseServiceHandle(service);
    CloseServiceHandle(manager);
}

int main()
{
    const auto library = LoadLibraryExW(L"slc.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) {
        std::printf("LoadLibrary failed %lu\n", GetLastError());
        return 2;
    }
    using Open = HRESULT (WINAPI *)(HANDLE*);
    using Close = HRESULT (WINAPI *)(HANDLE);
    const auto open = reinterpret_cast<Open>(GetProcAddress(library, "SLOpen"));
    const auto close = reinterpret_cast<Close>(GetProcAddress(library, "SLClose"));
    if (!open || !close) {
        std::puts("SLOpen or SLClose unavailable");
        FreeLibrary(library);
        return 2;
    }

    report_service();
    HANDLE context = nullptr;
    const auto start = GetTickCount64();
    const HRESULT result = open(&context);
    std::printf("SLOpen=%08lx elapsed=%llums context=%d\n",
                static_cast<DWORD>(result), GetTickCount64() - start, context != nullptr);
    HRESULT closed = E_FAIL;
    if (SUCCEEDED(result) && context) {
        closed = close(context);
        std::printf("SLClose=%08lx\n", static_cast<DWORD>(closed));
    }
    report_service(FAILED(result));
    FreeLibrary(library);
    if (result != S_OK || closed != S_OK) return 1;
    std::puts("SERVICE_CONNECTION_OK");
    return 0;
}
