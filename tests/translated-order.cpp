// Build for x86-windows-gnu and x86_64-windows-gnu. Both threads use the
// same load/store sites, switching between aligned, split and page-crossing
// payloads. Only the naturally aligned sequence number synchronizes them.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
using Word = std::uintptr_t;
constexpr unsigned rounds = 16384;
struct alignas(64) Endpoint {
    unsigned sequence;
    unsigned char* payload;
};
Endpoint channels[2];
unsigned page_size;
unsigned failed;
LONG interlocked;

[[gnu::noinline]] void write_word(unsigned char* dest, Word value)
{
    std::memcpy(dest, &value, sizeof(value));
}

[[gnu::noinline]] Word read_word(const unsigned char* src)
{
    Word value;
    std::memcpy(&value, src, sizeof(value));
    return value;
}

[[gnu::noinline]] int signed_half(const unsigned char* src)
{
    std::int16_t value;
    std::memcpy(&value, src, sizeof(value));
    return value;
}

bool await(Endpoint& channel, unsigned sequence)
{
    unsigned spin = 0;
    while (__atomic_load_n(&channel.sequence, __ATOMIC_ACQUIRE) != sequence) {
        if (__atomic_load_n(&failed, __ATOMIC_RELAXED)) return false;
        if ((++spin & 0xfff) == 0) SwitchToThread();
        else YieldProcessor();
    }
    return true;
}

DWORD WINAPI run(void* arg)
{
    const auto id = static_cast<unsigned>(reinterpret_cast<Word>(arg));
    auto& own = channels[id];
    auto& peer = channels[id ^ 1];
    const unsigned offsets[]{15, 64, 1, page_size - 1, 63, page_size - 3, 13, 128};
    constexpr auto seed = static_cast<Word>(0x95db6d4b6f14fb59ULL);
    for (unsigned i = 1; i <= rounds; ++i) {
        const auto offset = offsets[(i >> 5) % 8];
        const Word value = seed * i;
        auto* dest = own.payload + offset;
        auto* src = peer.payload + offset;
        if (!await(own, 2 * i - 2)) return 1;
        dest[-1] = 0x7b;
        dest[sizeof(Word)] = 0xda;
        write_word(dest, value ^ id);
        __atomic_store_n(&own.sequence, 2 * i - 1, __ATOMIC_RELEASE);
        if (!await(peer, 2 * i - 1)) return 1;
        const Word expected = value ^ (id ^ 1);
        if (read_word(src) != expected || signed_half(src) != static_cast<std::int16_t>(expected) ||
            src[-1] != 0x7b || src[sizeof(Word)] != 0xda) {
            __atomic_store_n(&failed, i, __ATOMIC_RELAXED);
            return 2;
        }
        __atomic_store_n(&peer.sequence, 2 * i, __ATOMIC_RELEASE);
        InterlockedIncrement(&interlocked);
    }
    return 0;
}
}

int main()
{
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    page_size = info.dwPageSize;
    if (page_size < 256) return 1;
    for (auto& c : channels) {
        c.payload = static_cast<unsigned char*>(
            VirtualAlloc(nullptr, 2 * page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!c.payload) return 1;
    }
    HANDLE workers[2]{};
    for (Word i = 0; i < 2; ++i) {
        workers[i] = CreateThread(nullptr, 0, run, reinterpret_cast<void*>(i), 0, nullptr);
        if (!workers[i]) return 1;
    }
    if (WaitForMultipleObjects(2, workers, TRUE, 30000) != WAIT_OBJECT_0) {
        std::puts("ORDER FAIL wait");
        return 1;
    }
    bool ok = true;
    for (unsigned i = 0; i < 2; ++i) {
        DWORD status = 0;
        if (!GetExitCodeThread(workers[i], &status) || status || channels[i].sequence != 2 * rounds) ok = false;
        CloseHandle(workers[i]);
        VirtualFree(channels[i].payload, 0, MEM_RELEASE);
    }
    ok &= failed == 0 && interlocked == 2 * rounds;
    std::printf("ORDER %s bits=%u turns=%ld first_error=%u\n", ok ? "OK" : "FAIL", unsigned(8 * sizeof(Word)),
                interlocked, failed);
    return ok ? 0 : 2;
}
