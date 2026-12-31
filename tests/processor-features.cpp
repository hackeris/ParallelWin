// SystemProcessorFeaturesBitMapInformation with both short and full buffers.
// The native Windows CPU view must agree with the legacy shared-data bytes.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <cstdint>
#include <cstdio>

int main()
{
    using Query = LONG(NTAPI*)(ULONG, void*, ULONG, ULONG*);
    const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (!query) return 1;
    std::array<std::uint64_t, 3> result = {0, 0, 0x123456789abcdef0ULL};
    const auto original = result;
    ULONG length{};
    constexpr ULONG infoClass = 250, size = 16;
    LONG status = query(infoClass, result.data(), size - 1, &length);
    std::printf("short=%08lx bytes=%lu\n", static_cast<ULONG>(status), length);
    const bool short_ok = static_cast<ULONG>(status) == 0xc0000004u && length == size && result == original;
    status = query(infoClass, result.data(), size, &length);
    std::printf("full=%08lx bytes=%lu flags=%016llx:%016llx\n",
                static_cast<ULONG>(status), length, result[1], result[0]);
    if (!short_ok) return 2;
    if (status || length != size || result[2] != original[2]) return 3;
    const auto* shared = reinterpret_cast<const volatile BYTE*>(0x7ffe0274);
    for (unsigned i = 0; i < 64; ++i) {
        const bool present = (result[0] >> i) & 1;
        if (present != (shared[i] != 0)) return 4;
    }
    for (unsigned i = 64; i < 72; ++i) if (shared[i] != 0) return 5;
#ifdef _M_ARM64
    for (unsigned i : {2u, 18u, 19u, 23u, 24u, 30u, 31u, 34u, 43u, 44u, 45u}) {
        const bool present = (result[0] >> i) & 1;
        if (present != (IsProcessorFeaturePresent(i) != FALSE)) return 6;
    }
#endif
    std::puts("PROCESSOR_FEATURES_OK");
    return 0;
}
