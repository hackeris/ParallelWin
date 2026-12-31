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
    const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(pd, format, &properties);
    auto features = VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
    const bool blit = (properties.optimalTilingFeatures & features) == features;
    std::printf("Transfer gpu %s blit %d\n", gpu.deviceName, int(blit));
    const auto usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageFormatProperties imageSupport{};
    OK(vkGetPhysicalDeviceImageFormatProperties(pd, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0,
                                                &imageSupport));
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
    DEVICE(vkResetCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdFillBuffer);
    DEVICE(vkCmdUpdateBuffer);
    DEVICE(vkCmdCopyBuffer);
    DEVICE(vkCmdCopyBufferToImage);
    DEVICE(vkCmdCopyImage);
    DEVICE(vkCmdBlitImage);
    DEVICE(vkCmdClearColorImage);
    DEVICE(vkCmdCopyImageToBuffer);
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
    VkImage images[3]{};
    VkDeviceMemory imageMemory[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        im.imageType = VK_IMAGE_TYPE_2D;
        im.format = format;
        im.extent = {w, h, 1};
        im.mipLevels = 1;
        im.arrayLayers = 1;
        im.samples = VK_SAMPLE_COUNT_1_BIT;
        im.usage = usage;
        OK(vkCreateImage(device, &im, nullptr, &images[i]));
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device, images[i], &req);
        EXPECT(allocate(req, 0, imageMemory[i]));
        OK(vkBindImageMemory(device, images[i], imageMemory[i], 0));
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
    std::vector<uint32_t> source(words);
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++)
            source[y * w + x] = 0xff000000u | ((x ^ y) << 16) | (y << 8) | x;
    std::vector<uint32_t> payload = source;
    auto cmd = commands[0];
    // Cancel a recording after both sent and unsent commands.
    OK(vkBeginCommandBuffer(cmd, &begin));
    vkCmdUpdateBuffer(cmd, buffers[0], 0, bytes, payload.data());
    vkCmdFillBuffer(cmd, buffers[1], 0, VK_WHOLE_SIZE, 0xfefefefe);
    OK(vkResetCommandBuffer(cmd, VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT));
    OK(vkBeginCommandBuffer(commands[1], &begin));
    vkCmdFillBuffer(commands[1], buffers[0], 0, bytes, 0xabababab);
    OK(vkResetCommandPool(device, pool, VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT));
    OK(vkBeginCommandBuffer(cmd, &begin));
    vkCmdUpdateBuffer(cmd, buffers[0], 0, bytes, payload.data());
    std::fill(payload.begin(), payload.end(), 0);
    constexpr uint32_t fillValue = 0x31028a45;
    vkCmdFillBuffer(cmd, buffers[1], 0, VK_WHOLE_SIZE, fillValue);
    constexpr auto transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    constexpr auto write = VK_ACCESS_TRANSFER_WRITE_BIT;
    constexpr auto read = VK_ACCESS_TRANSFER_READ_BIT;
    constexpr auto srcLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    constexpr auto dstLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    constexpr VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    auto transition = [&](unsigned i, VkImageLayout before, VkImageLayout after, VkFlags src, VkFlags dst) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = src;
        b.dstAccessMask = dst;
        b.oldLayout = before;
        b.newLayout = after;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = images[i];
        b.subresourceRange = range;
        return b;
    };
    VkBufferMemoryBarrier buf[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        buf[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        buf[i].srcAccessMask = write;
        buf[i].dstAccessMask = i ? write : read;
        buf[i].srcQueueFamilyIndex = buf[i].dstQueueFamilyIndex = 0;
        buf[i].buffer = buffers[i];
        buf[i].size = VK_WHOLE_SIZE;
    }
    VkImageMemoryBarrier initial[3];
    for (unsigned i = 0; i < 3; ++i)
        initial[i] = transition(i, VK_IMAGE_LAYOUT_UNDEFINED, dstLayout, 0, write);
    VkMemoryBarrier mem{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mem.srcAccessMask = write;
    mem.dstAccessMask = read | write;
    vkCmdPipelineBarrier(cmd, transfer, transfer, 0, 1, &mem, 2, buf, 3, initial);
    std::memset(initial, 0, sizeof(initial));
    VkBufferImageCopy upload[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        upload[i].bufferOffset = bytes / 2 * i;
        upload[i].imageSubresource = layers;
        upload[i].imageOffset = {0, int(h / 2 * i), 0};
        upload[i].imageExtent = {w, h / 2, 1};
    }
    vkCmdCopyBufferToImage(cmd, buffers[0], images[0], dstLayout, 2, upload);
    std::memset(upload, 0, sizeof(upload));
    VkClearColorValue clear{};
    clear.float32[1] = clear.float32[3] = 1;
    vkCmdClearColorImage(cmd, images[1], dstLayout, &clear, 1, &range);
    clear = {};
    VkImageMemoryBarrier paint[2] = {transition(0, dstLayout, srcLayout, write, read),
                                     transition(1, dstLayout, dstLayout, write, write)};
    vkCmdPipelineBarrier(cmd, transfer, transfer, 0, 0, nullptr, 0, nullptr, 2, paint);
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = layers;
    copy.extent = {w / 2, h, 1};
    vkCmdCopyImage(cmd, images[0], srcLayout, images[1], dstLayout, 1, &copy);
    auto src = transition(1, dstLayout, srcLayout, write, read);
    vkCmdPipelineBarrier(cmd, transfer, transfer, 0, 0, nullptr, 0, nullptr, 1, &src);
    if (blit) {
        VkImageBlit mirror{};
        mirror.srcSubresource = mirror.dstSubresource = layers;
        mirror.srcOffsets[1] = {w, h, 1};
        mirror.dstOffsets[0] = {w, 0, 0};
        mirror.dstOffsets[1] = {0, h, 1};
        vkCmdBlitImage(cmd, images[1], srcLayout, images[2], dstLayout, 1, &mirror, VK_FILTER_NEAREST);
    } else {
        copy.extent = {w, h, 1};
        vkCmdCopyImage(cmd, images[1], srcLayout, images[2], dstLayout, 1, &copy);
    }
    src = transition(2, dstLayout, srcLayout, write, read);
    vkCmdPipelineBarrier(cmd, transfer, transfer, 0, 0, nullptr, 0, nullptr, 1, &src);
    VkBufferImageCopy readback{};
    readback.imageSubresource = layers;
    readback.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(cmd, images[2], srcLayout, buffers[1], 1, &readback);
    std::vector<VkBufferCopy> copyList(regions);
    for (unsigned i = 0; i < regions; ++i)
        copyList[i] = {4u * i, bytes + 4u * i, 4};
    vkCmdCopyBuffer(cmd, buffers[0], buffers[1], regions, copyList.data());
    std::memset(copyList.data(), 0, sizeof(copyList[0]) * copyList.size());
    buf[1].dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, transfer, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, buf + 1, 0, nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    void *mapped = nullptr;
    OK(vkMapMemory(device, bufferMemory[1], 0, outputSize, 0, &mapped));
    auto *pixels = (uint32_t *)mapped;
    unsigned mismatch = 0;
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            unsigned sx = blit ? w - 1 - x : x;
            uint32_t expected = sx < w / 2 ? source[w * y + sx] : 0xff00ff00;
            if (pixels[y * w + x] != expected) ++mismatch;
        }
    for (unsigned i = 0; i < regions; i++)
        if (pixels[words + i] != source[i]) ++mismatch;
    for (unsigned i = 0; i < padding; i++)
        if (pixels[words + regions + i] != fillValue) ++mismatch;
    std::printf("Transfer bytes %u regions %u pixels %u mismatches %u\n", bytes, regions, words, mismatch);
    EXPECT(!mismatch);
    vkUnmapMemory(device, bufferMemory[1]);
    vkDestroyCommandPool(device, pool, nullptr);
    for (unsigned i = 0; i < 3; ++i) {
        vkDestroyImage(device, images[i], nullptr);
        vkFreeMemory(device, imageMemory[i], nullptr);
    }
    for (unsigned i = 0; i < 2; ++i) {
        vkDestroyBuffer(device, buffers[i], nullptr);
        vkFreeMemory(device, bufferMemory[i], nullptr);
    }
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("Transfer OK\n");
    return 0;
}
