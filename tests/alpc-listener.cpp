// Listener shutdown after a request has been taken but before a reply.
// Every call has a deadline so a missed wake can be reported by the test.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <cstdio>
#include <cwchar>
#include <string>

struct PortAttributes {
    ULONG flags{};
    SECURITY_QUALITY_OF_SERVICE qos{sizeof(SECURITY_QUALITY_OF_SERVICE), SecurityIdentification, 0, 0};
    SIZE_T maxMessage = 256, limits[5]{};
    ULONG types{};
};
struct Message {
    USHORT bytes{}, length = sizeof(Message), type{}, offset{};
    HANDLE pid{}, tid{};
    ULONG id{};
    ULONG_PTR view{};
};
extern "C" {
NTSTATUS NTAPI NtAlpcCreatePort(HANDLE*, OBJECT_ATTRIBUTES*, PortAttributes*);
NTSTATUS NTAPI NtAlpcConnectPort(HANDLE*, UNICODE_STRING*, OBJECT_ATTRIBUTES*, PortAttributes*, ULONG,
    void*, Message*, SIZE_T*, void*, void*, LARGE_INTEGER*);
NTSTATUS NTAPI NtAlpcAcceptConnectPort(HANDLE*, HANDLE, ULONG, OBJECT_ATTRIBUTES*, PortAttributes*,
    void*, Message*, void*, BOOLEAN);
NTSTATUS NTAPI NtAlpcSendWaitReceivePort(HANDLE, ULONG, Message*, void*, Message*, SIZE_T*, void*, LARGE_INTEGER*);
}

namespace {
constexpr ULONG sync = 0x20000;
constexpr LONG refused = LONG(0xc0000041);
constexpr LONG disconnected = LONG(0xc0000037);
struct Call {
    UNICODE_STRING name{};
    NTSTATUS status{};
    HANDLE client{};
    bool asynchronous{};
};

DWORD WINAPI openClient(void* data)
{
    auto& call = *static_cast<Call*>(data);
    PortAttributes attr;
    Message msg;
    SIZE_T size = sizeof(msg);
    LARGE_INTEGER limit{};
    limit.QuadPart = -30000000;
    call.status = NtAlpcConnectPort(&call.client, &call.name, nullptr, &attr, call.asynchronous ? 0 : sync,
                                    nullptr, &msg, &size, nullptr, nullptr, &limit);
    if (!call.status && call.asynchronous) {
        size = sizeof(msg);
        call.status = NtAlpcSendWaitReceivePort(call.client, 0, nullptr, nullptr, &msg, &size, nullptr, &limit);
    }
    return 0;
}

enum class Action { Accept, Refuse, Close, AsyncClose };
bool check(Action action)
{
    std::wstring name = L"\\RPC Control\\PWTestListener" + std::to_wstring(GetCurrentProcessId())
                      + L"-" + std::to_wstring(static_cast<int>(action));
    Call call;
    call.asynchronous = action == Action::AsyncClose;
    RtlInitUnicodeString(&call.name, name.c_str());
    OBJECT_ATTRIBUTES oa{};
    InitializeObjectAttributes(&oa, &call.name, 0, nullptr, nullptr);
    PortAttributes attr;
    HANDLE listener{}, server{};
    auto status = NtAlpcCreatePort(&listener, &oa, &attr);
    if (status) {
        std::printf("create=%08lx\n", status);
        return false;
    }
    HANDLE thread = CreateThread(nullptr, 0, openClient, &call, 0, nullptr);
    if (!thread) {
        CloseHandle(listener);
        return false;
    }
    Message msg;
    SIZE_T size = sizeof(msg);
    LARGE_INTEGER limit{};
    limit.QuadPart = -30000000;
    status = NtAlpcSendWaitReceivePort(listener, 0, nullptr, nullptr, &msg, &size, nullptr, &limit);
    if (!status && (action == Action::Refuse || action == Action::Accept))
        status = NtAlpcAcceptConnectPort(&server, listener, 0, nullptr, &attr, nullptr, &msg, nullptr, action == Action::Accept);
    const auto start = GetTickCount64();
    CloseHandle(listener);
    if (WaitForSingleObject(thread, 6000) != WAIT_OBJECT_0) ExitProcess(2);
    const auto elapsed = GetTickCount64() - start;
    const bool ok = !status && (action == Action::Accept ? (call.status == 0 && call.client) :
        (call.asynchronous ? !!call.client : !call.client) && (call.status == refused || call.status == disconnected));
    std::printf("action=%d port=%08lx client=%08lx elapsed=%llu %s\n", static_cast<int>(action),
                status, call.status, elapsed, ok ? "ok" : "failed");
    if (server) CloseHandle(server);
    if (call.client) CloseHandle(call.client);
    CloseHandle(thread);
    return ok;
}
}

int main()
{
    bool ok = check(Action::Accept);
    ok &= check(Action::Refuse);
    ok &= check(Action::Close);
    ok &= check(Action::AsyncClose);
    if (ok) std::puts("ALPC_LISTENER_OK");
    return ok ? 0 : 1;
}
