#include "desktop_gl.hpp"

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_ohos.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>
#include <native_window/external_window.h>
#include <native_buffer/native_buffer.h>
#include <qos/qos.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include "frame_gate.hpp"
#include <algorithm>
#include <thread>
#include <pthread.h>
#include <semaphore>

#include "shader_frag.h"
#include "shader_vert.h"

namespace display::gles
{
int trialLog = -1;
namespace
{
using pnt_desktop::DamageRect;
using pnt_desktop::DamageRegions;

long long us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
#define NOTE(...)                                                                                              \
    do {                                                                                                       \
        if (trialLog >= 0)                                                                                     \
            dprintf(trialLog, __VA_ARGS__);                                                                    \
    } while (0)
#define CHECK(call)                                                                                            \
    do {                                                                                                       \
        VkResult r_ = (call);                                                                                  \
        if (r_ != VK_SUCCESS) {                                                                                \
            NOTE("vkwsi error line=%d rc=%d\n", __LINE__, int(r_));                                            \
            return false;                                                                                      \
        }                                                                                                      \
    } while (0)
#define NEED(cond)                                                                                             \
    do {                                                                                                       \
        if (!(cond)) {                                                                                         \
            NOTE("vkwsi missing line=%d\n", __LINE__);                                                         \
            return false;                                                                                      \
        }                                                                                                      \
    } while (0)

constexpr VkDeviceSize kBytes = ((4096ull + 3840ull * 3840 * 4 + 65535) & ~65535ull);
OH_NativeBuffer* native;
struct stat identity;
} // namespace
void release_frame()
{
    release();
    if (native)
        OH_NativeBuffer_Unreference(native);
    native = nullptr;
}
int allocate_frame()
{
    release_frame();
    OH_NativeBuffer_Config config{};
    config.width = kBytes;
    config.height = 1;
    config.format = NATIVEBUFFER_PIXEL_FMT_BLOB;
    config.usage = NATIVEBUFFER_USAGE_MEM_DMA | NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_HW_RENDER |
                   NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE |
                   NATIVEBUFFER_USAGE_MEM_MMZ_CACHE | NATIVEBUFFER_USAGE_CPU_READ_OFTEN;
    native = OH_NativeBuffer_Alloc(&config);
    if (!native)
        return -1;
    auto* win = OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(native);
    int fd = -1;
    if (win) {
        auto* h = OH_NativeWindow_GetBufferHandleFromNative(win);
        if (h && h->fd >= 0 && h->size >= static_cast<int>(kBytes) && fstat(h->fd, &identity) == 0 &&
            lseek(h->fd, 0, SEEK_END) >= static_cast<off_t>(kBytes))
            fd = fcntl(h->fd, F_DUPFD_CLOEXEC, 0);
        OH_NativeWindow_DestroyNativeWindowBuffer(win);
    }
    if (fd >= 0) {
        void* b = mmap(nullptr, kBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (b != MAP_FAILED) {
            memset(b, 0, 4096);
            munmap(b, kBytes);
            return fd;
        }
        close(fd);
    }
    OH_NativeBuffer_Unreference(native);
    native = nullptr;
    return -1;
}

bool received_frame(int fd)
{
    struct stat info{};
    bool ok =
        native && fstat(fd, &info) == 0 && info.st_dev == identity.st_dev && info.st_ino == identity.st_ino;
    NOTE("vkwsi shared frame=%d\n", ok);
    return ok;
}

namespace
{
struct Image {
    VkImage image{};
    VkImageView view{};
    VkFramebuffer framebuffer{};
    VkSemaphore renderDone{};
    DamageRegions pending{};
    bool used = false;
};

struct State {
    VkInstance instance{};
    VkSurfaceKHR surface{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t family = 0;
    VkSwapchainKHR chain{};
    VkFormat format{};
    VkRenderPass pass{};
    VkPipeline pipeline{};
    VkShaderModule modules[2]{};
    VkDescriptorSetLayout setLayout{};
    VkPipelineLayout layout{};
    VkDescriptorPool descriptorPool{};
    VkDescriptorSet descriptorSet{};
    VkCommandPool pool{};
    VkCommandBuffer commands{};
    VkBuffer pixels{};
    VkDeviceMemory memory{};
    void* mapped{};
    VkFence fence{};
    VkSemaphore available{};
    std::vector<Image> images;
    int width = 0, height = 0;
    uint32_t index = UINT32_MAX;
    bool initialized = false;
    bool submitted = false, failed = false;
    long long start = 0, copied = 0, acquired = 0, sent = 0, pixelsDrawn = 0;
    unsigned rects = 0;
    uint32_t delayed = 0;

    bool init(NativeWindow*);
    bool swapchain();
    bool resources();
    bool pipelineInit();
    bool draw(Image&);
    void destroy();
};

State s;

bool State::init(NativeWindow* window)
{
    const char* instanceExtensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_OHOS_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = 2;
    ci.ppEnabledExtensionNames = instanceExtensions;
    CHECK(vkCreateInstance(&ci, nullptr, &instance));
    auto create =
        reinterpret_cast<PFN_vkCreateSurfaceOHOS>(vkGetInstanceProcAddr(instance, "vkCreateSurfaceOHOS"));
    NEED(create);
    VkSurfaceCreateInfoOHOS sci{VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_OHOS};
    sci.window = window;
    CHECK(create(instance, &sci, nullptr, &surface));

    uint32_t n = 0;
    CHECK(vkEnumeratePhysicalDevices(instance, &n, nullptr));
    NEED(n);
    std::vector<VkPhysicalDevice> devices(n);
    CHECK(vkEnumeratePhysicalDevices(instance, &n, devices.data()));
    for (auto gpu : devices) {
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, families.data());
        for (uint32_t i = 0; i < n; ++i) {
            VkBool32 supported = VK_FALSE;
            if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) ||
                vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, surface, &supported) != VK_SUCCESS || !supported)
                continue;
            family = i;
            physical = gpu;
            break;
        }
        if (physical)
            break;
    }
    NEED(physical);
    const char* deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, "VK_OHOS_external_memory"};
    float priority = 1.f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.queueFamilyIndex = family;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 2;
    di.ppEnabledExtensionNames = deviceExtensions;
    CHECK(vkCreateDevice(physical, &di, nullptr, &device));
    vkGetDeviceQueue(device, family, 0, &queue);
    return swapchain() && resources() && pipelineInit();
}

bool State::swapchain()
{
    VkSurfaceCapabilitiesKHR caps{};
    CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    NOTE("vkwsi extent=%ux%u native=%dx%d min=%u max=%u usage=%x alpha=%x tr=%x/%x\n", caps.currentExtent.width,
         caps.currentExtent.height, width, height, caps.minImageCount, caps.maxImageCount,
         caps.supportedUsageFlags, caps.supportedCompositeAlpha, caps.currentTransform,
         caps.supportedTransforms);
    if (caps.currentExtent.width != UINT32_MAX) {
        NEED(caps.currentExtent.width == uint32_t(width) && caps.currentExtent.height == uint32_t(height));
    }
    NEED(uint32_t(width) >= caps.minImageExtent.width && uint32_t(width) <= caps.maxImageExtent.width);
    NEED(uint32_t(height) >= caps.minImageExtent.height && uint32_t(height) <= caps.maxImageExtent.height);
    NEED(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    NEED(caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    uint32_t n = 0;
    CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, nullptr));
    NEED(n);
    std::vector<VkSurfaceFormatKHR> formats(n);
    CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, formats.data()));
    for (auto fmt : formats) {
        NOTE("vkwsi format=%u colorspace=%u\n", fmt.format, fmt.colorSpace);
        if (fmt.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && !format &&
            (fmt.format == VK_FORMAT_R8G8B8A8_UNORM || fmt.format == VK_FORMAT_B8G8R8A8_UNORM))
            format = fmt.format;
    }
    NEED(format);
    VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sc.surface = surface;
    sc.minImageCount = std::max(3u, caps.minImageCount);
    if (caps.maxImageCount)
        sc.minImageCount = std::min(sc.minImageCount, caps.maxImageCount);
    sc.imageFormat = format;
    sc.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sc.imageExtent = {uint32_t(width), uint32_t(height)};
    sc.imageArrayLayers = 1;
    sc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sc.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    NEED(caps.supportedCompositeAlpha);
    sc.compositeAlpha =
        VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
    sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sc.clipped = VK_FALSE;
    CHECK(vkCreateSwapchainKHR(device, &sc, nullptr, &chain));
    CHECK(vkGetSwapchainImagesKHR(device, chain, &n, nullptr));
    std::vector<VkImage> raw(n);
    CHECK(vkGetSwapchainImagesKHR(device, chain, &n, raw.data()));
    images.resize(n);
    for (uint32_t i = 0; i < n; ++i)
        images[i].image = raw[i];
    NOTE("vkwsi selected=%u images=%u\n", format, n);
    return true;
}

bool State::resources()
{
    VkDeviceSize size = VkDeviceSize(width) * height * 4;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    NEED(size <= props.limits.maxStorageBufferRange && 4096 + size <= kBytes);
    NEED(4096 % props.limits.minStorageBufferOffsetAlignment == 0);
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
    b.pNext = &ext;
    b.size = kBytes;
    b.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    CHECK(vkCreateBuffer(device, &b, nullptr, &pixels));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, pixels, &req);
    VkPhysicalDeviceMemoryProperties memoryProps;
    vkGetPhysicalDeviceMemoryProperties(physical, &memoryProps);
    auto getProperties = reinterpret_cast<PFN_vkGetNativeBufferPropertiesOHOS>(
        vkGetDeviceProcAddr(device, "vkGetNativeBufferPropertiesOHOS"));
    NEED(native && getProperties);
    VkNativeBufferPropertiesOHOS properties{VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
    CHECK(getProperties(device, native, &properties));
    NOTE("vkwsi props bytes=%lld require=%lld bits=%x/%x\n", (long long)properties.allocationSize,
         (long long)req.size, req.memoryTypeBits, properties.memoryTypeBits);
    NEED(properties.allocationSize >= req.size);
    req.memoryTypeBits &= properties.memoryTypeBits;
    uint32_t type = UINT32_MAX;
    constexpr auto required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memoryProps.memoryTypeCount; ++i) {
        auto flags = memoryProps.memoryTypes[i].propertyFlags;
        if ((req.memoryTypeBits & (1u << i)) && (flags & required) == required) {
            if (type == UINT32_MAX)
                type = i;
            if (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) {
                type = i;
                break;
            }
        }
    }
    NEED(type != UINT32_MAX);
    NOTE("vkwsi memoryType=%u flags=%x bytes=%llu\n", type, memoryProps.memoryTypes[type].propertyFlags,
         (unsigned long long)req.size);
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.buffer = pixels;
    VkImportNativeBufferInfoOHOS imported{VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS};
    imported.buffer = native;
    imported.pNext = &dedicated;
    a.pNext = &imported;
    a.allocationSize = properties.allocationSize;
    a.memoryTypeIndex = type;
    CHECK(vkAllocateMemory(device, &a, nullptr, &memory));
    CHECK(vkBindBufferMemory(device, pixels, memory, 0));
    CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = pi.poolSizeCount = 1;
    pi.pPoolSizes = &poolSize;
    CHECK(vkCreateDescriptorPool(device, &pi, nullptr, &descriptorPool));
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                         nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &binding;
    CHECK(vkCreateDescriptorSetLayout(device, &li, nullptr, &setLayout));
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descriptorPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &setLayout;
    CHECK(vkAllocateDescriptorSets(device, &ai, &descriptorSet));
    VkDescriptorBufferInfo buffer{pixels, 4096, size};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = descriptorSet;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &buffer;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.queueFamilyIndex = family;
    CHECK(vkCreateCommandPool(device, &cpi, nullptr, &pool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandBufferCount = 1;
    ca.commandPool = pool;
    CHECK(vkAllocateCommandBuffers(device, &ca, &commands));
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(vkCreateFence(device, &fi, nullptr, &fence));
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    CHECK(vkCreateSemaphore(device, &si, nullptr, &available));
    for (auto& im : images) {
        CHECK(vkCreateSemaphore(device, &si, nullptr, &im.renderDone));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = im.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        CHECK(vkCreateImageView(device, &vi, nullptr, &im.view));
    }
    return true;
}

bool State::pipelineInit()
{
    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &color;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = rp.subpassCount = 1;
    rp.pAttachments = &attachment;
    rp.pSubpasses = &sub;
    CHECK(vkCreateRenderPass(device, &rp, nullptr, &pass));
    for (auto& im : images) {
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass = pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &im.view;
        fb.width = width;
        fb.height = height;
        fb.layers = 1;
        CHECK(vkCreateFramebuffer(device, &fb, nullptr, &im.framebuffer));
    }
    VkPushConstantRange constant{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = li.pushConstantRangeCount = 1;
    li.pSetLayouts = &setLayout;
    li.pPushConstantRanges = &constant;
    CHECK(vkCreatePipelineLayout(device, &li, nullptr, &layout));
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (unsigned i = 0; i < 2; i++) {
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = i ? sizeof(shader_frag) : sizeof(shader_vert);
        info.pCode = i ? shader_frag : shader_vert;
        CHECK(vkCreateShaderModule(device, &info, nullptr, &modules[i]));
        auto& stage = stages[i];
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stage.pName = "main";
        stage.module = modules[i];
    }
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0, 0, float(width), float(height), 0, 1};
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    vp.pViewports = &viewport;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState colorState{};
    colorState.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &colorState;
    VkDynamicState scissor = VK_DYNAMIC_STATE_SCISSOR;
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 1;
    dyn.pDynamicStates = &scissor;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &raster;
    gp.pMultisampleState = &ms;
    gp.pColorBlendState = &blend;
    gp.pDynamicState = &dyn;
    gp.layout = layout;
    gp.renderPass = pass;
    CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline));
    return true;
}

bool State::draw(Image& im)
{
    CHECK(vkResetCommandPool(device, pool, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK(vkBeginCommandBuffer(commands, &bi));
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = im.image;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.oldLayout = im.used ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkPipelineStageFlags output = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    vkCmdPipelineBarrier(commands, output, output, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    DamageRect rect{0, 0, width, height};
    if (im.used && im.pending.count) {
        rect = im.pending.rects[0];
        for (uint32_t i = 1; i < im.pending.count; i++) {
            const auto& r = im.pending.rects[i];
            rect.left = std::min(rect.left, r.left);
            rect.top = std::min(rect.top, r.top);
            rect.right = std::max(rect.right, r.right);
            rect.bottom = std::max(rect.bottom, r.bottom);
        }
    }
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = pass;
    rp.framebuffer = im.framebuffer;
    rp.renderArea = {{rect.left, rect.top},
                     {uint32_t(rect.right - rect.left), uint32_t(rect.bottom - rect.top)}};
    pixelsDrawn = (rect.right - rect.left) * (rect.bottom - rect.top);
    rects = im.pending.count;
    vkCmdBeginRenderPass(commands, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &descriptorSet, 0,
                            nullptr);
    vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &width);
    vkCmdSetScissor(commands, 0, 1, &rp.renderArea);
    vkCmdDraw(commands, 3, 1, 0, 0);
    vkCmdEndRenderPass(commands);
    CHECK(vkEndCommandBuffer(commands));
    CHECK(vkResetFences(device, 1, &fence));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = submit.commandBufferCount = submit.signalSemaphoreCount = 1;
    submit.pWaitSemaphores = &available;
    submit.pWaitDstStageMask = &output;
    submit.pCommandBuffers = &commands;
    submit.pSignalSemaphores = &im.renderDone;
    CHECK(vkQueueSubmit(queue, 1, &submit, fence));
    submitted = true;
    return true;
}

void State::destroy()
{
    if (device) {
        vkDeviceWaitIdle(device);
        vkDestroyCommandPool(device, pool, nullptr);
        for (auto& image : images) {
            vkDestroyFramebuffer(device, image.framebuffer, nullptr);
            vkDestroyImageView(device, image.view, nullptr);
            vkDestroySemaphore(device, image.renderDone, nullptr);
        }
        vkDestroyFence(device, fence, nullptr);
        vkDestroySemaphore(device, available, nullptr);
        vkDestroyPipeline(device, pipeline, nullptr);
        for (auto m : modules)
            vkDestroyShaderModule(device, m, nullptr);
        vkDestroyRenderPass(device, pass, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        vkDestroyBuffer(device, pixels, nullptr);
        if (mapped)
            vkUnmapMemory(device, memory);
        vkFreeMemory(device, memory, nullptr);
        vkDestroySwapchainKHR(device, chain, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    if (instance) {
        vkDestroySurfaceKHR(instance, surface, nullptr);
        vkDestroyInstance(instance, nullptr);
    }
    *this = {};
}
} // namespace

namespace
{
bool detach_surface()
{
    s.destroy();
    return true;
}
long long fenceWait;
void finish_read()
{
    if (!s.submitted)
        return;
    VkResult rc = vkWaitForFences(s.device, 1, &s.fence, VK_TRUE, UINT64_MAX);
    fenceWait = us() - s.sent;
    if (rc != VK_SUCCESS) {
        NOTE("vkwsi fence err=%d\n", rc);
        vkDeviceWaitIdle(s.device);
        s.failed = true;
    }
    desktop_probe::end_read(s.mapped);
    s.submitted = false;
}

Result upload(NativeWindow* window, int width, int height, const DamageRegions& updates, uint64_t epoch,
              bool (*stable)(uint64_t))
{
    if (!native || width < 1 || height < 1 || s.failed)
        return Result::Failed;
    s.start = us();
    if (s.width != width || s.height != height)
        s.destroy();
    if (!s.instance) {
        s.start = us();
        s.width = width;
        s.height = height;
        if (!s.init(window))
            return Result::Failed;
    }
    if (!stable(epoch))
        return Result::Changed;
    const bool full = !s.initialized || !updates.count;
    const DamageRect all{0, 0, width, height};
    s.copied = us();
    uint32_t index = s.index;
    if (index == UINT32_MAX) {
        auto ready = vkAcquireNextImageKHR(s.device, s.chain, 0, s.available, VK_NULL_HANDLE, &index);
        if (ready == VK_NOT_READY || ready == VK_TIMEOUT) {
            ++s.delayed;
            return Result::Busy;
        }
        if (ready != VK_SUCCESS && ready != VK_SUBOPTIMAL_KHR)
            return Result::Failed;
        s.index = index;
    }
    if (!desktop_probe::begin_read(s.mapped, epoch, stable))
        return Result::Changed;
    s.acquired = us();
    for (auto& image : s.images) {
        bool entire = full || !image.used;
        for (uint32_t i = 0; !entire && i < updates.count; ++i)
            entire = !image.pending.add(updates.rects[i]);
        if (entire) {
            image.pending.count = 1;
            image.pending.rects[0] = all;
        }
    }
    if (!s.draw(s.images[index])) {
        desktop_probe::end_read(s.mapped);
        return Result::Failed;
    }
    s.initialized = true;
    s.sent = us();
    return Result::Ready;
}

bool present(int width, int height)
{
    if (s.failed || s.index == UINT32_MAX || s.width != width || s.height != height)
        return false;
    auto& im = s.images[s.index];
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = info.swapchainCount = 1;
    info.pWaitSemaphores = &im.renderDone;
    info.pSwapchains = &s.chain;
    info.pImageIndices = &s.index;
    const auto before = us();
    auto result = vkQueuePresentKHR(s.queue, &info);
    const auto after = us();
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        NOTE("vkwsi present error=%d\n", result);
        return false;
    }
    NOTE("vkwsi_frame image=%u copy=%lld acquire=%lld draw=%lld present=%lld pixels=%lld parts=%u delayed=%u "
         "fence=%lld\n",
         s.index, s.copied - s.start, s.acquired - s.copied, s.sent - s.acquired, after - before, s.pixelsDrawn,
         s.rects, s.delayed, fenceWait);
    s.delayed = 0;
    im.pending.count = 0;
    im.used = true;
    s.index = UINT32_MAX;
    return true;
}
class Renderer
{
  public:
    ~Renderer() { stop(); }

    bool start()
    {
        if (running_)
            return caller_ == std::this_thread::get_id();
        caller_ = std::this_thread::get_id();
        running_ = pthread_create(&thread_, nullptr, run, this) == 0;
        return running_;
    }

    bool running() const { return running_; }

    template <class Action> bool invoke(Action action)
    {
        if (!running_ || caller_ != std::this_thread::get_id())
            return false;
        action_ = [](void* data) { (*static_cast<Action*>(data))(); };
        data_ = &action;
        work_.release();
        done_.acquire();
        data_ = nullptr;
        return true;
    }

    void stop()
    {
        if (!running_)
            return;
        action_ = nullptr;
        work_.release();
        pthread_join(thread_, nullptr);
        running_ = false;
    }

  private:
    static void* run(void* arg)
    {
        auto& self = *static_cast<Renderer*>(arg);
#ifdef __OHOS__
        // Best effort. Failure leaves the system's default scheduling policy.
        OH_QoS_SetThreadQoS(QOS_USER_INTERACTIVE);
#endif
        for (;;) {
            self.work_.acquire();
            if (!self.action_)
                break;
            self.action_(self.data_);
            self.done_.release();
            // Publication may overlap the window event loop. It must finish
            // before the next render-thread operation, including destruction.
            finish_read();
        }
        s.destroy();
        return nullptr;
    }

    pthread_t thread_{};
    std::thread::id caller_{};
    bool running_ = false;
    std::binary_semaphore work_{0}, done_{0};
    void (*action_)(void*) = nullptr;
    void* data_ = nullptr;
};

Renderer renderer;
} // namespace

bool detach()
{
    if (!renderer.running())
        return true;
    bool detached = false;
    return renderer.invoke([&] { detached = detach_surface(); }) && detached;
}

void release() { renderer.stop(); }

Result prepare(NativeWindow* window, int width, int height, const uint8_t*,
               const pnt_desktop::DamageRegions& updates, uint64_t epoch, bool (*stable)(uint64_t), Upload& out)
{
    // The shared allocation is imported once. There is no CPU frame copy.
    out = {};
    Result result = Result::Failed;
    if (renderer.start()) {
        renderer.invoke([&] { result = upload(window, width, height, updates, epoch, stable); });
    }
    return result;
}

bool submit(int width, int height)
{
    bool swapped = false;
    return renderer.invoke([&] { swapped = present(width, height); }) && swapped;
}
} // namespace display::gles
