// Exercise point clipping, extended-format views, and both depth/stencil
// split layouts in a render pass with per-subpass input aspect restrictions.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <algorithm>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

int main(int argc, char** argv) {
    const bool lists=argc==2 && !std::strcmp(argv[1],"formats");
    std::setbuf(stdout,nullptr);
#ifdef _WIN32
    const auto dll=LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
#else
    EXPECT(!setenv("VK_DRIVER_FILES", std::getenv("PNT_TEST_MANIFEST"), 1));
    HMODULE dll=RTLD_DEFAULT;
#endif
    const auto proc=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll,"vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion=VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo=&app;
    const char* properties2=VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    ci.enabledExtensionCount=1;ci.ppEnabledExtensionNames=&properties2;
    OK(vkCreateInstance(&ci,nullptr,&instance));
    LOAD(vkGetDeviceProcAddr);LOAD(vkCreateDevice);LOAD(vkDestroyInstance);LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceFormatProperties);LOAD(vkGetPhysicalDeviceImageFormatProperties);
    LOAD(vkGetPhysicalDeviceMemoryProperties);LOAD(vkGetPhysicalDeviceProperties);
    uint32_t n=1;
    VkPhysicalDevice pd{};
    auto rc=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT((rc==VK_INCOMPLETE||rc==VK_SUCCESS)&&n==1&&pd);
    VkPhysicalDeviceProperties gpu{};
    vkGetPhysicalDeviceProperties(pd,&gpu);
    LOAD(vkGetPhysicalDeviceProperties2KHR);LOAD(vkEnumerateDeviceExtensionProperties);
    LOAD(vkGetPhysicalDeviceImageFormatProperties2KHR);
    const char* exts[]={VK_KHR_MAINTENANCE_2_EXTENSION_NAME,VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME};
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> extensions(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,extensions.data()));
    auto has=[&](const auto& e){ return !std::strcmp(e.extensionName,exts[0]); };
    if (!std::any_of(extensions.begin(),extensions.end(),has)) {
        std::printf("Unsupported %s\n",exts[0]);
        vkDestroyInstance(instance,nullptr);
        return 0;
    }
    struct Guard {
        uint64_t before=1234;
        VkPhysicalDevicePointClippingProperties value{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES};
        uint64_t after=4567;
    } clipping;
    clipping.value.pointClippingBehavior=VK_POINT_CLIPPING_BEHAVIOR_MAX_ENUM;
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props.pNext=&clipping.value;
    vkGetPhysicalDeviceProperties2KHR(pd,&props);
    EXPECT(props.pNext==&clipping.value && !clipping.value.pNext && clipping.before==1234 && clipping.after==4567);
    EXPECT(clipping.value.sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES);
    EXPECT(clipping.value.pointClippingBehavior==VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES ||
           clipping.value.pointClippingBehavior==VK_POINT_CLIPPING_BEHAVIOR_USER_CLIP_PLANES_ONLY);
    EXPECT(props.properties.vendorID==gpu.vendorID && props.properties.deviceID==gpu.deviceID);
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    di.enabledExtensionCount=lists?2:1;di.ppEnabledExtensionNames=exts;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkResetCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkResetCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdClearDepthStencilImage);DEVICE(vkCmdCopyImageToBuffer);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateFramebuffer);DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass);DEVICE(vkDestroyRenderPass);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCmdClearAttachments);DEVICE(vkCmdNextSubpass);
    VkQueue queue{};vkGetDeviceQueue(device,0,0,&queue);
    EXPECT(queue);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(pd,&memory);
    auto allocate=[&](VkMemoryRequirements req,VkFlags flags,VkDeviceMemory& out) {
        for(uint32_t i=0;i<memory.memoryTypeCount;++i) {
            if(!(req.memoryTypeBits&(1u<<i))||(memory.memoryTypes[i].propertyFlags&flags)!=flags)continue;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize=req.size;ai.memoryTypeIndex=i;
            return vkAllocateMemory(device,&ai,nullptr,&out)==VK_SUCCESS;
        }
        return false;
    };
    constexpr uint32_t width=64,height=64,pixels=width*height;
    constexpr VkFlags both=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    constexpr VkFlags dsUse=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    constexpr VkFlags depthUsage=dsUse|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    auto supports=[&](VkFormat format,VkFlags usage,VkFlags flags=0) {
        VkImageFormatProperties p{};
        return vkGetPhysicalDeviceImageFormatProperties(pd,format,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
                                                        usage,flags,&p)==VK_SUCCESS && (p.sampleCounts&1);
    };
    VkFormat depth=VK_FORMAT_UNDEFINED;
    for (auto f:{VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D16_UNORM_S8_UINT}) {
        if (supports(f,depthUsage)) { depth=f;break; }
    }
    EXPECT(depth!=VK_FORMAT_UNDEFINED);
    constexpr auto srgb=VK_FORMAT_R8G8B8A8_SRGB;
    constexpr auto color=VK_FORMAT_R8G8B8A8_UINT;
    constexpr auto flags=VK_IMAGE_CREATE_EXTENDED_USAGE_BIT_KHR|VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    constexpr auto colorUsage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    EXPECT(supports(srgb,colorUsage,flags));
    const VkFormat colorViews[]={srgb,color,VK_FORMAT_R32_UINT};
    VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    list.viewFormatCount=3;list.pViewFormats=colorViews;
    if (lists) {
        VkPhysicalDeviceImageFormatInfo2 in{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        in.pNext=&list;in.format=srgb;in.type=VK_IMAGE_TYPE_2D;in.flags=flags;in.usage=colorUsage;
        VkImageFormatProperties2 result{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        OK(vkGetPhysicalDeviceImageFormatProperties2KHR(pd,&in,&result));
        EXPECT(result.imageFormatProperties.maxExtent.width>=width);
        EXPECT(result.imageFormatProperties.maxExtent.height>=height);
        EXPECT(result.imageFormatProperties.sampleCounts&VK_SAMPLE_COUNT_1_BIT);
    }
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=12*pixels;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    OK(vkCreateBuffer(device,&bi,nullptr,&buffer));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device,buffer,&req);
    VkDeviceMemory bm{};
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,bm));
    OK(vkBindBufferMemory(device,buffer,bm,0));
    VkImage images[3]{};
    VkDeviceMemory memoryObjects[3]{};
    auto create=[&](uint32_t i,VkFormat format,VkFlags usage,VkFlags options) {
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        const VkFormat blockViews[]={format,VK_FORMAT_R32G32B32A32_UINT};
        VkImageFormatListCreateInfo other{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
        if (i==2) { other.viewFormatCount=2;other.pViewFormats=blockViews; }
        if (lists) im.pNext=i==1 ? &list : &other;
        im.flags=options;im.imageType=VK_IMAGE_TYPE_2D;im.format=format;im.extent={width,height,1};
        im.arrayLayers=im.mipLevels=1;im.samples=VK_SAMPLE_COUNT_1_BIT;im.usage=usage;
        if (vkCreateImage(device,&im,nullptr,&images[i])!=VK_SUCCESS) return false;
        vkGetImageMemoryRequirements(device,images[i],&req);
        return allocate(req,0,memoryObjects[i]) &&
               vkBindImageMemory(device,images[i],memoryObjects[i],0)==VK_SUCCESS;
    };
    auto view=[&](uint32_t i,VkFormat format,VkFlags aspects,VkFlags usage,VkImageView& out) {
        VkImageViewUsageCreateInfo restriction{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
        restriction.usage=usage;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.pNext=&restriction;vi.image=images[i];vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;
        vi.subresourceRange={aspects,0,1,0,1};
        return vkCreateImageView(device,&vi,nullptr,&out);
    };
    VkImageView views[5]{};
    EXPECT(create(0,depth,depthUsage,0));
    EXPECT(create(1,srgb,colorUsage,flags));
    list.pViewFormats=nullptr;  // the implementation cannot retain the chain
    OK(view(0,depth,both,dsUse,views[0]));
    OK(view(1,color,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,views[1]));
    OK(view(1,srgb,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_USAGE_SAMPLED_BIT,views[2]));
    OK(view(1,VK_FORMAT_R32_UINT,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_USAGE_STORAGE_BIT,views[3]));
    VkFormat block=VK_FORMAT_UNDEFINED;
    constexpr auto blockFlags=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT|VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
    for (auto f:{VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,VK_FORMAT_BC3_UNORM_BLOCK,VK_FORMAT_ASTC_4x4_UNORM_BLOCK}) {
        if (!supports(f,VK_IMAGE_USAGE_SAMPLED_BIT,blockFlags)) continue;
        EXPECT(create(2,f,VK_IMAGE_USAGE_SAMPLED_BIT,blockFlags));
        OK(view(2,VK_FORMAT_R32G32B32A32_UINT,VK_IMAGE_ASPECT_COLOR_BIT,VK_IMAGE_USAGE_SAMPLED_BIT,views[4]));
        block=f;
        break;
    }
    std::printf("Maintenance2 GPU %s clipping %u depth %u block %u\n",gpu.deviceName,
        unsigned(clipping.value.pointClippingBehavior),unsigned(depth),unsigned(block));
    constexpr auto writeDepth=VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL;
    constexpr auto writeStencil=VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
    constexpr auto read=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentDescription attachments[]={
        {0,depth,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
         VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,writeDepth,writeStencil},
        {0,color,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
         VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,read}};
    VkAttachmentReference refs[]={{0,writeDepth},{0,writeStencil},{1,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}};
    VkSubpassDescription sub[2]{};
    for (unsigned i=0;i<2;++i) {
        sub[i].pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub[i].inputAttachmentCount=1;sub[i].pInputAttachments=refs+i;
        sub[i].pDepthStencilAttachment=refs+i;
    }
    sub[1].colorAttachmentCount=1;sub[1].pColorAttachments=&refs[2];
    VkInputAttachmentAspectReference aspects[]={{0,0,VK_IMAGE_ASPECT_STENCIL_BIT},{1,0,VK_IMAGE_ASPECT_DEPTH_BIT}};
    VkRenderPassInputAttachmentAspectCreateInfo inputs{VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO};
    inputs.aspectReferenceCount=2;inputs.pAspectReferences=aspects;
    constexpr VkFlags stages=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT|
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr VkFlags access=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|
                             VK_ACCESS_INPUT_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubpassDependency deps[]={
        {VK_SUBPASS_EXTERNAL,0,transfer,stages,VK_ACCESS_TRANSFER_WRITE_BIT,access,0},
        {0,1,stages,stages,access,access,VK_DEPENDENCY_BY_REGION_BIT},
        {1,VK_SUBPASS_EXTERNAL,stages,transfer,access,VK_ACCESS_TRANSFER_READ_BIT,0}};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.pNext=&inputs;rp.attachmentCount=2;rp.pAttachments=attachments;
    rp.subpassCount=2;rp.pSubpasses=sub;rp.dependencyCount=3;rp.pDependencies=deps;
    VkRenderPass pass{};
    OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass=pass;fi.attachmentCount=2;fi.pAttachments=views;fi.width=width;fi.height=height;fi.layers=1;
    VkFramebuffer framebuffer{};
    OK(vkCreateFramebuffer(device,&fi,nullptr,&framebuffer));
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&pc,nullptr,&pool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool=pool;ca.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&ca,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd,&begin));
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image=images[0];barrier.subresourceRange={both,0,1,0,1};
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,transfer,0,0,nullptr,0,nullptr,1,&barrier);
    const VkClearDepthStencilValue initial{1.0f,0x36};
    vkCmdClearDepthStencilImage(cmd,images[0],barrier.newLayout,&initial,1,&barrier.subresourceRange);
    barrier.oldLayout=barrier.newLayout;barrier.newLayout=writeDepth;
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.dstAccessMask=access;
    vkCmdPipelineBarrier(cmd,transfer,stages,0,0,nullptr,0,nullptr,1,&barrier);
    VkClearValue clear[2]{};
    clear[1].color.uint32[0]=32;clear[1].color.uint32[1]=77;clear[1].color.uint32[2]=102;clear[1].color.uint32[3]=255;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass=pass;render.framebuffer=framebuffer;render.renderArea.extent={width,height};
    render.clearValueCount=2;render.pClearValues=clear;
    vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
    VkClearRect rect{{{0,0},{width,height}},0,1};
    VkClearAttachment value{};
    value.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
    value.clearValue.depthStencil={0.0f,0};
    vkCmdClearAttachments(cmd,1,&value,1,&rect);
    vkCmdNextSubpass(cmd,VK_SUBPASS_CONTENTS_INLINE);
    value.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;
    value.clearValue.depthStencil={1.0f,0xa7};
    vkCmdClearAttachments(cmd,1,&value,1,&rect);
    vkCmdEndRenderPass(cmd);
    barrier.oldLayout=writeStencil;barrier.newLayout=read;
    barrier.srcAccessMask=access;barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,stages,transfer,0,0,nullptr,0,nullptr,1,&barrier);
    for (unsigned i=0;i<3;++i) {
        VkBufferImageCopy region{};
        region.bufferOffset=4*pixels*i;
        const VkFlags masks[]={VK_IMAGE_ASPECT_DEPTH_BIT,VK_IMAGE_ASPECT_STENCIL_BIT,VK_IMAGE_ASPECT_COLOR_BIT};
        region.imageSubresource={masks[i],0,0,1};region.imageExtent={width,height,1};
        vkCmdCopyImageToBuffer(cmd,images[i==2],read,buffer,1,&region);
    }
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,transfer,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    void* mapped{};
    OK(vkMapMemory(device,bm,0,VK_WHOLE_SIZE,0,&mapped));
    const auto* data=static_cast<uint32_t*>(mapped);
    const auto* stencil=reinterpret_cast<const uint8_t*>(data+pixels);
    unsigned bad=0;
    for (unsigned i=0;i<pixels;++i) {
        uint32_t z=depth==VK_FORMAT_D16_UNORM_S8_UINT ? reinterpret_cast<const uint16_t*>(data)[i]:data[i];
        if (depth==VK_FORMAT_D24_UNORM_S8_UINT) z&=0x00ffffff;
        if (z || stencil[i]!=0xa7 || data[2*pixels+i]!=0xff664d20) {
            if (!bad) std::printf("First mismatch %u depth %08x stencil %02x rgba %08x\n",i,z,stencil[i],data[2*pixels+i]);
            ++bad;
        }
    }
    vkUnmapMemory(device,bm);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyFramebuffer(device,framebuffer,nullptr);
    vkDestroyRenderPass(device,pass,nullptr);
    for (auto v:views) if (v) vkDestroyImageView(device,v,nullptr);
    for (auto img:images) if (img) vkDestroyImage(device,img,nullptr);
    for (auto m:memoryObjects) if (m) vkFreeMemory(device,m,nullptr);
    vkDestroyBuffer(device,buffer,nullptr);
    vkFreeMemory(device,bm,nullptr);
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::printf("Maintenance2 split depth/stencil and mutable views, %u pixels, %u mismatches\n",pixels,bad);
    EXPECT(!bad);
    return 0;
}
