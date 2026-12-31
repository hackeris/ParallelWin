// Between a Windows Vulkan ICD (driver/vulkan) and the Android Vulkan daemon (pntvk):
// spawns the daemon, maps the shared memfd command ring, multiplexes synchronous queries and
// dma_buf/memory FD passing over SOCK_SEQPACKET, provides futex wake/wait synchronization, and
// supports clean shutdown / daemon-loss recovery.
#include "vulkan.hpp"

#include "../../../driver/common/vk_dxgi.hpp"
#include "../../../driver/common/vk_frame.hpp"
#include "draw.hpp"
#include "dxgk.hpp"
#include "internal.hpp"
#include "win32k.hpp"
#include "window.hpp"

#include <fcntl.h>
#include <linux/futex.h>
#include <linux/memfd.h>
#include <poll.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../log.hpp"
#include "../spawn.hpp"
#include "../vm.hpp"

namespace pn::win32k {

using namespace ::pntvk;

namespace {

// The zygote forks before Vulkan is connected. A direct fork after that
// cannot inherit a live transport, a worker or possibly locked mutexes.
std::atomic<pid_t> g_vk_owner{0};
std::mutex g_vk_mu;
int g_vk_sock = -1;
Header* g_vk_header = nullptr;
u64 g_vk_ring_at = 0;
FrameMap g_frame;
constexpr std::chrono::seconds kTransportPatience{10};

// One private, GPU-written BLOB per swapchain, indexed by the complete
// generation-tagged buffer handle. The FIFO drains before reuse or release,
// so no producer can overwrite or unmap an entry that is still being read.
struct NativeFrame {
    u64 device;
    u32 width, height;
    void* pixels;
    std::atomic<u64> lost_window{0};

    NativeFrame(const CreatePresentBufferReq& req, void* map)
        : device(req.device), width(req.width), height(req.height), pixels(map) {}
    NativeFrame(const NativeFrame&) = delete;
    NativeFrame& operator=(const NativeFrame&) = delete;
    ~NativeFrame() { munmap(pixels, bytes()); }
    size_t bytes() const { return size_t(width) * height * 4; }

    void sync([[maybe_unused]] size_t count) const {
#if defined(__aarch64__)
        // The dedicated cached allocation isn't necessarily CPU coherent.
        // Clean once before first GPU use. Thereafter win32k only reads it,
        // and invalidates after completion, outside the USER lock.
        uintptr_t ctr;
        asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
        const uintptr_t line = 4u << ((ctr >> 16) & 15);
        const auto base = reinterpret_cast<uintptr_t>(pixels);
        for (uintptr_t p = base & ~(line - 1); p < base + count; p += line)
            asm volatile("dc civac, %0" :: "r"(p) : "memory");
        asm volatile("dsb sy" ::: "memory");
#endif
    }
};
std::unordered_map<u64, NativeFrame> g_native_frames;
#ifdef PW12_TEST
// DXGI waits for the fence and consumes the source before releasing
// g_vk_mu. One growable, tightly packed allocation serves every swapchain.
std::unique_ptr<NativeFrame> g_dxgi_frame;
size_t g_dxgi_failed_size = 0;
#endif

i32 publish_locked(const PresentFrameReq& frame, Window* w, bool stretch, const void* pixels, u32 background = 0);

// One worker for this process, only while it has native swapchain buffers.
// Entries stay in the queue through the end of put_frame. There can be at
// most one for each buffer and each window, including a retired swapchain.
class PresentQueue {
    struct Ready {
        PresentFrameReq frame;
        NativeFrame* source;
        std::chrono::steady_clock::time_point blank;
    };
    std::mutex mutex;
    std::condition_variable wake, done;
    std::deque<Ready> frames;
    u64 generation = 0;
    pthread_t thread{};
    bool running = false, failed = false, stop = false;

    std::atomic<bool> any_lost{false};

    // Called after blank with the queue unlocked. Leave it unlocked on
    // successful USER acquisition, locked on cancellation or surface loss.
    bool acquire_window(const Ready& job, std::unique_lock<std::mutex>& lock) {
        using namespace std::chrono;
        auto retry = job.blank + milliseconds(200);
        if (user_try_lock_for(0)) return true;
        for (;;) {
            lock.lock();
            if (wake.wait_for(lock, milliseconds(1), [this] { return stop; })) return false;
            const auto now = steady_clock::now();
            if (now >= job.blank + kTransportPatience) {
                // Never overwrite pixels during a blit. Here USER was never
                // acquired, so the queued frame can safely be retired. Report
                // surface loss instead of hanging unrelated windows or
                // losing the entire logical device.
                job.source->lost_window.store(job.frame.hwnd);
                any_lost.store(true);
                frames.pop_front();
                done.notify_all();
                return false;
            }
            lock.unlock();
            const bool recover = now >= retry;
            if (recover) retry = now + milliseconds(200);
            if (user_try_lock_for(0, recover)) return true;
        }
    }

    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            wake.wait(lock, [this] { return stop || !frames.empty(); });
            if (stop) break;
            const auto job = frames.front();
            if (wake.wait_until(lock, job.blank, [this] { return stop; })) break;
            lock.unlock();
            // The ordinary USER lock parks callers during process exit.
            if (!acquire_window(job, lock)) continue;
            // Re-resolve the full HWND under USER. Never retain a window,
            // DC, guest pointer or USER lock across the wait for blank.
            auto* w = window(job.frame.hwnd);
            if (w && w->hwnd == job.frame.hwnd) publish_locked(job.frame, w, false, job.source->pixels);
            user_unlock();
            lock.lock();
            frames.pop_front();
            done.notify_all();
        }
    }

public:
    // The caller holds g_vk_mu for start, enqueue and shutdown. The worker
    // takes neither that lock nor the transport, including during wake-up.
    bool start() {
        if (running) return true;
        if (failed) return false;
        if (pthread_create(&thread, nullptr, [](void* self) -> void* {
                static_cast<PresentQueue*>(self)->run();
                return nullptr;
            }, this) != 0) {
            failed = true;
            return false;
        }
        running = true;
        return true;
    }

    bool lost(u64 hwnd) const {
        if (!any_lost.load()) return false;
        for (const auto& [id, frame] : g_native_frames) {
            const u64 full = frame.lost_window.load();
            if (full && (hwnd == full || hwnd == u16(full))) return true;
        }
        return false;
    }

    void enqueue(const PresentFrameReq& frame, NativeFrame& source) {
        using namespace std::chrono;
        const auto blank = steady_clock::time_point(nanoseconds(dxgk::next_vertical_blank()));
        std::lock_guard lock(mutex);
        frames.push_back({frame, &source, blank});
        wake.notify_one();
    }

    // Only wait before sending a new request, never in the middle of an
    // exchange. Wake, ring completion and unrelated RPCs must keep working.
    // Recheck after reacquiring the channel, including a possible reconnect.
    template<class Matches>
    bool drain(std::unique_lock<std::mutex>& channel, Matches matches) {
        const auto* header = g_vk_header;
        while (running) {
            std::unique_lock lock(mutex);
            const auto current = generation;
            const auto clear = [&] {
                return stop || generation != current ||
                       std::none_of(frames.begin(), frames.end(), [&](const Ready& entry) { return matches(entry.frame); });
            };
            if (clear()) break;
            channel.unlock();
            done.wait(lock, clear);
            lock.unlock();
            channel.lock();
            if (header != g_vk_header || g_vk_sock < 0) return false;
        }
        return true;
    }

    // Normal release drains the affected buffer/device first. Disconnect
    // cancels the remaining entries. Join before unmapping any live pixels.
    void shutdown() {
        failed = false;
        if (!running) return;
        {
            std::lock_guard lock(mutex);
            ++generation;
            stop = true;
            wake.notify_all();
            done.notify_all();
        }
        pthread_join(thread, nullptr);
        std::lock_guard lock(mutex);
        frames.clear();
        any_lost.store(false);
        running = stop = false;
    }
};
PresentQueue g_present;

void wake_all_locked(volatile u32* word) {
    if (word) syscall(SYS_futex, word, FUTEX_WAKE, INT32_MAX, nullptr, nullptr, 0);
}

void mark_lost_locked() {
    g_present.shutdown();
    g_native_frames.clear();
#ifdef PW12_TEST
    g_dxgi_frame.reset();
    g_dxgi_failed_size = 0;
#endif
    g_frame.reset();
    if (g_frame.fd >= 0) {
        ::close(g_frame.fd);
        g_frame.fd = -1;
    }
    if (g_vk_header) {
        __atomic_store_n(&g_vk_header->lost, 1u, __ATOMIC_RELEASE);
        wake_all_locked(&g_vk_header->ready);
        wake_all_locked(&g_vk_header->completed);
        wake_all_locked(&g_vk_header->sleeping);
    }
    if (g_vk_sock >= 0) {
        ::close(g_vk_sock);
        g_vk_sock = -1;
    }
}

bool wait_vk_word(volatile u32* word, u32 seen, u32 ms) {
    timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += long(ms % 1000) * 1000000;
    if (until.tv_nsec >= 1000000000) {
        until.tv_nsec -= 1000000000;
        ++until.tv_sec;
    }
    while (__atomic_load_n(word, __ATOMIC_ACQUIRE) == seen) {
        long r = syscall(SYS_futex, word, FUTEX_WAIT_BITSET, seen, &until, nullptr, FUTEX_BITSET_MATCH_ANY);
        if (r < 0 && errno == ETIMEDOUT) return __atomic_load_n(word, __ATOMIC_ACQUIRE) != seen;
    }
    return true;
}

bool sock_dead(int fd) {
    if (fd < 0) return true;
    pollfd p{fd, 0, 0};
    return poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR | POLLNVAL));
}

NTSTATUS vk_connect(Escape& e) {
    std::lock_guard lk(g_vk_mu);
    if (g_vk_header && (__atomic_load_n(&g_vk_header->lost, __ATOMIC_ACQUIRE) || sock_dead(g_vk_sock))) {
        mark_lost_locked();
        g_vk_header = nullptr;
        g_vk_ring_at = 0;
    }
    if (!g_vk_header) {
        if (!vulkan_available()) return st::NOT_SUPPORTED;
        int mem = static_cast<int>(syscall(SYS_memfd_create, "pntvk", MFD_CLOEXEC));
        if (mem < 0 || ftruncate(mem, kHeaderBytes + kRingSize) != 0) {
            if (mem >= 0) ::close(mem);
            return st::NO_MEMORY;
        }
        u64 base = 0;
        NTSTATUS s = AddressSpace::get().map_view(base, kHeaderBytes + kRingSize, MEM_MAPPED, PAGE_READWRITE, mem, 0, true, nullptr);
        if (!nt_success(s)) {
            ::close(mem);
            return s;
        }
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
            AddressSpace::get().unmap_view(base);
            ::close(mem);
            return st::INSUFFICIENT_RESOURCES;
        }
        const timeval patience{kTransportPatience.count(), 0};  // a daemon that hangs is one that is lost
        setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
        int pid = spawn_vulkan({sv[1], mem, log_fd()});
        ::close(sv[1]);
        if (pid < 0) {
            ::close(mem);
            AddressSpace::get().unmap_view(base);
            ::close(sv[0]);
            return st::UNSUCCESSFUL;
        }
        PN_INFO("[vulkan] daemon started, process %d", pid);
        g_frame.fd = mem;
        g_vk_sock = sv[0];
        g_vk_ring_at = base;
        g_vk_header = reinterpret_cast<Header*>(base);
    }
    if (!wait_vk_word(&g_vk_header->ready, 0, 5000) || __atomic_load_n(&g_vk_header->lost, __ATOMIC_ACQUIRE)) {
        logf("[vulkan] daemon did not start");
        mark_lost_locked();
        return st::UNSUCCESSFUL;
    }
    if (g_vk_header->version != kProtocolVersion) {
        logf("[vulkan] daemon speaks version %u, not %u", g_vk_header->version, kProtocolVersion);
        mark_lost_locked();
        return st::NOT_SUPPORTED;
    }
    e.a = g_vk_header->version;
    e.b = g_vk_header->api_version;
    e.p = g_vk_ring_at;
    return st::SUCCESS;
}

NTSTATUS vk_query_info(Escape& e) {
    std::lock_guard lk(g_vk_mu);
    if (!g_vk_header) return st::INVALID_PARAMETER;
    if (sock_dead(g_vk_sock)) mark_lost_locked();
    e.a = g_vk_header->version;
    e.b = g_vk_header->api_version;
    e.p = g_vk_header->lost ? 0 : g_vk_ring_at;
    return g_vk_header->lost ? st::UNSUCCESSFUL : st::SUCCESS;
}

// Take the one-shot FD over the existing private socket. A missing FD or
// mmap failure lets the ICD destroy the buffer and use the cached fallback.
// A short control exchange loses framing and requires reconnecting instead.
bool receive_frame_locked(u32 flags, u64 handle, size_t bytes, void*& pixels) {
    ControlHeader control{ControlKind::MapMemoryFd, 0, 0, flags, handle};
    ssize_t sent;
    do sent = send(g_vk_sock, &control, sizeof(control), MSG_NOSIGNAL);
    while (sent < 0 && errno == EINTR);
    if (sent != sizeof(control)) return false;
    u32 id = 0;
    std::vector<int> fds;
    const auto got = recv_fds(g_vk_sock, &id, sizeof(id), fds);
    pixels = MAP_FAILED;
    if (got == sizeof(id) && id == 1 && fds.size() == 1)
        pixels = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fds.front(), 0);
    for (int fd : fds) ::close(fd);
    return got == sizeof(id);
}

#ifdef PW12_TEST
bool prepare_dxgi_locked(const PresentFrameReq& frame, const NativeFrame*& native) {
    const size_t bytes = frame.bytes();
    if (g_dxgi_frame && bytes <= g_dxgi_frame->bytes()) {
        native = g_dxgi_frame.get();
        return true;
    }
    if (bytes == g_dxgi_failed_size) return true;
    const u64 size = (u64(frame.width) << 32) | frame.height;
    void* pixels;
    if (!receive_frame_locked(kDXGIFrameFd, size, bytes, pixels)) return false;
    g_dxgi_frame.reset();
    if (pixels == MAP_FAILED) {
        g_dxgi_failed_size = bytes;
        return true;
    }
    g_dxgi_failed_size = 0;
    const CreatePresentBufferReq req{0, frame.width, frame.height};
    g_dxgi_frame = std::make_unique<NativeFrame>(req, pixels);
    native = g_dxgi_frame.get();
    native->sync(bytes);
    PN_INFO("[vulkan] shared DXGI present %ux%u", frame.width, frame.height);
    return true;
}
#endif

bool map_present_locked(const CreatePresentBufferReq& req, CreatePresentBufferReply& out) {
    out.mapped = 0;
    if (!out.buffer || out.reserved) return true;
    const size_t bytes = size_t(req.width) * req.height * 4;
    void* pixels;
    if (!receive_frame_locked(kPresentBufferFd, out.buffer, bytes, pixels)) return false;
    if (pixels != MAP_FAILED) {
        auto [it, inserted] = g_native_frames.try_emplace(out.buffer, req, pixels);
        if (!inserted) {
            munmap(pixels, bytes);
            return false;
        }
        it->second.sync(bytes);
        out.mapped = 1;
        PN_INFO("[vulkan] shared present %ux%u", req.width, req.height);
    }
    return true;
}

NTSTATUS vk_map_memory_fd(Escape& e) {
    // Presentation buffers must never be mapped into the guest address space.
    if (e.b == kPresentBufferFd || e.b == kDXGIFrameFd) return st::INVALID_PARAMETER;
    std::lock_guard lk(g_vk_mu);
    const u64 size = e.p;
    if (g_vk_sock < 0 || !size || size > kMaxMemoryMapBytes || (size & 0xFFFull) != 0) return st::INVALID_PARAMETER;
    ControlHeader req{ControlKind::MapMemoryFd, e.a, 0, e.b, size};
    if (send(g_vk_sock, &req, sizeof req, MSG_NOSIGNAL) != sizeof req) {
        mark_lost_locked();
        return st::UNSUCCESSFUL;
    }
    u32 id = 0;
    std::vector<int> fds;
    if (recv_fds(g_vk_sock, &id, sizeof id, fds) != sizeof id || !id || fds.size() != 1) {
        for (int fd : fds) ::close(fd);
        if (sock_dead(g_vk_sock)) mark_lost_locked();
        return st::NO_MEMORY;
    }
    u64 base = 0;
    // WOW64 map results must fit the guest pointer, including the last byte.
    const u64 mask = (e.b & kMappedAllocation) && (e.b & kMappedLowAddress) ? UINT32_MAX : 0;
    NTSTATUS s = AddressSpace::get().map_view(base, size, MEM_MAPPED, PAGE_READWRITE, fds[0], 0, true, nullptr, mask);
    ::close(fds[0]);
    if (!nt_success(s)) return s;
    e.b = id;
    e.p = base;
    return st::SUCCESS;
}

// Use the same physical client coordinates as D3DKMTPresent, independent of
// the DPI mode selected by user32 on the calling thread.
NTSTATUS surface_extent(Escape& e) {
    UserGuard lock;
    auto* w = window(e.p);
    if (!w || w->destroying || w->dead) return st::INVALID_HANDLE;
    e.a = e.b = 0;
    if (!(w->style() & WS_MINIMIZE) && w->client().width() > 0 && w->client().height() > 0) {
        e.a = w->client().width();
        e.b = w->client().height();
    }
    return st::SUCCESS;
}

i32 check_frame(const PresentFrameReq& frame, Window* w, bool stretch, Rect& client) {
    if (!w || (!stretch && (w->destroying || w->dead))) return kSurfaceLost;
    client = {0, 0, w->client().width(), w->client().height()};
    if ((w->style() & WS_MINIMIZE) || client.empty() ||
        (!stretch && (client.width() != i32(frame.width) || client.height() != i32(frame.height)))) return kOutOfDate;
    return 0;
}

i32 publish_locked(const PresentFrameReq& frame, Window* w, bool stretch, const void* pixels, u32 background) {
    Rect client;
    if (const auto error = check_frame(frame, w, stretch, client)) return error;
    const i32 width = i32(frame.width), height = i32(frame.height);
    Bitmap b;
    b.width = width;
    b.height = height;
    b.dib_bits = reinterpret_cast<u64>(pixels);
    b.dib_stride = width * 4;
    const Rect bounds{0, 0, width, height};
    const u64 h = window_dc(w, false);
    auto d = dc_get(h);
    const bool valid = d && d->surface;
    if (valid) {
        Rect src = bounds, dst = client;
        if (background && (client.width() != width || client.height() != height)) {
            // Align the top and leading edges. Sample the real client extent
            // here, so a concurrent resize cannot introduce a stretched frame.
            const i32 cx = std::min(client.width(), width);
            const i32 cy = std::min(client.height(), height);
            const bool rtl = mirrored(w);
            const i32 sx = rtl ? width - cx : 0, dx = rtl ? client.width() - cx : 0;
            src = {sx, 0, sx + cx, cy};
            dst = {dx, 0, dx + cx, cy};
            if (cx < client.width()) {
                const Rect side = rtl ? Rect{0, 0, dx, cy} : Rect{cx, 0, client.width(), cy};
                fill(*d, offset(side, d->org_x, d->org_y), background);
            }
            if (cy < client.height()) {
                const Rect below{0, cy, client.width(), client.height()};
                fill(*d, offset(below, d->org_x, d->org_y), background);
            }
        }
        put_frame(*d, dst, b, src, frame.format == 37 || frame.format == 43);
    }
    if (h) release_dc(h);
    return valid ? 0 : kSurfaceLost;
}

i32 publish_frame(PresentFrameReq frame, bool stretch, u32 interval, const void* pixels, u32 background) {
    // Vulkan has already consumed the semaphore waits and completed the
    // copy to its private buffer. The application's device-local image can
    // be reacquired immediately. Only native buffers can outlive this RPC.
    if (frame.native_buffer && !stretch && interval == 1 && g_present.start()) {
        const auto it = g_native_frames.find(frame.native_buffer);
        if (it == g_native_frames.end() || it->second.lost_window.load()) return kSurfaceLost;
        UserGuard lock;
        auto* w = window(frame.hwnd);
        Rect client;
        if (const auto error = check_frame(frame, w, false, client)) return error;
        frame.hwnd = w->hwnd;  // include the generation even for a short HWND
        g_present.enqueue(frame, it->second);
        return 0;
    }
    for (u32 i = 0; i < interval; ++i) dxgk::wait_for_vertical_blank();
    UserGuard lock;
    return publish_locked(frame, window(frame.hwnd), stretch, pixels, background);
}

NTSTATUS vk_query(Escape& e) {
    if (!e.p) return st::INVALID_PARAMETER;
    auto* qb = gp<QueryBuffer>(e.p);
    if (qb->in_size > kMaxQueryBytes || qb->out_size > kMaxQueryBytes) return st::BUFFER_OVERFLOW;
    if (qb->in_size && !qb->in_ptr) return st::INVALID_PARAMETER;
    if (qb->out_size && !qb->out_ptr) return st::INVALID_PARAMETER;

    std::unique_lock lk(g_vk_mu);
    if (g_vk_sock < 0 || sock_dead(g_vk_sock)) {
        mark_lost_locked();
        return st::UNSUCCESSFUL;
    }

    std::vector<u8> send_buf(sizeof(ControlHeader) + qb->in_size);
    ControlHeader hdr{ControlKind::Query, qb->op, qb->in_size, e.a, 0};
    std::memcpy(send_buf.data(), &hdr, sizeof(hdr));
    if (qb->in_size) std::memcpy(send_buf.data() + sizeof(hdr), gp<const void>(qb->in_ptr), qb->in_size);

    if (hdr.op == kDXGISharedPresent) return st::INVALID_PARAMETER;
    const Op op = static_cast<Op>(hdr.op);
    CreatePresentBufferReq create{};
    if (op == Op::CreatePresentBuffer) {
        if (hdr.size != sizeof(create) || qb->out_size != sizeof(CreatePresentBufferReply)) return st::INVALID_PARAMETER;
        std::memcpy(&create, send_buf.data() + sizeof(hdr), sizeof(create));
        if (!create.device || !create.width || create.width > kPresentLimit ||
            !create.height || create.height > kPresentLimit) return st::INVALID_PARAMETER;
    }
    PresentFrameReq frame{};
#ifdef PW12_TEST
    const bool dxgi = hdr.op == kDXGIPresent;
#else
    constexpr bool dxgi = false;
#endif
    u32 interval = 1, background = 0;
    if (dxgi) {
        if (hdr.size == sizeof(DXGIUnscaledPresent)) {
            DXGIUnscaledPresent unscaled;
            std::memcpy(&unscaled, send_buf.data() + sizeof(hdr), sizeof(unscaled));
            if (unscaled.reserved || unscaled.background_rgb > 0xffffffu) return st::INVALID_PARAMETER;
            background = unscaled.background_rgb | 0xff000000u;
            hdr.size = sizeof(DXGIPresent);
            send_buf.resize(sizeof(hdr) + hdr.size);
            std::memcpy(send_buf.data(), &hdr, sizeof(hdr));
        }
        if (hdr.size != sizeof(DXGIPresent) || qb->out_size != sizeof(i32)) return st::INVALID_PARAMETER;
        DXGIPresent request;
        std::memcpy(&request, send_buf.data() + sizeof(hdr), sizeof(request));
        if (!request.valid()) return st::INVALID_PARAMETER;
        frame = request.frame();
        interval = request.interval;
    } else if (op == Op::PresentFrame) {
        if (hdr.size < sizeof(frame) || qb->out_size != sizeof(i32)) return st::INVALID_PARAMETER;
        std::memcpy(&frame, send_buf.data() + sizeof(hdr), sizeof(frame));
        if (hdr.size != frame.packet_size() || !frame.bytes()) return st::INVALID_PARAMETER;
    }
    // No reference into the map survives a wait. Different swapchains may
    // share an HWND during recreation. Compare its slot (a short HWND may
    // omit the generation) to serialize even a synchronous fallback behind
    // its native predecessor, without delaying unrelated windows.
    if (dxgi || op == Op::PresentFrame) {
        if (!g_present.drain(lk, [&](const PresentFrameReq& old) {
                return old.native_buffer == frame.native_buffer || u16(old.hwnd) == u16(frame.hwnd);
            })) return st::UNSUCCESSFUL;
    } else if (op == Op::DestroyBuffer && hdr.size == sizeof(DestroyResourceReq)) {
        DestroyResourceReq resource{};
        std::memcpy(&resource, send_buf.data() + sizeof(hdr), sizeof(resource));
        if (g_native_frames.contains(resource.handle) && !g_present.drain(lk, [&](const PresentFrameReq& old) {
                return old.device == resource.device && old.native_buffer == resource.handle;
            })) return st::UNSUCCESSFUL;
    } else if ((op == Op::DeviceWaitIdle || op == Op::QueueWaitIdle || op == Op::DestroyDevice) &&
               hdr.size == sizeof(u64)) {
        u64 device;
        std::memcpy(&device, send_buf.data() + sizeof(hdr), sizeof(device));
        if (!g_present.drain(lk, [&](const PresentFrameReq& old) { return old.device == device; })) return st::UNSUCCESSFUL;
    }

    const NativeFrame* native = nullptr;
#ifdef PW12_TEST
    if (dxgi) {
        if (!prepare_dxgi_locked(frame, native)) {
            mark_lost_locked();
            return st::UNSUCCESSFUL;
        }
        if (native) {
            hdr.op = kDXGISharedPresent;
            std::memcpy(send_buf.data(), &hdr, sizeof(hdr));
        }
    }
#endif
    if (frame.native_buffer) {
        const auto it = g_native_frames.find(frame.native_buffer);
        if (dxgi || frame.memory || it == g_native_frames.end()) return st::INVALID_PARAMETER;
        native = &it->second;
        if (frame.device != native->device || frame.width != native->width || frame.height != native->height)
            return st::INVALID_PARAMETER;
    } else if (!native && (dxgi || op == Op::PresentFrame)) {
        if (!g_frame.reserve(frame, false)) {
            *gp<i32>(qb->out_ptr) = dxgi ? i32(0x8007000eu) : -1;
            qb->bytes_written = sizeof(i32);
            return st::SUCCESS;
        }
    }

    if (send(g_vk_sock, send_buf.data(), send_buf.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(send_buf.size())) {
        mark_lost_locked();
        return st::UNSUCCESSFUL;
    }

    std::vector<u8> recv_buf(sizeof(ControlReply) + qb->out_size);
    ssize_t got = -1;
    do {
        got = recv(g_vk_sock, recv_buf.data(), recv_buf.size(), 0);
    } while (got < 0 && errno == EINTR);
    if (got < static_cast<ssize_t>(sizeof(ControlReply))) {
        mark_lost_locked();
        return st::UNSUCCESSFUL;
    }

    ControlReply reply{};
    std::memcpy(&reply, recv_buf.data(), sizeof(reply));
    if (reply.status < 0) {
        qb->bytes_written = 0;
        return st::UNSUCCESSFUL;
    }
    const u32 avail = static_cast<u32>(got - static_cast<ssize_t>(sizeof(ControlReply)));
    if (reply.size > avail || reply.size > qb->out_size) {
        qb->bytes_written = 0;
        return st::BUFFER_OVERFLOW;
    }
    if (dxgi || op == Op::PresentFrame) {
        if (reply.size != sizeof(i32)) return st::UNSUCCESSFUL;
        i32 result;
        std::memcpy(&result, recv_buf.data() + sizeof(reply), sizeof(result));
        if (!result) {
            if (native) native->sync(frame.bytes());
            result = publish_frame(frame, dxgi, interval, native ? native->pixels : g_frame.data, background);
            if (dxgi && result == kOutOfDate) result = 0x087a0001;  // DXGI_STATUS_OCCLUDED
            if (dxgi && result == kSurfaceLost) result = i32(0x887a0001u);  // DXGI_ERROR_INVALID_CALL
            std::memcpy(recv_buf.data() + sizeof(reply), &result, sizeof(result));
        }
    } else if (op == Op::CreatePresentBuffer) {
        CreatePresentBufferReply out{};
        if (reply.size != sizeof(out)) return st::UNSUCCESSFUL;
        std::memcpy(&out, recv_buf.data() + sizeof(reply), sizeof(out));
        if (!map_present_locked(create, out)) {
            mark_lost_locked();
            return st::UNSUCCESSFUL;
        }
        std::memcpy(recv_buf.data() + sizeof(reply), &out, sizeof(out));
    } else if (op == Op::DestroyBuffer && !g_native_frames.empty() && hdr.size == sizeof(DestroyResourceReq)) {
        DestroyResourceReq destroy{};
        std::memcpy(&destroy, send_buf.data() + sizeof(hdr), sizeof(destroy));
        const auto it = g_native_frames.find(destroy.handle);
        if (it != g_native_frames.end() && it->second.device == destroy.device) {
            g_native_frames.erase(it);
            if (g_native_frames.empty()) g_present.shutdown();
        }
    } else if (op == Op::DestroyDevice && hdr.size == sizeof(u64)) {
        u64 device;
        std::memcpy(&device, send_buf.data() + sizeof(hdr), sizeof(device));
        std::erase_if(g_native_frames, [device](const auto& entry) { return entry.second.device == device; });
        if (g_native_frames.empty()) g_present.shutdown();
    } else if (op == Op::ReleaseFrame) {
        // Native mappings belong to individual buffers, not the reusable memfd.
        // Both sides must drop their mappings before shrinking the file.
        g_frame.reset(true);
    }
    if (reply.size) std::memcpy(gp<void>(qb->out_ptr), recv_buf.data() + sizeof(ControlReply), reply.size);
    qb->bytes_written = reply.size;
    return st::SUCCESS;
}

}  // namespace

void vulkan_shutdown() {
    if (g_vk_owner.load() != getpid()) return;
    std::lock_guard lk(g_vk_mu);
    mark_lost_locked();
    g_vk_header = nullptr;
    g_vk_ring_at = 0;
}

NTSTATUS vulkan_escape(Escape& e) {
    const pid_t pid = getpid();
    pid_t owner = g_vk_owner.load();
    if (!owner) g_vk_owner.compare_exchange_strong(owner, pid);
    if (owner && owner != pid) return st::UNSUCCESSFUL;
    if (e.op == Escape::Connect) return vk_connect(e);
    if (e.op == Escape::Disconnect) {
        vulkan_shutdown();
        return st::SUCCESS;
    }
    if (e.op == Escape::QueryInfo) return vk_query_info(e);
    // Its memory stays when another thread disconnects, so what is read here once is good to the end.
    Header* header;
    {
        std::lock_guard lk(g_vk_mu);
        if (e.op == Escape::SurfaceExtent && g_present.lost(e.p)) return st::INVALID_HANDLE;
        header = g_vk_header;
    }
    if (!header) return st::INVALID_PARAMETER;
    switch (e.op) {
    case Escape::SurfaceExtent: return surface_extent(e);
    case Escape::MapMemoryFd: return vk_map_memory_fd(e);
    case Escape::Query: return vk_query(e);
    case Escape::Wake:
        syscall(SYS_futex, &header->sleeping, FUTEX_WAKE, 1, nullptr, nullptr, 0);
        return st::SUCCESS;
    case Escape::Wait: {
        __atomic_fetch_add(&header->waiting, 1, __ATOMIC_SEQ_CST);
        NTSTATUS s = st::SUCCESS;
        for (;;) {
            u32 seen = __atomic_load_n(&header->completed, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&header->lost, __ATOMIC_ACQUIRE)) {
                s = st::UNSUCCESSFUL;
                break;
            }
            if (static_cast<i32>(seen - e.a) >= 0) break;
            if (!wait_vk_word(&header->completed, seen, e.b)) {
                std::lock_guard lk(g_vk_mu);
                if (header != g_vk_header || sock_dead(g_vk_sock)) {
                    logf("[vulkan] daemon has ended");
                    if (header == g_vk_header) mark_lost_locked();
                    s = st::UNSUCCESSFUL;
                    break;
                }
                s = st::TIMEOUT;
                break;
            }
        }
        __atomic_fetch_sub(&header->waiting, 1, __ATOMIC_SEQ_CST);
        return s;
    }
    default:
        return st::INVALID_PARAMETER;
    }
}

}  // namespace pn::win32k
