// Build with Zig for x86-windows-gnu and x86_64-windows-gnu.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#if !defined(__x86_64__) && !defined(__i386__)
#error This test must run as an x86 or x64 Windows program
#endif

namespace {
using Word = std::uintptr_t;
constexpr Word iterations = 100000;
constexpr Word seed = static_cast<Word>(0x4b80794297ebd514ULL);

// Keep a single native-width MOV at each site. A misaligned C++ word dereference
// would be undefined, and an optimizer could fold a loop of identical loads.
[[gnu::noinline]] Word loads(const unsigned char* address)
{
    auto count = iterations;
    Word sum, value;
    asm volatile(
        "xor %[sum], %[sum]\n"
        "1: mov (%[address]), %[value]\n"
        "add %[value], %[sum]\n"
        "dec %[count]\n"
        "jnz 1b"
        : [sum] "=&r"(sum), [value] "=&r"(value), [count] "+&r"(count)
        : [address] "r"(address)
        : "cc", "memory");
    return sum;
}

[[gnu::noinline]] void stores(unsigned char* address, Word value)
{
    auto count = iterations;
    asm volatile(
        "1: mov %[value], (%[address])\n"
        "inc %[value]\n"
        "dec %[count]\n"
        "jnz 1b"
        : [value] "+&r"(value), [count] "+&r"(count)
        : [address] "r"(address)
        : "cc", "memory");
}
}

int main()
{
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const DWORD page = system.dwPageSize;
    LARGE_INTEGER frequency{};
    if (page < 128 || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) return 1;
    auto* region = static_cast<unsigned char*>(VirtualAlloc(nullptr, 2ull * page,
                                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!region) return 1;
    const double scale = 1e9 / frequency.QuadPart / iterations;
    // Also reuse both translated sites for aligned accesses after the split ones.
    const DWORD offsets[]{64, 65, 77, page - 3, 64};
    bool passed = true;
    for (DWORD offset : offsets) {
        auto* address = region + offset;
        for (unsigned pass = 0; pass < 2; ++pass) {
            const auto value = seed + offset + pass;
            std::memset(address - 1, 0xA5, sizeof(Word) + 2);
            LARGE_INTEGER begin{}, stored{}, loaded{};
            QueryPerformanceCounter(&begin);
            stores(address, value);
            QueryPerformanceCounter(&stored);
            const auto sum = loads(address);
            QueryPerformanceCounter(&loaded);
            Word result;
            std::memcpy(&result, address, sizeof(result));
            const bool valid = result == value + iterations - 1 && sum == result * iterations &&
                               address[-1] == 0xA5 && address[sizeof(Word)] == 0xA5;
            passed &= valid;
            std::printf("offset=%lu pass=%u store_ns=%.2f load_ns=%.2f result=%s\n",
                        offset, pass + 1, (stored.QuadPart - begin.QuadPart) * scale,
                        (loaded.QuadPart - stored.QuadPart) * scale, valid ? "ok" : "failed");
        }
    }
    VirtualFree(region, 0, MEM_RELEASE);
    return passed ? 0 : 2;
}
