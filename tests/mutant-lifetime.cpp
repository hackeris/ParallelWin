// Exercise ownership changes that are observable through the NT and Win32 APIs.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>

namespace {
constexpr DWORD timeout = 10000;
using Query = LONG (NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);

struct Basic {
    LONG count;
    BOOLEAN owned, abandoned;
    USHORT pad;
};
struct Owner {
    ULONG_PTR process, thread;
};
struct Context {
    HANDLE mutex, ready, finish;
};

DWORD WINAPI hold(void* arg)
{
    const auto& c = *static_cast<Context*>(arg);
    if (WaitForSingleObject(c.mutex, timeout) != WAIT_OBJECT_0 ||
        WaitForSingleObject(c.mutex, timeout) != WAIT_OBJECT_0) return 1;
    SetEvent(c.ready);
    if (WaitForSingleObject(c.finish, timeout) != WAIT_OBJECT_0) return 2;
    Sleep(30);
    // Exit without releasing either acquisition.
    return 0;
}

bool state(Query query, HANDLE mutex, LONG count, DWORD tid, bool abandoned)
{
    Basic b{};
    Owner owner{};
    ULONG blen = 0, olen = 0;
    const auto first = query(mutex, 0, &b, sizeof(b), &blen);
    const auto second = query(mutex, 1, &owner, sizeof(owner), &olen);
    const bool ok = first == 0 && blen == sizeof(b) && b.count == count &&
                    !!b.owned == (tid == GetCurrentThreadId()) && !!b.abandoned == abandoned &&
                    second == 0 && olen == sizeof(owner) && owner.thread == tid &&
                    owner.process == (tid ? GetCurrentProcessId() : 0);
    if (!ok)
        std::printf("basic=%lx/%lu depth=%ld owned=%u abandoned=%u owner=%lx/%lu pid=%zu tid=%zu expected=%lu\n",
                    first, blen, b.count, unsigned(b.owned), unsigned(b.abandoned), second, olen,
                    size_t(owner.process), size_t(owner.thread), tid);
    return ok;
}

bool run(Query query, unsigned mode)
{
    Context c{CreateMutexW(nullptr, FALSE, nullptr), CreateEventW(nullptr, TRUE, FALSE, nullptr),
              CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    HANDLE gate = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!c.mutex || !c.ready || !c.finish || !gate) return false;
    DWORD tid = 0;
    HANDLE worker = CreateThread(nullptr, 0, hold, &c, 0, &tid);
    if (!worker || WaitForSingleObject(c.ready, timeout) != WAIT_OBJECT_0) return false;
    bool ok = state(query, c.mutex, -1, tid, false);
    ok &= WaitForSingleObject(c.mutex, 0) == WAIT_TIMEOUT;
    SetEvent(c.finish);
    DWORD status;
    if (mode == 0) {
        // A blocked local waiter must also wake when the owning thread exits.
        status = WaitForSingleObject(c.mutex, timeout);
    } else {
        ok &= WaitForSingleObject(worker, timeout) == WAIT_OBJECT_0;
        ok &= state(query, c.mutex, 1, 0, true);
        const HANDLE objects[]{gate, c.mutex};
        // A failed wait-all must leave the abandoned state pending.
        ok &= WaitForMultipleObjects(2, objects, TRUE, 0) == WAIT_TIMEOUT;
        ok &= state(query, c.mutex, 1, 0, true);
        if (mode == 2) SetEvent(gate);
        status = WaitForMultipleObjects(2, objects, mode == 2, timeout);
        ok &= WaitForSingleObject(gate, 0) == WAIT_TIMEOUT;
    }
    ok &= status == WAIT_ABANDONED + (mode == 1 ? 1 : 0);
    ok &= state(query, c.mutex, 0, GetCurrentThreadId(), false);
    ok &= WaitForSingleObject(c.mutex, 0) == WAIT_OBJECT_0;
    ok &= ReleaseMutex(c.mutex) && ReleaseMutex(c.mutex);
    ok &= state(query, c.mutex, 1, 0, false);
    DWORD code = 1;
    ok &= WaitForSingleObject(worker, timeout) == WAIT_OBJECT_0 && GetExitCodeThread(worker, &code) && !code;
    CloseHandle(worker);
    CloseHandle(c.mutex);
    CloseHandle(c.ready);
    CloseHandle(c.finish);
    CloseHandle(gate);
    std::printf("mode=%u status=%lx result=%s\n", mode, status, ok ? "ok" : "failed");
    return ok;
}
}

int main()
{
    auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryMutant"));
    if (!query) return 2;
    bool ok = true;
    for (unsigned mode = 0; mode < 3; ++mode) ok &= run(query, mode);
    std::puts(ok ? "MUTANT_LIFETIME_OK" : "MUTANT_LIFETIME_FAIL");
    return ok ? 0 : 1;
}
