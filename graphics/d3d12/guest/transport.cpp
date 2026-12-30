/* The only address-bearing protocol ends at the Windows D3DKMTEscape ABI.
 * The native child gets the size-bounded value-only message. */
#include <windows.h>
#include "protocol.h"
#include "protocol.hpp"
#include "vk_protocol.hpp"
namespace {
struct KmtEscape {
    UINT adapter, device, type, flags;
    void *data;
    UINT bytes, context;
};
using EscapeFn = LONG(WINAPI *)(const KmtEscape *);
static EscapeFn escape_fn;
static LONG escape(pntvk::Escape &e) {
    KmtEscape k{gpu::kGpuAdapter, 0, 0, 0, &e, sizeof(e), 0};
    return escape_fn(&k);
}
} // namespace
extern "C" int pw12_transport(const void *input, uint32_t size, void *output, uint32_t *out_size) {
    static_assert(sizeof(void *) == 8);
    static_assert(PW12_MAX_BYTES == pntvk::kMaxQueryBytes);
    if (!escape_fn) {
        HMODULE gdi = LoadLibraryW(L"gdi32.dll");
        if (!gdi)
            return 0;
        auto proc = GetProcAddress(gdi, "D3DKMTEscape");
        if (!proc) {
            FreeLibrary(gdi);
            return 0;
        }
        escape_fn = reinterpret_cast<EscapeFn>(reinterpret_cast<void *>(proc));
        pntvk::Escape conn{};
        conn.op = pntvk::Escape::Connect;
        /* The kernel already verifies the daemon's ring version. We never
         * dereference the ring. Our private Query has a distinct ABI version. */
        LONG status = escape(conn);
        if (status < 0 || !conn.a || !conn.p) {
            escape_fn = nullptr;
            FreeLibrary(gdi);
            SetLastError(status < 0 ? (DWORD)status : 0xe0120001u);
            return 0;
        }
    }
    pntvk::QueryBuffer q{};
    q.op = PW12_QUERY;
    q.in_ptr = reinterpret_cast<uintptr_t>(input);
    q.in_size = size;
    q.out_ptr = reinterpret_cast<uintptr_t>(output);
    q.out_size = *out_size;
    pntvk::Escape e{};
    e.op = pntvk::Escape::Query;
    e.p = reinterpret_cast<uintptr_t>(&q);
    LONG status = escape(e);
    if (status < 0 || q.bytes_written > *out_size) {
        SetLastError(status < 0 ? (DWORD)status : 0xe0120002u);
        return 0;
    }
    *out_size = q.bytes_written;
    return 1;
}

/* Called under transport_lock only after a successful DEVICE handshake.
 * The daemon owns the matching, read-only mapping. The guest mapping
 * lives with this process and needs no Windows file handle. */
extern "C" void *pw12_upload_buffer(void) {
    static void *mapped;
    static bool attempted;
    if (!attempted && escape_fn) {
        attempted = true;
        pntvk::Escape e{};
        e.op = pntvk::Escape::MapMemoryFd;
        e.b = PW12_QUERY;
        e.p = PW12_UPLOAD_BYTES;
        if (escape(e) >= 0 && e.b == PW12_QUERY && e.p && !(e.p & 4095u))
            mapped = reinterpret_cast<void *>(e.p);
    }
    return mapped;
}
