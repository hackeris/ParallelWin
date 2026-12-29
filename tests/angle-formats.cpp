// Probe the D3D11 backend used by an installed ARM64 browser's ANGLE libraries.
// Pass the absolute directory containing libEGL.dll and libGLESv2.dll.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>

#include <array>
#include <cstdio>
#include <string>

namespace {
using Display = void*;
using Config = void*;
using Surface = void*;
using Context = void*;
using Bool = unsigned;
using GetProc = PROC (WINAPI*)(const char*);
using Platform = Display (WINAPI*)(unsigned, void*, const int*);
using Initialize = Bool (WINAPI*)(Display, int*, int*);
using Choose = Bool (WINAPI*)(Display, const int*, Config*, int, int*);
using Pbuffer = Surface (WINAPI*)(Display, Config, const int*);
using Create = Context (WINAPI*)(Display, Config, Context, const int*);
using Current = Bool (WINAPI*)(Display, Surface, Surface, Context);
using String = const char* (WINAPI*)(unsigned);
using InternalFormat = void (WINAPI*)(unsigned, unsigned, unsigned, int, int*);
using Error = unsigned (WINAPI*)();
using Terminate = Bool (WINAPI*)(Display);

bool check_d3d() {
    ID3D11Device* device = nullptr;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1,
                                         D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr)) {
        std::printf("D3D11CreateDevice failed %#lx\n", hr);
        return false;
    }
    for (int f : {27, 28, 29, 30, 31, 32, 45, 87, 91}) {
        UINT support = 0;
        HRESULT status = device->CheckFormatSupport(DXGI_FORMAT(f), &support);
        std::printf("DXGI %d hr=%#lx flags=%08x MSAA=", f, status, support);
        for (int n : {1, 2, 4, 8}) {
            UINT levels = 0;
            status = device->CheckMultisampleQualityLevels(DXGI_FORMAT(f), n, &levels);
            std::printf(" %dx:%d", n, FAILED(status) ? -1 : int(levels));
        }
        std::puts("");
    }
    device->Release();
    return true;
}

template<typename Fn>
Fn entry(HMODULE module, const char* name) {
    return reinterpret_cast<Fn>(GetProcAddress(module, name));
}
}

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 2 || !check_d3d()) return 1;
    const std::wstring dir = argv[1];
    auto load = [&](const wchar_t* dll) {
        return LoadLibraryExW((dir + L"\\" + dll).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    };
    auto gles = load(L"libGLESv2.dll");
    auto egl = load(L"libEGL.dll");
    if (!egl || !gles) {
        std::printf("Cannot load ANGLE libraries, error %lu\n", GetLastError());
        return 2;
    }
    auto get = entry<GetProc>(egl, "eglGetProcAddress");
    auto init = entry<Initialize>(egl, "eglInitialize");
    auto choose = entry<Choose>(egl, "eglChooseConfig");
    auto pbuffer = entry<Pbuffer>(egl, "eglCreatePbufferSurface");
    auto create = entry<Create>(egl, "eglCreateContext");
    auto current = entry<Current>(egl, "eglMakeCurrent");
    auto terminate = entry<Terminate>(egl, "eglTerminate");
    auto text = entry<String>(gles, "glGetString");
    auto query = entry<InternalFormat>(gles, "glGetInternalformativ");
    auto error = entry<Error>(gles, "glGetError");
    if (!get || !init || !choose || !pbuffer || !create || !current || !terminate || !text || !query || !error)
        return 3;
    auto platform = reinterpret_cast<Platform>(get("eglGetPlatformDisplayEXT"));
    if (!platform) return 4;
    constexpr int none = 0x3038;
    constexpr int attrs[] = {0x3203, 0x3208, none}; // EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE
    Display display = platform(0x3202, nullptr, attrs);
    if (!display || !init(display, nullptr, nullptr)) return 5;
    constexpr int config_attrs[] = {0x3033, 1, 0x3040, 0x40, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, none};
    Config config = nullptr;
    int count = 0;
    if (!choose(display, config_attrs, &config, 1, &count) || count < 1) return 6;
    constexpr int size[] = {0x3057, 32, 0x3056, 32, none};
    constexpr int version[] = {0x3098, 3, none};
    Context context = create(display, config, nullptr, version);
    Surface surface = pbuffer(display, config, size);
    if (!surface || !context || !current(display, surface, surface, context)) return 7;
    std::printf("%s, %s\n", text(0x1f01), text(0x1f02));
    bool rgba = false;
    for (unsigned format : {0x8058, 0x93a1, 0x8c43, 0x88f0}) {
        int n = 0;
        std::array<int, 16> values{};
        query(0x8d41, format, 0x9380, 1, &n); // GL_RENDERBUFFER, GL_NUM_SAMPLE_COUNTS
        if (n > 0) query(0x8d41, format, 0x80a9, int(values.size()), values.data());
        unsigned status = error();
        std::printf("GL %#x status=%#x count=%d samples=", format, status, n);
        for (int i = 0; i < n && i < int(values.size()); ++i) std::printf(" %d", values[i]);
        std::puts("");
        if (format == 0x8058) rgba = !status && n > 0;
    }
    current(display, nullptr, nullptr, nullptr);
    terminate(display);
    std::puts(rgba ? "ANGLE_RGBA8_OK" : "ANGLE_RGBA8_MISSING");
    return rgba ? 0 : 8;
}
