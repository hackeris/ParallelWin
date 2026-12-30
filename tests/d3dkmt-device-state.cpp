// Use a private pair of D3DKMT devices on the same adapter. No TDR or
// adapter reset is requested. Only the test's first device is stopped.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstddef>

namespace {
// Public D3DKMT layouts use native pointer widths. WoW64 marshals them
// to the 64-bit kernel layouts on entry to win32u.
struct Adapter { UINT handle; LUID luid; UINT sources, precise; };
struct Adapters { UINT count; Adapter entries[16]; };
struct Create {
    union { UINT adapter; void* pointer; };
    UINT flags, device;
    void* command;
    UINT bytes;
    void* allocations;
    UINT count;
    void* patches;
    UINT patchCount;
};
struct State { UINT device, query, result; BYTE tail[252]; };
struct Mark { UINT device, reason; };
struct Context {
    UINT device, node, engine, flags;
    void* privateData;
    UINT size, hint, context;
    BYTE rest[156];
};
static_assert(offsetof(Create, device) == sizeof(void*) + 4 && offsetof(Context, context) == sizeof(void*) + 24);
static_assert(sizeof(Adapter) == 20);
using Call = LONG (WINAPI*)(void*);
Call entry(const char* name) {
    return reinterpret_cast<Call>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), name));
}
constexpr UINT invalid = 0xc000000d;
constexpr UINT removed = 0xc00002b6;
constexpr UINT generic = 0x80000000;
constexpr UINT driverError = 0x80000006;

bool run(UINT adapter, UINT reason, Call create, Call destroy, Call makeContext, Call freeContext, Call get, Call mark)
{
    Create a{}, b{};
    a.adapter = b.adapter = adapter;
    const LONG ca = create(&a), cb = create(&b);
    if (ca || cb) {
        std::printf("create=%08lx peer=%08lx\n", ca, cb);
        if (!ca) destroy(&a.device);
        if (!cb) destroy(&b.device);
        return false;
    }
    const auto read = [&](UINT device, UINT type = 1) {
        State s{device, type, 0xffffffff, {}};
        return get(&s) ? ~0u : s.result;
    };
    Context c{}, late{}, other{};
    c.device = late.device = a.device;
    other.device = b.device;
    bool ok = a.device != b.device && read(a.device) == 1 && read(b.device) == 1;
    const auto made = makeContext(&c);
    Mark first{a.device, reason}, unknown{a.device, 0x1234}, wrong{c.context, reason};
    const auto bad = UINT(mark(&unknown)), wrongType = UINT(mark(&wrong));
    ok &= !made && c.context && bad == invalid && wrongType == invalid && read(a.device) == 1;
    const auto status = UINT(mark(&first));
    const auto state = read(a.device), reset = read(a.device, 3);
    // Use the existing context from before the stop. Only its handle is
    // needed for the rejected, empty D3DKMT_RENDER submission.
    struct alignas(8) Render { UINT context; BYTE tail[1020]; } render{};
    render.context = c.context;
    const auto submit = entry("D3DKMTRender");
    const auto submitCode = submit ? UINT(submit(&render)) : ~0u;
    ok &= submitCode == removed && !mark(&first) && read(a.device) == 4;
    if (submitCode != removed) std::printf("stopped render=%08x\n", submitCode);
    const auto lateCode = UINT(makeContext(&late)), otherCode = UINT(makeContext(&other));
    std::printf("reason=%08x before=%08lx invalid=%08x kind=%08x mark=%08x state=%u reset=%u late=%08x other=%08x\n",
                reason, made, bad, wrongType, status, state, reset, lateCode, otherCode);
    ok &= status == 0 && state == 4 && !reset && read(b.device) == 1 && lateCode == removed && !late.context &&
          !otherCode && other.context;
    if (late.context) freeContext(&late.context);
    if (other.context) ok &= !freeContext(&other.context);
    if (c.context) {
        ok &= UINT(destroy(&c.context)) == invalid;
        ok &= !freeContext(&c.context);
    }
    ok &= !destroy(&a.device);
    ok &= UINT(mark(&first)) == invalid && read(b.device) == 1;
    ok &= !destroy(&b.device);
    return ok;
}
}

int main()
{
    if (!LoadLibraryW(L"gdi32.dll")) return 2;
    const auto enumerate = entry("D3DKMTEnumAdapters"), close = entry("D3DKMTCloseAdapter");
    const auto create = entry("D3DKMTCreateDevice"), destroy = entry("D3DKMTDestroyDevice");
    const auto context = entry("D3DKMTCreateContext"), release = entry("D3DKMTDestroyContext");
    const auto get = entry("D3DKMTGetDeviceState");
    auto mark = entry("D3DKMTMarkDeviceAsError");
    if (!mark) mark = reinterpret_cast<Call>(GetProcAddress(GetModuleHandleW(L"win32u.dll"), "NtGdiDdDDIMarkDeviceAsError"));
    if (!enumerate || !close || !create || !destroy || !context || !release || !mark || !get) {
        std::printf("exports enum=%d close=%d create=%d destroy=%d context=%d release=%d get=%d mark=%d\n",
                    !!enumerate, !!close, !!create, !!destroy, !!context, !!release, !!get, !!mark);
        return 3;
    }
    Adapters list{};
    if (enumerate(&list) || !list.count || list.count > 16) return 4;
    bool ok = true;
    for (UINT i = 0; i < list.count; ++i) {
        ok &= run(list.entries[i].handle, generic, create, destroy, context, release, get, mark);
        ok &= run(list.entries[i].handle, driverError, create, destroy, context, release, get, mark);
        ok &= !close(&list.entries[i].handle);
    }
    if (ok) std::puts("D3DKMT_DEVICE_STATE_OK");
    return ok ? 0 : 1;
}
