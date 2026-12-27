#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <string>

namespace {
std::wstring filename;
HWND editor;
constexpr WORD save = 101;

bool read_document(HWND control)
{
    const HANDLE file = CreateFileW(filename.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char bytes[16384];
    DWORD size = 0;
    const bool read = ReadFile(file, bytes, sizeof(bytes), &size, nullptr) && size < sizeof(bytes);
    CloseHandle(file);
    if (!read) return false;
    if (!size) return true;
    wchar_t text[16384];
    const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, size, text, 16383);
    if (!units) return false;
    text[units] = L'\0';
    return SetWindowTextW(control, text) != 0;
}

bool write_document()
{
    const int size = GetWindowTextLengthW(editor);
    std::wstring text(size + 1, L'\0');
    GetWindowTextW(editor, text.data(), size + 1);
    std::string bytes(4 * (size + 1), '\0');
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, bytes.data(),
                                           static_cast<int>(bytes.size()), nullptr, nullptr);
    if (!length) return false;
    const HANDLE file = CreateFileW(filename.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool done = WriteFile(file, bytes.data(), length - 1, &written, nullptr) && written == static_cast<DWORD>(length - 1);
    CloseHandle(file);
    return done;
}

LRESULT CALLBACK editor_window(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
        case WM_CREATE:
            editor = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                                     ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                                     0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!editor || !read_document(editor)) return -1;
            SendMessageW(editor, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
            return 0;
        case WM_SIZE:
            MoveWindow(editor, 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
            return 0;
        case WM_SETFOCUS:
            SetFocus(editor);
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == save) {
                SetWindowTextW(window, write_document() ? L"Hondows 文件测试 · 已保存" : L"Hondows 文件测试 · 保存失败");
                return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc != 2) return 1;
    filename = argv[1];
    LocalFree(argv);
    WNDCLASSW cls{};
    cls.lpfnWndProc = editor_window;
    cls.hInstance = instance;
    cls.lpszClassName = L"HondowsFileEditor";
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&cls)) return 2;
    HMENU menu = CreateMenu();
    AppendMenuW(menu, MF_STRING, save, L"保存（Ctrl+S）");
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"Hondows 文件测试", WS_OVERLAPPEDWINDOW,
                                   100, 70, 600, 360, nullptr, menu, instance, nullptr);
    if (!window) return 3;
    ShowWindow(window, show);
    SetFocus(editor);
    ACCEL shortcut{FCONTROL | FVIRTKEY, 'S', save};
    HACCEL accelerators = CreateAcceleratorTableW(&shortcut, 1);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!TranslateAcceleratorW(window, accelerators, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    DestroyAcceleratorTable(accelerators);
    return 0;
}
