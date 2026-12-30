#include "display.hpp"
#include "desktop_gl.hpp"
#include "playback.hpp"
#include "desktop_damage.hpp"

#include <fcntl.h>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <uv.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <utility>

namespace display {
namespace {
constexpr int kMinDimension = 200;
constexpr int kMaxDimension = 3840;  // PocketNT's Win32k screen limit.
using pnt_desktop::DamageHistory;
using pnt_desktop::DamageRect;
using pnt_desktop::FrameHeader;

struct Size {
    int width = 0, height = 0;
    bool operator==(const Size&) const = default;
};

struct BufferVersion {
    uint32_t id;
    uint64_t sequence;
};

struct CopyStatistics {
    uint64_t frames = 0;
    uint64_t partial = 0;
    uint64_t copied_bytes = 0;
    uint64_t full_bytes = 0;
    uint64_t frame_checks = 0;
    uint64_t idle_checks = 0;
    uint64_t write_waits = 0;
    uint64_t copy_races = 0;
    uint64_t gpu_busy = 0;
};

// The window owns buffer circulation. Keep only a bounded number of our
// NativeBuffer references and virtual mappings, never a requested buffer.
// Every access still requires a new request and a signaled release fence.
struct NativeMapping {
    OH_NativeBuffer* native = nullptr;
    const BufferHandle* handle = nullptr;
    void* address = nullptr;
    uint32_t id = 0;
    int fd = -1, width = 0, height = 0, stride = 0, size = 0;
    uint64_t usage = 0;

    bool matches(OH_NativeBuffer* buffer, const BufferHandle& h, uint32_t seq) const {
        return native == buffer && id == seq && handle == &h && address == h.virAddr &&
               fd == h.fd && width == h.width && height == h.height && stride == h.stride &&
               size == h.size && usage == h.usage;
    }

    void release() {
        if (!native) return;
        OH_NativeBuffer_Unmap(native);
        OH_NativeBuffer_Unreference(native);
        *this = {};
    }
};
std::array<NativeMapping, 4> mappings{};

struct PreparedFrame {
    bool accelerated = false;
    bool persistent = false;
    bool ready() const { return buffer || accelerated; }
    OHNativeWindowBuffer* buffer = nullptr;
    BufferVersion* version = nullptr;
    uint64_t sequence = 0;
    uint64_t copied_bytes = 0;
    uint64_t full_bytes = 0;
    long long prepared_us = 0;
    long long prepare_us = 0;
    const char* reason = nullptr;
    unsigned regions = 0;
};

std::string socket_name;
int socket_fd = -1;
uv_loop_t* event_loop = nullptr;
uv_poll_t* socket_watch = nullptr;
void (*frame_available)() = nullptr;
std::string lines;
std::string ime_focus;
uint32_t clipboard_serial = 0;
uint32_t windows_clipboard_revision = 0;
std::string clipboard_expected;
std::string clipboard_reply;
std::deque<int> received_fds;
void* mapping = MAP_FAILED;
size_t mapped_size = 0;
size_t pixel_offset = 0;
const FrameHeader* header = nullptr;
const DamageHistory* damage_history = nullptr;
std::array<BufferVersion, 8> buffer_versions{};
size_t next_buffer_version = 0;
uint64_t seen = UINT64_MAX;
OHNativeWindow* window = nullptr;
uint64_t window_id = 0;
bool use_gles = false;
bool visible = false;
bool shell_ready = false;
PreparedFrame prepared;
Size requested{1280, 800};
Size sent, frame, displayed, buffer_size;
int copy_trace = -1;
bool copy_full_frame = false;
bool trace_timing = false;
CopyStatistics copy_statistics;

long long monotonic_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void reset_buffer_versions()
{
    for (auto& slot : mappings) slot.release();
    buffer_versions = {};
    next_buffer_version = 0;
}

void discard_prepared_frame()
{
    if (prepared.buffer) OH_NativeWindow_NativeWindowAbortBuffer(window, prepared.buffer);
    prepared = {};
}

void clear_frame()
{
    discard_prepared_frame();
    gles::release();
    buffer_size = {};
    if (mapping != MAP_FAILED) munmap(mapping, mapped_size);
    mapping = MAP_FAILED;
    header = nullptr;
    damage_history = nullptr;
    reset_buffer_versions();
    frame = {};
    displayed = {};
    seen = UINT64_MAX;
}

void close_socket_watch()
{
    if (!socket_watch) return;
    uv_close(reinterpret_cast<uv_handle_t*>(socket_watch), [](uv_handle_t* handle) {
        delete reinterpret_cast<uv_poll_t*>(handle);
    });
    socket_watch = nullptr;
}

void close_socket()
{
    close_socket_watch();
    playback::detach();
    if (socket_fd >= 0) close(socket_fd);
    socket_fd = -1;
    sent = {};
    lines.clear();
    ime_focus.clear();
    shell_ready = false;
    clipboard_expected.clear();
    clipboard_reply.clear();
    windows_clipboard_revision = 0;
    for (const int fd : received_fds) close(fd);
    received_fds.clear();
    clear_frame();
}

bool send_command(const std::string& line)
{
    if (socket_fd < 0 || line.find('\n') != std::string::npos) return false;
    const auto data = line + '\n';
    const ssize_t count = send(socket_fd, data.data(), data.size(), MSG_NOSIGNAL);
    if (count == static_cast<ssize_t>(data.size())) return true;
    if (count >= 0 || (errno != EAGAIN && errno != EINTR)) close_socket();
    return false;
}

bool send_size()
{
    if (sent == requested) return true;
    if (!send_line("z " + std::to_string(requested.width) + " " + std::to_string(requested.height))) return false;
    sent = requested;
    return true;
}

bool map_frame(const std::string& line)
{
    if (received_fds.empty()) return false;
    const int fd = received_fds.front();
    received_fds.pop_front();
    int w = 0, h = 0, stride = 0, offset = 0;
    struct stat info{};
    bool valid = std::sscanf(line.c_str(), "f %d %d %d %d", &w, &h, &stride, &offset) == 4 &&
                 w > 0 && w <= kMaxDimension && h > 0 && h <= kMaxDimension &&
                 stride == w * 4 && offset >= static_cast<int>(sizeof(FrameHeader)) && offset <= 4096;
    const size_t length = valid ? static_cast<size_t>(offset) + static_cast<size_t>(h) * stride : 0;
    void* data = MAP_FAILED;
    if (valid) {
        auto size = static_cast<off_t>(-1);
        if (fstat(fd, &info) == 0) size = info.st_size;
        else if (errno == EACCES && fcntl(fd, F_GET_SEALS) >= 0) size = lseek(fd, 0, SEEK_END);
        if (size >= static_cast<off_t>(length)) data = mmap(nullptr, length, PROT_READ, MAP_SHARED, fd, 0);
    }
    close(fd);
    if (data == MAP_FAILED) return false;

    const auto* next = static_cast<const FrameHeader*>(data);
    if (next->magic != pnt_desktop::kFrameMagic) {
        munmap(data, length);
        return false;
    }
    discard_prepared_frame();
    if (mapping != MAP_FAILED) munmap(mapping, mapped_size);
    mapping = data;
    mapped_size = length;
    pixel_offset = static_cast<size_t>(offset);
    header = next;
    damage_history = nullptr;
    if (pixel_offset >= sizeof(FrameHeader) + sizeof(DamageHistory)) {
        const auto* damage = reinterpret_cast<const DamageHistory*>(next + 1);
        if (damage->magic == pnt_desktop::kDamageMagic) damage_history = damage;
    }
    frame = {w, h};
    seen = UINT64_MAX;
    reset_buffer_versions();
    return true;
}

bool frame_ready()
{
    // Win32k sends the new mapping before publishing its first complete frame.
    return __atomic_load_n(&header->width, __ATOMIC_RELAXED) == static_cast<uint32_t>(frame.width) &&
           __atomic_load_n(&header->height, __ATOMIC_RELAXED) == static_cast<uint32_t>(frame.height) &&
           __atomic_load_n(&header->stride, __ATOMIC_RELAXED) == static_cast<uint32_t>(frame.width * 4);
}

bool has_new_frame()
{
    if (!visible || !window || !header) return false;
    // A newly received descriptor may already have valid dimensions but
    // sequence zero still precedes its first completed desktop frame.
    const auto sequence = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    return sequence && sequence != seen && frame_ready();
}

void notify_frame();

bool receive()
{
    for (int attempt = 0; attempt < 8; ++attempt) {
        char bytes[4096];
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 4)];
        iovec io{bytes, sizeof(bytes)};
        msghdr msg{};
        msg.msg_iov = &io;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);
        const ssize_t n = recvmsg(socket_fd, &msg, MSG_CMSG_CLOEXEC);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        for (auto* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
            const size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < count; ++i) {
                int fd;
                std::memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof(fd));
                received_fds.push_back(fd);
            }
        }
        if ((msg.msg_flags & MSG_CTRUNC) || received_fds.size() > 8) return false;
        lines.append(bytes, static_cast<size_t>(n));
        size_t newline;
        while ((newline = lines.find('\n')) != std::string::npos) {
            const auto line = lines.substr(0, newline);
            lines.erase(0, newline + 1);
            if (line.starts_with("f ") && !map_frame(line)) return false;
            if (line == "A") {
                if (received_fds.empty()) return false;
                playback::attach(received_fds.front());
                received_fds.pop_front();
            }
            if (line == "h 1") shell_ready = true;
            if (line.starts_with("I ")) ime_focus = line.substr(2);
            if (line.starts_with("C ")) {
                const auto end = line.data() + line.size();
                uint32_t revision = 0;
                const auto parsed = std::from_chars(line.data() + 2, end, revision);
                if (parsed.ec == std::errc{} && parsed.ptr == end) windows_clipboard_revision = revision;
            }
            if (!clipboard_expected.empty() && line.starts_with(clipboard_expected)) {
                clipboard_reply = line.substr(clipboard_expected.size());
                clipboard_expected.clear();
            }
        }
        if (lines.size() > 256 * 1024) return false;
    }
    return true;
}

bool read_session()
{
    if (!receive()) {
        close_socket();
        return false;
    }
    notify_frame();
    return true;
}

void watch_socket()
{
    if (!event_loop) return;
    // Keep socket reads, frame mappings and the surface on the ArkTS event loop.
    auto* watch = new uv_poll_t;
    if (uv_poll_init_socket(event_loop, watch, socket_fd) != 0) {
        delete watch;
        return;
    }
    socket_watch = watch;
    uv_unref(reinterpret_cast<uv_handle_t*>(watch));
    if (uv_poll_start(watch, UV_READABLE, [](uv_poll_t*, int status, int) {
        if (status < 0) close_socket();
        else read_session();
    }) != 0) close_socket_watch();
}

bool connect_session()
{
    sockaddr_un addr{};
    if (socket_name.size() >= sizeof(addr.sun_path) - 1) return false;
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path + 1, socket_name.data(), socket_name.size());
    socket_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (socket_fd < 0) return false;
    const auto len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + socket_name.size());
    if (connect(socket_fd, reinterpret_cast<const sockaddr*>(&addr), len) == 0 && send_size() && send_line("A")) {
        watch_socket();
        return true;
    }
    close_socket();
    return false;
}

BufferVersion& buffer_version(uint32_t id)
{
    for (auto& entry : buffer_versions)
        if (entry.sequence && entry.id == id) return entry;
    auto& entry = buffer_versions[next_buffer_version++ % buffer_versions.size()];
    entry = {id, 0};
    return entry;
}

int map_pixels(OH_NativeBuffer* native, const BufferHandle& handle, uint32_t id,
               void*& pixels, bool& retained)
{
    NativeMapping* available = nullptr;
    for (auto& slot : mappings) {
        if (slot.native && (slot.native == native || slot.id == id)) {
            if (slot.matches(native, handle, id)) {
                pixels = slot.address;
                retained = true;
                return 0;
            }
            // A replaced allocation must not inherit the old damage history.
            for (auto& entry : buffer_versions)
                if (entry.id == slot.id || entry.id == id) entry.sequence = 0;
            slot.release();
        }
        if (!slot.native) available = &slot;
    }
    const int rc = OH_NativeBuffer_Map(native, &pixels);
    // Keep CPU_WRITE and always submit via FlushBuffer. Leave explicit cache
    // modes and nonstandard mappings on the per-request Map/Unmap path.
    if (rc == 0 && pixels && available && pixels == handle.virAddr &&
        (handle.usage & NATIVEBUFFER_USAGE_CPU_WRITE) &&
        !(handle.usage & (NATIVEBUFFER_USAGE_MEM_MMZ_CACHE | NATIVEBUFFER_USAGE_CPU_READ_OFTEN)) &&
        OH_NativeBuffer_Reference(native) == 0) {
        *available = {native, &handle, pixels, id, handle.fd, handle.width, handle.height,
                      handle.stride, handle.size, handle.usage};
        retained = true;
    }
    return rc;
}

bool same_frame(uint64_t epoch)
{
    if (!damage_history) return true;
    // Keep the pixel reads before the final epoch check.
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return __atomic_load_n(&damage_history->epoch, __ATOMIC_ACQUIRE) == epoch;
}

uint64_t frame_epoch()
{
    return damage_history ? __atomic_load_n(&damage_history->epoch, __ATOMIC_ACQUIRE) : 0;
}

uint64_t copy_pixels(void* pixels, const BufferHandle& handle, DamageRect area)
{
    const auto* source = static_cast<const uint8_t*>(mapping) + pixel_offset;
    auto* dest = static_cast<uint8_t*>(pixels);
    const bool same_width = handle.width == frame.width;
    for (int y = area.top; y < area.bottom; ++y) {
        auto* dst = reinterpret_cast<uint32_t*>(dest + static_cast<size_t>(y) * handle.stride);
        const auto* src = reinterpret_cast<const uint32_t*>(source) +
            (static_cast<size_t>(y) * frame.height / handle.height) * frame.width;
        if (same_width) {
            for (int x = area.left; x < area.right; ++x) dst[x] = src[x] | 0xff000000;
        } else {
            for (int x = area.left; x < area.right; ++x)
                dst[x] = src[x * frame.width / handle.width] | 0xff000000;
        }
    }
    return uint64_t(area.right - area.left) * (area.bottom - area.top) * sizeof(uint32_t);
}

bool prepare_buffer()
{
    if (frame_epoch() & 1) {
        if (copy_trace >= 0) ++copy_statistics.write_waits;
        return false;
    }
    const auto began = trace_timing ? monotonic_us() : 0;
    if (buffer_size != frame) {
        if (OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, frame.width, frame.height) != 0)
            return false;
        buffer_size = frame;
        reset_buffer_versions();
    }
    OHNativeWindowBuffer* buffer = nullptr;
    int fence = -1;
    int rc = OH_NativeWindow_NativeWindowRequestBuffer(window, &buffer, &fence);
    if (fence >= 0) {
        pollfd wait{fence, POLLIN, 0};
        if (::poll(&wait, 1, 8) <= 0 || !(wait.revents & POLLIN)) rc = -ETIMEDOUT;
        close(fence);
    }
    if (!buffer) return false;
    const BufferHandle* handle = OH_NativeWindow_GetBufferHandleFromNative(buffer);
    if (rc == 0 && (!handle || handle->width < 1 || handle->width > kMaxDimension ||
        handle->height < 1 || handle->height > kMaxDimension ||
        handle->format != NATIVEBUFFER_PIXEL_FMT_BGRA_8888 || handle->stride < 4 * handle->width ||
        handle->stride % 4 != 0 || handle->size < 0 ||
        static_cast<size_t>(handle->size) < static_cast<size_t>(handle->height) * handle->stride)) rc = -ERANGE;

    OH_NativeBuffer* native = nullptr;
    void* pixels = nullptr;
    if (rc == 0) rc = OH_NativeBuffer_FromNativeWindowBuffer(buffer, &native);
    bool retained = false;
    uint32_t id = 0;
    if (rc == 0 && !native) rc = -EFAULT;
    if (rc == 0) {
        id = OH_NativeBuffer_GetSeqNum(native);
        rc = map_pixels(native, *handle, id, pixels, retained);
    }
    BufferVersion* version = nullptr;
    uint64_t copied_bytes = 0;
    uint64_t full_bytes = 0;
    uint64_t sequence = 0;
    bool consistent = false;
    const char* copy_reason = copy_full_frame ? "forced" : "no_history";
    unsigned regions_copied = 1;
    if (rc == 0 && pixels) {
        const DamageRect full{0, 0, handle->width, handle->height};
        const bool incremental = !copy_full_frame && damage_history &&
            handle->width == frame.width && handle->height == frame.height;
        const uint64_t epoch = frame_epoch();
        sequence = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
        if (epoch & 1) {
            if (copy_trace >= 0) ++copy_statistics.write_waits;
        } else if (frame_ready()) {
            pnt_desktop::DamageRegions regions{};
            if (incremental) {
                version = &buffer_version(id);
                regions = pnt_desktop::updates_since(*damage_history, version->sequence,
                                                      sequence, frame.width, frame.height);
                copy_reason = version->sequence ? "history_gap" : "no_version";
                version->sequence = 0;
            }
            if (regions.count) {
                copy_reason = "damage";
                regions_copied = regions.count;
                for (unsigned i = 0; i < regions.count; ++i)
                    copied_bytes += copy_pixels(pixels, *handle, regions.rects[i]);
            } else {
                copied_bytes = copy_pixels(pixels, *handle, full);
            }
            full_bytes = uint64_t(handle->width) * handle->height * sizeof(uint32_t);
            consistent = same_frame(epoch);
            if (!consistent && copy_trace >= 0) ++copy_statistics.copy_races;
        }
        if (!retained) rc = OH_NativeBuffer_Unmap(native);
        if (rc == 0 && (!copied_bytes || !consistent || !frame_ready())) rc = -EAGAIN;
    } else if (rc == 0) {
        OH_NativeBuffer_Unmap(native);
        rc = -EFAULT;
    }
    if (rc != 0) {
        OH_NativeWindow_NativeWindowAbortBuffer(window, buffer);
        // If the producer raced this copy, only the buffer just written lost its version.
        if (rc != -EAGAIN) reset_buffer_versions();
        return false;
    }
    prepared.buffer = buffer;
    prepared.version = version;
    prepared.sequence = sequence;
    prepared.copied_bytes = copied_bytes;
    prepared.full_bytes = full_bytes;
    prepared.reason = copy_reason;
    prepared.regions = regions_copied;
    if (trace_timing) {
        prepared.prepared_us = monotonic_us();
        prepared.prepare_us = prepared.prepared_us - began;
    }
    return true;
}

void close_window()
{
    discard_prepared_frame();
    gles::release();
    reset_buffer_versions();
    if (window) OH_NativeWindow_DestroyNativeWindow(window);
    window = nullptr;
    seen = UINT64_MAX;
    buffer_size = {};
}

bool configure_window()
{
    OHNativeWindow* target = nullptr;
    if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(window_id, &target) != 0 || !target) return false;
    const auto format = use_gles ? NATIVEBUFFER_PIXEL_FMT_RGBA_8888 : NATIVEBUFFER_PIXEL_FMT_BGRA_8888;
    const uint64_t usage = NATIVEBUFFER_USAGE_MEM_DMA |
        (use_gles ? NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_HW_TEXTURE : NATIVEBUFFER_USAGE_CPU_WRITE);
    if (OH_NativeWindow_NativeWindowHandleOpt(target, SET_FORMAT, format) == 0 &&
        OH_NativeWindow_NativeWindowHandleOpt(target, SET_USAGE, usage) == 0 &&
        OH_NativeWindow_NativeWindowSetScalingModeV2(target, OH_SCALING_MODE_SCALE_TO_WINDOW_V2) == 0 &&
        OH_NativeWindow_NativeWindowHandleOpt(target, SET_TIMEOUT, 8) == 0) {
        window = target;
        return true;
    }
    OH_NativeWindow_DestroyNativeWindow(target);
    return false;
}

void cpu_fallback()
{
    // The same surface cannot have an EGL and a CPU producer at once.
    // Retry acceleration only at the start of another Windows session.
    close_window();
    use_gles = false;
    if (window_id) configure_window();
}

void open_window()
{
    close_window();
    if (!window_id) return;
    if (!configure_window() && use_gles) cpu_fallback();
}

gles::Result prepare_gles()
{
    const auto began = trace_timing ? monotonic_us() : 0;
    if (!damage_history) return gles::Result::Failed;
    if (buffer_size != frame) {
        // An XComponent may keep its ID while its pixel dimensions change.
        if (!gles::detach() ||
            OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, frame.width, frame.height) != 0)
            return gles::Result::Failed;
        buffer_size = frame;
        seen = UINT64_MAX;
    }
    const auto epoch = frame_epoch();
    if (epoch & 1) {
        if (copy_trace >= 0) ++copy_statistics.write_waits;
        return gles::Result::Changed;
    }
    const auto sequence = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    if (!sequence || !frame_ready()) return gles::Result::Changed;
    pnt_desktop::DamageRegions updates{};
    if (!copy_full_frame)
        updates = pnt_desktop::updates_since(*damage_history, seen, sequence, frame.width, frame.height);
    const auto* src = static_cast<const uint8_t*>(mapping) + pixel_offset;
    const auto stable = [](uint64_t e) { return same_frame(e) && frame_ready(); };
    gles::Upload upload;
    const auto result = gles::prepare(window, frame.width, frame.height, src, updates, epoch, stable, upload);
    if (result == gles::Result::Busy) {
        // No pixels were touched. Preserve the last sequence and retry on VSync.
        if (copy_trace >= 0) ++copy_statistics.gpu_busy;
        return result;
    }
    const auto full = uint64_t(frame.width) * frame.height * 4;
    if (result == gles::Result::Changed) {
        // Keep the last successful sequence for partial uploads. Retrying
        // from it replays every rectangle the interrupted upload touched.
        if (!updates.count || upload.copied_bytes == full) seen = UINT64_MAX;
        if (copy_trace >= 0) ++copy_statistics.copy_races;
    }
    if (result != gles::Result::Ready) return result;

    prepared.accelerated = true;
    prepared.persistent = upload.persistent;
    prepared.sequence = sequence;
    prepared.copied_bytes = upload.copied_bytes;
    prepared.full_bytes = full;
    prepared.reason = updates.count ? "damage" : copy_full_frame ? "forced" : "refresh";
    prepared.regions = updates.count ? updates.count : 1;
    if (trace_timing) {
        prepared.prepared_us = monotonic_us();
        prepared.prepare_us = prepared.prepared_us - began;
    }
    return result;
}

bool prepare_frame()
{
    if (use_gles) {
        const auto result = prepare_gles();
        if (result != gles::Result::Failed) return result == gles::Result::Ready;
        cpu_fallback();
        if (!has_new_frame()) return false;
    }
    return prepare_buffer();
}

void notify_frame()
{
    if (!frame_available || prepared.ready() || !has_new_frame()) return;
    // Consume the pixels on publication. VSync only submits the prepared frame.
    prepare_frame();
    frame_available();
}

void submit_frame()
{
    auto began = trace_timing ? monotonic_us() : 0;
    if (prepared.accelerated) {
        if (!frame_ready()) {
            discard_prepared_frame();
            seen = UINT64_MAX;
            return;
        }
        if (!gles::submit(frame.width, frame.height)) {
            cpu_fallback();
            if (!has_new_frame() || !prepare_buffer()) return;
            began = trace_timing ? monotonic_us() : 0;
        }
    }
    if (prepared.buffer && OH_NativeWindow_NativeWindowFlushBuffer(window, prepared.buffer, -1, Region{}) != 0) {
        discard_prepared_frame();
        reset_buffer_versions();
        return;
    }
    if (prepared.version) prepared.version->sequence = prepared.sequence;
    seen = prepared.sequence;
    displayed = frame;
    if (trace_timing) {
        const auto finished = monotonic_us();
        dprintf(copy_trace,
                "frame time_us=%lld sequence=%llu submit_us=%lld queue_us=%lld copied_bytes=%llu"
                " reason=%s regions=%u checks=%llu backend=%s source=%dx%d waits=%llu races=%llu upload=%s gpu_busy=%llu\n",
                finished, static_cast<unsigned long long>(prepared.sequence), prepared.prepare_us + finished - began,
                began - prepared.prepared_us, static_cast<unsigned long long>(prepared.copied_bytes),
                prepared.reason, prepared.regions,
                static_cast<unsigned long long>(copy_statistics.frame_checks), prepared.accelerated ? "gles" : "cpu",
                frame.width, frame.height, static_cast<unsigned long long>(copy_statistics.write_waits),
                static_cast<unsigned long long>(copy_statistics.copy_races),
                prepared.persistent ? "storage" : prepared.accelerated ? "texture" : "window",
                static_cast<unsigned long long>(copy_statistics.gpu_busy));
    }
    if (copy_trace >= 0) {
        ++copy_statistics.frames;
        if (prepared.copied_bytes < prepared.full_bytes) ++copy_statistics.partial;
        copy_statistics.copied_bytes += prepared.copied_bytes;
        copy_statistics.full_bytes += prepared.full_bytes;
    }
    prepared = {};
}
}

void set_event_loop(uv_loop_s* loop, void (*callback)())
{
    event_loop = loop;
    frame_available = callback;
}

void begin(std::string name, const std::string& home, bool accelerated)
{
    end();
    use_gles = accelerated;
    if (window_id) open_window();
    socket_name = std::move(name);
    const int fd = open((home + "/trace.display").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    char mode = 0;
    const auto count = read(fd, &mode, 1);
    close(fd);
    if (count != 1 || (mode != '1' && mode != '2' && mode != '3')) return;
    copy_full_frame = mode == '2';
    copy_trace = open((home + "/display.log").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    trace_timing = mode == '3' && copy_trace >= 0;
}

void end()
{
    close_socket();
    close_window();
    use_gles = false;
    socket_name.clear();
    if (copy_trace >= 0) {
        dprintf(copy_trace,
                "mode=%s frames=%llu partial=%llu copied_bytes=%llu full_bytes=%llu checks=%llu idle_checks=%llu"
                " write_waits=%llu copy_races=%llu gpu_busy=%llu\n",
                copy_full_frame ? "full" : "damage", static_cast<unsigned long long>(copy_statistics.frames),
                static_cast<unsigned long long>(copy_statistics.partial),
                static_cast<unsigned long long>(copy_statistics.copied_bytes),
                static_cast<unsigned long long>(copy_statistics.full_bytes),
                static_cast<unsigned long long>(copy_statistics.frame_checks),
                static_cast<unsigned long long>(copy_statistics.idle_checks),
                static_cast<unsigned long long>(copy_statistics.write_waits),
                static_cast<unsigned long long>(copy_statistics.copy_races),
                static_cast<unsigned long long>(copy_statistics.gpu_busy));
        close(copy_trace);
        copy_trace = -1;
    }
    copy_statistics = {};
    copy_full_frame = false;
    trace_timing = false;
}

void surface(const std::string& id)
{
    uint64_t value = 0;
    const auto result = std::from_chars(id.data(), id.data() + id.size(), value);
    window_id = result.ec == std::errc{} && result.ptr == id.data() + id.size() ? value : 0;
    open_window();
    notify_frame();
}

void set_visible(bool value)
{
    visible = value;
    if (visible) notify_frame();
    else {
        discard_prepared_frame();
        reset_buffer_versions();
        gles::release();
        buffer_size = {};
        seen = UINT64_MAX;
    }
}

void resize(int width, int height)
{
    if (width < kMinDimension || height < kMinDimension) return;
    const int longest = std::max(width, height);
    if (longest > kMaxDimension) {
        width = std::max<int64_t>(kMinDimension, int64_t{width} * kMaxDimension / longest);
        height = std::max<int64_t>(kMinDimension, int64_t{height} * kMaxDimension / longest);
    }
    requested = {width, height};
}

int poll_session()
{
    if (socket_name.empty()) return 0;
    if (socket_fd < 0 && !connect_session()) return 1;
    if (!send_size()) return header ? 2 : 1;
    if (!socket_watch && !read_session()) return 1;
    return displayed.width ? 2 : 1;
}

bool desktop_ready()
{
    return shell_ready && displayed.width != 0;
}

bool present_frame()
{
    if (copy_trace >= 0) ++copy_statistics.frame_checks;
    if (!prepared.ready() && !has_new_frame()) {
        if (copy_trace >= 0) ++copy_statistics.idle_checks;
        return false;
    }
    if (prepared.ready() || prepare_frame()) {
        submit_frame();
        // A notification may have arrived while the previous buffer was waiting for VSync.
        if (has_new_frame()) prepare_frame();
    }
    return true;
}

bool send_line(const std::string& line)
{
    return line.size() <= 4096 && send_command(line);
}

void pointer(int x, int y, int buttons)
{
    if (!displayed.width) return;
    if (trace_timing && buttons)
        dprintf(copy_trace, "pointer time_us=%lld x=%d y=%d buttons=%d\n", monotonic_us(), x, y, buttons);
    send_line("m " + std::to_string(x * (displayed.width - 1) / 10000) + " " +
              std::to_string(y * (displayed.height - 1) / 10000) + " " + std::to_string(buttons));
}

const std::string& text_focus() { return ime_focus; }

uint32_t clipboard_revision() { return windows_clipboard_revision; }

std::string request_clipboard(const std::string* text, std::optional<uint32_t> revision)
{
    std::string escaped;
    if (text) {
        for (size_t i = 0; i < text->size(); ++i) {
            const char ch = (*text)[i];
            if (ch == '\r' && i + 1 < text->size() && (*text)[i + 1] == '\n') continue;
            if (ch == '\n' || ch == '\r') escaped += "\\n";
            else if (ch == '\\') escaped += "\\\\";
            else escaped += ch;
            if (escaped.size() > kClipboardPayloadLimit) return "too-large";
        }
    }
    if (++clipboard_serial == 0) ++clipboard_serial;
    const auto id = std::to_string(clipboard_serial);
    const std::string reply = "P " + id;
    const std::string command = revision ? "S " + id + ' ' + std::to_string(*revision) : reply;
    clipboard_reply.clear();
    clipboard_expected.clear();
    if (!send_command(text ? command + ' ' + escaped : command)) return "unavailable";
    clipboard_expected = reply + ' ';
    return {};
}

std::string take_clipboard_reply()
{
    auto reply = std::exchange(clipboard_reply, {});
    if (!reply.starts_with("text ")) return reply;
    std::string text = "text ";
    for (size_t i = text.size(); i < reply.size(); ++i) {
        if (reply[i] == '\\' && i + 1 < reply.size()) {
            ++i;
            text += reply[i] == 'n' ? '\n' : reply[i];
        } else {
            text += reply[i];
        }
    }
    return text;
}
}
