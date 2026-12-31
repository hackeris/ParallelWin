// Verify Vulkan capability discovery through the system loader. UUIDs
// identify the device and driver for comparison only and are never logged.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)

template<class T> struct Output {
    uint64_t before;
    T value;
    uint64_t after;
    VkStructureType type;

    explicit Output(VkStructureType tag) : before(0x1133), after(0x7799), type(tag) {
        std::memset(&value, 0xa5, sizeof(value));
        value.sType = tag;
        value.pNext = nullptr;
    }
    bool intact() const {
        return before == 0x1133 && after == 0x7799 && value.sType == type && !value.pNext;
    }
};

int main() {
#ifdef _WIN32
    const auto dll = LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
#else
    const char* manifest = std::getenv("PNT_TEST_MANIFEST");
    EXPECT(manifest && *manifest && !setenv("VK_DRIVER_FILES", manifest, 1));
    HMODULE dll = RTLD_DEFAULT;
#endif
    auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    const char* names[]{VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
                        VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
                        VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,
                        VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME};
    VkPhysicalDeviceIDProperties first{};
    for (uint32_t run = 0; run < 2; ++run) {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = 4;
        ci.ppEnabledExtensionNames = names;
        OK(vkCreateInstance(&ci, nullptr, &instance));
        LOAD(vkDestroyInstance);
        LOAD(vkEnumeratePhysicalDevices);
        LOAD(vkGetPhysicalDeviceProperties2KHR);
        LOAD(vkGetPhysicalDeviceExternalBufferPropertiesKHR);
        LOAD(vkGetPhysicalDeviceExternalSemaphorePropertiesKHR);
        LOAD(vkGetPhysicalDeviceExternalFencePropertiesKHR);
        LOAD(vkGetPhysicalDeviceImageFormatProperties2KHR);
        LOAD(vkEnumerateDeviceExtensionProperties);
        uint32_t count = 1;
        VkPhysicalDevice gpu{};
        auto rc = vkEnumeratePhysicalDevices(instance, &count, &gpu);
        EXPECT((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count == 1 && gpu);
        Output<VkPhysicalDeviceIDProperties> identity(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES);
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &identity.value;
        vkGetPhysicalDeviceProperties2KHR(gpu, &properties);
        EXPECT(identity.intact() && properties.pNext == &identity.value);
        const auto& ids = identity.value;
        const uint8_t zero[VK_UUID_SIZE]{};
        EXPECT(!ids.deviceLUIDValid && !ids.deviceNodeMask && !std::memcmp(ids.deviceLUID, zero, VK_LUID_SIZE));
        EXPECT(std::memcmp(ids.deviceUUID, zero, VK_UUID_SIZE) && std::memcmp(ids.driverUUID, zero, VK_UUID_SIZE));
        if (run) {
            EXPECT(!std::memcmp(ids.deviceUUID, first.deviceUUID, VK_UUID_SIZE));
            EXPECT(!std::memcmp(ids.driverUUID, first.driverUUID, VK_UUID_SIZE));
        } else first = ids;

        OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr));
        std::vector<VkExtensionProperties> extensions(count);
        OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data()));
        for (const auto& ext : extensions) {
            for (auto name : {VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
                              VK_KHR_EXTERNAL_FENCE_EXTENSION_NAME, "VK_KHR_external_memory_win32",
                              "VK_KHR_external_semaphore_win32", "VK_KHR_external_fence_win32"})
                EXPECT(std::strcmp(ext.extensionName, name));
        }

        VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.type = VK_IMAGE_TYPE_2D;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        VkPhysicalDeviceExternalImageFormatInfo external{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        info.pNext = &external;
        Output<VkExternalImageFormatProperties> image(VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES);
        VkImageFormatProperties2 result{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        result.pNext = &image.value;
        OK(vkGetPhysicalDeviceImageFormatProperties2KHR(gpu, &info, &result));
        EXPECT(result.imageFormatProperties.maxExtent.width && image.intact());
        EXPECT(image.value.externalMemoryProperties.externalMemoryFeatures == 0xa5a5a5a5u);

        for (auto type : {VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
                          VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
                          VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT}) {
            VkPhysicalDeviceExternalBufferInfo buffer{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
            buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            buffer.handleType = type;
            Output<VkExternalBufferProperties> b(VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES);
            vkGetPhysicalDeviceExternalBufferPropertiesKHR(gpu, &buffer, &b.value);
            const auto& memory = b.value.externalMemoryProperties;
            EXPECT(b.intact() && !memory.externalMemoryFeatures && !memory.exportFromImportedHandleTypes);
            EXPECT(memory.compatibleHandleTypes == type);
            external.handleType = type;
            std::memset(&result.imageFormatProperties, 0xff, sizeof(result.imageFormatProperties));
            EXPECT(vkGetPhysicalDeviceImageFormatProperties2KHR(gpu, &info, &result) == VK_ERROR_FORMAT_NOT_SUPPORTED);
            auto& p = result.imageFormatProperties;
            EXPECT(image.intact() && !p.maxExtent.width && !p.maxExtent.height && !p.maxExtent.depth &&
                   !p.maxMipLevels && !p.maxArrayLayers && !p.sampleCounts && !p.maxResourceSize);
        }
        for (auto type : {VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
                          VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT}) {
            VkPhysicalDeviceExternalSemaphoreInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
            info.handleType = type;
            Output<VkExternalSemaphoreProperties> sem(VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES);
            vkGetPhysicalDeviceExternalSemaphorePropertiesKHR(gpu, &info, &sem.value);
            EXPECT(sem.intact() && !sem.value.exportFromImportedHandleTypes && !sem.value.compatibleHandleTypes &&
                   !sem.value.externalSemaphoreFeatures);
        }
        for (auto type : {VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_FD_BIT, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
                          VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT}) {
            VkPhysicalDeviceExternalFenceInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO};
            info.handleType = type;
            Output<VkExternalFenceProperties> fence(VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES);
            vkGetPhysicalDeviceExternalFencePropertiesKHR(gpu, &info, &fence.value);
            EXPECT(fence.intact() && !fence.value.exportFromImportedHandleTypes && !fence.value.compatibleHandleTypes &&
                   !fence.value.externalFenceFeatures);
        }
        vkDestroyInstance(instance, nullptr);
    }
    auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(proc(nullptr, "vkEnumerateInstanceVersion"));
    uint32_t loaderVersion = VK_API_VERSION_1_0;
    if (version) OK(version(&loaderVersion));
    if (loaderVersion >= VK_API_VERSION_1_1) {
        // A newer loader supplies the promoted dependency itself and may
        // pass a 1.0 request to an older ICD without the properties2 name.
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = 3;
        ci.ppEnabledExtensionNames = names + 1;
        OK(vkCreateInstance(&ci, nullptr, &instance));
        LOAD(vkDestroyInstance);
        LOAD(vkGetPhysicalDeviceExternalBufferPropertiesKHR);
        LOAD(vkGetPhysicalDeviceExternalSemaphorePropertiesKHR);
        LOAD(vkGetPhysicalDeviceExternalFencePropertiesKHR);
        vkDestroyInstance(instance, nullptr);
    }
    std::puts("External capabilities verified, stable IDs and 40 handle queries OK");
    return 0;
}
