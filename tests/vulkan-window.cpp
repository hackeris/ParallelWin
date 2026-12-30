// Exercise Win32 WSI via the ICD and via the Windows loader.
// Read the client area's pixels through the window DC.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <vector>

struct VkWin32SurfaceCreateInfoKHR {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    HINSTANCE hinstance;
    HWND hwnd;
};
using PFN_vkCreateWin32SurfaceKHR = VkResult(VKAPI_PTR*)(VkInstance, const VkWin32SurfaceCreateInfoKHR*, const VkAllocationCallbacks*, VkSurfaceKHR*);
using PFN_vkGetPhysicalDeviceWin32PresentationSupportKHR = VkBool32(VKAPI_PTR*)(VkPhysicalDevice, uint32_t);

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

static void pump() {
    MSG m{};
    while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

int main(int argc, char** argv) {
    const bool transfer = argc == 2 && !std::strcmp(argv[1], "transfer");
    const bool useMutable = argc == 2 && !std::strcmp(argv[1], "mutable");
    const bool loader = transfer || useMutable || (argc == 2 && !std::strcmp(argv[1], "loader"));
    std::setbuf(stdout, nullptr);
#ifdef __x86_64__
    constexpr auto driver = L"pntvk64.dll";
#else
    constexpr auto driver = L"pntvk.dll";
#endif
    auto dll = LoadLibraryW(loader ? L"vulkan-1.dll" : driver);
    EXPECT(dll);
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, loader ? "vkGetInstanceProcAddr" : "vk_icdGetInstanceProcAddr"));
    const auto physical = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vk_icdGetPhysicalDeviceProcAddr"));
    EXPECT(proc && (loader || physical));
    VkInstance instance{};
    LOAD(vkEnumerateInstanceExtensionProperties);
    LOAD(vkCreateInstance);
    uint32_t count = 1;
    VkExtensionProperties ext{};
    EXPECT(vkEnumerateInstanceExtensionProperties(nullptr, &count, &ext) == VK_INCOMPLETE && count == 1);
    if (!loader) EXPECT(!proc(instance, "vkCreateWin32SurfaceKHR") && !proc(instance, "vkCreateSwapchainKHR"));

    const char* exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, "VK_KHR_win32_surface"};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = 2;
    ci.ppEnabledExtensionNames = exts;
    OK(vkCreateInstance(&ci, nullptr, &instance));
    EXPECT(proc(instance, "vkCreateSwapchainKHR") && proc(instance, "vkQueuePresentKHR"));
    LOAD(vkDestroyInstance);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkCreateDevice);
    LOAD(vkGetDeviceProcAddr);
    LOAD(vkCreateWin32SurfaceKHR);
    LOAD(vkDestroySurfaceKHR);
    LOAD(vkGetPhysicalDeviceWin32PresentationSupportKHR);
    LOAD(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD(vkGetPhysicalDeviceSurfaceSupportKHR);
    LOAD(vkGetPhysicalDeviceSurfaceFormatsKHR);
    LOAD(vkGetPhysicalDeviceSurfacePresentModesKHR);
    if (!loader) {
        EXPECT(physical(instance,"vkGetPhysicalDeviceWin32PresentationSupportKHR"));
        EXPECT(!physical(instance,"vkQueuePresentKHR"));
        EXPECT(!physical(instance,"vkCreateWin32SurfaceKHR"));
    }

    VkPhysicalDevice gpu{};
    count = 1;
    auto rc = vkEnumeratePhysicalDevices(instance, &count, &gpu);
    EXPECT((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count == 1 && gpu);
    EXPECT(vkGetPhysicalDeviceWin32PresentationSupportKHR(gpu, 0));

    const auto module = GetModuleHandleW(nullptr);
    SetProcessDPIAware();
    WNDCLASSW wc{};
    wc.hInstance = module;
    wc.lpszClassName = L"pntvk-direct";
    wc.lpfnWndProc = DefWindowProcW;
    EXPECT(RegisterClassW(&wc));
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Win32 Vulkan", WS_POPUP | WS_VISIBLE,
                                151, 141, 321, 239, nullptr, nullptr, module, nullptr);
    EXPECT(hwnd);
    UpdateWindow(hwnd);
    pump();
    VkWin32SurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    sci.hinstance = module;
    sci.hwnd = hwnd;
    VkSurfaceKHR surface{};
    OK(vkCreateWin32SurfaceKHR(instance, &sci, nullptr, &surface));
    VkBool32 supported = VK_FALSE;
    OK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu, 0, surface, &supported));
    EXPECT(supported);
    OK(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &count, nullptr));
    EXPECT(count == 1);
    VkPresentModeKHR mode;
    OK(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &count, &mode));
    EXPECT(mode == VK_PRESENT_MODE_FIFO_KHR);
    OK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr));
    EXPECT(count && count <= 4);
    std::vector<VkSurfaceFormatKHR> formats(count);
    uint32_t shortCount = count - 1;
    EXPECT(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &shortCount, formats.data()) == VK_INCOMPLETE && shortCount + 1 == count);
    OK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data()));

    const float priority = 1.0f;
    const char* swapExt[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME,
                             VK_KHR_MAINTENANCE_2_EXTENSION_NAME, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME};
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = useMutable ? 4 : 1;
    di.ppEnabledExtensionNames = swapExt;
    VkDevice device{};
    OK(vkCreateDevice(gpu, &di, nullptr, &device));

    DEVICE(vkDestroyDevice);
    DEVICE(vkGetDeviceQueue);
    DEVICE(vkDeviceWaitIdle);
    DEVICE(vkQueueWaitIdle);
    DEVICE(vkCreateSwapchainKHR);
    DEVICE(vkDestroySwapchainKHR);
    DEVICE(vkGetSwapchainImagesKHR);
    DEVICE(vkAcquireNextImageKHR);
    DEVICE(vkQueuePresentKHR);
    DEVICE(vkCreateFence);
    DEVICE(vkWaitForFences);
    DEVICE(vkResetFences);
    DEVICE(vkDestroyFence);
    DEVICE(vkCreateSemaphore);
    DEVICE(vkDestroySemaphore);
    DEVICE(vkCreateImageView);
    DEVICE(vkDestroyImageView);
    DEVICE(vkCreateRenderPass);
    DEVICE(vkDestroyRenderPass);
    DEVICE(vkCreateFramebuffer);
    DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateCommandPool);
    DEVICE(vkDestroyCommandPool);
    DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkFreeCommandBuffers);
    DEVICE(vkBeginCommandBuffer);
    DEVICE(vkEndCommandBuffer);
    DEVICE(vkCmdBeginRenderPass);
    DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdClearColorImage);
    DEVICE(vkQueueSubmit);

    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);
    EXPECT(queue);
    VkFence acq{};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(device, &fi, nullptr, &acq));
    VkSemaphore ready{}, done{};
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    OK(vkCreateSemaphore(device, &sem, nullptr, &ready));
    OK(vkCreateSemaphore(device, &sem, nullptr, &done));
    VkCommandPool pool{};
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    OK(vkCreateCommandPool(device, &cp, nullptr, &pool));

    VkSwapchainKHR chain{};
    unsigned pixels = 0;
    for (unsigned generation = 0; generation <= formats.size(); ++generation) {
        const auto fmt = formats[generation % formats.size()];
        VkSurfaceCapabilitiesKHR caps{};
        OK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
        const auto size = caps.currentExtent;
        const auto usage = transfer ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        EXPECT(size.width && size.height && (caps.supportedUsageFlags & usage));
        std::printf("WSI %ux%u format=%u\n",size.width,size.height,unsigned(fmt.format));
        VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sc.surface = surface;
        sc.minImageCount = caps.minImageCount + (generation % 2);
        sc.imageFormat = fmt.format;
        const bool srgb = fmt.format == VK_FORMAT_R8G8B8A8_SRGB || fmt.format == VK_FORMAT_B8G8R8A8_SRGB;
        const bool bgra = fmt.format == VK_FORMAT_B8G8R8A8_SRGB || fmt.format == VK_FORMAT_B8G8R8A8_UNORM;
        const VkFormat alternate = bgra ? (srgb ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_B8G8R8A8_SRGB)
                                        : (srgb ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8G8B8A8_SRGB);
        const VkFormat viewFormat = useMutable ? alternate : fmt.format;
        const VkFormat allowed[] = {fmt.format, alternate};
        VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
        list.viewFormatCount = 2;
        list.pViewFormats = allowed;
        if (useMutable) {
            sc.flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
            sc.pNext = &list;
        }
        sc.imageColorSpace = fmt.colorSpace;
        sc.imageExtent = size;
        sc.imageArrayLayers = 1;
        sc.imageUsage = usage;
        sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sc.preTransform = caps.currentTransform;
        sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sc.presentMode = mode;
        sc.clipped = VK_TRUE;
        sc.oldSwapchain = chain;
        OK(vkCreateSwapchainKHR(device, &sc, nullptr, &chain));
        EXPECT(chain && chain != sc.oldSwapchain);
        if (sc.oldSwapchain) vkDestroySwapchainKHR(device, sc.oldSwapchain, nullptr);

        uint32_t n = 0;
        OK(vkGetSwapchainImagesKHR(device, chain, &n, nullptr));
        EXPECT(n >= sc.minImageCount && n <= caps.maxImageCount);
        std::vector<VkImage> images(n);
        uint32_t subset = 1;
        EXPECT(vkGetSwapchainImagesKHR(device, chain, &subset, images.data()) == VK_INCOMPLETE && subset == 1);
        OK(vkGetSwapchainImagesKHR(device, chain, &n, images.data()));
        EXPECT(images[0] && images[1] && images[0] != images[1]);
        VkAttachmentDescription attachment{};
        attachment.format = viewFormat;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &color;
        VkRenderPassCreateInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        render.attachmentCount = 1;
        render.pAttachments = &attachment;
        render.subpassCount = 1;
        render.pSubpasses = &sub;
        VkRenderPass pass{};
        if (!transfer) OK(vkCreateRenderPass(device, &render, nullptr, &pass));

        for (unsigned frame = 0; frame < 4; ++frame) {
            uint32_t index = UINT32_MAX;
            const bool useFence = frame == 2;
            OK(vkAcquireNextImageKHR(device, chain, 1000000000, useFence ? VK_NULL_HANDLE : ready, useFence ? acq : VK_NULL_HANDLE, &index));
            EXPECT(index < n);
            if (useFence) {
                OK(vkWaitForFences(device, 1, &acq, VK_TRUE, 1000000000));
                OK(vkResetFences(device, 1, &acq));
            }
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = images[index];
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.format = viewFormat;
            VkImageViewUsageCreateInfo restriction{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
            restriction.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (useMutable) vi.pNext = &restriction;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView view{};
            if (!transfer) OK(vkCreateImageView(device, &vi, nullptr, &view));
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = pass;
            fb.attachmentCount = 1;
            fb.pAttachments = &view;
            fb.width = size.width;
            fb.height = size.height;
            fb.layers = 1;
            VkFramebuffer buffer{};
            if (!transfer) OK(vkCreateFramebuffer(device, &fb, nullptr, &buffer));

            VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            alloc.commandPool = pool;
            alloc.commandBufferCount = 1;
            VkCommandBuffer cmd{};
            OK(vkAllocateCommandBuffers(device, &alloc, &cmd));
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            OK(vkBeginCommandBuffer(cmd, &begin));
            VkClearValue clear{};
            clear.color.float32[frame % 3] = useMutable ? 0.25f : 1.0f;
            clear.color.float32[3] = 1.0f;
            if (transfer) {
                VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = images[index];
                barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &barrier);
                vkCmdClearColorImage(cmd, images[index], barrier.newLayout, &clear.color, 1, &barrier.subresourceRange);
                barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = 0;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &barrier);
            } else {
                VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                bi.renderPass = pass;
                bi.framebuffer = buffer;
                bi.renderArea.extent = size;
                bi.clearValueCount = 1;
                bi.pClearValues = &clear;
                vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
                vkCmdEndRenderPass(cmd);
            }
            OK(vkEndCommandBuffer(cmd));
            VkPipelineStageFlags stage = transfer ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.waitSemaphoreCount = useFence ? 0 : 1;
            submit.pWaitSemaphores = &ready;
            submit.pWaitDstStageMask = &stage;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &done;
            OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));

            if (frame == 3) {
                EXPECT(SetWindowPos(hwnd, nullptr, 0, 0, size.width + 47, size.height + 13, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
                UpdateWindow(hwnd);
                pump();
            }
            VkSwapchainKHR replacement{};
            if (frame == 1 && generation == 0) {
                // Images acquired before retirement may still be presented.
                sc.oldSwapchain = chain;
                OK(vkCreateSwapchainKHR(device, &sc, nullptr, &replacement));
                EXPECT(replacement && replacement != chain);
            }
            VkResult presented = VK_NOT_READY;
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &done;
            pi.swapchainCount = 1;
            pi.pSwapchains = &chain;
            pi.pImageIndices = &index;
            pi.pResults = &presented;
            rc = vkQueuePresentKHR(queue, &pi);
            EXPECT(rc == presented);
            // The PocketNT FIFO drains window writes on either idle barrier.
            // Test both before sampling the client DC.
            if (frame & 1) OK(vkQueueWaitIdle(queue));
            else OK(vkDeviceWaitIdle(device));
            if (frame == 3) {
                EXPECT(rc == VK_ERROR_OUT_OF_DATE_KHR);
                EXPECT(vkAcquireNextImageKHR(device, chain, 0, ready, VK_NULL_HANDLE, &index) == VK_ERROR_OUT_OF_DATE_KHR);
            } else {
                OK(rc);
                // A quarter-intensity clear distinguishes a real alternate
                // view (UNORM 64 vs sRGB 137) from a silently ignored flag.
                const uint32_t channel = useMutable ? (srgb ? 64u : 137u) : 255u;
                const uint32_t shift = frame * 8;
                const uint32_t expect = channel << shift;
                HDC dc = GetDC(hwnd);
                EXPECT(dc);
                const uint32_t pixel = GetPixel(dc, size.width / 2, size.height / 2);
                ReleaseDC(hwnd, dc);
                const uint32_t actual = (pixel >> shift) & 0xff;
                const bool close = useMutable && !(pixel & ~(0xffu << shift)) &&
                                   actual + 1 >= channel && actual <= channel + 1;
                if (pixel != expect && !close) std::printf("observed %#x expected %#x\n", pixel, expect);
                EXPECT(pixel == expect || close);
                ++pixels;
            }

            vkFreeCommandBuffers(device, pool, 1, &cmd);
            if (buffer) vkDestroyFramebuffer(device, buffer, nullptr);
            if (view) vkDestroyImageView(device, view, nullptr);
            if (replacement) {
                vkDestroySwapchainKHR(device, chain, nullptr);
                chain = replacement;
                OK(vkGetSwapchainImagesKHR(device, chain, &n, nullptr));
                EXPECT(n >= sc.minImageCount && n <= caps.maxImageCount);
                images.resize(n);
                OK(vkGetSwapchainImagesKHR(device, chain, &n, images.data()));
            }
        }
        if (pass) vkDestroyRenderPass(device, pass, nullptr);
        if (!generation) {
            ShowWindow(hwnd, SW_MINIMIZE);
            pump();
            OK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
            EXPECT(!caps.currentExtent.width && !caps.currentExtent.height);
            ShowWindow(hwnd, SW_RESTORE);
            pump();
        }
    }
    EXPECT(DestroyWindow(hwnd));
    VkSurfaceCapabilitiesKHR finalCaps{};
    EXPECT(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &finalCaps) == VK_ERROR_SURFACE_LOST_KHR);
    vkDestroySwapchainKHR(device, chain, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroySemaphore(device, ready, nullptr);
    vkDestroySemaphore(device, done, nullptr);
    vkDestroyFence(device, acq, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("WSI pixels OK %u, resize/recreate and surface loss OK\n", pixels);
    return 0;
}
