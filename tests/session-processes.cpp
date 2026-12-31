// Parent and child must see each other's guest threads. Counts and IDs must
// agree with Toolhelp even when the host does not expose sibling /proc files.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cwchar>
#include <string>

namespace {
constexpr DWORD timeout = 20000;

struct Times {
    FILETIME created{}, exited{}, kernel{}, user{};
};

bool visible(DWORD pid, DWORD tid, bool expect_process = true, bool expect_thread = true)
{
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS | TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W p{};
    p.dwSize = sizeof(p);
    bool seen = false;
    DWORD advertised = 0;
    for (BOOL next = Process32FirstW(snapshot, &p); next; next = Process32NextW(snapshot, &p)) {
        if (p.th32ProcessID != pid) continue;
        seen = true;
        advertised = p.cntThreads;
    }
    THREADENTRY32 t{};
    t.dwSize = sizeof(t);
    DWORD count = 0;
    bool member = false;
    for (BOOL next = Thread32First(snapshot, &t); next; next = Thread32Next(snapshot, &t)) {
        if (t.th32OwnerProcessID != pid) continue;
        ++count;
        if (t.th32ThreadID == tid) member = true;
    }
    CloseHandle(snapshot);
    std::printf("pid=%lu seen=%d threads=%lu/%lu tid=%lu member=%d\n", pid, seen, count, advertised, tid, member);
    if (seen != expect_process || member != expect_thread || (count != 0) != seen) return false;
    // Separate snapshots of the two lists can race with thread creation.
    if (seen && !advertised) return false;
    if (!member) return true;
    HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    Times pt, tt;
    const bool ok = thread && process && GetProcessIdOfThread(thread) == pid && GetThreadId(thread) == tid &&
                    GetProcessTimes(process, &pt.created, &pt.exited, &pt.kernel, &pt.user) && pt.created.dwHighDateTime &&
                    GetThreadTimes(thread, &tt.created, &tt.exited, &tt.kernel, &tt.user) && tt.created.dwHighDateTime;
    if (!ok) std::printf("query failed error=%lu thread=%p process=%p\n", GetLastError(), thread, process);
    if (thread) CloseHandle(thread);
    if (process) CloseHandle(process);
    return ok;
}

struct Worker {
    HANDLE stop;
    HANDLE mutex;
};

DWORD WINAPI work(void* arg)
{
    const auto& w = *static_cast<Worker*>(arg);
    if (WaitForSingleObject(w.mutex, timeout) != WAIT_OBJECT_0) return 2;
    // Leave the mutex held. Its lifetime extends into the parent.
    return WaitForSingleObject(w.stop, timeout) == WAIT_OBJECT_0 ? 0 : 1;
}

int child(DWORD parent, DWORD main_thread, DWORD* worker, HANDLE ready, HANDLE stop, HANDLE done, HANDLE finish,
          HANDLE mutex)
{
    Worker args{stop, mutex};
    const HANDLE thread = CreateThread(nullptr, 0, work, &args, 0, worker);
    if (!thread) return 2;
    const bool ok = visible(parent, main_thread) && visible(GetCurrentProcessId(), *worker);
    SetEvent(ready);
    if (WaitForSingleObject(thread, timeout) != WAIT_OBJECT_0) return 3;
    CloseHandle(thread);
    SetEvent(done);
    if (WaitForSingleObject(finish, timeout) != WAIT_OBJECT_0) return 4;
    if (WaitForSingleObject(mutex, timeout) != WAIT_OBJECT_0) return 6;
    return ok ? 0 : 5;
}
}

int wmain(int argc, wchar_t** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 1 && argc != 3) return 1;
    const bool parent = argc == 1;
    const DWORD pid = parent ? GetCurrentProcessId() : std::wcstoul(argv[1], nullptr, 10);
    const DWORD tid = parent ? GetCurrentThreadId() : std::wcstoul(argv[2], nullptr, 10);
    const auto prefix = L"Local\\SessionProcesses-" + std::to_wstring(pid) + L"-" + std::to_wstring(tid);
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(DWORD), prefix.c_str());
    auto* worker = static_cast<DWORD*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(DWORD)));
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-ready").c_str());
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-stop").c_str());
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-done").c_str());
    HANDLE finish = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-finish").c_str());
    HANDLE mutex = CreateMutexW(nullptr, FALSE, (prefix + L"-mutex").c_str());
    if (!mutex || !worker || !ready || !stop || !done || !finish) return 6;
    if (!parent) return child(pid, tid, worker, ready, stop, done, finish, mutex);
    wchar_t exe[MAX_PATH]{};
    DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!length || length >= MAX_PATH) return 7;
    auto line = L"\"" + std::wstring(exe) + L"\" " + std::to_wstring(pid) + L" " + std::to_wstring(tid);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 8;
    bool ok = WaitForSingleObject(ready, timeout) == WAIT_OBJECT_0;
    const DWORD id = *worker;
    ok &= id && visible(pi.dwProcessId, id);
    ok &= visible(pi.dwProcessId, pi.dwThreadId);
    SetEvent(stop);
    ok &= WaitForSingleObject(done, timeout) == WAIT_OBJECT_0;
    ok &= visible(pi.dwProcessId, id, true, false);
    ok &= WaitForSingleObject(mutex, timeout) == WAIT_ABANDONED;
    ok &= ReleaseMutex(mutex) != FALSE;
    SetEvent(finish);
    DWORD status = STILL_ACTIVE;
    ok &= WaitForSingleObject(pi.hProcess, timeout) == WAIT_OBJECT_0;
    ok &= GetExitCodeProcess(pi.hProcess, &status) && !status;
    ok &= visible(pi.dwProcessId, pi.dwThreadId, false, false);
    ok &= WaitForSingleObject(mutex, timeout) == WAIT_ABANDONED;
    ok &= ReleaseMutex(mutex) != FALSE;
    CloseHandle(mutex);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::printf("child exit=%lu %s\n", status, ok ? "SESSION_PROCESSES_OK" : "SESSION_PROCESSES_FAIL");
    return ok ? 0 : 9;
}
