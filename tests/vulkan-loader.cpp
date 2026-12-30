// Runtime loader + manifest discovery. No direct pntvk symbol lookup.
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
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)
int main() {
    std::setbuf(stdout,nullptr);
    HMODULE lib = LoadLibraryW(L"vulkan-1.dll");
    EXPECT(lib);
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkEnumerateInstanceExtensionProperties);
    LOAD(vkCreateInstance);
    uint32_t n = 0;
    OK(vkEnumerateInstanceExtensionProperties(nullptr,&n,nullptr));
    std::printf("Loader extensions %u\n",n);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    OK(vkCreateInstance(&ci,nullptr,&instance));
    LOAD(vkDestroyInstance);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkEnumerateDeviceExtensionProperties);
    LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceFeatures);
    LOAD(vkGetPhysicalDeviceFormatProperties);
    LOAD(vkGetPhysicalDeviceImageFormatProperties);
    LOAD(vkGetPhysicalDeviceSparseImageFormatProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(vkCreateDevice);
    LOAD(vkGetDeviceProcAddr);
    OK(vkEnumeratePhysicalDevices(instance,&n,nullptr));
    EXPECT(n != 0);
    std::vector<VkPhysicalDevice> devices(n);
    OK(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
    const auto pd = devices[0];
    VkPhysicalDeviceProperties p{};
    vkGetPhysicalDeviceProperties(pd, &p);
    std::printf("Loader gpu %s API %u.%u.%u\n",p.deviceName,VK_VERSION_MAJOR(p.apiVersion),VK_VERSION_MINOR(p.apiVersion),VK_VERSION_PATCH(p.apiVersion));
    EXPECT((p.apiVersion==VK_API_VERSION_1_0 || p.apiVersion==VK_API_VERSION_1_1));
    const auto color = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties fmt{};
    vkGetPhysicalDeviceFormatProperties(pd, color, &fmt);
    EXPECT(fmt.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    const bool compute = p.limits.maxComputeWorkGroupInvocations != 0;
    VkFormatFeatureFlags buffers = VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT | VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
    if (compute) buffers |= VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
    EXPECT(!(fmt.bufferFeatures & ~buffers));
    EXPECT(fmt.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
    EXPECT(fmt.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
    const bool storage = fmt.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    EXPECT(!storage || compute);
    vkGetPhysicalDeviceFormatProperties(pd, VK_FORMAT_R32G32_SFLOAT, &fmt);
    EXPECT(fmt.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    vkGetPhysicalDeviceFormatProperties(pd, VK_FORMAT_UNDEFINED, &fmt);
    EXPECT(!fmt.linearTilingFeatures && !fmt.optimalTilingFeatures && !fmt.bufferFeatures);
    VkImageFormatProperties ip{};
    OK(vkGetPhysicalDeviceImageFormatProperties(pd, color, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &ip));
    EXPECT(ip.maxExtent.width > 0 && ip.maxExtent.height > 0 && (ip.sampleCounts & VK_SAMPLE_COUNT_1_BIT) && ip.maxResourceSize);
    EXPECT(p.limits.maxSampleMaskWords && !(ip.sampleCounts & ~0x7fu));
    const auto result = vkGetPhysicalDeviceImageFormatProperties(pd, color, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                                 VK_IMAGE_USAGE_STORAGE_BIT, 0, &ip);
    if (storage) {
        EXPECT(result == VK_SUCCESS && ip.maxExtent.width && ip.maxExtent.height && ip.sampleCounts == VK_SAMPLE_COUNT_1_BIT);
    } else {
        EXPECT(result == VK_ERROR_FORMAT_NOT_SUPPORTED && !ip.maxExtent.width && !ip.maxExtent.height);
        EXPECT(!ip.maxResourceSize && !ip.sampleCounts);
    }
    EXPECT(vkGetPhysicalDeviceImageFormatProperties(pd,color,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,VK_IMAGE_CREATE_SPARSE_BINDING_BIT,&ip)==VK_ERROR_FORMAT_NOT_SUPPORTED);
    n=1;
    vkGetPhysicalDeviceSparseImageFormatProperties(pd, color, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
       VK_IMAGE_TILING_OPTIMAL, &n, nullptr);
    EXPECT(!n);
    n=1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,&family);
    EXPECT(n==1 && family.queueCount==1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    EXPECT(bool(family.queueFlags & VK_QUEUE_COMPUTE_BIT) == compute);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkDestroyDevice);
    DEVICE(vkGetDeviceQueue);
    DEVICE(vkDeviceWaitIdle);
    VkQueue q{};
    vkGetDeviceQueue(device,0,0,&q);
    EXPECT(q);
    OK(vkDeviceWaitIdle(device));
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::printf("Loader formats, device and queue OK\n");
    return 0;
}
