// Measure PE reads through ReadFile and compare fresh guest pages with reused pages.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

int main()
{
    if (!std::freopen("C:\\PeIoProbe.txt", "w", stdout)) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const HANDLE dll = CreateFileW(L"C:\\Windows\\System32\\shell32.dll", GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER size{};
    if (dll == INVALID_HANDLE_VALUE || !GetFileSizeEx(dll, &size) || size.QuadPart < (8 << 20)) return 3;
    constexpr DWORD bytes = 8 << 20;
    auto* warm = static_cast<unsigned char*>(VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!warm) return 4;
    const auto read = [&](void* dest) {
        LARGE_INTEGER begin{};
        DWORD seen = 0;
        return SetFilePointerEx(dll, begin, nullptr, FILE_BEGIN) &&
               ReadFile(dll, dest, bytes, &seen, nullptr) && seen == bytes;
    };
    if (!read(warm)) return 5;
    auto* cached = static_cast<unsigned char*>(VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!cached) return 6;
    std::memcpy(cached, warm, bytes);
    constexpr std::array methods{"read_fresh", "read_reused", "touch_and_read", "copy_fresh", "copy_reused"};
    std::array<std::array<double, 9>, methods.size()> samples{};
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    for (size_t turn = 0; turn < samples.front().size(); ++turn) {
        for (size_t i = 0; i < methods.size(); ++i) {
            const size_t method = (turn + i) % methods.size();
            const bool reused = method == 1 || method == 4;
            auto* memory = reused ? cached : static_cast<unsigned char*>(
                VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            if (!memory) return 7;
            LARGE_INTEGER start{}, end{};
            QueryPerformanceCounter(&start);
            if (method == 2)
                for (DWORD offset = 0; offset < bytes; offset += 4096)
                    static_cast<volatile unsigned char*>(memory)[offset] = 0;
            if (method <= 2) {
                if (!read(memory)) return 8;
            } else {
                std::memcpy(memory, warm, bytes);
            }
            QueryPerformanceCounter(&end);
            if (std::memcmp(memory, warm, bytes) != 0) return 9;
            samples[method][turn] = 1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart;
            if (!reused) VirtualFree(memory, 0, MEM_RELEASE);
        }
    }
    for (size_t i = 0; i < methods.size(); ++i) {
        auto& elapsed = samples[i];
        std::sort(elapsed.begin(), elapsed.end());
        std::printf("PE_IO %s 8 MiB median=%.3f ms [%.3f, %.3f]\n", methods[i], elapsed[4], elapsed.front(), elapsed.back());
    }
    std::puts("PE_IO PASS");
}
