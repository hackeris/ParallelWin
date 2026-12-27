#include <IPCKit/ipc_cparcel.h>
#include <IPCKit/ipc_cremote_object.h>
#include <IPCKit/ipc_cskeleton.h>
#include <dlfcn.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace {
std::mutex probe_mutex;
std::condition_variable probe_done;
bool finished = false;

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
    application.pApplicationName = "Hondows graphics probe";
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
                for (const char* required : {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                                              "VK_EXT_external_memory_host", "VK_OHOS_external_memory"}) {
                    bool supported = false;
                    for (const auto& ext : list) supported |= std::strcmp(required, ext.extensionName) == 0;
                    std::fprintf(log, "%s: %s\n", required, supported ? "yes" : "no");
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

void probe_renderer(FILE* log)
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
        }
    }
    // The upstream probe retains its Vulkan objects until this diagnostic process exits.
}

int handle_probe(uint32_t code, const OHIPCParcel* input, OHIPCParcel*, void*)
{
    if (OH_IPCSkeleton_GetCallingUid() != getuid()) return 1909001;
    if (code == 2) {
        std::lock_guard lock(probe_mutex);
        finished = true;
        probe_done.notify_one();
        return 0;
    }
    int fd = -1;
    if (code != 1 || OH_IPCParcel_ReadFileDescriptor(input, &fd) != 0 || fd < 0) return 1909002;
    FILE* log = fdopen(fd, "w");
    if (!log) {
        close(fd);
        return 1909003;
    }
    if (probe_vulkan(log)) probe_renderer(log);
    std::fclose(log);
    return 0;
}
}

extern "C" __attribute__((visibility("default"))) OHIPCRemoteStub* NativeChildProcess_OnConnect()
{
    return OH_IPCRemoteStub_Create("io.hondows.graphics.probe", handle_probe, nullptr, nullptr);
}

extern "C" __attribute__((visibility("default"))) void NativeChildProcess_MainProc()
{
    std::unique_lock lock(probe_mutex);
    probe_done.wait_for(lock, std::chrono::seconds(25), [] { return finished; });
}
