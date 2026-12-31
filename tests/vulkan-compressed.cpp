// Standard Windows Vulkan 1.0 loader test. Also runs through an isolated
// Linux ICD manifest with the real PocketNT daemon and validation layers.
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

int main() {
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
    LOAD(vkGetPhysicalDeviceFeatures);
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(pd,&features);
    std::printf("Compressed GPU %s BC %u ETC2 %u ASTC %u\n",gpu.deviceName,features.textureCompressionBC,
        features.textureCompressionETC2,features.textureCompressionASTC_LDR);
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    VkPhysicalDeviceFeatures enabled{};
    enabled.textureCompressionBC=features.textureCompressionBC;
    enabled.textureCompressionETC2=features.textureCompressionETC2;
    enabled.textureCompressionASTC_LDR=features.textureCompressionASTC_LDR;
    di.pEnabledFeatures=&enabled;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkResetCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkResetCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdCopyImageToBuffer);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);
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
    DEVICE(vkCmdFillBuffer);
    DEVICE(vkCmdCopyBufferToImage);
    constexpr uint32_t total=8192,layers=3,levels=3;
    VkBuffer output{};
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size=total;buffer.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    OK(vkCreateBuffer(device,&buffer,nullptr,&output));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device,output,&req);
    VkDeviceMemory host{};
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,host));
    OK(vkBindBufferMemory(device,output,host,0));
    void* mapped{};
    OK(vkMapMemory(device,host,0,VK_WHOLE_SIZE,0,&mapped));

    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&poolInfo,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));

    // Vulkan 1.0 compressed formats, in enum order. Both views in each
    // compatibility pair have identical block dimensions and byte size.
    constexpr uint8_t sizes[][3]={
        {4,4,8},{4,4,8},{4,4,16},{4,4,16},{4,4,8},{4,4,16},{4,4,16},{4,4,16},
        {4,4,8},{4,4,8},{4,4,16},{4,4,8},{4,4,16},
        {4,4,16},{5,4,16},{5,5,16},{6,5,16},{6,6,16},{8,5,16},{8,6,16},{8,8,16},
        {10,5,16},{10,6,16},{10,8,16},{10,10,16},{12,10,16},{12,12,16},
    };
    constexpr uint32_t first=VK_FORMAT_BC1_RGB_UNORM_BLOCK,last=VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
    constexpr auto usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    constexpr auto required=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_BLIT_SRC_BIT|
                            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    uint32_t count=0,mutableViews=0;
    for(uint32_t f=first;f<=last;++f) {
        const auto fmt=VkFormat(f);
        const auto other=VkFormat(first+((f-first)^1));
        const auto full=f<=VK_FORMAT_BC7_SRGB_BLOCK?features.textureCompressionBC:
            f<=VK_FORMAT_EAC_R11G11_SNORM_BLOCK?features.textureCompressionETC2:features.textureCompressionASTC_LDR;
        VkFormatProperties props{},pair{};
        vkGetPhysicalDeviceFormatProperties(pd,fmt,&props);
        vkGetPhysicalDeviceFormatProperties(pd,other,&pair);
        if(full)EXPECT((props.optimalTilingFeatures&required)==required);
        const bool sampled=props.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        VkImageFormatProperties info{};
        auto valid=[&](VkImageCreateFlags flags) {
            return vkGetPhysicalDeviceImageFormatProperties(pd,fmt,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
                usage,flags,&info)==VK_SUCCESS&&info.maxArrayLayers>=layers&&info.maxMipLevels>=levels;
        };
        if(!sampled) {
            EXPECT(!valid(0));
            continue;
        }
        if(!valid(0))continue;
        const bool reinterpret=(pair.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)&&
            valid(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
        const auto& shape=sizes[(f-first)/2];
        const uint32_t bw=shape[0],bh=shape[1],unit=shape[2],w=2*bw+1,h=2*bh+1;
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        if(reinterpret)im.flags=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        im.imageType=VK_IMAGE_TYPE_2D;im.format=fmt;im.extent={w,h,1};
        im.mipLevels=levels;im.arrayLayers=layers;im.samples=VK_SAMPLE_COUNT_1_BIT;im.usage=usage;
        VkImage image{};
        VkDeviceMemory memory{};
        OK(vkCreateImage(device,&im,nullptr,&image));
        vkGetImageMemoryRequirements(device,image,&req);
        EXPECT(allocate(req,0,memory));
        OK(vkBindImageMemory(device,image,memory,0));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.format=reinterpret?other:fmt;vi.viewType=VK_IMAGE_VIEW_TYPE_2D_ARRAY;vi.image=image;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,levels,0,layers};
        VkImageView view{};
        OK(vkCreateImageView(device,&vi,nullptr,&view));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cmd,&begin));
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.image=image;b.subresourceRange=vi.subresourceRange;
        b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,0,nullptr,0,nullptr,1,&b);
        VkBufferImageCopy uploads[levels]{},downloads[levels]{};
        for(uint32_t level=0;level<levels;++level) {
            auto& u=uploads[level];
            u.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level,0,layers};
            u.imageExtent={w>>level,h>>level,1};u.bufferOffset=16+level*1024;
            auto& d=downloads[level];
            d=u;d.bufferOffset=total/2+16+level*1536;
            if(!level) {
                u.bufferRowLength=bw*5;u.bufferImageHeight=bh*4;
                d.imageOffset={int32_t(bw),int32_t(bh),0};
                d.imageExtent={w-bw,h-bh,1};
                d.bufferRowLength=bw*5;d.bufferImageHeight=bh*6;
            }
        }
        vkCmdCopyBufferToImage(cmd,output,image,b.newLayout,levels,uploads);
        vkCmdFillBuffer(cmd,output,total/2,total/2,0xa7a7a7a7);
        b.srcAccessMask=b.dstAccessMask;b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout=b.newLayout;b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkMemoryBarrier prior{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        prior.srcAccessMask=prior.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&prior,0,nullptr,1,&b);
        vkCmdCopyImageToBuffer(cmd,image,b.newLayout,output,levels,downloads);
        prior.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&prior,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(cmd));
        auto* data=static_cast<uint8_t*>(mapped);
        std::vector<uint8_t> expected(total,0xa7);
        for(uint32_t repeat=0;repeat<2;++repeat) {
            for(uint32_t i=0;i<total/2;++i) data[i]=expected[i]=uint8_t((i*53+f*7+repeat*13)^(i>>6));
            for(uint32_t z=0;z<layers;++z) {
                for(uint32_t y=0;y<2;++y)
                    std::memcpy(&expected[downloads[0].bufferOffset+(z*6+y)*5*unit],
                                data+uploads[0].bufferOffset+((z*4+y+1)*5+1)*unit,2*unit);
                for(uint32_t level=1;level<levels;++level)
                    std::memcpy(&expected[downloads[level].bufferOffset+z*unit],data+uploads[level].bufferOffset+z*unit,unit);
            }
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
            OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));OK(vkQueueWaitIdle(queue));
            unsigned bad=0;
            for(uint32_t j=0;j<total;++j)if(data[j]!=expected[j]) {
                if(!bad++)std::printf("First mismatch fmt=%u iteration=%u offset=%u observed=%02x expected=%02x\n",
                    f,repeat,j,data[j],expected[j]);
            }
            EXPECT(!bad);
        }
        ++count;
        if(reinterpret)++mutableViews;
        OK(vkResetCommandPool(device,pool,0));
        vkDestroyImageView(device,view,nullptr);vkDestroyImage(device,image,nullptr);vkFreeMemory(device,memory,nullptr);
    }
    std::printf("Compressed %u formats, %u compatible views, %u layers, %u mips, 2 padded transfers, 0 mismatches\n",
                count,mutableViews,layers,levels);
    vkDestroyCommandPool(device,pool,nullptr);
    vkUnmapMemory(device,host);
    vkDestroyBuffer(device,output,nullptr);vkFreeMemory(device,host,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    return 0;
}
