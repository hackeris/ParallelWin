#include "graphics_launcher.hpp"
#ifdef WITH_ZINK
#include "opengl_probe.hpp"
#include "opengl_renderer.hpp"
#endif

#include <IPCKit/ipc_cparcel.h>
#include <IPCKit/ipc_cremote_object.h>
#include <IPCKit/ipc_cskeleton.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace {
std::mutex probe_mutex;
std::condition_variable probe_done;
bool finished = false;
std::array<int, 3> renderer_fds{-1, -1, -1};
GraphicsRequest renderer_request = RunRenderer;

bool probe_vulkan(FILE* log)
{
    std::fputs("Native Child Process (Create with IPC)\n", log);
    void* loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    auto get = loader ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr")) : nullptr;
    if (!get) {
        const char* error = dlerror();
        std::fprintf(log, "Vulkan loader: %s\n", error ? error : "vkGetInstanceProcAddr unavailable");
        return false;
    }
    auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
    auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(get(nullptr, "vkEnumerateInstanceVersion"));
    uint32_t supported = VK_API_VERSION_1_0;
    if (version) version(&supported);
    std::fprintf(log, "Vulkan loader API %u.%u\n", VK_API_VERSION_MAJOR(supported), VK_API_VERSION_MINOR(supported));
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "ParallelWin graphics probe";
    application.apiVersion = supported >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
    VkInstanceCreateInfo config{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    config.pApplicationInfo = &application;
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = create ? create(&config, nullptr, &instance) : VK_ERROR_INCOMPATIBLE_DRIVER;
    if (result != VK_SUCCESS) {
        std::fprintf(log, "vkCreateInstance: %d\n", result);
        dlclose(loader);
        return false;
    }

    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get(instance, "vkEnumeratePhysicalDevices"));
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(get(instance, "vkGetPhysicalDeviceProperties"));
    auto extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(get(instance, "vkEnumerateDeviceExtensionProperties"));
    auto get_features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get(instance, "vkGetPhysicalDeviceFeatures2"));
    auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(get(instance, "vkDestroyInstance"));
    uint32_t count = 0;
    if (enumerate(instance, &count, nullptr) == VK_SUCCESS && count) {
        std::vector<VkPhysicalDevice> devices(count);
        if (enumerate(instance, &count, devices.data()) == VK_SUCCESS) {
            for (const auto device : devices) {
                VkPhysicalDeviceProperties props{};
                properties(device, &props);
                std::fprintf(log, "%s | Vulkan %u.%u.%u\n", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
                             VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));
                uint32_t size = 0;
                if (extensions(device, nullptr, &size, nullptr) != VK_SUCCESS) continue;
                std::vector<VkExtensionProperties> list(size);
                if (extensions(device, nullptr, &size, list.data()) != VK_SUCCESS) continue;
                const auto supports = [&](const char* name) {
                    return std::any_of(list.begin(), list.end(),
                                       [&](const auto& ext) { return std::strcmp(name, ext.extensionName) == 0; });
                };
                for (const char* name : {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                                         "VK_EXT_external_memory_host", "VK_OHOS_external_memory",
                                         "VK_EXT_calibrated_timestamps"}) {
                    std::fprintf(log, "%s: %s\n", name, supports(name) ? "yes" : "no");
                }
                std::fprintf(log, "Vulkan timestamp period: %g ns\n", static_cast<double>(props.limits.timestampPeriod));
                if (get_features) {
                    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
                    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT ordered{
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT};
                    VkPhysicalDeviceShaderTileImageFeaturesEXT tile{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_FEATURES_EXT};
                    if (supports(VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME) ||
                        supports(VK_ARM_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME)) {
                        features.pNext = &ordered;
                    }
                    if (supports(VK_EXT_SHADER_TILE_IMAGE_EXTENSION_NAME)) {
                        tile.pNext = features.pNext;
                        features.pNext = &tile;
                    }
                    get_features(device, &features);
                    std::fprintf(log, "Vulkan blending: dualSrcBlend %u, rasterizationOrderColorAttachmentAccess %u, shaderTileImageColorReadAccess %u\n",
                                 features.features.dualSrcBlend, ordered.rasterizationOrderColorAttachmentAccess, tile.shaderTileImageColorReadAccess);
                }
            }
        }
    } else {
        std::fputs("Vulkan: no physical device\n", log);
    }
    destroy(instance, nullptr);
    dlclose(loader);
    return count != 0;
}

bool probe_renderer(FILE* log)
{
    void* library = dlopen("libhondows_renderer.so", RTLD_NOW | RTLD_LOCAL);
    auto probe = library ? reinterpret_cast<int(*)()>(dlsym(library, "HondowsRendererProbe")) : nullptr;
    if (!probe) {
        const char* error = dlerror();
        std::fprintf(log, "PocketNT Vulkan renderer: %s\n", error ? error : "entry unavailable");
    } else {
        std::fputs("\nPocketNT Vulkan renderer\n", log);
        std::fflush(log);
        if (dup2(fileno(log), STDOUT_FILENO) >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0) {
            const int result = probe();
            std::fprintf(log, "PocketNT renderer status: %d\n", result);
            return result == 0;
        }
    }
    return false;
}

int handle_renderer(const OHIPCParcel* input, OHIPCParcel* output, GraphicsRequest request)
{
    std::lock_guard lock(probe_mutex);
    if (finished || renderer_fds[0] >= 0) return 1909002;
    std::array<int, 3> fds{-1, -1, -1};
    for (int& fd : fds) {
        int received = -1;
        if (OH_IPCParcel_ReadFileDescriptor(input, &received) == 0 && received >= 0) {
            fd = fcntl(received, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            close(received);
        }
        if (fd < 0) break;
    }
    if (fds.back() < 0 || OH_IPCParcel_WriteInt32(output, getpid()) != 0) {
        for (int fd : fds) if (fd >= 0) close(fd);
        return 1909003;
    }
    renderer_fds = fds;
    renderer_request = request;
    probe_done.notify_one();
    return 0;
}

void run_renderer(const std::array<int, 3>& fds, GraphicsRequest request)
{
    pollfd client{request == RunRendererInfo ? fds[1] : fds[0], 0, 0};
    if (poll(&client, 1, 0) != 0) return;
    if (dup2(fds[2], STDERR_FILENO) < 0 || dup2(fds[2], STDOUT_FILENO) < 0) return;
    close(fds[2]);
    if (request == RunRendererInfo) {
        void* library = dlopen("libhondows_renderer.so", RTLD_NOW | RTLD_LOCAL);
        auto info = library ? reinterpret_cast<int(*)(int)>(dlsym(library, "HondowsRendererInfo")) : nullptr;
        _exit(info ? info(fds[1]) : 1);
    }
    // The native child already runs IPC threads. Replacing their descriptors with
    // dup2 can let a later close in the runtime disconnect the renderer.
#ifdef WITH_ZINK
    if (request == RunOpenGL) _exit(run_opengl_renderer(fds[0], fds[1]));
#endif
    if (request == RunCompatibleRenderer) {
        setenv("POCKETNT_GPU_API_1_2", "1", 1);
        setenv("POCKETNT_GPU_LACKS", "host-query-reset,geometry,dual-src,logic-op,null,demote", 1);
        setenv("POCKETNT_GPU_LOG", "1", 1);
    }
    const bool icd = request == RunVulkan;
    void* library = dlopen(icd ? "libhondows_vulkan.so" : "libhondows_renderer.so", RTLD_NOW | RTLD_LOCAL);
    const char* entry = icd ? "HondowsVulkanRun" : "HondowsRendererRun";
    auto run = library ? reinterpret_cast<int(*)(int, int)>(dlsym(library, entry)) : nullptr;
    if (run) _exit(run(fds[0], fds[1]));
    const char* error = dlerror();
    dprintf(STDERR_FILENO, "[gpu] %s: %s\n", entry, error ? error : "unavailable");
}

int handle_probe(uint32_t code, const OHIPCParcel* input, OHIPCParcel* output, void*)
{
    if (OH_IPCSkeleton_GetCallingUid() != getuid()) return 1909001;
#ifndef WITH_ZINK
    if (code == RunOpenGL) return 1909002;
#endif
    if (code == RunRenderer || code == RunCompatibleRenderer || code == RunOpenGL || code == RunRendererInfo || code == RunVulkan)
        return handle_renderer(input, output, static_cast<GraphicsRequest>(code));
    if (code == CloseProbe) {
        std::lock_guard lock(probe_mutex);
        finished = true;
        probe_done.notify_one();
        return 0;
    }
    int fd = -1;
    if (code != RunProbe || OH_IPCParcel_ReadFileDescriptor(input, &fd) != 0 || fd < 0) return 1909002;
    FILE* log = fdopen(fd, "w");
    if (!log) {
        close(fd);
        return 1909003;
    }
    // Keep the driver's allocations and shader compilation away from the UI process.
    GraphicsSupport support = SoftwareOnly;
    if (probe_vulkan(log) && probe_renderer(log)) {
        // The default Windows OpenGL ICD uses the same D3D11 adapter.
        support = Direct3D;
#ifdef WITH_ZINK
        if (probe_zink(log)) support = Direct3DAndZink;
#endif
    }
    std::fclose(log);
    return OH_IPCParcel_WriteInt32(output, support);
}
}

extern "C" __attribute__((visibility("default"))) OHIPCRemoteStub* NativeChildProcess_OnConnect()
{
    return OH_IPCRemoteStub_Create("io.hondows.graphics.probe", handle_probe, nullptr, nullptr);
}

extern "C" __attribute__((visibility("default"))) void NativeChildProcess_MainProc()
{
    std::unique_lock lock(probe_mutex);
    probe_done.wait_for(lock, std::chrono::seconds(25), [] { return finished || renderer_fds[0] >= 0; });
    const auto fds = renderer_fds;
    const auto request = renderer_request;
    lock.unlock();
    if (fds[0] >= 0) run_renderer(fds, request);
}
