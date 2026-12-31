// A stock WebView2Loader must find the installed runtime without an explicit
// browser folder. Exercise COM callbacks, local navigation and script results.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <WebView2.h>
#include <cstdio>
#include <cwchar>

static HWND mainWindow;
static ICoreWebView2Controller* controller;
static ICoreWebView2* page;
static ICoreWebView2Environment* environment;
static EventRegistrationToken nav;
static bool listening;
static int result = 8;
static void finish(int code)
{
    result = code;
    SetTimer(mainWindow, 9, code ? 150 : 5500, nullptr);
}
static bool check(const char* name, HRESULT hr)
{
    printf("%s=%08lx\n", name, static_cast<unsigned long>(hr));
    if (FAILED(hr))
        finish(9);
    return SUCCEEDED(hr);
}
template <class T, class A, class B> struct Handler final : T {
    IID iid{};
    LONG refs = 1;
    HRESULT (*call)(A, B);
    Handler(const wchar_t* id, HRESULT (*fn)(A, B)) : call(fn) { CLSIDFromString(id, &iid); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (!IsEqualIID(id, IID_IUnknown) && !IsEqualIID(id, iid))
            return E_NOINTERFACE;
        *out = static_cast<T*>(this);
        AddRef();
        return S_OK;
    }
    // Static handlers keep one reference until process exit.
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override { return InterlockedDecrement(&refs); }
    HRESULT STDMETHODCALLTYPE Invoke(A a, B b) override { return call(a, b); }
};
static HRESULT script(HRESULT hr, LPCWSTR answer)
{
    if (!check("script", hr))
        return S_OK;
    const bool ok = answer && !wcscmp(answer, L"\"WV_JS_OK:42\"");
    printf("script result %ls\n", answer ? answer : L"null");
    puts(ok ? "WEBVIEW_OK" : "WEBVIEW_SCRIPT_FAILED");
    finish(ok ? 0 : 10);
    return S_OK;
}
static HRESULT loaded(ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args)
{
    BOOL yes = FALSE;
    args->get_IsSuccess(&yes);
    COREWEBVIEW2_WEB_ERROR_STATUS status{};
    args->get_WebErrorStatus(&status);
    printf("Navigation: %d error=%d\n", int(yes), int(status));
    if (!yes) {
        finish(11);
        return S_OK;
    }
    static Handler<ICoreWebView2ExecuteScriptCompletedHandler, HRESULT, LPCWSTR> cb(
        L"{49511172-cc67-4bca-9923-137112f4c4cc}", script);
    check("run", sender->ExecuteScript(L"document.querySelector('h1').textContent+':'+(6*7)", &cb));
    return S_OK;
}
static HRESULT created(HRESULT hr, ICoreWebView2Controller* c)
{
    if (!check("controller", hr) || !c)
        return S_OK;
    controller = c;
    c->AddRef();
    RECT rc{};
    GetClientRect(mainWindow, &rc);
    if (!check("bounds", c->put_Bounds(rc)) || !check("show", c->put_IsVisible(TRUE)) ||
        !check("get", c->get_CoreWebView2(&page)))
        return S_OK;
    static Handler<ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2*,
                   ICoreWebView2NavigationCompletedEventArgs*>
        cb(L"{d33a35bf-1c49-4f98-93ab-006e0533fe1c}", loaded);
    listening = check("listen", page->add_NavigationCompleted(&cb, &nav));
    if (listening)
        check("navigate", page->NavigateToString(
                              L"<!doctype html><style>body{background:#08605b;color:white;padding:40px;font:28px "
                              L"system-ui}</style>"
                              L"<h1></h1><p>WebView2 · "
                              L"平行窗</p><script>document.querySelector('h1').textContent='WV_JS_OK';</script>"));
    return S_OK;
}
static HRESULT ready(HRESULT hr, ICoreWebView2Environment* env)
{
    if (!check("environment", hr) || !env)
        return S_OK;
    environment = env;
    env->AddRef();
    static Handler<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*> cb(
        L"{6c4819f3-c9b7-4260-8127-c9f5bde7f68c}", created);
    check("create controller", env->CreateCoreWebView2Controller(mainWindow, &cb));
    return S_OK;
}
static LRESULT CALLBACK proc(HWND win, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_CLOSE || msg == WM_TIMER) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(win, msg, w, l);
}
int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("pid %lu\n", GetCurrentProcessId());
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 1;
    HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
    if (!loader) {
        printf("Cannot load %lu\n", GetLastError());
        return 2;
    }
    auto version = (decltype(&GetAvailableCoreWebView2BrowserVersionString))GetProcAddress(
        loader, "GetAvailableCoreWebView2BrowserVersionString");
    auto start = (decltype(&CreateCoreWebView2EnvironmentWithOptions))GetProcAddress(
        loader, "CreateCoreWebView2EnvironmentWithOptions");
    if (!version || !start)
        return 3;
    wchar_t* id{};
    HRESULT hr = version(nullptr, &id);
    printf("version=%08lx %ls\n", (unsigned long)hr, id ? id : L"none");
    CoTaskMemFree(id);
    if (FAILED(hr))
        return 4;
    WNDCLASSW cls{};
    cls.lpszClassName = L"ParallelWinWebTest";
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = proc;
    cls.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassW(&cls))
        return 5;
    mainWindow =
        CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"WebView2 test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 420,
                        350, 1150, 700, nullptr, nullptr, cls.hInstance, nullptr);
    if (!mainWindow)
        return 6;
    SetTimer(mainWindow, 9, 60000, nullptr);
    wchar_t profile[MAX_PATH];
    const auto length = ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\ParallelWinQA\\WebView2", profile, MAX_PATH);
    if (!length || length > MAX_PATH)
        return 7;
    static Handler<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*>
        cb(L"{4e8a3389-c9d8-4bd2-b6b5-124fee6cc14d}", ready);
    check("create environment", start(nullptr, profile, nullptr, &cb));
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (page) {
        if (listening)
            page->remove_NavigationCompleted(nav);
        page->Release();
    }
    if (controller) {
        controller->Close();
        controller->Release();
    }
    if (environment)
        environment->Release();
    DestroyWindow(mainWindow);
    CoUninitialize();
    return result;
}
