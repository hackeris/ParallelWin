// Moves a small window and scrolls an edit control to exercise desktop damage.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <string>

namespace {
void messages()
{
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
}
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    const auto instance = GetModuleHandleW(nullptr);
    HWND window = CreateWindowExW(0, L"STATIC", L"ParallelWin desktop motion", WS_OVERLAPPEDWINDOW,
                                  448, 310, 620, 430, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    RECT client{};
    if (!GetClientRect(window, &client)) return 2;
    HWND editor = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                  WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY,
                                  0, 0, client.right, client.bottom, window, nullptr, instance, nullptr);
    if (!editor) return 3;
    std::wstring text;
    for (unsigned i = 1; i <= 400; ++i)
        text += L"Line " + std::to_wstring(i) + L"    ParallelWin desktop motion\r\n";
    if (!SetWindowTextW(editor, text.c_str())) return 4;
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    std::printf("DESKTOP_MOTION ready %dx%d\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    Sleep(600);

    for (int frame = 0; frame < 120; ++frame) {
        const int step = frame % 60;
        const int x = 448 + 9 * (step <= 30 ? step : 60 - step);
        const int y = 310 + 30 * (frame / 60);
        if (!SetWindowPos(window, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)) return 5;
        messages();
        Sleep(36);
    }
    std::puts("DESKTOP_MOTION scroll");
    for (int frame = 0; frame < 120; ++frame) {
        SendMessageW(editor, WM_VSCROLL, SB_LINEDOWN, 0);
        messages();
        Sleep(36);
    }
    ShowWindow(window, SW_MINIMIZE);
    messages();
    Sleep(400);
    ShowWindow(window, SW_RESTORE);
    messages();
    Sleep(650);
    DestroyWindow(window);
    std::puts("DESKTOP_MOTION_OK");
}
