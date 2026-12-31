// Checks both a normal Win32 call and a query made from a window callback.
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>

#include <cstdio>
#include <cstring>

namespace {
constexpr UINT query_property = WM_APP + 10;
constexpr UINT nested_property = WM_APP + 11;
constexpr ULONG_PTR mark = 42;
ATOM property_atom = 0;

#if defined(__aarch64__)
extern "C" unsigned check_service_registers(FARPROC entry, ULONG_PTR first, ULONG_PTR second, ULONG_PTR expected);
#endif

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == query_property) return SendMessageW(window, nested_property, 0, 0);
    if (message == nested_property)
        return reinterpret_cast<LRESULT>(GetPropW(window, MAKEINTATOM(property_atom)));
    return DefWindowProcW(window, message, wp, lp);
}

struct Worker {
    HWND window;
    HWND parent;
    HANDLE running;
    LONG stop = 0;
    LONG queries = 0;
#if defined(__aarch64__)
    ULONG_PTR stack_low = 0;
    ULONG_PTR stack_high = 0;
#endif
};

DWORD WINAPI query_thread(void* argument)
{
    auto& worker = *static_cast<Worker*>(argument);
#if defined(__aarch64__)
    GetCurrentThreadStackLimits(&worker.stack_low, &worker.stack_high);
#endif
    bool ready = false;
    do {
        if (GetAncestor(worker.window, GA_PARENT) != worker.parent ||
            GetPropW(worker.window, MAKEINTATOM(property_atom)) != reinterpret_cast<HANDLE>(mark))
            return 1;
        InterlockedIncrement(&worker.queries);
        if (!ready) {
            SetEvent(worker.running);
            ready = true;
        }
    } while (!InterlockedCompareExchange(&worker.stop, 0, 0));
    return 0;
}

bool check_thread(HWND window, HWND parent, int suspensions)
{
    Worker worker{window, parent, CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!worker.running) return false;
    HANDLE thread = CreateThread(nullptr, 0, query_thread, &worker, 0, nullptr);
    bool ok = thread && WaitForSingleObject(worker.running, 2000) == WAIT_OBJECT_0;
    for (int pass = 0; ok && pass < suspensions; ++pass) {
        if (SuspendThread(thread) == DWORD(-1)) {
            ok = false;
            break;
        }
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        const BOOL got_context = GetThreadContext(thread, &context);
        const LONG previous = InterlockedCompareExchange(&worker.queries, 0, 0);
        ok = ResumeThread(thread) != DWORD(-1) && got_context;
#if defined(__aarch64__)
        if (ok && (context.Sp < worker.stack_low || context.Sp > worker.stack_high)) {
            std::puts("WIN32K_LEAF suspended context did not report the Windows thread stack");
            ok = false;
        }
#endif
        if (ok) {
            const auto deadline = GetTickCount64() + 2000;
            while (InterlockedCompareExchange(&worker.queries, 0, 0) == previous && GetTickCount64() < deadline)
                Sleep(1);
            ok = InterlockedCompareExchange(&worker.queries, 0, 0) != previous;
        }
    }
    InterlockedExchange(&worker.stop, 1);
    DWORD status = 1;
    if (thread) {
        // The worker uses this stack frame until it exits.
        WaitForSingleObject(thread, INFINITE);
        GetExitCodeThread(thread, &status);
        CloseHandle(thread);
    }
    CloseHandle(worker.running);
    return ok && status == 0;
}

template <typename Query>
bool measure(const char* name, Query query, LONGLONG frequency)
{
    constexpr int loops = 100000;
    for (int i = 0; i < 1000; ++i) if (!query()) return false;
    LARGE_INTEGER before{}, after{};
    QueryPerformanceCounter(&before);
    for (int i = 0; i < loops; ++i) if (!query()) return false;
    QueryPerformanceCounter(&after);
    const double us = 1e6 * (after.QuadPart - before.QuadPart) / frequency / loops;
    std::printf("WIN32K_LEAF %s %.3f us/call\n", name, us);
    return true;
}
}

int main(int argc, char* argv[])
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = instance;
    cls.lpszClassName = L"ParallelWinLeafTest";
    if (!RegisterClassW(&cls)) return 1;

    HWND parent = CreateWindowExW(0, cls.lpszClassName, L"Win32k test", WS_OVERLAPPEDWINDOW,
                                  10, 10, 200, 100, nullptr, nullptr, instance, nullptr);
    HWND child = CreateWindowExW(0, cls.lpszClassName, L"", WS_CHILD, 2, 2, 80, 30,
                                 parent, nullptr, instance, nullptr);
    if (!parent || !child) return 2;
    property_atom = GlobalAddAtomW(L"ParallelWinLeafTiming");
    const auto name = MAKEINTATOM(property_atom);
    const auto marker = reinterpret_cast<HANDLE>(mark);
    if (!property_atom || !SetPropW(child, name, marker)) return 3;
    if (SendMessageW(child, query_property, 0, 0) != static_cast<LRESULT>(mark)) return 4;
    std::puts("WIN32K_LEAF nested window callback passed");

#if defined(__aarch64__)
    const auto win32u = GetModuleHandleW(L"win32u.dll");
    const auto stub = GetProcAddress(win32u, "NtUserGetProp");
    const auto placement_stub = GetProcAddress(win32u, "NtUserGetWindowPlacement");
    if (!stub || !placement_stub) return 5;
    const unsigned leaf = check_service_registers(stub, reinterpret_cast<ULONG_PTR>(child), property_atom, mark);
    WINDOWPLACEMENT placement{sizeof(placement)};
    const unsigned full = check_service_registers(placement_stub, reinterpret_cast<ULONG_PTR>(parent),
                                                   reinterpret_cast<ULONG_PTR>(&placement), TRUE);
    if (leaf || full || placement.rcNormalPosition.left >= placement.rcNormalPosition.right) {
        std::printf("WIN32K_LEAF register check failed: leaf=%u full=%u\n", leaf, full);
        return 5;
    }
    std::puts("WIN32K_LEAF guest registers and stack passed");
    const bool stress = argc == 2 && std::strcmp(argv[1], "thread-stress") == 0;
    const int suspensions = stress ? 128 : 10;
    const int workers = stress ? 8 : 1;
#else
    const int suspensions = argc == 2 && std::strcmp(argv[1], "thread-control") == 0 ? 10 : 0;
    const int workers = 1;
#endif
    for (int worker = 0; worker < workers; ++worker)
        if (!check_thread(child, parent, suspensions)) return 6;
    std::printf("WIN32K_LEAF concurrent queries passed with %d workers and %d suspend/resume cycles\n",
                workers, workers * suspensions);

    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return 7;
    for (int pass = 0; pass < 3; ++pass) {
        if (!measure("GetProp", [&] { return GetPropW(child, name) == marker; }, frequency.QuadPart) ||
            !measure("GetAncestor", [&] { return GetAncestor(child, GA_PARENT) == parent; }, frequency.QuadPart))
            return 8;
    }
    RemovePropW(child, name);
    GlobalDeleteAtom(property_atom);
    DestroyWindow(parent);
    std::puts("WIN32K_LEAF_OK");
}
