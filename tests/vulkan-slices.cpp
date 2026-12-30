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
    const VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    VkDevice device{};
    LOAD(vkEnumerateDeviceExtensionProperties);
    const char* ext=VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&ext;
    uint32_t count{};
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&count,nullptr));
    std::vector<VkExtensionProperties> exts(count);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&count,exts.data()));
    bool present=false;
    for(const auto& e:exts) if(!std::strcmp(e.extensionName,ext)) {
        EXPECT(e.specVersion==VK_KHR_MAINTENANCE1_SPEC_VERSION);
        present=true;
    }
    if(!present) {
        EXPECT(vkCreateDevice(pd,&di,nullptr,&device)==VK_ERROR_EXTENSION_NOT_PRESENT);
        vkDestroyInstance(instance,nullptr);
        std::printf("maintenance1 unavailable, unsupported request rejected\n");
        return 0;
    }
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(pd,format,&properties);
    constexpr auto required=VK_FORMAT_FEATURE_TRANSFER_SRC_BIT_KHR|VK_FORMAT_FEATURE_TRANSFER_DST_BIT_KHR;
    EXPECT((properties.optimalTilingFeatures&required)==required);
    std::printf("maintenance1 %s transfers %x\n",gpu.deviceName,properties.optimalTilingFeatures);
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkResetCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkResetCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdUpdateBuffer);DEVICE(vkCmdCopyImageToBuffer);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateFramebuffer);DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass);DEVICE(vkDestroyRenderPass);DEVICE(vkGetRenderAreaGranularity);
    DEVICE(vkTrimCommandPoolKHR);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCmdCopyBufferToImage);DEVICE(vkCmdCopyImage);DEVICE(vkCmdClearAttachments);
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
    constexpr uint32_t width=13,height=9,depth=6,layers=7,aw=17,ah=13;
    constexpr uint32_t plane=width*height,arrayPlane=aw*ah,volume=plane*depth,array=arrayPlane*layers;
    // Offsets in pixels. Keep untouched guards around every input and output.
    constexpr uint32_t aSrc=64,vSrc=1664,vAfter=2432,aAfter=3200,vTarget=4800,total=5632,bytes=total*4;
    static_assert(aSrc+array<vSrc&&vSrc+volume<vAfter&&vAfter+volume<aAfter&&
                  aAfter+array<vTarget&&vTarget+volume<total);
    std::vector<uint32_t> expected(total,0x4fe3a50cu);
    for(uint32_t i=0;i<array;++i)expected[aSrc+i]=0xa1100000u+i*353;
    for(uint32_t i=0;i<volume;++i)expected[vSrc+i]=0xb2200000u+i*187;
    VkMemoryRequirements req{};
    VkBuffer staging{};
    VkDeviceMemory mapped{},imageMemory[2]{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&staging));
    vkGetBufferMemoryRequirements(device,staging,&req);
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,mapped));
    OK(vkBindBufferMemory(device,staging,mapped,0));
    void* data{};
    OK(vkMapMemory(device,mapped,0,bytes,0,&data));
    std::memcpy(data,expected.data(),bytes);
    vkUnmapMemory(device,mapped);
    VkImage images[2]{};
    auto& flat=images[0];
    auto& vol=images[1];
    constexpr auto transfer=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    constexpr VkImageCreateFlags slices=VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT_KHR;
    VkImageFormatProperties info{};
    const bool renderable=vkGetPhysicalDeviceImageFormatProperties(pd,format,VK_IMAGE_TYPE_3D,VK_IMAGE_TILING_OPTIMAL,
        transfer|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,slices,&info)==VK_SUCCESS;
    for(unsigned i=0;i<2;++i) {
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        im.format=format;im.samples=VK_SAMPLE_COUNT_1_BIT;im.usage=transfer;
        if(i) {
            im.imageType=VK_IMAGE_TYPE_3D;im.extent={2*width,2*height,2*depth};im.mipLevels=2;im.arrayLayers=1;
            if(renderable) { im.flags=slices;im.usage|=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; }
        } else {
            im.imageType=VK_IMAGE_TYPE_2D;im.extent={aw,ah,1};im.mipLevels=1;im.arrayLayers=layers;
        }
        OK(vkGetPhysicalDeviceImageFormatProperties(pd,format,im.imageType,im.tiling,im.usage,im.flags,&info));
        OK(vkCreateImage(device,&im,nullptr,&images[i]));
        vkGetImageMemoryRequirements(device,images[i],&req);
        EXPECT(allocate(req,0,imageMemory[i]));
        OK(vkBindImageMemory(device,images[i],imageMemory[i],0));
    }
    constexpr auto color=VK_IMAGE_ASPECT_COLOR_BIT;
    constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
    VkRenderPass pass{};
    VkImageView views[2]{};
    VkFramebuffer frames[2]{};
    if(renderable) {
        VkAttachmentDescription attachment{0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,general,general};
        VkAttachmentReference reference{0,general};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;sub.pColorAttachments=&reference;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=1;rp.pAttachments=&attachment;rp.subpassCount=1;rp.pSubpasses=&sub;
        OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
        for(unsigned i=0;i<2;++i) {
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image=vol;vi.format=format;vi.viewType=i?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D;
            vi.subresourceRange={color,1,1,i?4u:2u,i?2u:1u};
            OK(vkCreateImageView(device,&vi,nullptr,&views[i]));
            VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass=pass;fi.attachmentCount=1;fi.pAttachments=&views[i];
            fi.width=width;fi.height=height;fi.layers=i+1;
            OK(vkCreateFramebuffer(device,&fi,nullptr,&frames[i]));
        }
    }
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&cp,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd,&begin));
    constexpr auto xfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    constexpr auto rt=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr VkAccessFlags rw=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT;
    constexpr VkAccessFlags draw=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    auto barrier=[&](VkPipelineStageFlags from,VkPipelineStageFlags to,VkAccessFlags src,VkAccessFlags dst) {
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask=src;memory.dstAccessMask=dst;
        vkCmdPipelineBarrier(cmd,from,to,0,1,&memory,0,nullptr,0,nullptr);
    };
    VkImageMemoryBarrier start[2]{};
    for(unsigned i=0;i<2;++i) {
        auto& b=start[i];
        b.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;b.newLayout=general;b.image=images[i];
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.subresourceRange={color,i,1,0,i?1u:layers};
    }
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,xfer,0,0,nullptr,0,nullptr,2,start);
    VkBufferImageCopy a{},v{};
    a.imageSubresource={color,0,0,layers};a.imageExtent={aw,ah,1};a.bufferOffset=aSrc*4;
    v.imageSubresource={color,1,0,1};v.imageExtent={width,height,depth};v.bufferOffset=vSrc*4;
    vkCmdCopyBufferToImage(cmd,staging,flat,general,1,&a);
    vkCmdCopyBufferToImage(cmd,staging,vol,general,1,&v);
    barrier(xfer,xfer,rw,rw);
    const VkImageCopy to3d{{color,0,2,3},{5,4,0},{color,1,0,1},{2,1,1},{9,6,3}};
    vkCmdCopyImage(cmd,flat,general,vol,general,1,&to3d);
    barrier(xfer,xfer,rw,rw);
    v.bufferOffset=vAfter*4;
    vkCmdCopyImageToBuffer(cmd,vol,general,staging,1,&v);
    const VkImageCopy to2d{{color,1,0,1},{0,0,2},{color,0,1,4},{4,4,0},{width,height,4}};
    vkCmdCopyImage(cmd,vol,general,flat,general,1,&to2d);
    barrier(xfer,xfer,rw,rw);
    a.bufferOffset=aAfter*4;
    vkCmdCopyImageToBuffer(cmd,flat,general,staging,1,&a);
    if(renderable) {
        barrier(xfer,rt,rw,draw);
        for(unsigned i=0;i<2;++i) {
            VkClearValue bg{};bg.color.float32[i]=1;bg.color.float32[3]=1;
            VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            render.renderPass=pass;render.framebuffer=frames[i];render.renderArea.extent={width,height};
            render.clearValueCount=1;render.pClearValues=&bg;
            vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
            if(i) {
                VkClearAttachment blue{};blue.aspectMask=color;
                blue.clearValue.color.float32[2]=1;blue.clearValue.color.float32[3]=1;
                const VkClearRect partial{{{1,2},{11,3}},1,1};
                vkCmdClearAttachments(cmd,1,&blue,1,&partial);
            }
            vkCmdEndRenderPass(cmd);
            if(!i)barrier(rt,rt,draw,draw);
        }
        barrier(rt,xfer,draw,rw);
        v.bufferOffset=vTarget*4;
        vkCmdCopyImageToBuffer(cmd,vol,general,staging,1,&v);
    }
    barrier(xfer,VK_PIPELINE_STAGE_HOST_BIT,rw,VK_ACCESS_HOST_READ_BIT);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    OK(vkMapMemory(device,mapped,0,bytes,0,&data));
    std::copy_n(expected.data()+vSrc,volume,expected.data()+vAfter);
    std::copy_n(expected.data()+aSrc,array,expected.data()+aAfter);
    for(unsigned z=0;z<3;++z) for(unsigned y=0;y<6;++y)
        std::copy_n(expected.data()+aSrc+(z+2)*arrayPlane+(y+4)*aw+5,9,
                    expected.data()+vAfter+(z+1)*plane+(y+1)*width+2);
    for(unsigned z=0;z<4;++z) for(unsigned y=0;y<height;++y)
        std::copy_n(expected.data()+vAfter+(z+2)*plane+y*width,width,
                    expected.data()+aAfter+(z+1)*arrayPlane+(y+4)*aw+4);
    if(renderable) {
        std::copy_n(expected.data()+vAfter,volume,expected.data()+vTarget);
        std::fill_n(expected.data()+vTarget+2*plane,plane,0xff0000ffu);
        std::fill_n(expected.data()+vTarget+4*plane,2*plane,0xff00ff00u);
        for(unsigned y=2;y<5;++y) std::fill_n(expected.data()+vTarget+5*plane+y*width+1,11,0xffff0000u);
    }
    const auto* actual=static_cast<const uint32_t*>(data);
    unsigned bad=0;
    auto check=[&](const char* phase,unsigned start,unsigned end) {
        unsigned errors=0;
        for(unsigned i=start;i<end;++i) if(actual[i]!=expected[i]) {
            if(!errors)std::printf("%s mismatch at %u, observed %08x expected %08x\n",phase,i-start,actual[i],expected[i]);
            ++errors;
        }
        if(errors)std::printf("%s mismatches %u\n",phase,errors);
        bad+=errors;
    };
    check("inputs",0,vAfter);check("2D->3D",vAfter,aAfter);check("3D->2D",aAfter,vTarget);check("views",vTarget,total);
    vkUnmapMemory(device,mapped);
    vkDestroyCommandPool(device,pool,nullptr);
    for(unsigned i=0;i<2;++i) {
        if(renderable) {
            vkDestroyFramebuffer(device,frames[i],nullptr);
            vkDestroyImageView(device,views[i],nullptr);
        }
        vkDestroyImage(device,images[i],nullptr);
        vkFreeMemory(device,imageMemory[i],nullptr);
    }
    if(renderable)vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyBuffer(device,staging,nullptr);vkFreeMemory(device,mapped,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Slice copies, 2D/2D array views %u, %u pixels including guards, %u mismatches\n",unsigned(renderable),total,bad);
    EXPECT(!bad);
    return 0;
}
