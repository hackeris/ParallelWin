#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>

int wmain(int argc, wchar_t** argv)
{
    if (argc == 2) {
        const HANDLE client = CreateFileW(argv[1], GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (client == INVALID_HANDLE_VALUE) return 3;
        const DWORD value = 0x1234ABCD;
        DWORD size = 0;
        const bool sent = WriteFile(client, &value, sizeof(value), &size, nullptr) && size == sizeof(value);
        CloseHandle(client);
        return sent ? 0 : 4;
    }

    auto* report = std::fopen("C:\\NamedPipeProbe.txt", "w");
    if (!report) return 2;
    wchar_t pipe_path[100]{};
    std::swprintf(pipe_path, 100, L"\\\\.\\pipe\\ParallelWin.PipeProbe.%lu", GetCurrentProcessId());
    const HANDLE pipe = CreateNamedPipeW(pipe_path, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
                                         PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (pipe == INVALID_HANDLE_VALUE || !operation.hEvent) {
        std::fprintf(report, "PIPE FAIL create %lu\n", GetLastError());
        std::fclose(report);
        return 2;
    }
    const BOOL connected = ConnectNamedPipe(pipe, &operation);
    const DWORD listen_status = connected ? ERROR_SUCCESS : GetLastError();
    wchar_t image[MAX_PATH]{};
    GetModuleFileNameW(nullptr, image, MAX_PATH);
    wchar_t command[MAX_PATH+120]{};
    std::swprintf(command, MAX_PATH+120, L"\"%ls\" \"%ls\"", image, pipe_path);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(image, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process);
    DWORD status = 999;
    if (started && WaitForSingleObject(process.hProcess, 5000) == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &status);
    DWORD transferred = 0, value = 0;
    bool read = false;
    if (status == 0 && (listen_status == ERROR_SUCCESS || listen_status == ERROR_PIPE_CONNECTED ||
        (listen_status == ERROR_IO_PENDING && WaitForSingleObject(operation.hEvent, 3000) == WAIT_OBJECT_0 &&
         GetOverlappedResult(pipe, &operation, &transferred, FALSE)))) {
        ResetEvent(operation.hEvent);
        read = ReadFile(pipe, &value, sizeof(value), &transferred, &operation) ||
            (GetLastError() == ERROR_IO_PENDING && WaitForSingleObject(operation.hEvent, 3000) == WAIT_OBJECT_0 &&
             GetOverlappedResult(pipe, &operation, &transferred, FALSE));
    }
    const bool ok = read && transferred == sizeof(value) && value == 0x1234ABCD;
    std::fprintf(report, "PIPE %s client=%lu listen=%lu value=%08lx\n", ok ? "PASS" : "FAIL", status, listen_status, value);
    std::fclose(report);
    if (started) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    CancelIo(pipe);
    CloseHandle(pipe);
    CloseHandle(operation.hEvent);
    return ok ? 0 : 1;
}
