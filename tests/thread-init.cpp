// Build both a probe and its companion DLL from this file. The probe checks
// how ntdll initializes threads within its own process.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>

#ifdef THREAD_INIT_DLL
namespace {
volatile LONG notifications = 0;
volatile LONG selected = 0;
}

extern "C" __declspec(dllexport) LONG watch_thread(DWORD id)
{
    InterlockedExchange(&selected, static_cast<LONG>(id));
    return InterlockedExchange(&notifications, 0);
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (GetCurrentThreadId() != static_cast<DWORD>(selected)) return TRUE;
    if (reason == DLL_THREAD_ATTACH) InterlockedIncrement(&notifications);
    if (reason == DLL_THREAD_DETACH) InterlockedExchangeAdd(&notifications, 1 << 16);
    return TRUE;
}
#else
namespace {
using Create = LONG (NTAPI *)(PHANDLE, ACCESS_MASK, void*, HANDLE, LPTHREAD_START_ROUTINE, void*,
                              ULONG, SIZE_T, SIZE_T, SIZE_T, void*);
using Watch = LONG (*)(DWORD);

DWORD WINAPI run(void* result)
{
    // SameTebFlags is at a different offset in the 32-bit TEB.
    const auto* teb = reinterpret_cast<const BYTE*>(NtCurrentTeb());
    *static_cast<USHORT*>(result) = *reinterpret_cast<const USHORT*>(teb + (sizeof(void*) == 8 ? 0x17ee : 0xfca));
    return 0;
}

bool test(Create create, Watch watch, ULONG flags, USHORT expected, LONG events)
{
    HANDLE worker = nullptr;
    USHORT actual = 0xffff;
    constexpr ULONG suspended = 1;
    const LONG status = create(&worker, THREAD_ALL_ACCESS, nullptr, GetCurrentProcess(), run, &actual,
                               flags | suspended, 0, 0, 0, nullptr);
    if (status < 0) {
        std::printf("NtCreateThreadEx failed %#lx\n", status);
        return false;
    }
    watch(GetThreadId(worker));
    const bool started = actual == 0xffff && ResumeThread(worker) == 1;
    if (!started || WaitForSingleObject(worker, 10000) != WAIT_OBJECT_0) ExitProcess(3);
    DWORD code = 0;
    const bool finished = GetExitCodeThread(worker, &code) && code == 0;
    CloseHandle(worker);
    const LONG count = watch(0);
    std::printf("flags=%#lx teb=%#x attach=%ld detach=%ld exit=%#lx\n",
                flags, actual, count & 0xffff, count >> 16, code);
    return finished && (actual & 0x4008) == expected && count == events;
}
}

int main()
{
    auto create = reinterpret_cast<Create>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateThreadEx"));
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!create || length < 4 || length >= MAX_PATH) return 2;
    std::wcscpy(path + length - 4, L".dll");
    HMODULE module = LoadLibraryW(path);
    auto watch = module ? reinterpret_cast<Watch>(GetProcAddress(module, "watch_thread")) : nullptr;
    if (!watch) return 2;
    constexpr ULONG skip_attach = 2;
    bool ok = test(create, watch, 0, 0, 0x10001);
    ok &= test(create, watch, skip_attach, 8, 0);
#if defined(__aarch64__)
    // Only a native start routine can run without the translator's loader setup.
    constexpr ULONG skip_loader = 0x20;
    ok &= test(create, watch, skip_attach | skip_loader, 0x4008, 0);
#endif
    ok &= test(create, watch, 0, 0, 0x10001);
    FreeLibrary(module);
    std::puts(ok ? "THREAD_INIT_OK" : "THREAD_INIT_FAIL");
    return ok ? 0 : 1;
}
#endif
