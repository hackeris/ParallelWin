#ifdef __OHOS__
#include "opengl.hpp"

#include <linux/memfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <mutex>

#include "../log.hpp"
#include "../spawn.hpp"
#include "../vm.hpp"
#include "draw.hpp"
#include "window.hpp"

namespace pn::win32k {
namespace {
std::mutex render_lock;
int renderer = -1;
void* transfer = MAP_FAILED;
bool renderer_lost = false;

void disconnect()
{
    if (renderer >= 0) close(renderer);
    renderer = -1;
    if (transfer != MAP_FAILED) munmap(transfer, pntgl::kTransferBytes);
    transfer = MAP_FAILED;
}

bool connect()
{
    const int mem = static_cast<int>(syscall(SYS_memfd_create, "pntgl", MFD_CLOEXEC));
    if (mem < 0) return false;
    int sockets[2]{-1, -1};
    bool ready = ftruncate(mem, pntgl::kTransferBytes) == 0;
    if (ready)
        transfer = mmap(nullptr, pntgl::kTransferBytes, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0);
    ready = transfer != MAP_FAILED && socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) == 0;
    if (ready) {
        const timeval timeout{12, 0};
        renderer = sockets[0];
        ready = setsockopt(renderer, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
                setsockopt(renderer, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0 &&
                spawn_gpu({sockets[1], mem, log_fd()}, true) > 0;
        close(sockets[1]);
    }
    close(mem);
    if (!ready) disconnect();
    return ready;
}

bool present_window(u64 hdc, u32 width, u32 height)
{
    UserGuard guard;
    auto dc = dc_get(hdc);
    const Window* target = dc ? window(dc->hwnd) : nullptr;
    if (!target || !dc->surface) return false;
    const Rect& client = target->client();
    if (client.empty()) return false;

    // The renderer filled the transfer mapping with bottom-up BGRA pixels.
    // Borrow it for this blit while render_lock keeps the next request out.
    Bitmap frame;
    frame.width = width;
    frame.height = height;
    frame.dib_bits = reinterpret_cast<u64>(transfer);
    frame.dib_stride = width * sizeof(u32);
    frame.bottom_up = true;
    put_frame(*dc, Rect{0, 0, client.width(), client.height()}, frame, Rect{0, 0, frame.width, frame.height}, false);

    static bool logged = false;
    if (!logged) {
        logged = true;
        PN_INFO("[opengl] Win32k presented a shared readback to a window (%u x %u)", width, height);
    }
    return true;
}
}

NTSTATUS opengl_escape(u64 packet, u32 size)
{
    auto& vm = AddressSpace::get();
    pntgl::Escape call{};
    if (size != sizeof(call) || !vm.writable(packet, size) ||
        vm.copy_guest(packet, &call, size, false) != size ||
        call.magic != pntgl::kMagic || call.request.input_size > pntgl::kTransferBytes ||
        call.request.output_capacity > pntgl::kTransferBytes) return st::INVALID_PARAMETER;
    auto request = call.request;
    const bool window_present = request.op == pntgl::Op::PresentWindow;
    if (window_present) {
        const auto width = request.args[2], height = request.args[3];
        if (!width || !height || width > pntgl::kMaxSide || height > pntgl::kMaxSide ||
            request.input_size || request.output_capacity) return st::INVALID_PARAMETER;
        request = {pntgl::Op::Present, request.context, 0, width * height * 4};
    }
    if (!window_present && request.output_capacity && !vm.writable(call.output, request.output_capacity))
        return st::ACCESS_VIOLATION;

    std::lock_guard guard(render_lock);
    if (renderer_lost || (renderer < 0 && (request.op != pntgl::Op::Create || !connect()))) return st::NOT_SUPPORTED;
    if (request.input_size && vm.copy_guest(call.input, transfer, request.input_size, false) != request.input_size)
        return st::ACCESS_VIOLATION;

    ssize_t count;
    do count = send(renderer, &request, sizeof(request), MSG_NOSIGNAL);
    while (count < 0 && errno == EINTR);
    if (count == sizeof(request)) {
        do count = recv(renderer, &call.reply, sizeof(call.reply), MSG_TRUNC);
        while (count < 0 && errno == EINTR);
    } else {
        count = -1;
    }
    if (count != sizeof(call.reply) || call.reply.output_size > request.output_capacity) {
        renderer_lost = true;
        disconnect();
        return st::UNSUCCESSFUL;
    }
    if (window_present) {
        const auto& a = call.request.args;
        const u64 hdc = (u64(a[1]) << 32) | a[0];
        if (!call.reply.ok || call.reply.output_size != request.output_capacity ||
            !present_window(hdc, a[2], a[3])) return st::UNSUCCESSFUL;
        call.reply.output_size = 0;
    } else if (call.reply.output_size &&
               vm.copy_guest(call.output, transfer, call.reply.output_size, true) != call.reply.output_size) {
        return st::ACCESS_VIOLATION;
    }
    return vm.copy_guest(packet, &call, size, true) == size ? st::SUCCESS : st::ACCESS_VIOLATION;
}
}
#endif
