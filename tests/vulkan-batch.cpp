// Verify command recording through the Windows Vulkan loader.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <algorithm>
#include <chrono>

#define EXPECT(test)                                                                                                 \
    do {                                                                                                             \
        if (!(test)) {                                                                                               \
            std::printf("FAIL %d %s\n", __LINE__, #test);                                                            \
            return 1;                                                                                                \
        }                                                                                                            \
    } while (0)
#define OK(call)                                                                                                     \
    do {                                                                                                             \
        auto ec = (call);                                                                                            \
        if (ec != VK_SUCCESS) {                                                                                      \
            std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec));                                             \
            return 1;                                                                                                \
        }                                                                                                            \
    } while (0)
#define LOAD(fn)                                                                                                     \
    auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn));                                                       \
    EXPECT(fn)
#define DEVICE(fn)                                                                                                   \
    auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn));                                          \
    EXPECT(fn)

int main() {
    std::setbuf(stdout, nullptr);
    const auto dll = LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    OK(vkCreateInstance(&ci, nullptr, &instance));
    LOAD(vkGetDeviceProcAddr);
    LOAD(vkCreateDevice);
    LOAD(vkDestroyInstance);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceFormatProperties);
    LOAD(vkGetPhysicalDeviceImageFormatProperties);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkGetPhysicalDeviceProperties);
    uint32_t n = 1;
    VkPhysicalDevice pd{};
    auto rc = vkEnumeratePhysicalDevices(instance, &n, &pd);
    EXPECT((rc == VK_INCOMPLETE || rc == VK_SUCCESS) && n == 1 && pd);
    VkPhysicalDeviceProperties gpu{};
    vkGetPhysicalDeviceProperties(pd, &gpu);
    std::printf("Record gpu %s\n", gpu.deviceName);
    const float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    VkDevice device{};
    OK(vkCreateDevice(pd, &di, nullptr, &device));
    DEVICE(vkGetDeviceQueue);
    DEVICE(vkQueueSubmit);
    DEVICE(vkQueueWaitIdle);
    DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);
    DEVICE(vkDestroyBuffer);
    DEVICE(vkGetBufferMemoryRequirements);
    DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);
    DEVICE(vkDestroyImage);
    DEVICE(vkGetImageMemoryRequirements);
    DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);
    DEVICE(vkFreeMemory);
    DEVICE(vkMapMemory);
    DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);
    DEVICE(vkResetCommandPool);
    DEVICE(vkDestroyCommandPool);
    DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);
    DEVICE(vkEndCommandBuffer);
    DEVICE(vkCmdCopyBuffer);
    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);
    EXPECT(queue);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(pd, &memory);
    auto allocate = [&](VkMemoryRequirements req, VkFlags flags, VkDeviceMemory &out) {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
            if (!(req.memoryTypeBits & (1u << i)) || (memory.memoryTypes[i].propertyFlags & flags) != flags) continue;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = i;
            return vkAllocateMemory(device, &ai, nullptr, &out) == VK_SUCCESS;
        }
        return false;
    };
    constexpr unsigned w = 256, h = 64, words = w * h, bytes = words * 4, regions = 3000, padding = 32;
    constexpr unsigned outputSize = bytes + 4 * (regions + padding);
    VkBuffer buffers[2]{};
    VkDeviceMemory bufferMemory[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = i ? outputSize : bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        OK(vkCreateBuffer(device, &bi, nullptr, &buffers[i]));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffers[i], &req);
        EXPECT(allocate(req, i ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) : 0,
                        bufferMemory[i]));
        OK(vkBindBufferMemory(device, buffers[i], bufferMemory[i], 0));
    }
    VkCommandPoolCreateInfo poolCreate{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolCreate.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device, &poolCreate, nullptr, &pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool;
    alloc.commandBufferCount = 2;
    VkCommandBuffer commands[2]{};
    OK(vkAllocateCommandBuffers(device, &alloc, commands));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    constexpr unsigned count = 4096;
    VkCommandBuffer cmd = commands[0];
    using clock = std::chrono::steady_clock;
    std::vector<long long> us;
    for (unsigned run = 0; run < 4; ++run) {
        const auto start = clock::now();
        OK(vkBeginCommandBuffer(cmd, &begin));
        for (unsigned i = 0; i < count; ++i) {
            VkBufferCopy copy{4u * i, 4u * i, 4};
            vkCmdCopyBuffer(cmd, buffers[0], buffers[1], 1, &copy);
        }
        OK(vkEndCommandBuffer(cmd));
        auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - start).count();
        if (run) us.push_back(elapsed);
        OK(vkResetCommandPool(device, pool, 0));
    }
    std::sort(us.begin(), us.end());
    std::printf("Record %u independent copy commands, median %lld us over 3 measured recordings\n", count, us[1]);
    vkDestroyCommandPool(device, pool, nullptr);
    for (unsigned i = 0; i < 2; ++i) {
        vkDestroyBuffer(device, buffers[i], nullptr);
        vkFreeMemory(device, bufferMemory[i], nullptr);
    }
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("Record OK\n");
    return 0;
}
