// Launch an unmodified Microsoft D3D12 sample in the same directory and
// verify its window, independently of the driver's resource readback path.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>

namespace {
struct Sample {
    DWORD pid;
    HWND window = nullptr;
};

BOOL CALLBACK find_window(HWND handle, LPARAM context) {
    auto& sample = *reinterpret_cast<Sample*>(context);
    DWORD pid = 0;
    GetWindowThreadProcessId(handle, &pid);
    RECT client{};
    if (pid != sample.pid || !IsWindowVisible(handle) || !GetClientRect(handle, &client) ||
        client.right < 320 || client.bottom < 180) return TRUE;
    sample.window = handle;
    return FALSE;
}

struct Point {
    int x, y;
    int rgb[3];
};

// Normalized coordinates in thousandths. Check the background as well as
// the interior of the triangle to distinguish a missing draw from a bad clear.
#if defined(TEST_HELLOTEXTURE)
constexpr wchar_t program[] = L"HelloTexture.exe";
// Cell centers on both sides of the 8x8 black and white checkerboard.
constexpr Point points[] = {
    {100, 100, {0, 51, 102}},
    {484, 361, {0, 0, 0}},
    {516, 361, {255, 255, 255}},
    {484, 417, {255, 255, 255}},
    {516, 417, {0, 0, 0}},
    {453, 472, {255, 255, 255}},
    {547, 472, {0, 0, 0}},
    {422, 639, {255, 255, 255}},
    {578, 639, {0, 0, 0}},
};
#elif defined(TEST_HELLOTRIANGLE) || defined(TEST_HELLOFRAMEBUFFERING) || \
      defined(TEST_HELLOCONSTBUFFERS) || defined(TEST_HELLOBUNDLES)
#if defined(TEST_HELLOBUNDLES)
constexpr wchar_t program[] = L"HelloBundles.exe";
#elif defined(TEST_HELLOFRAMEBUFFERING)
constexpr wchar_t program[] = L"HelloFrameBuffering.exe";
#elif defined(TEST_HELLOCONSTBUFFERS)
constexpr wchar_t program[] = L"HelloConstBuffers.exe";
#else
constexpr wchar_t program[] = L"HelloTriangle.exe";
#endif
constexpr Point points[] = {
    {100, 100, {0, 51, 102}},
    {500, 350, {214, 21, 21}},
    {580, 650, {41, 188, 26}},
    {420, 650, {41, 26, 188}},
    {500, 500, {128, 64, 64}},
};
#else
#error Select a sample to verify
#endif

bool inspect(HWND window, bool log, int& shift) {
    RECT bounds{};
    if (!GetClientRect(window, &bounds) || !bounds.right || !bounds.bottom) return false;
    HDC dc = GetDC(window);
    if (!dc) return false;
    bool ok = true;
    shift = 0;
#if defined(TEST_HELLOCONSTBUFFERS)
    // The sample scrolls the triangle horizontally. Infer its center using
    // the green/blue gradient, then check colors relative to that position.
    ok = false;
    const int width = bounds.right;
    for (int x = 0; x < width; x += width / 16 + 1) {
        const auto c = GetPixel(dc, x, bounds.bottom / 2);
        const int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
        if (std::abs(r - 127) > 3 || std::abs(g + b - 128) > 3) continue;
        shift = x - width / 2 - (g - b) * width / (8 * 255);
        ok = std::abs(shift) < width * 3 / 8;
        break;
    }
#endif
    for (const auto& point : points) {
        const int x = point.x * bounds.right / 1000 + (point.y == 100 ? 0 : shift);
        const int y = point.y * bounds.bottom / 1000;
        COLORREF color = GetPixel(dc, x, y);
        const int rgb[] = {GetRValue(color), GetGValue(color), GetBValue(color)};
        if (log) std::printf("pixel (%d,%d) rgb=%d,%d,%d\n", x, y, rgb[0], rgb[1], rgb[2]);
        for (int i = 0; i < 3; ++i) ok &= std::abs(rgb[i] - point.rgb[i]) <= 5;
    }
    ReleaseDC(window, dc);
    return ok;
}
} // namespace

int main() {
    SetProcessDPIAware();
    wchar_t path[MAX_PATH];
    const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return 2;
    auto* filename = std::wcsrchr(path, L'\\');
    if (!filename || filename - path + 1 + sizeof(program) / sizeof(wchar_t) > MAX_PATH) return 2;
    std::wcscpy(filename + 1, program);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        std::printf("CreateProcess failed with %lu\n", GetLastError());
        return 2;
    }
    CloseHandle(process.hThread);
    Sample sample{process.dwProcessId};
    const auto start = GetTickCount64();
    bool ok = false;
    unsigned matching = 0;
    int shift = 0;
#if defined(TEST_HELLOCONSTBUFFERS)
    int first = 0;
#endif
    while (GetTickCount64() - start < 15000 && WaitForSingleObject(process.hProcess, 25) == WAIT_TIMEOUT) {
        if (!sample.window) EnumWindows(find_window, reinterpret_cast<LPARAM>(&sample));
        // Require a stable window across repeated presents, then ask the
        // application to drain its work and exit through its normal message loop.
        bool matches = sample.window && inspect(sample.window, false, shift);
#if defined(TEST_HELLOCONSTBUFFERS)
        // A single correct frame cannot establish visibility of later CPU
        // writes to the persistently mapped constant buffer.
        if (!matches) continue;
        if (!matching || shift < first) first = shift;
        if (++matching < 10 || shift - first < 64) continue;
        std::printf("dynamic offset moved from %d to %d px\n", first, shift);
#else
        matching = matches ? matching + 1 : 0;
        if (matching < 10) continue;
#endif
        ok = true;
        break;
    }
    if (sample.window) {
        ok &= inspect(sample.window, true, shift);
        DWORD owner = 0;
        GetWindowThreadProcessId(sample.window, &owner);
        if (owner == sample.pid) PostMessageW(sample.window, WM_CLOSE, 0, 0);
    }
    DWORD status = STILL_ACTIVE;
    const bool exited = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
                        GetExitCodeProcess(process.hProcess, &status) && status == 0;
    CloseHandle(process.hProcess);
    std::printf("%ls rendered=%d exit=%08lx\n", program, int(ok), status);
    std::puts(ok && exited ? "D3D12_HELLO_OK" : "D3D12_HELLO_FAIL");
    return ok && exited ? 0 : 1;
}
