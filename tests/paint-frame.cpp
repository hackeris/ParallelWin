// Check client update lifetime while a nonclient paint is in progress.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <initializer_list>

namespace {
enum Trigger { Flush, Rect, Region, Paint, Default, Read };
enum Action { Record, NestedQuery, NestedPaint, NestedFlush, FlushInErase, Invalidate, Validate };
constexpr const char* trigger_name[] = {"flush", "rect", "region", "paint", "default", "read"};
constexpr const char* action_name[] = {"record", "query", "paint", "flush", "flush-in-erase", "invalidate", "validate"};

struct Trial {
    Trigger trigger;
    Action action;
    unsigned frames = 0, erases = 0, paints = 0;
    bool failed = false;
    bool preserves_client() const { return trigger == Flush || trigger == Rect || trigger == Region; }
};

Trial* current;

bool paint(HWND hwnd) {
    PAINTSTRUCT ps{};
    return BeginPaint(hwnd, &ps) && EndPaint(hwnd, &ps) && !ps.fErase;
}

bool flush(HWND hwnd) {
    return RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASENOW | RDW_NOCHILDREN);
}

LRESULT CALLBACK callback(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (!current || (message != WM_NCPAINT && message != WM_PAINT && message != WM_ERASEBKGND))
        return DefWindowProcW(hwnd, message, wp, lp);
    Trial& t = *current;
    const bool visible = GetUpdateRect(hwnd, nullptr, FALSE) != FALSE;
    switch (message) {
    case WM_PAINT:
        if (++t.paints != 1 || t.trigger != Default || !visible || t.frames || t.erases) {
            t.failed = true;
            return 0;
        }
        return DefWindowProcW(hwnd, message, wp, lp);
    case WM_NCPAINT:
        if (++t.frames != 1 || t.erases || visible != t.preserves_client()) t.failed = true;
        if (t.failed) return 0;
        if (t.action == NestedQuery && !!GetUpdateRect(hwnd, nullptr, TRUE) != visible) t.failed = true;
        if (t.action == NestedPaint && !paint(hwnd)) t.failed = true;
        if (t.action == NestedFlush && !flush(hwnd)) t.failed = true;
        if (t.action == Invalidate && !InvalidateRect(hwnd, nullptr, TRUE)) t.failed = true;
        return 0;
    case WM_ERASEBKGND: {
        // The first erase belongs to the original request. A second one
        // can only be caused by fresh invalidation from WM_NCPAINT.
        bool expected = (t.preserves_client() && t.action != NestedPaint) || t.action == Invalidate;
        if (t.frames != 1 || visible != (t.erases == 0 && expected) || !wp) t.failed = true;
        if (++t.erases > 2) t.failed = true;
        if (!t.failed && t.action == FlushInErase && !flush(hwnd)) t.failed = true;
        if (t.action == Validate && !ValidateRect(hwnd, nullptr)) t.failed = true;
        return 1;
    }
    }
    return 0;
}

bool check(HWND hwnd, HRGN region, Trial t) {
    if (!RedrawWindow(hwnd, nullptr, nullptr, RDW_VALIDATE | RDW_NOERASE | RDW_NOFRAME | RDW_NOCHILDREN))
        return false;
    current = &t;
    bool ok = RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_NOCHILDREN);
    bool pending = t.trigger == Read || t.action == Invalidate ||
        (t.preserves_client() && t.action != NestedPaint && t.action != Validate);
    RECT rect{};
    switch (t.trigger) {
    case Flush:   ok &= flush(hwnd); break;
    case Rect:    ok &= !!GetUpdateRect(hwnd, &rect, TRUE) == pending; break;
    case Region:  ok &= GetUpdateRgn(hwnd, region, TRUE) == SIMPLEREGION; break;
    case Paint:   ok &= paint(hwnd); break;
    case Default: ok &= !!UpdateWindow(hwnd); break;
    case Read:    ok &= !!GetUpdateRect(hwnd, &rect, FALSE); break;
    }
    ok &= !!GetUpdateRect(hwnd, nullptr, FALSE) == pending;
    const unsigned first = t.trigger == Read ? 0 : 1;
    ok &= t.frames == first && t.erases == first;
    ok &= paint(hwnd);
    current = nullptr;
    ok &= !t.failed && t.frames == 1 && t.paints == (t.trigger == Default) &&
          t.erases == 1 + unsigned(first && t.action == Invalidate);
    if (!ok) std::printf("frame failure: %s %s paints=%u frames=%u erases=%u callback=%d\n",
                         trigger_name[t.trigger], action_name[t.action], t.paints, t.frames, t.erases, t.failed);
    return ok;
}
}

int main() {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = callback;
    cls.lpszClassName = L"FrameUpdateProbe";
    if (!RegisterClassW(&cls)) return 2;
    HWND hwnd = CreateWindowW(cls.lpszClassName, L"Frame update", WS_OVERLAPPEDWINDOW,
                              90, 90, 380, 180, nullptr, nullptr, cls.hInstance, nullptr);
    HRGN region = CreateRectRgn(0, 0, 1, 1);
    if (!hwnd || !region) return 3;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);
    bool ok = true;
    for (auto trigger : {Flush, Rect, Region, Paint, Default, Read})
        for (auto action : {Record, NestedQuery, NestedPaint, NestedFlush, FlushInErase, Invalidate, Validate})
            ok &= check(hwnd, region, {trigger, action});
    DeleteObject(region);
    DestroyWindow(hwnd);
    if (!ok) return 1;
    std::puts("PAINT_FRAME_OK");
    return 0;
}
