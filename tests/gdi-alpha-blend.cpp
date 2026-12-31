// Compare GDI AlphaBlend pixels against the scalar formula, then time a full-size blend.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>

namespace {
struct Surface {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    uint32_t* pixels = nullptr;

    Surface(int width, int height)
    {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        void* data = nullptr;
        if (dc) bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        if (bitmap) previous = SelectObject(dc, bitmap);
        pixels = static_cast<uint32_t*>(data);
    }

    ~Surface()
    {
        if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }

    bool ok() const { return pixels && previous && previous != HGDI_ERROR; }
};

uint32_t blend(uint32_t s, uint32_t d, unsigned scale, bool per_pixel)
{
    const unsigned a = per_pixel ? (s >> 24) * scale / 255 : scale;
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const unsigned scaled = ((s >> shift) & 255) * scale / 255;
        const unsigned background = (((d >> shift) & 255) * (255 - a) + 127) / 255;
        result |= std::min(scaled + background, 255u) << shift;
    }
    return result;
}

uint32_t premultiply(uint32_t p)
{
    const unsigned alpha = p >> 24;
    uint32_t result = p & 0xff000000;
    for (unsigned shift = 0; shift < 24; shift += 8)
        result |= (((p >> shift) & 255) * alpha / 255) << shift;
    return result;
}

bool verify(bool scaled)
{
    constexpr int width = 59, height = 29;
    constexpr int left = 5, top = 3, right = 54, bottom = 27;
    const int draw_width = scaled ? 47 : width;
    const int draw_height = scaled ? 23 : height;
    Surface source(width, height), dest(width, height);
    if (!source.ok() || !dest.ok() || IntersectClipRect(dest.dc, left, top, right, bottom) == ERROR)
        return false;
    std::mt19937 random(37);
    for (const bool per_pixel : {false, true}) {
        for (const uint8_t scale : {0, 1, 63, 127, 128, 254, 255}) {
            uint32_t initial[width * height];
            for (int i = 0; i < width * height; ++i) {
                const uint32_t p = random();
                source.pixels[i] = per_pixel ? premultiply(p) : p;
                dest.pixels[i] = initial[i] = random();
            }
            const BLENDFUNCTION function{AC_SRC_OVER, 0, scale, static_cast<BYTE>(per_pixel ? AC_SRC_ALPHA : 0)};
            if (!AlphaBlend(dest.dc, 0, 0, draw_width, draw_height, source.dc, 0, 0, width, height, function) || !GdiFlush())
                return false;
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const int at = y * width + x;
                    const bool covered = x >= left && x < std::min(right, draw_width) &&
                                         y >= top && y < std::min(bottom, draw_height);
                    const int sample = y * height / draw_height * width + x * width / draw_width;
                    const uint32_t expected = covered
                        ? blend(source.pixels[sample], initial[at], scale, per_pixel)
                        : initial[at];
                    if (dest.pixels[at] != expected) {
                        std::printf("GDI_ALPHA mismatch at %d,%d scaled=%d alpha=%d constant=%u expected=%08x actual=%08x\n",
                                    x, y, scaled, per_pixel, scale, expected, dest.pixels[at]);
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

bool benchmark()
{
    constexpr int width = 800, height = 520, iterations = 32;
    Surface source(width, height), dest(width, height);
    if (!source.ok() || !dest.ok()) return false;
    std::mt19937 random(56);
    for (int i = 0; i < width * height; ++i) {
        source.pixels[i] = premultiply(random());
        dest.pixels[i] = random();
    }
    const BLENDFUNCTION function{AC_SRC_OVER, 0, 233, AC_SRC_ALPHA};
    LARGE_INTEGER frequency{}, start{}, end{};
    QueryPerformanceFrequency(&frequency);
    for (int run = 0; run < 5; ++run) {
        QueryPerformanceCounter(&start);
        for (int i = 0; i < iterations; ++i)
            if (!AlphaBlend(dest.dc, 0, 0, width, height, source.dc, 0, 0, width, height, function))
                return false;
        if (!GdiFlush()) return false;
        QueryPerformanceCounter(&end);
        std::printf("GDI_ALPHA %d calls in %.3f ms\n", iterations,
                    1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart);
    }
    return true;
}
}

int main()
{
    if (!std::freopen("C:\\GdiAlphaBlendProbe.txt", "w", stdout)) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!verify(false) || !verify(true) || !benchmark()) return 1;
    std::puts("GDI_ALPHA PASS");
}
