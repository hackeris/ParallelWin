// Exercise a local client on a pipe owned by this process. The optional
// workstation check uses only the local service and prints no host details.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <lm.h>

#include <cstdio>
#include <cstring>
#include <cwchar>

int main(int argc, char** argv)
{
    wchar_t name[96]{};
    const DWORD pid = GetCurrentProcessId();
    std::swprintf(name, 96, L"\\\\.\\pipe\\ParallelWin.LocalPipe.%lu", pid);
    const HANDLE server = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                           PIPE_TYPE_BYTE | PIPE_WAIT, 1, 1024, 1024, 0, nullptr);
    if (server == INVALID_HANDLE_VALUE) return 2;
    const HANDLE client = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (client == INVALID_HANDLE_VALUE || (!ConnectNamedPipe(server, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED)) {
        std::printf("connect failed %lu\n", GetLastError());
        CloseHandle(server);
        if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
        return 3;
    }

    wchar_t remote[MAX_COMPUTERNAME_LENGTH + 1]{};
    const BOOL named = GetNamedPipeClientComputerNameW(server, remote, MAX_COMPUTERNAME_LENGTH + 1);
    const DWORD result = named ? ERROR_SUCCESS : GetLastError();
    ULONG serverId{}, clientId{};
    const bool ids = GetNamedPipeClientProcessId(server, &clientId) && GetNamedPipeServerProcessId(client, &serverId) &&
        clientId == pid && serverId == pid;
    CloseHandle(client);
    CloseHandle(server);
    std::printf("client computer error=%lu process ids=%d\n", result, int(ids));
    bool ok = ids && result == ERROR_PIPE_LOCAL;
    if (argc == 2 && !std::strcmp(argv[1], "--workstation")) {
        BYTE* info{};
        const DWORD status = NetWkstaGetInfo(nullptr, 100, &info);
        std::printf("local workstation status=%lu\n", status);
        ok &= status == NERR_Success && info != nullptr;
        if (info) NetApiBufferFree(info);
    }
    if (!ok) return 1;
    std::puts("LOCAL_PIPE_OK");
    return 0;
}
