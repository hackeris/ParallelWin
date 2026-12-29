// Build with Zig for x86_64-windows-gnu.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#if !defined(__x86_64__)
#error This test must run as an x64 Windows program
#endif

namespace {
constexpr std::uint64_t iterations = 100000;
constexpr std::uint64_t seed = 0x4b80794297ebd514;

// Keep a single x64 MOV at each site. A misaligned C++ uint64_t dereference
// would be undefined, and an optimizer could fold a loop of identical loads.
[[gnu::noinline]] std::uint64_t loads(const unsigned char* address)
{
    auto count = iterations;
    std::uint64_t sum;
    asm volatile(
        "xor %[sum], %[sum]\n"
        "1: movq (%[address]), %%rdx\n"
        "addq %%rdx, %[sum]\n"
        "dec %[count]\n"
        "jnz 1b"
        : [sum] "=&r"(sum), [count] "+&r"(count)
        : [address] "r"(address)
        : "rdx", "cc", "memory");
    return sum;
}

[[gnu::noinline]] void stores(unsigned char* address, std::uint64_t value)
{
    auto count = iterations;
    asm volatile(
        "1: movq %[value], (%[address])\n"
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
    const DWORD offsets[]{64, 77, page - 3, 64};
    bool passed = true;
    for (DWORD offset : offsets) {
        auto* address = region + offset;
        for (unsigned pass = 0; pass < 2; ++pass) {
            const auto value = seed + offset + pass;
            std::memset(address - 1, 0xA5, 10);
            LARGE_INTEGER begin{}, stored{}, loaded{};
            QueryPerformanceCounter(&begin);
            stores(address, value);
            QueryPerformanceCounter(&stored);
            const auto sum = loads(address);
            QueryPerformanceCounter(&loaded);
            std::uint64_t result;
            std::memcpy(&result, address, sizeof(result));
            const bool valid = result == value + iterations - 1 && sum == result * iterations &&
                               address[-1] == 0xA5 && address[8] == 0xA5;
            passed &= valid;
            std::printf("offset=%lu pass=%u store_ns=%.2f load_ns=%.2f result=%s\n",
                        offset, pass + 1, (stored.QuadPart - begin.QuadPart) * scale,
                        (loaded.QuadPart - stored.QuadPart) * scale, valid ? "ok" : "failed");
        }
    }
    VirtualFree(region, 0, MEM_RELEASE);
    return passed ? 0 : 2;
}
