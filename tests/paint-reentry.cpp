// Exercise update-region and background-erase semantics using public Win32 APIs.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

namespace {

enum Request { Flush, QueryRect, QueryRegion, Paint, DefaultPaint, ShowWindowFlush, PositionFlush };
enum Action {
    SameRect, SameRegion, SameFlush, Requeue, Reenter, Validate,
    Decline, RefreshNoerase, BorrowPaint, DeclineRequeue
};
RECT area{7, 11, 46, 51};

// Compare the first erase, the maximum nesting depth and the final BeginPaint.
// "inside" is whether the region is visible to the first WM_ERASEBKGND.
// "pending" means GetUpdateRect still reports damage after the initial operation.
struct Trial {
    const char* name;
    Request request;
    Action action;
    int initial, depth, inside, total, deferred, pending;
};

const Trial trials[] = {
    {"default-rect",     DefaultPaint,    SameRect,       1, 1, 0, 1, 0, 0},
    {"default-requeue",  DefaultPaint,    Requeue,        1, 1, 0, 2, 0, 1},
    {"default-reenter",  DefaultPaint,    Reenter,        2, 2, 0, 2, 0, 1},
    {"rect-noerase",     QueryRect,       RefreshNoerase, 1, 1, 1, 1, 0, 1},
    {"rect-begin",       QueryRect,       BorrowPaint,    1, 1, 1, 1, 0, 0},
    {"rect-decline-new", QueryRect,       DeclineRequeue, 1, 1, 1, 2, 0, 1},
    {"paint-requeue",    Paint,           Requeue,        1, 1, 0, 2, 0, 1},
    {"paint-reenter",    Paint,           Reenter,        2, 2, 0, 2, 0, 1},
    {"show-rect",        ShowWindowFlush, SameRect,       1, 1, 1, 1, 0, 1},
    {"setpos-rect",      PositionFlush,   SameRect,       1, 1, 1, 1, 0, 1},
    {"flush-rect",       Flush,           SameRect,       1, 1, 1, 1, 0, 1},
    {"rect-rect",        QueryRect,       SameRect,       1, 1, 1, 1, 0, 1},
    {"region-rect",      QueryRegion,     SameRect,       1, 1, 1, 1, 0, 1},
    {"flush-region",     Flush,           SameRegion,     1, 1, 1, 1, 0, 1},
    {"rect-flush",       QueryRect,       SameFlush,      1, 1, 1, 1, 0, 1},
    {"paint-rect",       Paint,           SameRect,       1, 1, 0, 1, 0, 0},
    {"flush-requeue",    Flush,           Requeue,        1, 1, 1, 2, 0, 1},
    {"rect-requeue",     QueryRect,       Requeue,        1, 1, 1, 2, 0, 1},
    {"rect-reenter",     QueryRect,       Reenter,        2, 2, 1, 2, 0, 1},
    {"rect-validate",    QueryRect,       Validate,       1, 1, 1, 1, 0, 0},
    {"flush-decline",    Flush,           Decline,        1, 1, 1, 1, 1, 1},
    {"rect-decline",     QueryRect,       Decline,        1, 1, 1, 1, 1, 1},
    {"rgn-decline",      QueryRegion,     Decline,        1, 1, 1, 1, 1, 1},
    {"paint-decline",    Paint,           Decline,        1, 1, 0, 1, 1, 0},
};

const Trial* trial;
int calls, depth, maximum, inside, bad;
HRGN region;

LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg != WM_ERASEBKGND || !trial)
        return DefWindowProcW(hwnd, msg, wp, lp);
    ++calls;
    ++depth;
    if (depth > maximum) maximum = depth;
    // The limit makes a recursive kernel regression observable without exhausting the stack.
    if (depth <= 3) {
        RECT r{};
        BOOL pending = GetUpdateRect(hwnd, &r, FALSE);
        if (depth == 1 && calls == 1) inside = !!pending;
        if (!wp || (pending && !EqualRect(&area, &r))) ++bad;
        switch (trial->action) {
        case SameRect:
            if (!!GetUpdateRect(hwnd, &r, TRUE) != !!pending || (pending && !EqualRect(&area, &r))) ++bad;
            break;
        case SameRegion:
            if (GetUpdateRgn(hwnd, region, TRUE) != SIMPLEREGION) ++bad;
            break;
        case SameFlush:
            if (!RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASENOW | RDW_NOCHILDREN)) ++bad;
            break;
        case Validate:
            if (!ValidateRect(hwnd, nullptr)) ++bad;
            break;
        case Requeue:
        case Reenter:
            if (calls == 1) {
                if (!InvalidateRect(hwnd, &area, TRUE)) ++bad;
                if (trial->action == Reenter && !GetUpdateRect(hwnd, nullptr, TRUE)) ++bad;
            }
            break;
        case RefreshNoerase:
            if (!ValidateRect(hwnd, nullptr) || !InvalidateRect(hwnd, &area, FALSE)) ++bad;
            break;
        case BorrowPaint: {
            PAINTSTRUCT ps{};
            if (!BeginPaint(hwnd, &ps) || !EndPaint(hwnd, &ps) || ps.fErase) ++bad;
            break;
        }
        case DeclineRequeue:
            if (calls == 1) {
                if (!InvalidateRect(hwnd, &area, TRUE)) ++bad;
                --depth;
                return 0;
            }
            break;
        case Decline:
            break;
        }
    }
    --depth;
    return trial->action != Decline;
}

bool check(HWND hwnd, const Trial& t)
{
    ValidateRect(hwnd, nullptr);
    calls = depth = maximum = bad = 0;
    inside = -1;
    const bool show = t.request == ShowWindowFlush || t.request == PositionFlush;
    if (show) {
        ShowWindow(hwnd, SW_HIDE);
        GetClientRect(hwnd, &area);
    } else area = RECT{7, 11, 46, 51};
    trial = &t;
    if (!show && !InvalidateRect(hwnd, &area, TRUE)) ++bad;
    RECT r{};
    PAINTSTRUCT ps{};
    switch (t.request) {
    case Flush:
        if (!RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASENOW | RDW_NOCHILDREN)) ++bad;
        break;
    case QueryRect:
        if (!!GetUpdateRect(hwnd, &r, TRUE) != t.pending || !EqualRect(&r, &area)) ++bad;
        break;
    case QueryRegion:
        if (GetUpdateRgn(hwnd, region, TRUE) != SIMPLEREGION ||
            GetRgnBox(region, &r) != SIMPLEREGION || !EqualRect(&r, &area)) ++bad;
        break;
    case DefaultPaint:
        if (!UpdateWindow(hwnd)) ++bad;
        break;
    case ShowWindowFlush:
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        break;
    case PositionFlush:
        if (!SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                    SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE)) ++bad;
        break;
    case Paint:
        if (!BeginPaint(hwnd, &ps) || !EndPaint(hwnd, &ps)) ++bad;
        break;
    }
    const int initial = calls;
    const int pending = !!GetUpdateRect(hwnd, &r, FALSE);
    if (pending && !EqualRect(&r, &area)) ++bad;
    if (t.request != Paint || pending) {
        if (!!GetUpdateRect(hwnd, nullptr, TRUE) != pending) ++bad;
        if (!BeginPaint(hwnd, &ps) || !EndPaint(hwnd, &ps)) ++bad;
    }
    if (GetUpdateRect(hwnd, nullptr, FALSE)) ++bad;
    trial = nullptr;
    const bool ok = !bad && initial == t.initial && maximum == t.depth && inside == t.inside &&
            calls == t.total && !!ps.fErase == t.deferred && pending == t.pending;
    if (!ok) std::printf("PAINT_REENTRY_FAIL %s first=%d total=%d depth=%d inside=%d pending=%d fErase=%d errors=%d\n",
        t.name, initial, calls, maximum, inside, pending, !!ps.fErase, bad);
    return ok;
}

}

int main()
{
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = procedure;
    cls.lpszClassName = L"UpdateRegionProbe";
    if (!RegisterClassW(&cls)) return 2;
    HWND hwnd = CreateWindowW(cls.lpszClassName, L"Update Region", WS_POPUP,
        30, 40, 180, 120, nullptr, nullptr, cls.hInstance, nullptr);
    region = CreateRectRgn(0, 0, 0, 0);
    if (!hwnd || !region) return 3;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);
    int failures = 0;
    for (auto& t : trials) if (!check(hwnd, t)) ++failures;
    DestroyWindow(hwnd);
    DeleteObject(region);
    if (failures) return 1;
    std::puts("PAINT_REENTRY_OK");
    return 0;
}
