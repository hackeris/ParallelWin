#include "client.hpp"

#include <stdio.h>

extern "C" __declspec(dllimport) long WINAPI NtDisplayString(void*);
void say(const char* f, ...) {
    char s[300];
    va_list a;
    va_start(a, f);
    vsnprintf(s, sizeof s, f, a);
    va_end(a);
    WCHAR w[300];
    int n = 0;
    for (; s[n]; ++n) w[n] = WCHAR(s[n]);
    struct { USHORT size, room; WCHAR* text; } u = {USHORT(n * 2), USHORT(n * 2), w};
    NtDisplayString(&u);
}

namespace {
struct KmtEscape {  // D3DKMT_ESCAPE
    UINT adapter, device, type, flags;
    void* data;
    UINT size, context;
};
LONG(WINAPI* g_escape)(const KmtEscape*);
constexpr u32 kFirstArena = 4u << 20, kMaxArena = 64u << 20, kLargest = 4u << 20;
}  // namespace

bool Client::escape(u32 op, u32 a, u32& b, u64& p) {
    gpu::Escape e{gpu::Escape::kMagic, op, a, b, p};
    KmtEscape k{gpu::kGpuAdapter, 0, 0, 0, &e, sizeof e, 0};
    LONG s = g_escape(&k);
    b = e.b;
    p = e.p;
    return s >= 0;
}

bool Client::connect() {
    g_escape = reinterpret_cast<decltype(g_escape)>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTEscape")));
    u32 b = 0;
    u64 p = 0;
    if (!g_escape || !escape(gpu::Escape::Connect, 0, b, p)) return false;
    // DXGI unloads a UMD after the last device is released. The kernel
    // keeps this process's renderer, ring, object namespace and completed
    // serial alive. A newly loaded Client would start again at serial one
    // and consume readbacks before the GPU has written them. Keep the same
    // client and arena allocator when the application reopens the adapter.
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&g_escape), &self)) return false;
    header_ = reinterpret_cast<gpu::Header*>(p);
    ring_ = reinterpret_cast<u8*>(p) + gpu::kHeader;
    head_ = header_->head;
    return true;
}

Client* Client::get() {
    static SRWLOCK once = SRWLOCK_INIT;
    static Client* client = nullptr;
    AcquireSRWLockExclusive(&once);
    if (!client) {
        auto* c = new Client;
        if (c->connect()) client = c;
        else delete c;
    }
    ReleaseSRWLockExclusive(&once);
    return client;
}

void Client::wake() {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!header_->sleeping) return;
    u32 b = 0;
    u64 p = 0;
    header_->sleeping = 0;
    escape(gpu::Escape::Wake, 0, b, p);
}

void* Client::reserve(u32 size) {
    u32 at = head_ & (gpu::kRingSize - 1), left = gpu::kRingSize - at;
    u32 need = size > left ? left + size : size;
    for (int spins = 0; gpu::kRingSize - (head_ - __atomic_load_n(&header_->tail, __ATOMIC_ACQUIRE)) < need; ++spins) {
        wake();
        if (header_->lost) header_->tail = head_;  // nobody reads: what is written does not matter
        else if (spins > 100) Sleep(1);
        else YieldProcessor();
    }
    if (size > left) {
        auto* pad = reinterpret_cast<gpu::Command*>(ring_ + at);
        pad->op = gpu::Op::Pad;
        pad->size = left;
        head_ += left;
        at = 0;
    }
    pending_ = size;
    return ring_ + at;
}

void Client::push() {
    head_ += pending_;
    __atomic_store_n(&header_->head, head_, __ATOMIC_RELEASE);
}

u32 Client::flush() {
    auto* c = command<gpu::FlushCmd>(gpu::Op::Flush);
    c->serial = serial_;
    push();
    __atomic_store_n(&header_->submitted, serial_, __ATOMIC_RELEASE);
    wake();
    return serial_++;
}

bool Client::wait(u32 serial) {
    if (int(serial - serial_) >= 0) flush();
    for (int i = 0; i < 500; ++i) {
        if (done(serial)) return true;
        YieldProcessor();
    }
    while (!done(serial)) {
        if (header_->lost) return false;
        u32 b = 1000;
        u64 p = 0;
        escape(gpu::Escape::Wait, serial, b, p);
    }
    return true;
}

u32 Client::add_arena(gpu::ArenaKind kind, u64 size) {
    u32 b = 0;
    u64 p = size;
    if (header_->lost || !escape(gpu::Escape::AddArena, kind, b, p)) {
        say("[pntd3d] no memory for %u MB", u32(size >> 20));
        return 0;
    }
    if (bases_.size() <= b) bases_.resize(b + 1);
    bases_[b] = reinterpret_cast<u8*>(p);
    return b;
}

Client::Range Client::grow_pool(gpu::ArenaKind kind, u32 bytes, u32& next_size) {
    const u32 target = next_size ? next_size : kFirstArena;
    const u64 required = u64(bytes) + gpu::kArenaTail;
    const u64 size = required > target ? required : target;
    const u32 arena = add_arena(kind, size);
    if (!arena) return {};
    // A large individual resource gets a suitably sized arena without raising the pool's target.
    if (size <= kMaxArena) next_size = target < kMaxArena ? target * 2 : kMaxArena;
    return {arena, 0, static_cast<u32>(size - gpu::kArenaTail)};
}

void Client::reclaim() {
    while (used_at_ < used_.size() && done(used_[used_at_].serial)) {
        const Slice& s = used_[used_at_++].slice;
        used_bytes_ -= s.size;
        Pool& p = pools_[s.kind];
        if (s.size <= kLargest) {
            p.free[__builtin_ctz(s.size) - 8].push_back(s);
            continue;
        }
        size_t i = 0;
        while (i < p.big.size() && (p.big[i].arena < s.arena || (p.big[i].arena == s.arena && p.big[i].offset < s.offset))) ++i;
        p.big.insert(p.big.begin() + long(i), {s.arena, s.offset, s.size});
        auto join = [&](size_t a) {
            auto &x = p.big[a], &y = p.big[a + 1];
            if (x.arena != y.arena || x.offset + x.size != y.offset) return;
            x.size += y.size;
            p.big.erase(p.big.begin() + long(a) + 1);
        };
        if (i + 1 < p.big.size()) join(i);
        if (i > 0) join(i - 1);
    }
    if (used_at_ == used_.size()) used_.clear(), used_at_ = 0;
    else if (used_at_ > 4096) used_.erase(used_.begin(), used_.begin() + long(used_at_)), used_at_ = 0;
}

Slice Client::take(u32 size, gpu::ArenaKind kind) {
    Pool& p = pools_[kind];
    if (size < 256) size = 256;
    if (size <= kLargest) {
        u32 c = 32 - u32(__builtin_clz(size - 1));  // rounded up to a power of two
        size = 1u << c;
        auto& f = p.free[c - 8];
        if (f.empty()) reclaim();
        if (f.empty() && used_bytes_ > 256u << 20) wait(used_[used_at_].serial), reclaim();
        if (!f.empty()) {
            Slice s = f.back();
            f.pop_back();
            return s;
        }
        if (p.bump.size < size) {  // what is left of the old one goes to the lists
            while (p.bump.size >= 256) {
                u32 part = 1u << (31 - __builtin_clz(p.bump.size));
                if (part > kLargest) part = kLargest;
                p.free[__builtin_ctz(part) - 8].push_back({p.bump.arena, p.bump.offset, part, u8(kind)});
                p.bump.offset += part, p.bump.size -= part;
            }
            p.bump = grow_pool(kind, size, p.next_small_arena);
            if (!p.bump.arena) return {};
        }
        Slice s{p.bump.arena, p.bump.offset, size, u8(kind)};
        p.bump.offset += size, p.bump.size -= size;
        return s;
    }
    if (size > UINT32_MAX - 0xFFFF) return {};
    size = (size + 0xFFFF) & ~0xFFFFu;
    for (int pass = 0; pass < 3; ++pass) {
        for (size_t i = 0; i < p.big.size(); ++i) {
            Range& r = p.big[i];
            if (r.size < size) continue;
            Slice s{r.arena, r.offset, size, u8(kind)};
            r.offset += size, r.size -= size;
            if (!r.size) p.big.erase(p.big.begin() + long(i));
            return s;
        }
        if (pass == 0) {
            reclaim();
            if (used_bytes_ > 256u << 20) wait(used_[used_at_].serial), reclaim();
        } else if (pass == 1) {
            const auto room = grow_pool(kind, size, p.next_large_arena);
            if (!room.arena) return {};
            p.big.push_back(room);
        }
    }
    return {};
}

void Client::give(const Slice& s) {
    if (!s) return;
    used_.push_back({s, serial_});
    used_bytes_ += s.size;
}

u32 Client::new_id(int table) {
    auto& t = ids_[table];
    if (t.free.empty()) return t.next++;
    u32 id = t.free.back();
    t.free.pop_back();
    return id;
}
