// Run a closed Office application and observe its own windows. The drive,
// licensing and Office configuration are the same as for a normal launch.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string>

namespace {
struct Application {
    const wchar_t* exe;
    const wchar_t* frame;
};

constexpr Application applications[] = {
    {L"POWERPNT.EXE", L"PPTFrameClass"},
    {L"WINWORD.EXE", L"OpusApp"},
    {L"EXCEL.EXE", L"XLMAIN"}
};

bool hasClass(HWND window, const wchar_t* expected)
{
    wchar_t name[32];
    return GetClassNameW(window, name, 32) && !std::wcscmp(name, expected);
}

struct Observation {
    DWORD pid;
    const wchar_t* frameClass;
    HWND frame = nullptr;
    HWND modal = nullptr;
};

BOOL CALLBACK observe(HWND window, LPARAM state)
{
    auto& observation = *reinterpret_cast<Observation*>(state);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != observation.pid || !IsWindowVisible(window)) return TRUE;
    if (hasClass(window, observation.frameClass)) {
        observation.frame = window;
    } else if (IsWindowEnabled(window)) {
        const HWND owner = GetAncestor(window, GA_ROOTOWNER);
        if (owner && owner != window && !IsWindowEnabled(owner) && hasClass(owner, observation.frameClass))
            observation.modal = window;
    }
    return TRUE;
}

int observeStartup(HANDLE process, DWORD pid, const Application& app)
{
    const auto start = GetTickCount64();
    ULONGLONG enabledSince = 0;
    HWND lastFrame = nullptr, lastModal = nullptr;
    while (GetTickCount64() - start < 90000) {
        const DWORD wait = WaitForSingleObject(process, 200);
        if (wait == WAIT_OBJECT_0) {
            DWORD status = 0;
            GetExitCodeProcess(process, &status);
            std::printf("Office exited before startup could be verified (0x%08lx)\n", status);
            return 2;
        }
        if (wait != WAIT_TIMEOUT) {
            std::printf("Process wait error %lu\n", GetLastError());
            return 2;
        }

        Observation state{pid, app.frame};
        SetLastError(ERROR_SUCCESS);
        if (!EnumWindows(observe, reinterpret_cast<LPARAM>(&state))) {
            std::printf("Window enumeration error %lu\n", GetLastError());
            return 2;
        }
        const auto now = GetTickCount64();
        if (state.modal && state.modal == lastModal) {
            wchar_t name[96]{};
            GetClassNameW(state.modal, name, 96);
            std::printf("OFFICE_STARTUP_MODAL at=%llums class=%ls\n", now - start, name);
            return 1;
        }
        lastModal = state.modal;
        if (!state.frame || !IsWindowEnabled(state.frame)) {
            enabledSince = 0;
        } else if (!enabledSince || state.frame != lastFrame) {
            enabledSince = now;
        } else if (now - enabledSince >= 30000) {
            DWORD_PTR ignored = 0;
            if (SendMessageTimeoutW(state.frame, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &ignored)) {
                std::puts("OFFICE_STARTUP_WINDOW_OK");
                return 0;
            }
            if (!IsWindow(state.frame)) enabledSince = 0;
        }
        lastFrame = state.frame;
    }
    std::puts("Office window did not settle before the deadline");
    return 2;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) {
        std::puts("Usage: OfficeStartup.exe <Office executable path>");
        return 2;
    }
    const std::wstring path = argv[1];
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || path.find(L'"') != std::wstring::npos) return 2;
    for (const auto& app : applications) {
        if (_wcsicmp(path.c_str() + slash + 1, app.exe)) continue;
        auto command = L"\"" + path + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
            std::printf("Office launch error %lu\n", GetLastError());
            return 2;
        }
        CloseHandle(process.hThread);
        const int result = observeStartup(process.hProcess, process.dwProcessId, app);
        CloseHandle(process.hProcess);
        return result;
    }
    std::puts("Expected POWERPNT.EXE, WINWORD.EXE or EXCEL.EXE");
    return 2;
}
