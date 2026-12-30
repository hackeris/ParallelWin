// System Vulkan loader 1.0 Win32 WSI exercise. Requires SDK vulkan_core.h only.
// Verify returned pixels through the same app's DC, not a device-side screenshot.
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
using PFN_vkCreateWin32SurfaceKHR = VkResult(VKAPI_PTR*)(VkInstance, const VkWin32SurfaceCreateInfoKHR*,
                                                         const VkAllocationCallbacks*, VkSurfaceKHR*);
using PFN_vkGetPhysicalDeviceWin32PresentationSupportKHR = VkBool32(VKAPI_PTR*)(VkPhysicalDevice, uint32_t);

#define EXPECT(test)                                                                                                   \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            std::printf("FAIL %d %s\n", __LINE__, #test);                                                              \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)
#define OK(call)                                                                                                       \
    do {                                                                                                               \
        auto ec = (call);                                                                                              \
        if (ec != VK_SUCCESS) {                                                                                        \
            std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec));                                               \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)
#define LOAD(fn)                                                                                                       \
    auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn));                                                         \
    EXPECT(fn)
#define DEVICE(fn)                                                                                                     \
    auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn));                                            \
    EXPECT(fn)

static void pump() {
    MSG m{};
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

int main() {
    std::setbuf(stdout, nullptr);
    const auto dll = LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkEnumerateInstanceExtensionProperties);
    LOAD(vkCreateInstance);
    uint32_t count = 1;
    VkExtensionProperties ext{};
    EXPECT(vkEnumerateInstanceExtensionProperties(nullptr, &count, &ext) == VK_INCOMPLETE && count == 1);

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

    VkPhysicalDevice gpu{};
    count = 1;
    auto rc = vkEnumeratePhysicalDevices(instance, &count, &gpu);
    EXPECT((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count == 1 && gpu);
    EXPECT(vkGetPhysicalDeviceWin32PresentationSupportKHR(gpu, 0));

    const auto module = GetModuleHandleW(nullptr);
    SetProcessDPIAware();
    WNDCLASSW wc{};
    wc.hInstance = module;
    wc.lpszClassName = L"vulkan-windows";
    wc.lpfnWndProc = DefWindowProcW;
    EXPECT(RegisterClassW(&wc));
    const float priority = 1.0f;
    const char* swapExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &swapExt;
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
    DEVICE(vkCreateCommandPool);
    DEVICE(vkDestroyCommandPool);
    DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkFreeCommandBuffers);
    DEVICE(vkBeginCommandBuffer);
    DEVICE(vkEndCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdClearColorImage);
    DEVICE(vkQueueSubmit);
    DEVICE(vkResetCommandPool);
    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);
    EXPECT(queue);
    struct Slot {
        HWND hwnd{};
        VkSurfaceKHR surface{};
        VkSwapchainKHR chain{};
        VkSemaphore ready{};
        VkCommandBuffer cmd{};
        VkExtent2D size{};
        std::vector<VkImage> images;
        uint32_t color = 0;
    } slots[2];
    VkCommandPool pool{};
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    OK(vkCreateCommandPool(device, &cp, nullptr, &pool));
    VkSemaphore done{};
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    OK(vkCreateSemaphore(device, &sem, nullptr, &done));
    VkFence fence{};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(device, &fi, nullptr, &fence));
    for (unsigned i = 0; i < 2; ++i) {
        auto& w = slots[i];
        w.hwnd = CreateWindowExW(0, wc.lpszClassName, i ? L"Vulkan B" : L"Vulkan A", WS_POPUP | WS_VISIBLE,
                                 i ? 432 : 25, 88, i ? 437 : 359, i ? 259 : 241, nullptr, nullptr, module, nullptr);
        EXPECT(w.hwnd);
        UpdateWindow(w.hwnd);
        pump();
        VkWin32SurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        sci.hinstance = module;
        sci.hwnd = w.hwnd;
        OK(vkCreateWin32SurfaceKHR(instance, &sci, nullptr, &w.surface));
        VkBool32 supported = VK_FALSE;
        OK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu, 0, w.surface, &supported));
        EXPECT(supported);
        VkSurfaceCapabilitiesKHR caps{};
        OK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, w.surface, &caps));
        w.size = caps.currentExtent;
        EXPECT(w.size.width && w.size.height && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT));
        OK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, w.surface, &count, nullptr));
        EXPECT(count);
        std::vector<VkSurfaceFormatKHR> formats(count);
        OK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, w.surface, &count, formats.data()));
        const auto target = i ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
        VkSurfaceFormatKHR fmt{};
        for (const auto& f : formats)
            if (f.format == target) fmt = f;
        EXPECT(fmt.format == target);
        VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sc.surface = w.surface;
        sc.minImageCount = caps.minImageCount + i;
        sc.imageFormat = fmt.format;
        sc.imageColorSpace = fmt.colorSpace;
        sc.imageExtent = w.size;
        sc.imageArrayLayers = 1;
        sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sc.preTransform = caps.currentTransform;
        sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        sc.clipped = VK_TRUE;
        OK(vkCreateSwapchainKHR(device, &sc, nullptr, &w.chain));
        OK(vkGetSwapchainImagesKHR(device, w.chain, &count, nullptr));
        EXPECT(count >= sc.minImageCount);
        w.images.resize(count);
        OK(vkGetSwapchainImagesKHR(device, w.chain, &count, w.images.data()));
        OK(vkCreateSemaphore(device, &sem, nullptr, &w.ready));
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = pool;
        alloc.commandBufferCount = 1;
        OK(vkAllocateCommandBuffers(device, &alloc, &w.cmd));
        std::printf("DualWSI %u %ux%u format=%u images=%u\n", i, w.size.width, w.size.height, unsigned(fmt.format),
                    count);
    }
    auto retire = [&](Slot& w) {
        vkFreeCommandBuffers(device, pool, 1, &w.cmd);
        vkDestroySemaphore(device, w.ready, nullptr);
        vkDestroySwapchainKHR(device, w.chain, nullptr);
        vkDestroySurfaceKHR(instance, w.surface, nullptr);
        return DestroyWindow(w.hwnd);
    };
    unsigned checked = 0;
    constexpr unsigned paired = 48, single = 32;
    for (unsigned frame = 0; frame < paired + single; ++frame) {
        if (frame) {
            OK(vkWaitForFences(device, 1, &fence, VK_TRUE, 2000000000));
            OK(vkResetFences(device, 1, &fence));
        }
        if (frame == paired) {
            OK(vkDeviceWaitIdle(device));
            EXPECT(retire(slots[0]));
            std::printf("DualWSI first window retired after %u paired presents\n", paired);
        }
        pump();
        OK(vkResetCommandPool(device, pool, 0));
        const unsigned active = frame < paired ? 2u : 1u;
        VkSwapchainKHR chains[2]{};
        VkSemaphore waits[2]{};
        VkCommandBuffer commands[2]{};
        VkPipelineStageFlags stages[] = {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT};
        uint32_t indices[2]{};
        for (unsigned j = 0; j < active; ++j) {
            const unsigned i = active == 2 ? (j ^ (frame & 1)) : 1;
            auto& w = slots[i];
            chains[j] = w.chain;
            waits[j] = w.ready;
            commands[j] = w.cmd;
            OK(vkAcquireNextImageKHR(device, w.chain, 2000000000, w.ready, VK_NULL_HANDLE, &indices[j]));
            EXPECT(indices[j] < w.images.size());
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            OK(vkBeginCommandBuffer(w.cmd, &begin));
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = w.images[indices[j]];
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(w.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &barrier);
            const uint8_t r = i ? 36 : 72 + frame;
            const uint8_t g = i ? 141 - frame : 30 + frame;
            const uint8_t b = i ? 99 + frame : 25;
            w.color = RGB(r, g, b);
            VkClearColorValue clear{};
            clear.float32[0] = r / 255.f;
            clear.float32[1] = g / 255.f;
            clear.float32[2] = b / 255.f;
            clear.float32[3] = 1.f;
            vkCmdClearColorImage(w.cmd, barrier.image, barrier.newLayout, &clear, 1, &barrier.subresourceRange);
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = 0;
            vkCmdPipelineBarrier(w.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &barrier);
            OK(vkEndCommandBuffer(w.cmd));
        }
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = active;
        submit.pWaitSemaphores = waits;
        submit.pWaitDstStageMask = stages;
        submit.commandBufferCount = active;
        submit.pCommandBuffers = commands;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &done;
        OK(vkQueueSubmit(queue, 1, &submit, fence));
        VkResult results[] = {VK_NOT_READY, VK_NOT_READY};
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &done;
        pi.swapchainCount = active;
        pi.pSwapchains = chains;
        pi.pImageIndices = indices;
        pi.pResults = results;
        OK(vkQueuePresentKHR(queue, &pi));
        for (unsigned j = 0; j < active; ++j)
            EXPECT(results[j] == VK_SUCCESS);
        // Both waits must drain any queued window writes before reading the DC.
        if (frame & 1)
            OK(vkQueueWaitIdle(queue));
        else
            OK(vkDeviceWaitIdle(device));
        for (unsigned i = 2 - active; i < 2; ++i) {
            auto& w = slots[i];
            HDC dc = GetDC(w.hwnd);
            EXPECT(dc);
            for (unsigned k = 0; k < 5; ++k) {
                const int x = k == 4 ? w.size.width / 2 : (k & 1) ? w.size.width - 1 : 0;
                const int y = k == 4 ? w.size.height / 2 : (k & 2) ? w.size.height - 1 : 0;
                const auto observed = GetPixel(dc, x, y);
                if (observed != w.color)
                    std::printf("DualWSI mismatch frame=%u slot=%u pixel=%d,%d got=%#x expected=%#x\n", frame, i, x, y,
                                unsigned(observed), unsigned(w.color));
                EXPECT(observed == w.color);
                ++checked;
            }
            ReleaseDC(w.hwnd, dc);
        }
    }
    OK(vkDeviceWaitIdle(device));
    EXPECT(retire(slots[1]));
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroySemaphore(device, done, nullptr);
    vkDestroyFence(device, fence, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("DualWSI %u pixels OK, %u paired + %u single presents\n", checked, paired, single);
    return 0;
}
