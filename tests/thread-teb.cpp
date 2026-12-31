// Verify aligned reads from a live thread's own NT_TIB, including the calling
// thread and a peer in the same process. No offsets into private TEB fields.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
using QueryThread = LONG(WINAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
constexpr ULONG atomic_info = 58;
struct Request {
    void* value;
    ULONG offset;
    ULONG bytes;
};
struct Peer {
    HANDLE ready;
    HANDLE quit;
    const void* teb;
};
DWORD WINAPI wait_here(void* p) {
    auto& peer = *static_cast<Peer*>(p);
    peer.teb = NtCurrentTeb();
    SetEvent(peer.ready);
    return WaitForSingleObject(peer.quit, 15000) == WAIT_OBJECT_0 ? 0 : 1;
}
bool verify(QueryThread query, HANDLE thread, const void* teb, ULONG info) {
    bool ok = true;
    for (ULONG n = 1; n <= sizeof(teb); n *= 2) {
        // Check the high bytes as well; the low bits of a pointer are typically zero.
        for (ULONG i = 0; i < sizeof(teb); i += n) {
            unsigned char out[16];
            std::memset(out, 0xa5, sizeof(out));
            Request r{out, ULONG(offsetof(NT_TIB, Self) + i), n};
            ULONG returned = 0;
            auto status = query(thread, info, &r, sizeof(r), &returned);
            auto expected = reinterpret_cast<const unsigned char*>(&teb);
            if (status || returned != sizeof(r) || std::memcmp(out, expected + i, n) || out[n] != 0xa5) {
                std::printf("info=%lu width=%lu offset=%lu status=%08lx returned=%lu\n", info, n, i, ULONG(status), returned);
                ok = false;
                break;
            }
        }
    }
    return ok;
}
bool rejects(QueryThread query, HANDLE thread, ULONG offset, ULONG n, ULONG len, ULONG expected = 0xc000000d) {
    uint64_t value = UINT64_MAX;
    Request r{&value, offset, n};
    LONG status = query(thread, atomic_info, &r, len, nullptr);
    if (ULONG(status) == expected && value == UINT64_MAX) return true;
    std::printf("expected=%08lx status=%08lx bytes=%lu len=%lu\n", expected, ULONG(status), n, len);
    return false;
}
}  // namespace

int main() {
    auto query = reinterpret_cast<QueryThread>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    if (!query) return 1;
    Peer peer{CreateEventW(nullptr, FALSE, FALSE, nullptr), CreateEventW(nullptr, FALSE, FALSE, nullptr), nullptr};
    if (!peer.ready || !peer.quit) return 2;
    DWORD id = 0;
    auto worker = CreateThread(nullptr, 0, wait_here, &peer, 0, &id);
    if (!worker || WaitForSingleObject(peer.ready, 15000) != WAIT_OBJECT_0) return 2;
    bool ok = true;
    constexpr ULONG ordinary_info = 26;
    for (ULONG info : {ordinary_info, atomic_info}) {
        ok &= verify(query, GetCurrentThread(), NtCurrentTeb(), info);
        ok &= verify(query, worker, peer.teb, info);
    }
    constexpr ULONG at = offsetof(NT_TIB, Self);
    ok &= rejects(query, worker, at, 0, sizeof(Request));
    ok &= rejects(query, worker, at, 3, sizeof(Request));
    ok &= rejects(query, worker, at + 1, 2, sizeof(Request));
    ok &= rejects(query, worker, 0x10000, 4, sizeof(Request));
    ok &= rejects(query, worker, at, 4, sizeof(Request) - 1, 0xc0000004);
    auto limited = OpenThread(THREAD_QUERY_INFORMATION, FALSE, id);
    ok &= limited && rejects(query, limited, at, 4, sizeof(Request), 0xc0000022);
    if (limited) CloseHandle(limited);
    SetEvent(peer.quit);
    DWORD exitCode = 1;
    ok &= WaitForSingleObject(worker, 15000) == WAIT_OBJECT_0 && GetExitCodeThread(worker, &exitCode) && exitCode == 0;
    CloseHandle(worker);
    CloseHandle(peer.ready);
    CloseHandle(peer.quit);
    std::puts(ok ? "ATOMIC_TEB_OK" : "ATOMIC_TEB_FAIL");
    return ok ? 0 : 3;
}
