// A regular layered framebuffer, independent of multiview or geometry shaders.
// Check the whole view, individual clear rectangles and untouched guard layers.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

int main() {
#ifdef _WIN32
    auto dll = LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
#else
    const char* manifest = std::getenv("PNT_TEST_MANIFEST");
    EXPECT(manifest && *manifest && !setenv("VK_DRIVER_FILES", manifest, 1));
    HMODULE dll = RTLD_DEFAULT;
#endif
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    OK(vkCreateInstance(&ci, nullptr, &instance));
    LOAD(vkGetDeviceProcAddr); LOAD(vkCreateDevice); LOAD(vkDestroyInstance); LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceProperties); LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkGetPhysicalDeviceImageFormatProperties);
    uint32_t count = 1;
    VkPhysicalDevice gpu{};
    auto rc = vkEnumeratePhysicalDevices(instance, &count, &gpu);
    EXPECT((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count == 1 && gpu);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(gpu, &properties);
    const auto& limits = properties.limits;
    constexpr uint32_t width = 8, height = 8, layers = 256;
    constexpr auto format = VK_FORMAT_R8G8B8A8_UNORM;
    constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageFormatProperties formatProps{};
    OK(vkGetPhysicalDeviceImageFormatProperties(gpu, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                usage, 0, &formatProps));
    std::printf("Framebuffer limit %u, array %u, format %u\n", limits.maxFramebufferLayers,
                limits.maxImageArrayLayers, formatProps.maxArrayLayers);
    EXPECT(limits.maxFramebufferLayers >= layers && limits.maxImageArrayLayers >= layers &&
           formatProps.maxArrayLayers >= layers);
    const uint32_t base = std::min(limits.maxImageArrayLayers, formatProps.maxArrayLayers) >= layers + 4 ? 2 : 0;
    const uint32_t total = layers + base * 2;

    const float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    VkDevice device{};
    OK(vkCreateDevice(gpu, &di, nullptr, &device));
    DEVICE(vkGetDeviceQueue); DEVICE(vkQueueSubmit); DEVICE(vkQueueWaitIdle); DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer); DEVICE(vkDestroyBuffer); DEVICE(vkGetBufferMemoryRequirements); DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage); DEVICE(vkDestroyImage); DEVICE(vkGetImageMemoryRequirements); DEVICE(vkBindImageMemory);
    DEVICE(vkCreateImageView); DEVICE(vkDestroyImageView); DEVICE(vkCreateFramebuffer); DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass); DEVICE(vkDestroyRenderPass);
    DEVICE(vkAllocateMemory); DEVICE(vkFreeMemory); DEVICE(vkMapMemory); DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool); DEVICE(vkDestroyCommandPool); DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer); DEVICE(vkEndCommandBuffer); DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdBeginRenderPass); DEVICE(vkCmdEndRenderPass); DEVICE(vkCmdClearAttachments);
    DEVICE(vkCmdCopyImageToBuffer); DEVICE(vkCmdClearColorImage);
    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);
    EXPECT(queue);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
    auto allocate = [&](VkMemoryRequirements req, VkFlags flags, VkDeviceMemory& out) {
        for (uint32_t t = 0; t < memory.memoryTypeCount; ++t) {
            if (!(req.memoryTypeBits & (1u << t)) || (memory.memoryTypes[t].propertyFlags & flags) != flags) continue;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = t;
            return vkAllocateMemory(device, &ai, nullptr, &out) == VK_SUCCESS;
        }
        return false;
    };
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = width * height * total * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    OK(vkCreateBuffer(device, &bi, nullptr, &buffer));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkDeviceMemory bm{}, im{};
    EXPECT(allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, bm));
    OK(vkBindBufferMemory(device, buffer, bm, 0));
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent = {width, height, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = total;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = usage;
    VkImage image{};
    OK(vkCreateImage(device, &ii, nullptr, &image));
    vkGetImageMemoryRequirements(device, image, &req);
    EXPECT(allocate(req, 0, im));
    OK(vkBindImageMemory(device, image, im, 0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, base, layers};
    VkImageView view{};
    OK(vkCreateImageView(device, &vi, nullptr, &view));
    VkAttachmentDescription color{};
    color.format = format;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = color.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference ref{0, color.initialLayout};
    VkSubpassDescription sub{};
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ri.attachmentCount = ri.subpassCount = 1;
    ri.pAttachments = &color;
    ri.pSubpasses = &sub;
    VkRenderPass pass{};
    OK(vkCreateRenderPass(device, &ri, nullptr, &pass));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = pass;
    fi.attachmentCount = 1;
    fi.pAttachments = &view;
    fi.width = width;
    fi.height = height;
    fi.layers = layers;
    VkFramebuffer fb{};
    OK(vkCreateFramebuffer(device, &fi, nullptr, &fb));

    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device, &pc, nullptr, &pool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = pool;
    ca.commandBufferCount = 1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device, &ca, &cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd, &begin));
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.image = image;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, total};
    auto transition = [&](VkPipelineStageFlags src, VkPipelineStageFlags dst, VkImageLayout layout, VkAccessFlags access) {
        b.newLayout = layout;
        b.dstAccessMask = access;
        vkCmdPipelineBarrier(cmd, src, dst, 0, 0, nullptr, 0, nullptr, 1, &b);
        b.oldLayout = layout;
        b.srcAccessMask = access;
    };
    constexpr auto transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    constexpr auto render = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    transition(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, transfer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkClearColorValue blue{{0, 0, 1, 1}};
    vkCmdClearColorImage(cmd, image, b.oldLayout, &blue, 1, &b.subresourceRange);
    transition(transfer, render, color.initialLayout, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    VkClearValue red{};
    red.color = {{1, 0, 0, 1}};
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = pass;
    rp.framebuffer = fb;
    rp.renderArea.extent = {width, height};
    rp.clearValueCount = 1;
    rp.pClearValues = &red;
    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment clear{};
    clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    clear.clearValue.color = {{0, 1, 0, 1}};
    VkClearRect rect{{{2, 1}, {5, 4}}, 1, layers - 3};
    vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
    clear.clearValue.color = {{1, 1, 1, 1}};
    rect = {rp.renderArea, layers - 2, 2};
    vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
    vkCmdEndRenderPass(cmd);
    transition(render | transfer, transfer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, total};
    copy.imageExtent = ii.extent;
    vkCmdCopyImageToBuffer(cmd, image, b.oldLayout, buffer, 1, &copy);
    VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    read.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, transfer, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, nullptr, 0, nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    void* mapped{};
    OK(vkMapMemory(device, bm, 0, VK_WHOLE_SIZE, 0, &mapped));
    auto* words = static_cast<const uint32_t*>(mapped);
    uint32_t bad = 0;
    for (uint32_t z = 0; z < total; ++z) {
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                uint32_t expected = 0xffff0000u;
                if (z >= base && z < base + layers) {
                    if (z >= base + layers - 2) expected = 0xffffffffu;
                    else if (z > base && x >= 2 && x < 7 && y >= 1 && y < 5) expected = 0xff00ff00u;
                    else expected = 0xff0000ffu;
                }
                const uint32_t value = *words++;
                if (value != expected && ++bad == 1)
                    std::printf("Layer %u pixel %u,%u observed %08x expected %08x\n", z, x, y, value, expected);
            }
        }
    }
    vkUnmapMemory(device, bm);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyFramebuffer(device, fb, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    vkDestroyImageView(device, view, nullptr);
    vkDestroyImage(device, image, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, im, nullptr);
    vkFreeMemory(device, bm, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("Layered framebuffer %u layers, %u mismatches, %u pixels\n", layers, bad, width * height * total);
    EXPECT(!bad);
    return 0;
}
