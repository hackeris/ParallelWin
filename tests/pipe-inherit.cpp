// A parent hands its first pipe instance to a child, then closes the original.
// The child must be able to reserve a second instance and reconnect the first.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>

namespace {
constexpr DWORD timeout = 6000;
constexpr DWORD first = 0x13579BDF;
constexpr DWORD second = 0x2468ACE0;

HANDLE create_server(const wchar_t* path, SECURITY_ATTRIBUTES* inherit, DWORD flags = 0) {
    return CreateNamedPipeW(path, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | flags,
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 2, 8192, 4096, 0, inherit);
}

HANDLE send_value(const wchar_t* path, DWORD value) {
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return h;
    DWORD n = 0;
    if (WriteFile(h, &value, sizeof value, &n, nullptr) && n == sizeof value) return h;
    CloseHandle(h);
    return INVALID_HANDLE_VALUE;
}

struct Server {
    HANDLE pipe;
    OVERLAPPED op{};
    bool pending = false;

    bool listen() {
        op.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!op.hEvent) return false;
        pending = !ConnectNamedPipe(pipe, &op) && GetLastError() == ERROR_IO_PENDING;
        return pending;
    }

    bool read(DWORD& value) {
        DWORD n = 0;
        if (WaitForSingleObject(op.hEvent, timeout) != WAIT_OBJECT_0 ||
            !GetOverlappedResult(pipe, &op, &n, FALSE)) return false;
        pending = false;
        ResetEvent(op.hEvent);
        if (!ReadFile(pipe, &value, sizeof value, &n, &op)) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            pending = true;
            if (WaitForSingleObject(op.hEvent, timeout) != WAIT_OBJECT_0 ||
                !GetOverlappedResult(pipe, &op, &n, FALSE)) return false;
            pending = false;
        }
        return n == sizeof value;
    }

    ~Server() {
        if (pending) {
            CancelIo(pipe);
            DWORD ignored;
            GetOverlappedResult(pipe, &op, &ignored, TRUE);
        }
        if (op.hEvent) CloseHandle(op.hEvent);
        CloseHandle(pipe);
    }
};

int child(const wchar_t* path, HANDLE inherited, HANDLE ready, int state) {
    if (WaitForSingleObject(ready, timeout) != WAIT_OBJECT_0) return 10;
    CloseHandle(ready);
    Server a{inherited};
    DWORD flags = 0, out = 0, in = 0, limit = 0;
    if (!GetNamedPipeInfo(a.pipe, &flags, &out, &in, &limit)) return 11;
    HANDLE duplicate = create_server(path, nullptr, FILE_FLAG_FIRST_PIPE_INSTANCE);
    bool reserved = duplicate == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED;
    if (duplicate != INVALID_HANDLE_VALUE) CloseHandle(duplicate);
    if (state == 0) {
        if (!a.listen()) return 12;
        HANDLE old = send_value(path, first);
        DWORD n = 0;
        if (old == INVALID_HANDLE_VALUE || !a.read(n) || n != first) return 13;
        CloseHandle(old);
        CloseHandle(a.op.hEvent);
        a.op = {};
    }
    if (state != 2 && !DisconnectNamedPipe(a.pipe)) return 14;
    Server b{create_server(path, nullptr)};
    if (b.pipe == INVALID_HANDLE_VALUE || !b.listen()) return 15;
    if (!a.listen()) return 16;
    HANDLE c1 = send_value(path, first), c2 = send_value(path, second);
    if (c1 == INVALID_HANDLE_VALUE || c2 == INVALID_HANDLE_VALUE) return 17;
    DWORD x = 0, y = 0;
    if (!a.read(x) || !b.read(y) || !((x == first && y == second) || (x == second && y == first))) return 18;
    CloseHandle(c1);
    CloseHandle(c2);
    if (!reserved) return 19;
    if (flags != (PIPE_SERVER_END | PIPE_TYPE_MESSAGE) || out < 8192 || in < 4096 || limit != 2) return 20;
    return 0;
}

int run(int state) {
    wchar_t path[100]{}, image[MAX_PATH]{}, cmd[MAX_PATH + 196]{};
    std::swprintf(path, 100, L"\\\\.\\pipe\\ParallelWin.Inherit.%lu.%d", GetCurrentProcessId(), state);
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE pipe = create_server(path, &inherit, FILE_FLAG_FIRST_PIPE_INSTANCE);
    HANDLE ready = CreateEventW(&inherit, TRUE, FALSE, nullptr);
    if (pipe == INVALID_HANDLE_VALUE || !ready || !GetModuleFileNameW(nullptr, image, MAX_PATH)) return 1;
    HANDLE client = INVALID_HANDLE_VALUE;
    if (state != 0) {
        client = send_value(path, first);
        OVERLAPPED op{};
        if (client == INVALID_HANDLE_VALUE || ConnectNamedPipe(pipe, &op) || GetLastError() != ERROR_PIPE_CONNECTED)
            return 2;
        if (state == 2 && !DisconnectNamedPipe(pipe)) return 3;
    }
    std::swprintf(cmd, MAX_PATH + 196, L"\"%ls\" \"%ls\" %llu %llu %d", image, path,
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(pipe)),
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(ready)), state);
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(image, cmd, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process)) return 4;
    CloseHandle(process.hThread);
    CloseHandle(pipe);
    SetEvent(ready);
    CloseHandle(ready);
    DWORD status = 5;
    if (WaitForSingleObject(process.hProcess, timeout * 4) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
    if (status != 0) return static_cast<int>(status);
    HANDLE reused = create_server(path, nullptr, FILE_FLAG_FIRST_PIPE_INSTANCE);
    if (reused == INVALID_HANDLE_VALUE) return 6;
    CloseHandle(reused);
    return 0;
}

bool surviving_instance() {
    wchar_t path[100]{};
    std::swprintf(path, 100, L"\\\\.\\pipe\\ParallelWin.Slots.%lu.%llu", GetCurrentProcessId(), GetTickCount64());
    constexpr unsigned count = 7;
    HANDLE slots[count]{};
    unsigned created = 0;
    for (; created < count; ++created) {
        slots[created] = CreateNamedPipeW(path, PIPE_ACCESS_DUPLEX | (created ? 0 : FILE_FLAG_FIRST_PIPE_INSTANCE),
                                         PIPE_TYPE_BYTE | PIPE_WAIT, count, 4096, 4096, 0, nullptr);
        if (slots[created] == INVALID_HANDLE_VALUE) break;
    }
    if (created < count) {
        while (created) CloseHandle(slots[--created]);
        return false;
    }
    for (unsigned i = 0; i + 1 < count; ++i) CloseHandle(slots[i]);
    HANDLE server = slots[count - 1];
    HANDLE client = WaitNamedPipeW(path, timeout) ? send_value(path, first) : INVALID_HANDLE_VALUE;
    DWORD value = 0, bytes = 0;
    const bool connected = client != INVALID_HANDLE_VALUE &&
                           (ConnectNamedPipe(server, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED);
    const bool ok = connected && ReadFile(server, &value, sizeof value, &bytes, nullptr) &&
                    bytes == sizeof value && value == first;
    if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
    CloseHandle(server);
    return ok;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 5) {
        auto handle = [](const wchar_t* arg) { return reinterpret_cast<HANDLE>(std::wcstoull(arg, nullptr, 10)); };
        return child(argv[1], handle(argv[2]), handle(argv[3]), _wtoi(argv[4]));
    }
    const char* states[] = {"listening", "connected", "disconnected"};
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        int status = run(i);
        std::printf("PIPE_INHERIT %s status=%d\n", states[i], status);
        ok &= status == 0;
    }
    const bool survived = surviving_instance();
    std::printf("PIPE_SURVIVING_INSTANCE status=%u\n", survived ? 0 : 1);
    ok &= survived;
    return ok ? 0 : 1;
}
