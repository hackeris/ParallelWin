#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <string>

namespace {

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
};

bool impersonation(HANDLE server, const char* phase, bool expected)
{
    const BOOL impersonated = ImpersonateNamedPipeClient(server);
    const DWORD error = impersonated ? 0 : GetLastError();
    const bool reverted = !impersonated || RevertToSelf();
    std::printf("%s impersonated=%d error=%lu\n", phase, impersonated, error);
    return reverted && (expected ? impersonated != FALSE : !impersonated && error == ERROR_CANNOT_IMPERSONATE);
}

bool connect(HANDLE server)
{
    return ConnectNamedPipe(server, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
}

bool read_marker(HANDLE server)
{
    char marker = 0;
    DWORD size = 0;
    return ReadFile(server, &marker, 1, &size, nullptr) && size == 1 && marker == 'A';
}

bool send_marker(HANDLE client)
{
    DWORD size = 0;
    return WriteFile(client, "A", 1, &size, nullptr) && size == 1;
}

int reader(const wchar_t* server_number)
{
    Handle server{reinterpret_cast<HANDLE>(std::wcstoull(server_number, nullptr, 10))};
    if (!connect(server.value)) return 2;
    const bool before = impersonation(server.value, "inherited-before-read", false);
    return read_marker(server.value) && impersonation(server.value, "inherited-after-read", true) && before ? 0 : 3;
}

DWORD WINAPI reconnect_client(void* name)
{
    const auto pipe = static_cast<const wchar_t*>(name);
    for (unsigned retry = 0; retry < 200; ++retry) {
        Handle client{CreateFileW(pipe, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
        if (client) return send_marker(client.value) ? 0 : 1;
        Sleep(5);
    }
    return 2;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc == 2) return reader(argv[1]);

    const auto name = L"\\\\.\\pipe\\PWPipeImpersonation-" + std::to_wstring(GetCurrentProcessId());
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    Handle server{CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                  1, 4096, 4096, 0, &inherit)};
    if (!server) return 4;

    {
        Handle client{CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
        if (!client || !connect(server.value)) return 5;
        const bool before = impersonation(server.value, "connected-before-read", false);
        if (!send_marker(client.value)) return 6;
        DWORD available = 0;
        if (!PeekNamedPipe(server.value, nullptr, 0, nullptr, &available, nullptr) || available != 1) return 7;
        const bool peek = impersonation(server.value, "peeked-before-read", false);
        if (!read_marker(server.value)) return 8;
        const bool after = impersonation(server.value, "connected-after-read", true);
        if (!DisconnectNamedPipe(server.value) || !before || !peek || !after) return 9;
    }

    Handle client{CreateThread(nullptr, 0, reconnect_client, const_cast<wchar_t*>(name.c_str()), 0, nullptr)};
    if (!client || !connect(server.value)) return 10;
    const bool reset = impersonation(server.value, "reconnected-before-read", false);
    if (!read_marker(server.value) || !DisconnectNamedPipe(server.value) || !reset) return 11;
    if (WaitForSingleObject(client.value, 5000) != WAIT_OBJECT_0) return 12;

    // Windows may wake the server on the same listener after each disconnect.
    // Use a fresh instance to test the state visible through an inherited handle.
    const auto shared_name = name + L"-shared";
    Handle shared{CreateNamedPipeW(shared_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                  1, 4096, 4096, 0, &inherit)};
    if (!shared) return 13;
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return 14;
    auto command = L"\"" + std::wstring(exe) + L"\" " +
                   std::to_wstring(reinterpret_cast<std::uintptr_t>(shared.value));
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &info)) return 15;
    Handle child{info.hProcess}, thread{info.hThread};
    Handle writer{CreateFileW(shared_name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (!writer || !send_marker(writer.value)) return 16;
    DWORD exit = 0;
    if (WaitForSingleObject(child.value, 8000) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child.value, &exit) || exit != 0) {
        std::printf("reader-exit=%lu\n", exit);
        return 17;
    }
    return impersonation(shared.value, "original-after-inherited-read", true) ? 0 : 18;
}
