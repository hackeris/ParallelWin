// Exercises anonymous DIB allocation in a fragmented guest address space and checks
// that a DIB backed by a section still shares its pixels at the requested offset.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<void*> ranges;
    for (int i = 0; i < 768; ++i) {
        void* address = VirtualAlloc(nullptr, 64 * 1024, MEM_RESERVE, PAGE_NOACCESS);
        if (!address) return 1;
        ranges.push_back(address);
    }
    for (size_t i = 2; i < ranges.size(); i += 3) {
        if (!VirtualFree(ranges[i], 0, MEM_RELEASE)) return 2;
        ranges[i] = nullptr;
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 256;
    info.bmiHeader.biHeight = -256;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    std::array<double, 7> samples{};
    for (auto& duration : samples) {
        LARGE_INTEGER start{}, end{};
        QueryPerformanceCounter(&start);
        for (int i = 0; i < 360; ++i) {
            void* pixels = nullptr;
            HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
            if (!bitmap || !pixels || *static_cast<DWORD*>(pixels)) return 3;
            *static_cast<DWORD*>(pixels) = 0x00345678;
            if (!DeleteObject(bitmap)) return 4;
        }
        QueryPerformanceCounter(&end);
        duration = 1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart;
        std::printf("DIB 360 create/delete %.3f ms\n", duration);
    }
    std::sort(samples.begin(), samples.end());
    std::printf("DIB median %.3f ms\n", samples[3]);
    info.bmiHeader.biWidth = 64;
    info.bmiHeader.biHeight = -48;
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 128 * 1024, nullptr);
    if (!mapping) return 5;
    void* mapped = MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 64 * 1024, 64 * 1024);
    if (!mapped) return 6;
    void* shared = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &shared, mapping, 64 * 1024);
    if (!bitmap || !shared) return 7;
    *static_cast<DWORD*>(shared) = 0x00345678;
    if (*static_cast<DWORD*>(mapped) != 0x00345678) return 8;
    DeleteObject(bitmap);
    UnmapViewOfFile(mapped);
    CloseHandle(mapping);
    for (void* address : ranges)
        if (address && !VirtualFree(address, 0, MEM_RELEASE)) return 9;
    std::puts("DIB_BENCH_OK");
}
