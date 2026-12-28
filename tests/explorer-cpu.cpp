#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>

namespace {

volatile std::uint64_t result;
constexpr unsigned chain_length = 16384;
unsigned chain[chain_length];

__attribute__((noinline)) std::uint64_t arithmetic(std::uint64_t value, unsigned repetitions)
{
    for (unsigned i = 0; i < repetitions; ++i) {
        value ^= value << 13;
        value ^= value >> 7;
        value ^= value << 17;
    }
    return value;
}

__attribute__((noinline)) unsigned dependent_reads(unsigned index, unsigned repetitions)
{
    for (unsigned i = 0; i < repetitions; ++i) index = chain[index];
    return index;
}

} // namespace

int main()
{
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency)) return 1;
    FILE* report = std::fopen("C:\\ExplorerCpu.txt", "wb");
    if (!report) return 2;

    std::uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    std::fprintf(report, "CTR_EL0=%016llx IDC=%llu DIC=%llu L1Ip=%llu\n", (unsigned long long)ctr,
                 (unsigned long long)((ctr >> 28) & 1), (unsigned long long)((ctr >> 29) & 1),
                 (unsigned long long)((ctr >> 14) & 3));

    // The multiplier and increment produce a single cycle over this power-of-two array.
    for (unsigned i = 0; i < chain_length; ++i) chain[i] = (i * 1103515245u + 12345u) % chain_length;
    const auto elapsed_ms = [&](LARGE_INTEGER start, LARGE_INTEGER end) {
        return 1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart;
    };
    for (unsigned run = 0; run < 7; ++run) {
        LARGE_INTEGER begin, end;
        QueryPerformanceCounter(&begin);
        result = arithmetic(begin.QuadPart, 16000000);
        QueryPerformanceCounter(&end);
        const double integer_ms = elapsed_ms(begin, end);
        QueryPerformanceCounter(&begin);
        result = dependent_reads(run + 1, 6000000);
        QueryPerformanceCounter(&end);
        std::fprintf(report, "integer_ms=%.3f dependent_reads_ms=%.3f\n", integer_ms, elapsed_ms(begin, end));
    }
    return std::fclose(report) == 0 ? 0 : 3;
}
