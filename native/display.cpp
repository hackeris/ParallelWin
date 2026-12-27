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

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <utility>

namespace display {
namespace {
constexpr int kWidth = 1280;
constexpr int kHeight = 800;
constexpr int kMaxDimension = 4096;
constexpr uint32_t kFrameMagic = 0x46544E50;
struct FrameHeader {
    uint32_t magic, width, height, stride;
    uint64_t sequence;
};

std::string socket_name;
int socket_fd = -1;
std::string lines;
std::deque<int> frame_fds;
void* mapping = MAP_FAILED;
size_t mapped_size = 0;
size_t pixel_offset = 0;
const FrameHeader* header = nullptr;
uint64_t seen = UINT64_MAX;
OHNativeWindow* window = nullptr;

void clear_frame()
{
    if (mapping != MAP_FAILED) munmap(mapping, mapped_size);
    mapping = MAP_FAILED;
    header = nullptr;
    seen = UINT64_MAX;
}

void close_socket()
{
    if (socket_fd >= 0) close(socket_fd);
    socket_fd = -1;
    lines.clear();
    for (const int fd : frame_fds) close(fd);
    frame_fds.clear();
    clear_frame();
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
        send_line("z 1280 800")) return true;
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
    if (next->magic != kFrameMagic || next->width != static_cast<uint32_t>(w) ||
        next->height != static_cast<uint32_t>(h) || next->stride != static_cast<uint32_t>(stride)) {
        munmap(data, length);
        return false;
    }
    clear_frame();
    mapping = data;
    mapped_size = length;
    pixel_offset = static_cast<size_t>(offset);
    header = next;
    return true;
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
        }
        if (lines.size() > 256 * 1024) return false;
    }
    return true;
}

bool present()
{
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
        for (int y = 0; y < handle->height; ++y) {
            auto* dst = reinterpret_cast<uint32_t*>(dest + static_cast<size_t>(y) * handle->stride);
            const auto* src = reinterpret_cast<const uint32_t*>(source +
                (static_cast<size_t>(y) * header->height / handle->height) * header->stride);
            for (int x = 0; x < handle->width; ++x)
                dst[x] = src[x * header->width / handle->width] | 0xff000000;
        }
        rc = OH_NativeBuffer_Unmap(native);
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
    if (id.empty()) return;
    char* end = nullptr;
    const uint64_t surface_id = std::strtoull(id.c_str(), &end, 10);
    if (*end || !surface_id || OH_NativeWindow_CreateNativeWindowFromSurfaceId(surface_id, &window) != 0)
        return;
    if (OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, kWidth, kHeight) != 0 ||
        OH_NativeWindow_NativeWindowHandleOpt(window, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_BGRA_8888) != 0 ||
        OH_NativeWindow_NativeWindowHandleOpt(window, SET_USAGE,
            static_cast<uint64_t>(NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA)) != 0 ||
        OH_NativeWindow_NativeWindowSetScalingModeV2(window, OH_SCALING_MODE_SCALE_TO_WINDOW_V2) != 0 ||
        OH_NativeWindow_NativeWindowHandleOpt(window, SET_TIMEOUT, 8) != 0) {
        OH_NativeWindow_DestroyNativeWindow(window);
        window = nullptr;
    }
}

int poll_frame()
{
    if (socket_name.empty()) return 0;
    if (socket_fd < 0 && !connect_session()) return 1;
    if (!receive()) {
        close_socket();
        return 1;
    }
    if (!header) return 1;
    const uint64_t sequence = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    if (window && sequence != seen && present()) seen = sequence;
    return 2;
}

bool send_line(const std::string& line)
{
    if (socket_fd < 0 || line.size() > 4096 || line.find('\n') != std::string::npos) return false;
    const auto data = line + '\n';
    const ssize_t count = send(socket_fd, data.data(), data.size(), MSG_NOSIGNAL);
    if (count == static_cast<ssize_t>(data.size())) return true;
    if (count >= 0 || (errno != EAGAIN && errno != EINTR)) close_socket();
    return false;
}

void pointer(int x, int y, int buttons)
{
    send_line("m " + std::to_string(x * (kWidth - 1) / 10000) + " " +
              std::to_string(y * (kHeight - 1) / 10000) + " " + std::to_string(buttons));
}
}
