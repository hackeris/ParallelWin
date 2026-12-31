// A real RPC demand-start client. Connect locally and release the COM
// object without opening, reading or changing any tasks.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <initguid.h>
#include <taskschd.h>
#include <cstdio>

namespace {
DWORD state()
{
    DWORD current = 0;
    const auto manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (manager) {
        const auto service = OpenServiceW(manager, L"Schedule", SERVICE_QUERY_STATUS);
        SERVICE_STATUS s{};
        if (service) {
            if (QueryServiceStatus(service, &s)) current = s.dwCurrentState;
            CloseServiceHandle(service);
        }
        CloseServiceHandle(manager);
    }
    return current;
}
}

int main()
{
    const DWORD before = state();
    if (!before || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    const auto lib = LoadLibraryExW(L"taskschd.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) {
        CoUninitialize();
        return 2;
    }
    const DWORD loaded = state();
    ITaskService* service = nullptr;
    const ULONGLONG begin = GetTickCount64();
    HRESULT hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ITaskService, reinterpret_cast<void**>(&service));
    VARIANT_BOOL connected = VARIANT_FALSE;
    if (SUCCEEDED(hr)) {
        VARIANT empty{};
        hr = service->Connect(empty, empty, empty, empty);
        if (SUCCEEDED(hr)) hr = service->get_Connected(&connected);
        service->Release();
    }
    const DWORD after = state();
    std::printf("before=%lu loaded=%lu after=%lu hr=%08lx connected=%d ms=%llu\n",
                before, loaded, after, static_cast<DWORD>(hr), connected != VARIANT_FALSE,
                GetTickCount64() - begin);
    FreeLibrary(lib);
    CoUninitialize();
    if (FAILED(hr) || !connected || after != SERVICE_RUNNING) return 3;
    if (before == SERVICE_STOPPED && loaded != SERVICE_STOPPED) return 4;
    std::puts("SCHEDULER_CONNECTION_OK");
    return 0;
}
