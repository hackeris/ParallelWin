#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>

#include <cstdio>

namespace {
// Resolve the exports at run time so a failed DLL_PROCESS_ATTACH can be
// reported by this console process before any window has been created.
decltype(&DefWindowProcW) default_proc;
bool created;

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_CREATE) created = true;
    return default_proc(window, message, wparam, lparam);
}

DWORD WINAPI check_thread(void* parameter)
{
    const auto user = static_cast<HMODULE>(parameter);
    const auto register_class = reinterpret_cast<decltype(&RegisterClassW)>(GetProcAddress(user, "RegisterClassW"));
    const auto unregister_class = reinterpret_cast<decltype(&UnregisterClassW)>(GetProcAddress(user, "UnregisterClassW"));
    const auto create = reinterpret_cast<decltype(&CreateWindowExW)>(GetProcAddress(user, "CreateWindowExW"));
    const auto destroy = reinterpret_cast<decltype(&DestroyWindow)>(GetProcAddress(user, "DestroyWindow"));
    default_proc = reinterpret_cast<decltype(&DefWindowProcW)>(GetProcAddress(user, "DefWindowProcW"));
    if (!register_class || !unregister_class || !create || !destroy || !default_proc) return 4;
    WNDCLASSW cls{};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"User32InitProbe";
    if (!register_class(&cls)) return 5;
    HWND window = create(0, cls.lpszClassName, L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window || !created) return 6;
    if (!destroy(window) || !unregister_class(cls.lpszClassName, cls.hInstance)) return 7;
    return 0;
}
}

int main()
{
    const auto user = LoadLibraryW(L"user32.dll");
    if (!user) {
        std::printf("USER32 load failed, error %lu\n", GetLastError());
        return 1;
    }
    const auto ole = LoadLibraryW(L"ole32.dll");
    if (!ole) {
        std::printf("OLE32 load failed, error %lu\n", GetLastError());
        return 2;
    }
    const auto initialize = reinterpret_cast<decltype(&CoInitializeEx)>(GetProcAddress(ole, "CoInitializeEx"));
    const auto uninitialize = reinterpret_cast<decltype(&CoUninitialize)>(GetProcAddress(ole, "CoUninitialize"));
    if (!initialize || !uninitialize || FAILED(initialize(nullptr, COINIT_MULTITHREADED))) return 3;

    // The new thread must see USER32's callback table when it first enters win32k.
    DWORD result = 8;
    HANDLE thread = CreateThread(nullptr, 0, check_thread, user, 0, nullptr);
    if (thread) {
        if (WaitForSingleObject(thread, 15000) == WAIT_OBJECT_0) GetExitCodeThread(thread, &result);
        CloseHandle(thread);
    }
    uninitialize();
    if (result) std::printf("Window initialization failed at step %lu\n", result);
    else std::puts("USER32_INIT_OK");
    return static_cast<int>(result);
}
