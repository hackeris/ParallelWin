// Compare the standard system loader against direct ICD dispatch, never calling
// a command merely because the loader's trampoline has a non-null address.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <array>
#include <iterator>
enum class Scope { Global, Instance, Physical, Device };
struct Command { const char* name; Scope scope; bool direct, core; };
static constexpr Command catalog[] = {
    {"vkAllocateCommandBuffers", Scope::Device, true, true},
    {"vkAllocateDescriptorSets", Scope::Device, true, true},
    {"vkAllocateMemory", Scope::Device, true, true},
    {"vkBeginCommandBuffer", Scope::Device, true, true},
    {"vkBindBufferMemory", Scope::Device, true, true},
    {"vkBindImageMemory", Scope::Device, true, true},
    {"vkCmdBeginQuery", Scope::Device, true, true},
    {"vkCmdBeginRenderPass", Scope::Device, true, true},
    {"vkCmdBindDescriptorSets", Scope::Device, true, true},
    {"vkCmdBindIndexBuffer", Scope::Device, true, true},
    {"vkCmdBindPipeline", Scope::Device, true, true},
    {"vkCmdBindVertexBuffers", Scope::Device, true, true},
    {"vkCmdBlitImage", Scope::Device, true, true},
    {"vkCmdClearAttachments", Scope::Device, true, true},
    {"vkCmdClearColorImage", Scope::Device, true, true},
    {"vkCmdClearDepthStencilImage", Scope::Device, true, true},
    {"vkCmdCopyBuffer", Scope::Device, true, true},
    {"vkCmdCopyBufferToImage", Scope::Device, true, true},
    {"vkCmdCopyImage", Scope::Device, true, true},
    {"vkCmdCopyImageToBuffer", Scope::Device, true, true},
    {"vkCmdCopyQueryPoolResults", Scope::Device, true, true},
    {"vkCmdDispatch", Scope::Device, true, true},
    {"vkCmdDispatchIndirect", Scope::Device, true, true},
    {"vkCmdDraw", Scope::Device, true, true},
    {"vkCmdDrawIndexed", Scope::Device, true, true},
    {"vkCmdDrawIndexedIndirect", Scope::Device, true, true},
    {"vkCmdDrawIndirect", Scope::Device, true, true},
    {"vkCmdEndQuery", Scope::Device, true, true},
    {"vkCmdEndRenderPass", Scope::Device, true, true},
    {"vkCmdExecuteCommands", Scope::Device, true, true},
    {"vkCmdFillBuffer", Scope::Device, true, true},
    {"vkCmdNextSubpass", Scope::Device, true, true},
    {"vkCmdPipelineBarrier", Scope::Device, true, true},
    {"vkCmdPushConstants", Scope::Device, true, true},
    {"vkCmdResetEvent", Scope::Device, true, true},
    {"vkCmdResetQueryPool", Scope::Device, true, true},
    {"vkCmdResolveImage", Scope::Device, true, true},
    {"vkCmdSetBlendConstants", Scope::Device, true, true},
    {"vkCmdSetDepthBias", Scope::Device, true, true},
    {"vkCmdSetDepthBounds", Scope::Device, true, true},
    {"vkCmdSetEvent", Scope::Device, true, true},
    {"vkCmdSetLineWidth", Scope::Device, true, true},
    {"vkCmdSetScissor", Scope::Device, true, true},
    {"vkCmdSetStencilCompareMask", Scope::Device, true, true},
    {"vkCmdSetStencilReference", Scope::Device, true, true},
    {"vkCmdSetStencilWriteMask", Scope::Device, true, true},
    {"vkCmdSetViewport", Scope::Device, true, true},
    {"vkCmdUpdateBuffer", Scope::Device, true, true},
    {"vkCmdWaitEvents", Scope::Device, true, true},
    {"vkCmdWriteTimestamp", Scope::Device, true, true},
    {"vkCreateBuffer", Scope::Device, true, true},
    {"vkCreateBufferView", Scope::Device, true, true},
    {"vkCreateCommandPool", Scope::Device, true, true},
    {"vkCreateComputePipelines", Scope::Device, true, true},
    {"vkCreateDescriptorPool", Scope::Device, true, true},
    {"vkCreateDescriptorSetLayout", Scope::Device, true, true},
    {"vkCreateEvent", Scope::Device, true, true},
    {"vkCreateFence", Scope::Device, true, true},
    {"vkCreateFramebuffer", Scope::Device, true, true},
    {"vkCreateGraphicsPipelines", Scope::Device, true, true},
    {"vkCreateImage", Scope::Device, true, true},
    {"vkCreateImageView", Scope::Device, true, true},
    {"vkCreatePipelineCache", Scope::Device, true, true},
    {"vkCreatePipelineLayout", Scope::Device, true, true},
    {"vkCreateQueryPool", Scope::Device, true, true},
    {"vkCreateRenderPass", Scope::Device, true, true},
    {"vkCreateSampler", Scope::Device, true, true},
    {"vkCreateSemaphore", Scope::Device, true, true},
    {"vkCreateShaderModule", Scope::Device, true, true},
    {"vkDestroyBuffer", Scope::Device, true, true},
    {"vkDestroyBufferView", Scope::Device, true, true},
    {"vkDestroyCommandPool", Scope::Device, true, true},
    {"vkDestroyDescriptorPool", Scope::Device, true, true},
    {"vkDestroyDescriptorSetLayout", Scope::Device, true, true},
    {"vkDestroyDevice", Scope::Device, true, true},
    {"vkDestroyEvent", Scope::Device, true, true},
    {"vkDestroyFence", Scope::Device, true, true},
    {"vkDestroyFramebuffer", Scope::Device, true, true},
    {"vkDestroyImage", Scope::Device, true, true},
    {"vkDestroyImageView", Scope::Device, true, true},
    {"vkDestroyPipeline", Scope::Device, true, true},
    {"vkDestroyPipelineCache", Scope::Device, true, true},
    {"vkDestroyPipelineLayout", Scope::Device, true, true},
    {"vkDestroyQueryPool", Scope::Device, true, true},
    {"vkDestroyRenderPass", Scope::Device, true, true},
    {"vkDestroySampler", Scope::Device, true, true},
    {"vkDestroySemaphore", Scope::Device, true, true},
    {"vkDestroyShaderModule", Scope::Device, true, true},
    {"vkDeviceWaitIdle", Scope::Device, true, true},
    {"vkEndCommandBuffer", Scope::Device, true, true},
    {"vkFlushMappedMemoryRanges", Scope::Device, true, true},
    {"vkFreeCommandBuffers", Scope::Device, true, true},
    {"vkFreeDescriptorSets", Scope::Device, true, true},
    {"vkFreeMemory", Scope::Device, true, true},
    {"vkGetBufferMemoryRequirements", Scope::Device, true, true},
    {"vkGetDeviceMemoryCommitment", Scope::Device, true, true},
    {"vkGetDeviceProcAddr", Scope::Device, true, true},
    {"vkGetDeviceQueue", Scope::Device, true, true},
    {"vkGetEventStatus", Scope::Device, true, true},
    {"vkGetFenceStatus", Scope::Device, true, true},
    {"vkGetImageMemoryRequirements", Scope::Device, true, true},
    {"vkGetImageSparseMemoryRequirements", Scope::Device, true, true},
    {"vkGetImageSubresourceLayout", Scope::Device, true, true},
    {"vkGetPipelineCacheData", Scope::Device, true, true},
    {"vkGetQueryPoolResults", Scope::Device, true, true},
    {"vkGetRenderAreaGranularity", Scope::Device, true, true},
    {"vkInvalidateMappedMemoryRanges", Scope::Device, true, true},
    {"vkMapMemory", Scope::Device, true, true},
    {"vkMergePipelineCaches", Scope::Device, true, true},
    {"vkQueueBindSparse", Scope::Device, true, true},
    {"vkQueueSubmit", Scope::Device, true, true},
    {"vkQueueWaitIdle", Scope::Device, true, true},
    {"vkResetCommandBuffer", Scope::Device, true, true},
    {"vkResetCommandPool", Scope::Device, true, true},
    {"vkResetDescriptorPool", Scope::Device, true, true},
    {"vkResetEvent", Scope::Device, true, true},
    {"vkResetFences", Scope::Device, true, true},
    {"vkSetEvent", Scope::Device, true, true},
    {"vkUnmapMemory", Scope::Device, true, true},
    {"vkUpdateDescriptorSets", Scope::Device, true, true},
    {"vkWaitForFences", Scope::Device, true, true},
    {"vkCreateInstance", Scope::Global, true, true},
    {"vkEnumerateInstanceExtensionProperties", Scope::Global, true, true},
    {"vkEnumerateInstanceLayerProperties", Scope::Global, true, true},
    {"vkGetInstanceProcAddr", Scope::Global, true, true},
    {"vkDestroyInstance", Scope::Instance, true, true},
    {"vkEnumeratePhysicalDevices", Scope::Instance, true, true},
    {"vkCreateDevice", Scope::Physical, true, true},
    {"vkEnumerateDeviceExtensionProperties", Scope::Physical, true, true},
    {"vkEnumerateDeviceLayerProperties", Scope::Physical, true, true},
    {"vkGetPhysicalDeviceFeatures", Scope::Physical, true, true},
    {"vkGetPhysicalDeviceFormatProperties", Scope::Physical, true, true},
    {"vkGetPhysicalDeviceImageFormatProperties", Scope::Physical, true, true},
    {"vkGetPhysicalDeviceMemoryProperties", Scope::Physical, true, true},
    {"vkGetPhysicalDeviceProperties", Scope::Physical, true, true},
    {"vkGetPhysicalDeviceQueueFamilyProperties", Scope::Physical, true, true},
    {"vkGetPhysicalDeviceSparseImageFormatProperties", Scope::Physical, true, true},
    {"vkAcquireNextImageKHR", Scope::Device, true, false},
    {"vkCreateSwapchainKHR", Scope::Device, true, false},
    {"vkCreateWin32SurfaceKHR", Scope::Instance, true, false},
    {"vkDestroySurfaceKHR", Scope::Instance, true, false},
    {"vkDestroySwapchainKHR", Scope::Device, true, false},
    {"vkEnumerateInstanceVersion", Scope::Instance, true, false},
    {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", Scope::Physical, true, false},
    {"vkGetPhysicalDeviceSurfaceFormatsKHR", Scope::Physical, true, false},
    {"vkGetPhysicalDeviceSurfacePresentModesKHR", Scope::Physical, true, false},
    {"vkGetPhysicalDeviceSurfaceSupportKHR", Scope::Physical, true, false},
    {"vkGetPhysicalDeviceWin32PresentationSupportKHR", Scope::Physical, true, false},
    {"vkGetSwapchainImagesKHR", Scope::Device, true, false},
    {"vkQueuePresentKHR", Scope::Device, true, false},
};


#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)
template<class T>struct Checked {
    uint8_t prefix[16];
    T value;
    uint8_t suffix[16];
    Checked() { std::memset(this,0xa5,sizeof(*this)); }
    bool intact() const {
        for(auto b:prefix)if(b!=0xa5)return false;
        for(auto b:suffix)if(b!=0xa5)return false;
        return true;
    }
};
struct Coverage {
    bool instance[std::size(catalog)]{};
    bool device[std::size(catalog)]{};
};

static int test(PFN_vkGetInstanceProcAddr proc, const char* label, Coverage& seen) {
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    const char* exts[] = {VK_KHR_SURFACE_EXTENSION_NAME, "VK_KHR_win32_surface"};
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = 2;
    ci.ppEnabledExtensionNames = exts;
    OK(vkCreateInstance(&ci,nullptr,&instance));
    LOAD(vkDestroyInstance);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkEnumerateDeviceExtensionProperties);
    LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceFeatures);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkGetPhysicalDeviceFormatProperties);
    LOAD(vkGetPhysicalDeviceImageFormatProperties);
    LOAD(vkGetPhysicalDeviceSparseImageFormatProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(vkGetInstanceProcAddr);
    LOAD(vkEnumerateDeviceLayerProperties);
    EXPECT(vkGetInstanceProcAddr(nullptr,"vkCreateInstance"));
    EXPECT(!vkGetInstanceProcAddr(nullptr,"vkDestroyDevice"));
    EXPECT(vkGetInstanceProcAddr(instance,"vkEnumeratePhysicalDevices"));
    LOAD(vkCreateDevice);
    LOAD(vkGetDeviceProcAddr);

    Checked<VkPhysicalDevice> pdBox;
    uint32_t n = 1;
    auto rc = vkEnumeratePhysicalDevices(instance,&n,&pdBox.value);
    EXPECT((rc==VK_SUCCESS||rc==VK_INCOMPLETE) && n==1 && pdBox.intact());
    auto pd=pdBox.value;
    Checked<VkPhysicalDeviceProperties> props;
    vkGetPhysicalDeviceProperties(pd,&props.value);
    EXPECT(props.intact() && (props.value.apiVersion==VK_API_VERSION_1_0 || props.value.apiVersion==VK_API_VERSION_1_1));
    std::printf("%s properties size %zu alignments %llu %llu\n",label,sizeof(props.value),
        (unsigned long long)props.value.limits.minUniformBufferOffsetAlignment,
        (unsigned long long)props.value.limits.minStorageBufferOffsetAlignment);
    EXPECT(props.value.limits.minUniformBufferOffsetAlignment&&props.value.limits.minStorageBufferOffsetAlignment);
    Checked<uint32_t> layers;
    OK(vkEnumerateDeviceLayerProperties(pd,&layers.value,nullptr));
    EXPECT(layers.intact());
    if(!std::strcmp(label,"ICD")) EXPECT(layers.value==0);
    Checked<VkPhysicalDeviceFeatures> feats;
    vkGetPhysicalDeviceFeatures(pd,&feats.value);
    EXPECT(feats.intact() && !feats.value.sparseBinding);
    Checked<VkPhysicalDeviceMemoryProperties> memory;
    vkGetPhysicalDeviceMemoryProperties(pd,&memory.value);
    EXPECT(memory.intact()&&memory.value.memoryTypeCount>0&&memory.value.memoryHeapCount>0);
    Checked<VkQueueFamilyProperties> family;
    n=1;
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,&family.value);
    EXPECT(family.intact()&&n==1&&family.value.queueCount==1&&(family.value.queueFlags&VK_QUEUE_GRAPHICS_BIT));
    EXPECT(!(family.value.queueFlags&VK_QUEUE_SPARSE_BINDING_BIT));
    Checked<VkFormatProperties> format;
    vkGetPhysicalDeviceFormatProperties(pd,VK_FORMAT_R8G8B8A8_UNORM,&format.value);
    EXPECT(format.intact()&&(format.value.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT));
    Checked<VkImageFormatProperties> image;
    OK(vkGetPhysicalDeviceImageFormatProperties(pd,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,0,&image.value));
    EXPECT(image.intact()&&(image.value.sampleCounts&VK_SAMPLE_COUNT_1_BIT));
    const bool storage = format.value.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    EXPECT(!storage || (family.value.queueFlags & VK_QUEUE_COMPUTE_BIT));
    rc=vkGetPhysicalDeviceImageFormatProperties(pd,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_STORAGE_BIT,0,&image.value);
    EXPECT(image.intact());
    if (storage) {
        EXPECT(rc==VK_SUCCESS&&image.value.maxExtent.width&&image.value.sampleCounts&&image.value.maxResourceSize);
    } else {
        EXPECT(rc==VK_ERROR_FORMAT_NOT_SUPPORTED&&!image.value.maxExtent.width&&!image.value.sampleCounts&&!image.value.maxResourceSize);
    }
    Checked<VkSparseImageFormatProperties> sparse;
    n=1;
    vkGetPhysicalDeviceSparseImageFormatProperties(pd,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_TYPE_2D,VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,VK_IMAGE_TILING_OPTIMAL,&n,&sparse.value);
    EXPECT(!n&&sparse.intact()&&sparse.value.aspectMask==0xa5a5a5a5u);
    Checked<VkExtensionProperties> ext;
    n=1;
    rc=vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,&ext.value);
    EXPECT((rc==VK_INCOMPLETE||rc==VK_SUCCESS)&&n==1&&ext.intact());
    const float priority=1;
    const char* swapExt=VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;
    qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;
    di.pQueueCreateInfos=&qi;
    di.enabledExtensionCount=1;
    di.ppEnabledExtensionNames=&swapExt;
    Checked<VkDevice> deviceBox;
    OK(vkCreateDevice(pd,&di,nullptr,&deviceBox.value));
    EXPECT(deviceBox.intact());
    auto device=deviceBox.value;
    DEVICE(vkAllocateMemory);
    DEVICE(vkGetDeviceMemoryCommitment);
    DEVICE(vkFreeMemory);
    DEVICE(vkGetImageSparseMemoryRequirements);
    DEVICE(vkDestroyDevice);
    DEVICE(vkGetDeviceQueue);
    DEVICE(vkCreateBuffer);
    DEVICE(vkDestroyBuffer);
    DEVICE(vkGetBufferMemoryRequirements);
    DEVICE(vkCreateImage);
    DEVICE(vkDestroyImage);
    DEVICE(vkGetImageMemoryRequirements);
    Checked<VkQueue> queue;
    vkGetDeviceQueue(device,0,0,&queue.value);
    EXPECT(queue.intact()&&queue.value);
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size=4096;
    bc.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    Checked<VkBuffer> buffer;
    OK(vkCreateBuffer(device,&bc,nullptr,&buffer.value));
    EXPECT(buffer.intact()&&buffer.value);
    Checked<VkMemoryRequirements> req;
    vkGetBufferMemoryRequirements(device,buffer.value,&req.value);
    EXPECT(req.intact()&&req.value.size>=bc.size&&req.value.alignment&&req.value.memoryTypeBits);
    vkDestroyBuffer(device,buffer.value,nullptr);
    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    im.imageType=VK_IMAGE_TYPE_2D;
    im.format=VK_FORMAT_R8G8B8A8_UNORM;
    im.extent={128,65,1};
    im.mipLevels=1;
    im.arrayLayers=1;
    im.samples=VK_SAMPLE_COUNT_1_BIT;
    im.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    Checked<VkImage> color;
    OK(vkCreateImage(device,&im,nullptr,&color.value));
    EXPECT(color.intact()&&color.value);
    vkGetImageMemoryRequirements(device,color.value,&req.value);
    EXPECT(req.intact()&&req.value.size>=128*65*4&&req.value.alignment&&req.value.memoryTypeBits);
    Checked<VkSparseImageMemoryRequirements> entries;
    Checked<uint32_t> count;
    vkGetImageSparseMemoryRequirements(device,color.value,&count.value,nullptr);
    EXPECT(count.intact()&&!count.value);
    count.value=1;
    vkGetImageSparseMemoryRequirements(device,color.value,&count.value,&entries.value);
    EXPECT(count.intact()&&!count.value&&entries.intact());
    EXPECT(entries.value.formatProperties.aspectMask==0xa5a5a5a5u);
    vkDestroyImage(device,color.value,nullptr);
    // vkQueueBindSparse cannot be called on a queue without sparse binding.
    // A dispatch address permits discovery, not submission on that queue.
    unsigned lazy=0;
    for(uint32_t i=0;i<memory.value.memoryTypeCount;++i) {
        const auto& type=memory.value.memoryTypes[i];
        if(!(type.propertyFlags&VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))continue;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.memoryTypeIndex=i;info.allocationSize=64*1024;
        Checked<VkDeviceMemory> allocation;
        OK(vkAllocateMemory(device,&info,nullptr,&allocation.value));
        EXPECT(allocation.intact()&&allocation.value);
        Checked<VkDeviceSize> bytes;
        vkGetDeviceMemoryCommitment(device,allocation.value,&bytes.value);
        EXPECT(bytes.intact()&&bytes.value<=info.allocationSize);
        std::printf("%s lazy memory type %u committed %llu bytes\n",label,i,static_cast<unsigned long long>(bytes.value));
        vkFreeMemory(device,allocation.value,nullptr);
        ++lazy;
    }
    std::printf("%s lazy types %u, sparse binding disabled, non-sparse image requirements empty\n",label,lazy);

    unsigned gipa=0,gdpa=0,devCount=0,core=0,wsi=0,extCount=0;
    for(size_t i=0;i<std::size(catalog);++i) {
        auto& e=catalog[i];
        bool g=proc(e.scope==Scope::Global?VK_NULL_HANDLE:instance,e.name)!=nullptr;
        bool d=e.scope==Scope::Device && vkGetDeviceProcAddr(device,e.name);
        seen.instance[i]=g;
        seen.device[i]=d;
        if(e.core) {++core;gipa+=g;gdpa+=d;devCount+=e.scope==Scope::Device;}
        else if(std::strstr(e.name,"KHR")) { ++extCount; wsi+=e.scope==Scope::Device?d:g;}
    }
    std::printf("%s guarded writes OK; Vulkan 1.0 GIPA %u/%u GDPA %u/%u WSI %u/%u\n",label,gipa,core,gdpa,devCount,wsi,extCount);
    EXPECT(gdpa==devCount);
    if(!std::strcmp(label,"ICD"))EXPECT(gipa==core);
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    return 0;
}

int main() {
    std::setbuf(stdout,nullptr);
    auto loader=LoadLibraryW(L"vulkan-1.dll");
    EXPECT(loader);
    Coverage standard{},direct{};
    EXPECT(!test(reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader,"vkGetInstanceProcAddr")),"loader",standard));
#ifdef __x86_64__
    auto icd=LoadLibraryW(L"pntvk64.dll");
#else
    auto icd=LoadLibraryW(L"pntvk.dll");
#endif
    EXPECT(icd);
    EXPECT(!test(reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(icd,"vk_icdGetInstanceProcAddr")),"ICD",direct));
    unsigned traps=0,unresolved=0;
    for(size_t i=0;i<std::size(catalog);++i) {
        auto& e=catalog[i];
        if(e.scope==Scope::Device) {
            traps+=standard.instance[i]&&!direct.device[i];
            unresolved+=standard.device[i]&&!direct.device[i];
        }
        if(e.direct&&e.core&&(!direct.instance[i]||(e.scope==Scope::Device&&!direct.device[i])))
            std::printf("expected ICD command missing %s\n",e.name);
    }
    std::printf("Device names with no ICD target: loader GIPA %u, GDPA %u\n",traps,unresolved);
    EXPECT(!traps&&!unresolved);
    return 0;
}
