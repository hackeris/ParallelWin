// Windows.UI.Composition via the WinRT ABI. MinGW supplies combase
// declarations but no Composition projection. The interface IDs and method
// slots below correspond to the named methods in Windows.winmd.
// Expected screen pixels: #21aca0 from (436,450) to (669,554), exclusive,
// surrounded by black in the 560 x 310 window.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdio>
#include <cwchar>
#include <roapi.h>
#include <windows.h>
#include <winstring.h>
#define TRY(expr)                                   \
    do {                                            \
        HRESULT hr = (expr);                        \
        if (FAILED(hr)) {                           \
            printf("%s failed %08lx\n", #expr, hr); \
            return 1;                               \
        }                                           \
    } while (0)
struct Ptr {
    IUnknown* obj = nullptr;
    ~Ptr()
    {
        if (obj) obj->Release();
    }
    Ptr() = default;
    Ptr(const Ptr&) = delete;
    Ptr& operator=(const Ptr&) = delete;
    HRESULT as(const wchar_t* name, Ptr& p)
    {
        GUID id{};
        HRESULT h = IIDFromString(name, &id);
        if (FAILED(h)) return h;
        return obj->QueryInterface(id, reinterpret_cast<void**>(&p.obj));
    }
    template <typename... Args> HRESULT run(int slot, Args... args)
    {
        auto method = reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(IUnknown*, Args...)>(
            (*reinterpret_cast<void***>(obj))[slot]);
        return method(obj, args...);
    }
};
struct Options {
    DWORD size;
    int type, apartment;
};
struct Color {
    BYTE a, r, g, b;
};
struct Size2 {
    float x, y;
};
struct Vec3 {
    float x, y, z;
};
int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);

    auto cb = LoadLibraryW(L"combase.dll");
    if (!cb) return 2;
#define LOAD_API(name)                                                          \
    auto name = reinterpret_cast<decltype(&::name)>(GetProcAddress(cb, #name)); \
    if (!name) {                                                                \
        puts(#name " missing");                                                 \
        return 6;                                                               \
    }
    LOAD_API(RoInitialize)
    LOAD_API(WindowsCreateString)
    LOAD_API(WindowsDeleteString)
    LOAD_API(RoActivateInstance)
    LOAD_API(RoUninitialize)
#undef LOAD_API
    TRY(RoInitialize(RO_INIT_SINGLETHREADED));
    struct Apartment {
        decltype(&::RoUninitialize) uninitialize;
        ~Apartment() { uninitialize(); }
    } apartment{RoUninitialize};
    WNDCLASSW cls{};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"WinRTCompositionProbe";
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if (!RegisterClassW(&cls)) return 3;
    HWND win = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"WinRT composition", WS_VISIBLE | WS_POPUP, 310,
                               330, 560, 310, nullptr, nullptr, cls.hInstance, nullptr);
    if (!win) return 4;
    UpdateWindow(win);
    auto core = LoadLibraryW(L"CoreMessaging.dll");
    if (!core) return 5;
    auto queue = reinterpret_cast<HRESULT(WINAPI*)(Options, IUnknown**)>(
        GetProcAddress(core, "CreateDispatcherQueueController"));
    if (!queue) return 5;
    Ptr ctrl;
    TRY(queue({sizeof(Options), 2, 0}, &ctrl.obj));
    HSTRING str{};
    const wchar_t* name = L"Windows.UI.Composition.Compositor";
    TRY(WindowsCreateString(name, wcslen(name), &str));
    Ptr unknown, compositor, interop, desktop, target, sp, vis, c0, brush;
    const HRESULT activate = RoActivateInstance(str, reinterpret_cast<IInspectable**>(&unknown.obj));
    WindowsDeleteString(str);
    TRY(activate);
    TRY(unknown.as(L"{b403ca50-7f8c-4e83-985f-cc45060036d8}", compositor));
    TRY(unknown.as(L"{29e691fa-4567-4dca-b319-d0f207eb6807}", interop));
    TRY(interop.run(3, win, FALSE, &desktop.obj)); // ICompositorDesktopInterop::CreateDesktopWindowTarget
    printf("target ok hwnd=%p\n", win);
    TRY(desktop.as(L"{a1bea8ba-d726-4663-8129-6b5e7927ffa6}", target));
    TRY(compositor.run(22, &sp.obj)); // CreateSpriteVisual
    TRY(sp.as(L"{117e202d-a859-4c89-873b-c2aa566788e3}", vis));
    TRY(compositor.run(8, Color{255, 33, 172, 160}, &c0.obj)); // CreateColorBrush
    TRY(c0.as(L"{ab0d7608-30c0-40e9-b568-b60a6bd1fb46}", brush));
    TRY(sp.run(7, brush.obj));          // ISpriteVisual::put_Brush
    TRY(vis.run(36, Size2{320, 148}));  // Size
    TRY(vis.run(21, Vec3{90, 100, 0})); // Offset
    Ptr inset, clip;
    TRY(compositor.run(16, 36.f, 20.f, 51.f, 24.f, &inset.obj)); // CreateInsetClipWithInsets
    TRY(inset.as(L"{1ccd2a52-cfc7-4ace-9983-146bb8eb6a3c}", clip));
    TRY(vis.run(15, clip.obj));  // IVisual::put_Clip
    TRY(target.run(7, vis.obj)); // ICompositionTarget::put_Root
    puts("WinRT frame ready");
    for (int i = 0; i < 165; ++i) {
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(60);
    }
    TRY(target.run(7, static_cast<IUnknown*>(nullptr)));
    DestroyWindow(win);
    puts("done");
}
