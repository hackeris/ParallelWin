// Exercise CancelSynchronousIo only on this process and its own I/O.
// Every wait has a way to finish on kernels without cancellation support.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <initializer_list>
#include <vector>

namespace {
enum class Op { Read, Write, Connect, Wait, Transact, Watch, Receive };

struct Job {
    Op op;
    HANDLE target = INVALID_HANDLE_VALUE, peer = INVALID_HANDLE_VALUE;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE next = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    wchar_t name[MAX_PATH]{}, child[MAX_PATH]{};
    bool directory = false, created = false, reused = false;
    DWORD error = ERROR_IO_PENDING;

    ~Job()
    {
        if (op == Op::Receive) {
            if (target != INVALID_HANDLE_VALUE) closesocket(reinterpret_cast<SOCKET>(target));
            if (peer != INVALID_HANDLE_VALUE) closesocket(reinterpret_cast<SOCKET>(peer));
        } else {
            if (target != INVALID_HANDLE_VALUE) CloseHandle(target);
            if (peer != INVALID_HANDLE_VALUE) CloseHandle(peer);
        }
        if (ready) CloseHandle(ready);
        if (next) CloseHandle(next);
        if (created) DeleteFileW(child);
        if (directory) RemoveDirectoryW(name);
    }

    bool open()
    {
        if (!ready || !next) return false;
        if (op == Op::Read) return CreatePipe(&target, &peer, nullptr, 4096);
        if (op == Op::Write) return CreatePipe(&peer, &target, nullptr, 4096);
        if (op == Op::Watch) {
            wchar_t temp[MAX_PATH]{};
            const DWORD n = GetTempPathW(MAX_PATH, temp);
            if (!n || n > MAX_PATH - 64) return false;
            std::swprintf(name, MAX_PATH, L"%lsPW-Cancel-%lu-%llu", temp, GetCurrentProcessId(), GetTickCount64());
            if (!CreateDirectoryW(name, nullptr)) return false;
            directory = true;
            target = CreateFileW(name, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            return target != INVALID_HANDLE_VALUE;
        }
        if (op == Op::Receive) {
            // A non-overlapped socket pair entirely on loopback.
            SOCKET listener = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, 0);
            if (listener == INVALID_SOCKET) return false;
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            auto addr = reinterpret_cast<sockaddr*>(&address);
            int n = sizeof(address);
            const SOCKET client = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, 0);
            target = reinterpret_cast<HANDLE>(client);
            if (client != INVALID_SOCKET && !bind(listener, addr, n) && !getsockname(listener, addr, &n) &&
                !listen(listener, 1) && !connect(client, addr, n))
                peer = reinterpret_cast<HANDLE>(accept(listener, nullptr, nullptr));
            closesocket(listener);
            return peer != INVALID_HANDLE_VALUE;
        }
        std::swprintf(name, MAX_PATH, L"\\\\.\\pipe\\PW-Cancel-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
        HANDLE server = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE,
                                          1, 4096, 4096, 1000, nullptr);
        if (server == INVALID_HANDLE_VALUE) return false;
        if (op == Op::Connect) {
            target = server;
            return true;
        }
        peer = server;
        target = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (target == INVALID_HANDLE_VALUE) return false;
        if (!ConnectNamedPipe(server, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return false;
        DWORD mode = PIPE_READMODE_MESSAGE;
        return SetNamedPipeHandleState(target, &mode, nullptr, nullptr);
    }

    void unblock()
    {
        if (op == Op::Watch) {
            std::swprintf(child, MAX_PATH, L"%ls\\wake", name);
            HANDLE f = CreateFileW(child, GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                created = true;
                CloseHandle(f);
            }
        } else if (op == Op::Connect) {
            peer = CreateFileW(name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        } else if (op == Op::Receive) {
            shutdown(reinterpret_cast<SOCKET>(peer), SD_SEND);
        } else if (peer != INVALID_HANDLE_VALUE) {
            CloseHandle(peer);
            peer = INVALID_HANDLE_VALUE;
        }
    }
};

DWORD WINAPI worker(void* argument)
{
    auto& j = *static_cast<Job*>(argument);
    std::vector<BYTE> data(j.op == Op::Write ? 8 * 1024 * 1024 : 1024);
    DWORD n{};
    SetEvent(j.ready);
    BOOL ok = FALSE;
    switch (j.op) {
        case Op::Read: case Op::Receive: ok = ReadFile(j.target, data.data(), 1, &n, nullptr); break;
        case Op::Write:
            ok = WriteFile(j.target, data.data(), static_cast<DWORD>(data.size()), &n, nullptr);
            break;
        case Op::Connect: ok = ConnectNamedPipe(j.target, nullptr); break;
        case Op::Wait: ok = WaitNamedPipeW(j.name, 3000); break;
        case Op::Transact: ok = TransactNamedPipe(j.target, data.data(), 1, data.data() + 1, 1, &n, nullptr); break;
        case Op::Watch:
            ok = ReadDirectoryChangesW(j.target, data.data(), static_cast<DWORD>(data.size()), FALSE,
                                       FILE_NOTIFY_CHANGE_FILE_NAME, &n, nullptr, nullptr);
            break;
    }
    j.error = ok ? ERROR_SUCCESS : GetLastError();
    if (j.op == Op::Read && j.error == ERROR_OPERATION_ABORTED) {
        // The next wait on the same thread must not inherit the cancellation.
        SetEvent(j.next);
        j.reused = ReadFile(j.target, data.data(), 1, &n, nullptr) && n == 1 && data[0] == 'y';
    }
    return 0;
}

// A worker signals readiness just before it enters the blocking call.
DWORD cancelPending(HANDLE thread)
{
    for (int i = 0; i < 50; ++i) {
        if (i) Sleep(10);
        if (CancelSynchronousIo(thread)) return ERROR_SUCCESS;
        const DWORD error = GetLastError();
        if (error != ERROR_NOT_FOUND) return error;
    }
    return ERROR_NOT_FOUND;
}

bool check(Op op)
{
    Job job{op};
    if (!job.open()) {
        std::printf("setup failed op=%d error=%lu\n", static_cast<int>(op), GetLastError());
        return false;
    }
    DWORD tid{};
    HANDLE thread = CreateThread(nullptr, 0, worker, &job, 0, &tid);
    if (!thread || WaitForSingleObject(job.ready, 5000)) ExitProcess(2);
    HANDLE query = OpenThread(THREAD_QUERY_INFORMATION, FALSE, tid);
    Sleep(50);
    const bool pending = WaitForSingleObject(thread, 0) == WAIT_TIMEOUT;
    const bool denied = query && !CancelSynchronousIo(query) && GetLastError() == ERROR_ACCESS_DENIED;
    if (query) CloseHandle(query);
    const DWORD cancel = cancelPending(thread);
    if (op == Op::Read && !cancel && !WaitForSingleObject(job.next, 1000)) {
        Sleep(20);
        DWORD sent{};
        WriteFile(job.peer, "y", 1, &sent, nullptr);
    }
    const bool ended = !cancel && WaitForSingleObject(thread, 2000) == WAIT_OBJECT_0;
    if (!ended) {
        job.unblock();
        if (WaitForSingleObject(thread, 5000)) ExitProcess(3);
    }
    const DWORD late = CancelSynchronousIo(thread) ? ERROR_SUCCESS : GetLastError();
    CloseHandle(thread);
    const bool reusable = op != Op::Read || job.reused;
    std::printf("op=%d pending=%d denied=%d cancel=%lu complete=%d error=%lu late=%lu reuse=%d\n",
                static_cast<int>(op), pending, denied, cancel, ended, job.error, late, reusable);
    return pending && denied && ended && job.error == ERROR_OPERATION_ABORTED &&
           late == ERROR_NOT_FOUND && reusable;
}

// Keep four readers alive and rotate which one gets cancelled. An unrelated
// reader must remain blocked until it gets the byte for this round.
constexpr unsigned readers = 4, rounds = 32;
struct Reader {
    Job pipe{Op::Read};
    HANDLE go = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE thread = nullptr;
    DWORD error = ERROR_IO_PENDING;
    ~Reader()
    {
        if (thread) CloseHandle(thread);
        if (go) CloseHandle(go);
    }
};

DWORD WINAPI readRounds(void* argument)
{
    auto& r = *static_cast<Reader*>(argument);
    for (unsigned i = 0; i < rounds; ++i) {
        if (WaitForSingleObject(r.go, 10000)) return 1;
        BYTE value{};
        DWORD n{};
        SetEvent(r.pipe.ready);
        if (ReadFile(r.pipe.target, &value, 1, &n, nullptr))
            r.error = n == 1 && value == i ? ERROR_SUCCESS : ERROR_INVALID_DATA;
        else
            r.error = GetLastError();
        SetEvent(r.pipe.next);
    }
    return 0;
}

bool concurrent()
{
    Reader jobs[readers];
    for (auto& r : jobs)
        if (!r.go || !r.pipe.open()) return false;
    // Never destroy a worker's stack-owned job while it may still be running.
    for (auto& r : jobs) {
        r.thread = CreateThread(nullptr, 0, readRounds, &r, 0, nullptr);
        if (!r.thread) ExitProcess(6);
    }
    unsigned aborted = 0, received = 0;
    for (unsigned i = 0; i < rounds; ++i) {
        for (auto& r : jobs) SetEvent(r.go);
        for (auto& r : jobs)
            if (WaitForSingleObject(r.pipe.ready, 5000)) ExitProcess(7);
        auto& target = jobs[i % readers];
        if (cancelPending(target.thread) || WaitForSingleObject(target.pipe.next, 3000)) ExitProcess(8);
        aborted += target.error == ERROR_OPERATION_ABORTED;
        for (auto& r : jobs) {
            if (&r != &target) {
                const BYTE value = static_cast<BYTE>(i);
                DWORD n{};
                if (WaitForSingleObject(r.pipe.next, 0) != WAIT_TIMEOUT ||
                    !WriteFile(r.pipe.peer, &value, 1, &n, nullptr) || n != 1 ||
                    WaitForSingleObject(r.pipe.next, 3000)) ExitProcess(9);
                received += r.error == ERROR_SUCCESS;
            }
            ResetEvent(r.pipe.ready);
            ResetEvent(r.pipe.next);
        }
    }
    for (auto& r : jobs)
        if (WaitForSingleObject(r.thread, 5000)) ExitProcess(10);
    std::printf("concurrent cancels=%u reads=%u\n", aborted, received);
    return aborted == rounds && received == rounds * (readers - 1);
}

bool overlapped()
{
    wchar_t name[128]{};
    std::swprintf(name, 128, L"\\\\.\\pipe\\PW-Async-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE,
                                   1, 0, 4096, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    HANDLE peer = CreateFileW(name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE thread = OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId());
    bool ok = peer != INVALID_HANDLE_VALUE && ov.hEvent && thread;
    if (ok && !ConnectNamedPipe(pipe, &ov)) {
        const DWORD reason = GetLastError();
        DWORD n = 0;
        ok = reason == ERROR_PIPE_CONNECTED || (reason == ERROR_IO_PENDING &&
             !WaitForSingleObject(ov.hEvent, 2000) && GetOverlappedResult(pipe, &ov, &n, FALSE));
    }
    char byte{};
    DWORD done = 0, sent = 0;
    if (ok) {
        ResetEvent(ov.hEvent);
        ok = !ReadFile(pipe, &byte, 1, &done, &ov) && GetLastError() == ERROR_IO_PENDING;
    }
    if (ok) {
        const bool untouched = !CancelSynchronousIo(thread) && GetLastError() == ERROR_NOT_FOUND &&
                               WaitForSingleObject(ov.hEvent, 0) == WAIT_TIMEOUT;
        ok = WriteFile(peer, "z", 1, &sent, nullptr) && sent == 1 &&
             !WaitForSingleObject(ov.hEvent, 2000) && GetOverlappedResult(pipe, &ov, &done, FALSE) &&
             done == 1 && byte == 'z' && untouched;
    }
    std::printf("overlapped intact=%d\n", ok);
    if (thread) CloseHandle(thread);
    if (!ok && CancelIoEx(pipe, &ov) && WaitForSingleObject(ov.hEvent, 2000)) ExitProcess(4);
    if (peer != INVALID_HANDLE_VALUE) CloseHandle(peer);
    CloseHandle(pipe);
    if (ov.hEvent) CloseHandle(ov.hEvent);
    return ok;
}
}

int main()
{
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 5;
    bool ok = !CancelSynchronousIo(GetCurrentThread()) && GetLastError() == ERROR_NOT_FOUND;
    for (auto op : {Op::Read, Op::Write, Op::Connect, Op::Wait, Op::Transact, Op::Watch, Op::Receive})
        ok &= check(op);
    ok &= overlapped();
    if (ok) ok = concurrent();
    WSACleanup();
    if (ok) std::puts("SYNCHRONOUS_CANCEL_OK");
    return ok ? 0 : 1;
}
