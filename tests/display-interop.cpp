// Check both Windows views of the same virtual SDR output. MinGW does
// not provide Windows.Graphics.Display. Declare the used ABI prefixes.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi1_6.h>
#include <roapi.h>
#include <winstring.h>
#include <wrl/client.h>

#include <cmath>
#include <initializer_list>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace {
struct Point { float x, y; };

struct AdvancedColorInfo : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_CurrentAdvancedColorKind(INT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_RedPrimary(Point*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_GreenPrimary(Point*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_BluePrimary(Point*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_WhitePoint(Point*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxLuminanceInNits(float*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MinLuminanceInNits(float*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxAverageFullFrameLuminanceInNits(float*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SdrWhiteLevelInNits(float*) = 0;
};

struct Handler final : IUnknown {
    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        constexpr GUID typed = {0x9de1c534, 0x6ae1, 0x11e0, {0x84,0xe1,0x18,0xa9,0x05,0xbc,0xc5,0x3f}};
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != typed && iid != __uuidof(IAgileObject)) return E_NOINTERFACE;
        *out = static_cast<IUnknown*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = InterlockedDecrement(&refs);
        if (!count) delete this;
        return count;
    }
    virtual HRESULT STDMETHODCALLTYPE Invoke(IInspectable*, IInspectable*) { return S_OK; }
};

struct DisplayInformation5 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAdvancedColorInfo(AdvancedColorInfo**) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_AdvancedColorInfoChanged(IUnknown*, INT64*) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_AdvancedColorInfoChanged(INT64) = 0;
};

struct DisplayInterop : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetForWindow(HWND, REFIID, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetForMonitor(HMONITOR, REFIID, void**) = 0;
};

#define CHECK(expr) do { \
    HRESULT hr = (expr); \
    if (FAILED(hr)) { std::printf("line %d hr=%08lx\n", __LINE__, hr); return false; } \
} while (0)

bool equal(float a, float b) { return std::fabs(a - b) < 0.00001f; }

bool srgb(const float* red, const float* green, const float* blue, const float* white) {
    return equal(red[0], .64f) && equal(red[1], .33f) &&
           equal(green[0], .30f) && equal(green[1], .60f) &&
           equal(blue[0], .15f) && equal(blue[1], .06f) &&
           equal(white[0], .3127f) && equal(white[1], .329f);
}

bool inspect(DisplayInformation5* info, const DXGI_OUTPUT_DESC1& out) {
    ComPtr<AdvancedColorInfo> color;
    CHECK(info->GetAdvancedColorInfo(&color));
    INT32 kind = -1;
    Point r{}, g{}, b{}, w{};
    float low = 0, high = 0, full = 0, reference = 0;
    CHECK(color->get_CurrentAdvancedColorKind(&kind));
    CHECK(color->get_RedPrimary(&r));
    CHECK(color->get_GreenPrimary(&g));
    CHECK(color->get_BluePrimary(&b));
    CHECK(color->get_WhitePoint(&w));
    CHECK(color->get_MinLuminanceInNits(&low));
    CHECK(color->get_MaxLuminanceInNits(&high));
    CHECK(color->get_MaxAverageFullFrameLuminanceInNits(&full));
    CHECK(color->get_SdrWhiteLevelInNits(&reference));
    std::printf("WinRT kind=%d red=%.6f/%.6f white=%.6f/%.6f nits=%.3f/%.3f/%.3f/%.3f\n",
                int(kind), r.x, r.y, w.x, w.y, low, high, full, reference);
    auto match = [](Point p, const float* v) { return equal(p.x, v[0]) && equal(p.y, v[1]); };
    return !kind && equal(reference, 80.f) &&
           equal(low, out.MinLuminance) && equal(high, out.MaxLuminance) &&
           equal(full, out.MaxFullFrameLuminance) && match(r, out.RedPrimary) &&
           match(g, out.GreenPrimary) && match(b, out.BluePrimary) && match(w, out.WhitePoint);
}

bool check(HWND window) {
    const auto base = LoadLibraryW(L"combase.dll");
    const auto core = LoadLibraryW(L"CoreMessaging.dll");
    if (!base || !core) return false;
#define LOAD(name) auto name = reinterpret_cast<decltype(&::name)>(GetProcAddress(base, #name)); if (!name) return false
    LOAD(RoInitialize);
    LOAD(RoUninitialize);
    LOAD(WindowsCreateString);
    LOAD(WindowsDeleteString);
    LOAD(RoGetActivationFactory);
#undef LOAD
    CHECK(RoInitialize(RO_INIT_SINGLETHREADED));
    struct Apartment {
        decltype(&::RoUninitialize) end;
        ~Apartment() { end(); }
    } apartment{RoUninitialize};
    struct Options { DWORD size; int type, apartment; };
    auto create = reinterpret_cast<HRESULT(WINAPI*)(Options, IUnknown**)>(
        GetProcAddress(core, "CreateDispatcherQueueController"));
    if (!create) return false;
    ComPtr<IUnknown> queue;
    CHECK(create({sizeof(Options), 2, 0}, &queue));

    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutput6> modern;
    DXGI_OUTPUT_DESC1 desc{};
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    CHECK(factory->EnumAdapters1(0, &adapter));
    CHECK(adapter->EnumOutputs(0, &output));
    CHECK(output.As(&modern));
    CHECK(modern->GetDesc1(&desc));
    std::printf("DXGI bpc=%u red=%.6f/%.6f white=%.6f/%.6f nits=%.3f/%.3f/%.3f\n",
                desc.BitsPerColor, desc.RedPrimary[0], desc.RedPrimary[1],
                desc.WhitePoint[0], desc.WhitePoint[1],
                desc.MinLuminance, desc.MaxLuminance, desc.MaxFullFrameLuminance);
    if (!srgb(desc.RedPrimary, desc.GreenPrimary, desc.BluePrimary, desc.WhitePoint) ||
        desc.BitsPerColor != 8 || desc.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ||
        !(desc.MinLuminance >= 0 && desc.MinLuminance < 80 && desc.MaxFullFrameLuminance >= 80 &&
          desc.MaxFullFrameLuminance <= desc.MaxLuminance)) return false;

    constexpr GUID interop = {0x7449121c, 0x382b, 0x4705, {0x8d,0xa7,0xa7,0x95,0xba,0x48,0x20,0x13}};
    constexpr GUID version5 = {0x3a5442dc, 0x2cde, 0x4a8d, {0x80,0xd1,0x21,0xdc,0x5a,0xdc,0xc1,0xaa}};
    constexpr wchar_t name[] = L"Windows.Graphics.Display.DisplayInformation";
    HSTRING id{};
    CHECK(WindowsCreateString(name, ARRAYSIZE(name) - 1, &id));
    ComPtr<DisplayInterop> api;
    auto request = RoGetActivationFactory(id, interop, reinterpret_cast<void**>(api.GetAddressOf()));
    WindowsDeleteString(id);
    CHECK(request);
    for (bool monitor : {false, true}) {
        ComPtr<DisplayInformation5> display;
        auto out = reinterpret_cast<void**>(display.GetAddressOf());
        if (monitor) {
            CHECK(api->GetForMonitor(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), version5, out));
        } else {
            CHECK(api->GetForWindow(window, version5, out));
        }
        ComPtr<IUnknown> handler;
        handler.Attach(new Handler);
        INT64 token = 0;
        CHECK(display->add_AdvancedColorInfoChanged(handler.Get(), &token));
        const bool ok = inspect(display.Get(), desc);
        CHECK(display->remove_AdvancedColorInfoChanged(token));
        if (!ok) return false;
    }
    return true;
}
}  // namespace

int main() {
    HWND window = CreateWindowW(L"STATIC", L"Display colors", WS_OVERLAPPEDWINDOW, 32, 24, 240, 128,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;
    const bool ok = check(window);
    DestroyWindow(window);
    if (!ok) return 2;
    std::puts("DISPLAY_INTEROP_OK");
}
