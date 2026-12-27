#include "display.hpp"

#include <fcntl.h>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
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
constexpr uint32_t kFrameMagic = 0x46544E50;
struct Size {
    int width = 0, height = 0;
    bool operator==(const Size&) const = default;
};

struct FrameHeader {
    uint32_t magic, width, height, stride;
    uint64_t sequence;
};

std::string socket_name;
int socket_fd = -1;
std::string lines;
std::string ime_focus;
uint32_t clipboard_serial = 0;
uint32_t windows_clipboard_revision = 0;
std::string clipboard_expected;
std::string clipboard_reply;
std::deque<int> frame_fds;
void* mapping = MAP_FAILED;
size_t mapped_size = 0;
size_t pixel_offset = 0;
const FrameHeader* header = nullptr;
uint64_t seen = UINT64_MAX;
OHNativeWindow* window = nullptr;
Size requested{1280, 800};
Size sent, frame, displayed, buffer_size;

void clear_frame()
{
    if (mapping != MAP_FAILED) munmap(mapping, mapped_size);
    mapping = MAP_FAILED;
    header = nullptr;
    frame = {};
    displayed = {};
    seen = UINT64_MAX;
}

void close_socket()
{
    if (socket_fd >= 0) close(socket_fd);
    socket_fd = -1;
    sent = {};
    lines.clear();
    ime_focus.clear();
    clipboard_expected.clear();
    clipboard_reply.clear();
    windows_clipboard_revision = 0;
    for (const int fd : frame_fds) close(fd);
    frame_fds.clear();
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

bool connect_session()
{
    sockaddr_un addr{};
    if (socket_name.size() >= sizeof(addr.sun_path) - 1) return false;
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path + 1, socket_name.data(), socket_name.size());
    socket_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (socket_fd < 0) return false;
    const auto len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + socket_name.size());
    if (connect(socket_fd, reinterpret_cast<const sockaddr*>(&addr), len) == 0 &&
        send_size()) return true;
    close_socket();
    return false;
}

bool map_frame(const std::string& line)
{
    if (frame_fds.empty()) return false;
    const int fd = frame_fds.front();
    frame_fds.pop_front();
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
    if (next->magic != kFrameMagic) {
        munmap(data, length);
        return false;
    }
    if (mapping != MAP_FAILED) munmap(mapping, mapped_size);
    mapping = data;
    mapped_size = length;
    pixel_offset = static_cast<size_t>(offset);
    header = next;
    frame = {w, h};
    seen = UINT64_MAX;
    return true;
}

bool frame_ready()
{
    // Win32k sends the new mapping before publishing its first complete frame.
    return __atomic_load_n(&header->width, __ATOMIC_RELAXED) == static_cast<uint32_t>(frame.width) &&
           __atomic_load_n(&header->height, __ATOMIC_RELAXED) == static_cast<uint32_t>(frame.height) &&
           __atomic_load_n(&header->stride, __ATOMIC_RELAXED) == static_cast<uint32_t>(frame.width * 4);
}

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
                frame_fds.push_back(fd);
            }
        }
        if ((msg.msg_flags & MSG_CTRUNC) || frame_fds.size() > 8) return false;
        lines.append(bytes, static_cast<size_t>(n));
        size_t newline;
        while ((newline = lines.find('\n')) != std::string::npos) {
            const auto line = lines.substr(0, newline);
            lines.erase(0, newline + 1);
            if (line.starts_with("f ") && !map_frame(line)) return false;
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

bool present()
{
    if (buffer_size != frame) {
        if (OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, frame.width, frame.height) != 0)
            return false;
        buffer_size = frame;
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
    if (rc == 0) rc = OH_NativeBuffer_Map(native, &pixels);
    if (rc == 0 && pixels) {
        const auto* source = static_cast<const uint8_t*>(mapping) + pixel_offset;
        auto* dest = static_cast<uint8_t*>(pixels);
        const bool same_width = handle->width == frame.width;
        for (int y = 0; y < handle->height; ++y) {
            auto* dst = reinterpret_cast<uint32_t*>(dest + static_cast<size_t>(y) * handle->stride);
            const auto* src = reinterpret_cast<const uint32_t*>(source) +
                (static_cast<size_t>(y) * frame.height / handle->height) * frame.width;
            if (same_width) {
                for (int x = 0; x < handle->width; ++x) dst[x] = src[x] | 0xff000000;
            } else {
                for (int x = 0; x < handle->width; ++x)
                    dst[x] = src[x * frame.width / handle->width] | 0xff000000;
            }
        }
        rc = OH_NativeBuffer_Unmap(native);
        if (rc == 0 && !frame_ready()) rc = -EAGAIN;
    } else if (rc == 0) {
        rc = -EFAULT;
    }
    if (rc == 0) rc = OH_NativeWindow_NativeWindowFlushBuffer(window, buffer, -1, Region{});
    if (rc != 0) OH_NativeWindow_NativeWindowAbortBuffer(window, buffer);
    return rc == 0;
}
}

void begin(std::string name)
{
    end();
    socket_name = std::move(name);
}

void end()
{
    close_socket();
    socket_name.clear();
}

void surface(const std::string& id)
{
    if (window) OH_NativeWindow_DestroyNativeWindow(window);
    window = nullptr;
    seen = UINT64_MAX;
    buffer_size = {};
    if (id.empty()) return;
    char* end = nullptr;
    const uint64_t surface_id = std::strtoull(id.c_str(), &end, 10);
    if (*end || !surface_id || OH_NativeWindow_CreateNativeWindowFromSurfaceId(surface_id, &window) != 0)
        return;
    if (OH_NativeWindow_NativeWindowHandleOpt(window, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_BGRA_8888) != 0 ||
        OH_NativeWindow_NativeWindowHandleOpt(window, SET_USAGE,
            static_cast<uint64_t>(NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA)) != 0 ||
        OH_NativeWindow_NativeWindowSetScalingModeV2(window, OH_SCALING_MODE_SCALE_TO_WINDOW_V2) != 0 ||
        OH_NativeWindow_NativeWindowHandleOpt(window, SET_TIMEOUT, 8) != 0) {
        OH_NativeWindow_DestroyNativeWindow(window);
        window = nullptr;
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

int poll_frame()
{
    if (socket_name.empty()) return 0;
    if (socket_fd < 0 && !connect_session()) return 1;
    if (!send_size()) return header ? 2 : 1;
    if (!receive()) {
        close_socket();
        return 1;
    }
    if (!header) return 1;
    const uint64_t sequence = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    if (!frame_ready()) return displayed.width ? 2 : 1;
    if (window && sequence != seen && present()) {
        seen = sequence;
        displayed = frame;
    }
    return displayed.width ? 2 : 1;
}

bool send_line(const std::string& line)
{
    return line.size() <= 4096 && send_command(line);
}

void pointer(int x, int y, int buttons)
{
    if (!displayed.width) return;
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
