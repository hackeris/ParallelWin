// Exercise the nine-grid drawing used by uxtheme and check the pixels returned by GetDIBits.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using Pixel = std::uint32_t;
constexpr int width = 1023;
constexpr int height = 384;
constexpr Pixel background = 0xBD283D71;

BITMAPINFO bitmap_info(int rows) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = rows;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

Pixel blend(Pixel source, Pixel dest) {
    const auto inverse = 255 - (source >> 24);
    Pixel output = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const auto front = (source >> shift) & 255u;
        const auto back = ((dest >> shift) & 255u) * inverse;
        output |= std::min(255u, front + (back + 127) / 255) << shift;
    }
    return output;
}

int main() {
    if (!std::freopen("C:\\GdiTheme.txt", "w", stdout)) return 1;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    auto draw = reinterpret_cast<BOOL (WINAPI*)(HDC, DWORD, const void*)>(
        GetProcAddress(LoadLibraryW(L"win32u.dll"), "NtGdiDrawStream"));
    HDC dc = CreateCompatibleDC(nullptr);
    auto info = bitmap_info(-height);
    void* source_bits = nullptr;
    void* dest_bits = nullptr;
    HBITMAP source = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &source_bits, nullptr, 0);
    HBITMAP dest = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &dest_bits, nullptr, 0);
    if (!draw || !dc || !source || !dest || !source_bits || !dest_bits) return 2;
    auto* input = static_cast<Pixel*>(source_bits);
    auto* output = static_cast<Pixel*>(dest_bits);
    for (size_t i = 0; i < size_t(width) * height; ++i)
        input[i] = static_cast<Pixel>(i) * 0x13579ABDu;

    std::vector<Pixel> readback(width * height);
    for (int rows : {-height, height}) {
        auto request = bitmap_info(rows);
        if (GetDIBits(dc, source, 0, height, readback.data(), &request, DIB_RGB_COLORS) != height) return 3;
        for (int y = 0; y < height; ++y) {
            const int source_y = rows < 0 ? y : height - y - 1;
            if (std::memcmp(&readback[y * width], &input[source_y * width], width * sizeof(Pixel)) != 0) return 4;
        }
    }
    constexpr int first_scan = 2;
    constexpr int scans = 3;
    for (int requested_width : {width - 7, width + 3}) {
        auto partial = bitmap_info(height);
        partial.bmiHeader.biWidth = requested_width;
        std::fill_n(readback.data(), requested_width * scans, 0xFFFFFFFF);
        if (GetDIBits(dc, source, first_scan, scans, readback.data(), &partial, DIB_RGB_COLORS) != scans) {
            std::printf("GDI_THEME FAIL partial GetDIBits width=%d\n", requested_width);
            return 9;
        }
        for (int scan = 0; scan < scans; ++scan)
            for (int x = 0; x < requested_width; ++x) {
                const int y = height - 1 - first_scan - scan;
                const Pixel expected = x < width ? input[y * width + x] : 0;
                if (readback[scan * requested_width + x] != expected) {
                    std::printf("GDI_THEME FAIL partial GetDIBits width=%d scan=%d x=%d\n", requested_width, scan, x);
                    return 10;
                }
            }
    }

    HGDIOBJ old = SelectObject(dc, dest);
    if (!old || !IntersectClipRect(dc, 3, 0, width - 2, height - 5)) return 5;
    const auto handle = [](auto object) { return static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(object)); };
    const std::array<DWORD, 24> stream{
        0x44727753, 0, handle(dc), 0, 0, width, height, 1, handle(source),
        9, 5, 1, width - 1, height - 1, 0, 0, width, height,
        4, 0, 0, 0, 0, 0,
    };
    constexpr DWORD bytes = sizeof(stream);
    std::fill_n(output, width * height, background);
    if (!draw(dc, bytes, stream.data())) return 6;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const auto i = y * width + x;
            const Pixel expected = x >= 5 && x < width - 2 && y >= 1 && y < height - 5
                                   ? blend(input[i], background) : background;
            if (output[i] != expected) {
                std::printf("GDI_THEME FAIL at %d,%d %08x != %08x\n", x, y, output[i], expected);
                return 7;
            }
        }

    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    std::array<double, 7> samples{};
    for (double& sample : samples) {
        LARGE_INTEGER start{}, end{};
        QueryPerformanceCounter(&start);
        for (int i = 0; i < 64; ++i)
            if (!draw(dc, bytes, stream.data())) return 8;
        QueryPerformanceCounter(&end);
        sample = 1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart;
    }
    std::sort(samples.begin(), samples.end());
    std::printf("GDI_THEME 64 draws median=%.3f ms [%.3f, %.3f]\n", samples[3], samples.front(), samples.back());
    SelectObject(dc, old);
    DeleteObject(dest);
    DeleteObject(source);
    DeleteDC(dc);
    std::puts("GDI_THEME PASS");
}
