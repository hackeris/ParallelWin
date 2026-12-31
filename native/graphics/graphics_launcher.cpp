#include "graphics_launcher.hpp"
#include "renderer_command.hpp"

#include <AbilityKit/native_child_process.h>
#include <IPCKit/ipc_cparcel.h>
#include <IPCKit/ipc_cremote_object.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <semaphore>
#include <thread>

namespace {
using Descriptors = std::array<int, 4>;
std::mutex create_mutex;
std::mutex pending_mutex;
std::binary_semaphore created{0};
struct Launch {
    Descriptors fds;
    GraphicsRequest request;
};
Launch pending{};

void finish_renderer(int result, OHIPCRemoteProxy* remote, const Launch& launch)
{
    const auto& fds = launch.fds;
    int32_t pid = -1;
    if (remote && result == NCP_NO_ERROR) {
        auto* request = OH_IPCParcel_Create();
        auto* reply = OH_IPCParcel_Create();
        if (request && reply && OH_IPCParcel_WriteFileDescriptor(request, fds[1]) == 0 &&
            OH_IPCParcel_WriteFileDescriptor(request, fds[2]) == 0 && OH_IPCParcel_WriteFileDescriptor(request, fds[3]) == 0) {
            result = OH_IPCRemoteProxy_SendRequest(remote, launch.request, request, reply, nullptr);
            if (result == 0) result = OH_IPCParcel_ReadInt32(reply, &pid);
        } else {
            result = -1;
        }
        if (request) OH_IPCParcel_Destroy(request);
        if (reply) OH_IPCParcel_Destroy(reply);
    }
    if (remote) OH_IPCRemoteProxy_Destroy(remote);
    if (result != 0 || pid <= 0) dprintf(fds[3], "[gpu] HarmonyOS renderer launch failed: %d\n", result);
    send(fds[0], &pid, sizeof(pid), MSG_NOSIGNAL);
    for (int fd : fds) close(fd);
}

void renderer_started(int result, OHIPCRemoteProxy* remote)
{
    std::lock_guard lock(pending_mutex);
    std::thread([result, remote, launch = pending] {
        finish_renderer(result, remote, launch);
        created.release();
    }).detach();
}

void launch_renderer(const Launch& launch)
{
    std::lock_guard lock(create_mutex);
    {
        std::lock_guard work(pending_mutex);
        pending = launch;
    }
    const int result = OH_Ability_CreateNativeChildProcess("libhondows_child.so", renderer_started);
    if (result == NCP_NO_ERROR) created.acquire();
    else finish_renderer(result, nullptr, launch);
}
}

void serve_graphics_launcher(int socket, bool compatible)
{
    for (;;) {
        RendererCommand command{};
        iovec data{&command, sizeof(command)};
        alignas(cmsghdr) char ancillary[CMSG_SPACE(sizeof(Descriptors))]{};
        msghdr message{};
        message.msg_iov = &data;
        message.msg_iovlen = 1;
        message.msg_control = ancillary;
        message.msg_controllen = sizeof(ancillary);
        const auto bytes = recvmsg(socket, &message, MSG_CMSG_CLOEXEC);
        if (bytes < 0 && errno == EINTR) continue;
        if (bytes <= 0) break;
        const auto* rights = CMSG_FIRSTHDR(&message);
        if (!rights || rights->cmsg_level != SOL_SOCKET || rights->cmsg_type != SCM_RIGHTS) continue;
        if (rights->cmsg_len != CMSG_LEN(sizeof(Descriptors))) {
            const auto count = (rights->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < count; ++i) {
                int fd;
                std::memcpy(&fd, CMSG_DATA(rights) + i * sizeof(fd), sizeof(fd));
                close(fd);
            }
            continue;
        }
        Descriptors fds;
        std::memcpy(fds.data(), CMSG_DATA(rights), sizeof(fds));
        if (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) {
            for (int fd : fds) close(fd);
            continue;
        }
        switch (command) {
        case RendererCommand::Direct3D: launch_renderer({fds, compatible ? RunCompatibleRenderer : RunRenderer}); break;
        case RendererCommand::OpenGL: launch_renderer({fds, RunOpenGL}); break;
        case RendererCommand::DeviceInfo: launch_renderer({fds, RunRendererInfo}); break;
        case RendererCommand::Vulkan: launch_renderer({fds, RunVulkan}); break;
        default: for (int fd : fds) close(fd);
        }
    }
    close(socket);
}
