// Test the installed driver through the standard Windows Vulkan loader.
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

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

int main() {
    std::setbuf(stdout,nullptr);
    const auto dll=LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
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
    VkFormatProperties properties{};
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkResetCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkResetCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdFillBuffer);DEVICE(vkCmdUpdateBuffer);DEVICE(vkCmdCopyBuffer);
    DEVICE(vkCmdCopyBufferToImage);DEVICE(vkCmdCopyImage);DEVICE(vkCmdBlitImage);DEVICE(vkCmdClearColorImage);DEVICE(vkCmdCopyImageToBuffer);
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
    DEVICE(vkDeviceWaitIdle);DEVICE(vkCreateFence);DEVICE(vkDestroyFence);DEVICE(vkGetFenceStatus);
    DEVICE(vkWaitForFences);DEVICE(vkResetFences);DEVICE(vkGetImageSubresourceLayout);
    DEVICE(vkFlushMappedMemoryRanges);DEVICE(vkInvalidateMappedMemoryRanges);
    const auto atom=gpu.limits.nonCoherentAtomSize;
    const auto alignment=gpu.limits.minMemoryMapAlignment;
    EXPECT(alignment>=64 && !(alignment&(alignment-1)) && atom && !(atom&(atom-1)));
    std::printf("Mapped gpu %s alignment %u atom %u\n",gpu.deviceName,unsigned(alignment),unsigned(atom));
    constexpr unsigned bytes=2*1024*1024,source=0x1110,target=0x2230,returned=0x3340,length=256;
    VkBuffer b[3]{};
    VkDeviceMemory mem[3]{};
    VkDeviceSize at[3]{};
    unsigned char* view[3]{};
    auto alignUp=[](VkDeviceSize x,VkDeviceSize n){return (x+n-1)/n*n;};
    for(unsigned i=0;i<3;++i){
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        OK(vkCreateBuffer(device,&bi,nullptr,&b[i]));
        VkMemoryRequirements req{};vkGetBufferMemoryRequirements(device,b[i],&req);
        at[i]=alignUp(4096,std::max(req.alignment,atom));
        req.size+=at[i];
        EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,mem[i]));
        OK(vkBindBufferMemory(device,b[i],mem[i],at[i]));
        void* p{};
        constexpr VkDeviceSize offset=13;
        OK(vkMapMemory(device,mem[i],offset,VK_WHOLE_SIZE,0,&p));
        EXPECT(p && !((uintptr_t(p)-offset)%alignment));
        view[i]=static_cast<unsigned char*>(p)+(at[i]-offset);
        std::memset(view[i],0x5a+i,bytes);
    }
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};OK(vkCreateCommandPool(device,&pi,nullptr,&pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=pool;ai.commandBufferCount=3;
    VkCommandBuffer c[3]{};
    OK(vkAllocateCommandBuffers(device,&ai,c));
    VkFence f[2]{};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for(auto& fence:f)OK(vkCreateFence(device,&fi,nullptr,&fence));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    auto barrier=[&](VkCommandBuffer cmd,VkPipelineStageFlags src,VkPipelineStageFlags dst,VkAccessFlags from,VkAccessFlags to) {
        VkMemoryBarrier dep{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        dep.srcAccessMask=from;dep.dstAccessMask=to;
        vkCmdPipelineBarrier(cmd,src,dst,0,1,&dep,0,nullptr,0,nullptr);
    };
    const auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT,host=VK_PIPELINE_STAGE_HOST_BIT;
    const auto write=VK_ACCESS_TRANSFER_WRITE_BIT,read=VK_ACCESS_TRANSFER_READ_BIT;
    auto submit=[&](VkCommandBuffer cmd,VkFence fence) {
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.pCommandBuffers=&cmd;si.commandBufferCount=1;
        return vkQueueSubmit(queue,1,&si,fence);
    };
    constexpr uint64_t timeout=5'000'000'000ull;
    OK(vkBeginCommandBuffer(c[0],&begin));
    VkBufferCopy regions[]={{source,target,128},{source+128,target+128,128}};
    barrier(c[0],host,transfer,VK_ACCESS_HOST_WRITE_BIT,read);
    vkCmdCopyBuffer(c[0],b[0],b[1],2,regions);
    barrier(c[0],transfer,host,write,VK_ACCESS_HOST_READ_BIT);
    OK(vkEndCommandBuffer(c[0]));
    auto range=[&](unsigned i,unsigned first) {
        VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        r.memory=mem[i];r.offset=(at[i]+first)/atom*atom;
        r.size=alignUp(at[i]+first+length,atom)-r.offset;
        return r;
    };
    auto start=std::chrono::steady_clock::now();
    for(unsigned frame=0;frame<16;++frame){
        EXPECT(vkGetFenceStatus(device,f[0])==VK_NOT_READY);
        for(unsigned j=0;j<length;++j)view[0][source+j]=static_cast<unsigned char>(frame*19+j);
        view[1][target-1]=static_cast<unsigned char>(frame+16);
        view[1][target+length]=static_cast<unsigned char>(frame+64);
        if(frame==4){
            auto r=range(0,source);
            OK(vkFlushMappedMemoryRanges(device,1,&r));
        }
        OK(submit(c[0],f[0]));
        switch(frame%4) {
            case 0:OK(vkWaitForFences(device,1,&f[0],VK_TRUE,timeout));break;
            case 1:{
                auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                VkResult state;
                do { state=vkGetFenceStatus(device,f[0]); }
                while(state==VK_NOT_READY && std::chrono::steady_clock::now()<limit);
                EXPECT(state==VK_SUCCESS);break;
            }
            case 2:OK(vkQueueWaitIdle(queue));break;
            case 3:OK(vkDeviceWaitIdle(device));break;
        }
        if(frame==4){
            auto r=range(1,target);
            OK(vkInvalidateMappedMemoryRanges(device,1,&r));
        }
        EXPECT(!std::memcmp(view[0]+source,view[1]+target,length));
        EXPECT(view[1][target-1]==frame+16 && view[1][target+length]==frame+64);
        EXPECT(view[2][target]==0x5c && view[2][bytes-1]==0x5c);
        OK(vkResetFences(device,1,f));
    }
    auto duration=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start);
    std::printf("Mapped 16 coherent submissions, 256 bytes in 6 MiB of persistent views, %u ms\n",unsigned(duration.count()));
    // The second submission consumes A's result and overwrites its second
    // half. Waiting on A must only make the non-overlapping bytes visible.
    for(unsigned j=0;j<length;++j)view[0][source+j]=static_cast<unsigned char>(j^0xa5);
    OK(vkBeginCommandBuffer(c[1],&begin));
    barrier(c[1],transfer,transfer,write,read);
    VkBufferCopy back{target,returned,length};
    vkCmdCopyBuffer(c[1],b[1],b[0],1,&back);
    barrier(c[1],transfer,transfer,read,write);
    vkCmdFillBuffer(c[1],b[1],target+128,128,0x73737373);
    barrier(c[1],transfer,host,write,VK_ACCESS_HOST_READ_BIT);
    OK(vkEndCommandBuffer(c[1]));
    OK(submit(c[0],f[0]));
    OK(submit(c[1],f[1]));
    OK(vkWaitForFences(device,1,&f[0],VK_TRUE,timeout));
    EXPECT(!std::memcmp(view[0]+source,view[1]+target,128));
    OK(vkWaitForFences(device,1,&f[1],VK_TRUE,timeout));
    EXPECT(!std::memcmp(view[0]+source,view[0]+returned,length));
    for(unsigned j=128;j<length;++j)EXPECT(view[1][target+j]==0x73);
    std::printf("Mapped overlapping GPU writes and fence ordering OK\n");
    // Unmap a coherent upload before submission. Remapping the same storage
    // must preserve GPU results even though the new view has a different base.
    vkUnmapMemory(device,mem[0]);
    void* p{};
    OK(vkMapMemory(device,mem[0],at[0]+returned,length,0,&p));
    for(unsigned j=0;j<length;++j)EXPECT(static_cast<unsigned char*>(p)[j]==(j^0xa5));
    vkUnmapMemory(device,mem[0]);
    vkUnmapMemory(device,mem[2]);
    VkImage image{};
    VkDeviceMemory imageMem{};
    VkImageFormatProperties support{};
    auto imageUsage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    auto imageResult=vkGetPhysicalDeviceImageFormatProperties(pd,format,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_LINEAR,imageUsage,0,&support);
    if(imageResult==VK_SUCCESS){
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        im.imageType=VK_IMAGE_TYPE_2D;im.format=format;im.extent={7,5,1};
        im.tiling=VK_IMAGE_TILING_LINEAR;im.mipLevels=im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
        im.usage=imageUsage;im.initialLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;
        OK(vkCreateImage(device,&im,nullptr,&image));
        VkMemoryRequirements req{};vkGetImageMemoryRequirements(device,image,&req);
        if(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,imageMem)){
            OK(vkBindImageMemory(device,image,imageMem,0));
            VkImageSubresource sub{VK_IMAGE_ASPECT_COLOR_BIT,0,0};
            VkSubresourceLayout layout{};
            vkGetImageSubresourceLayout(device,image,&sub,&layout);
            EXPECT(layout.rowPitch>=7*4 && layout.offset+4*layout.rowPitch+7*4<=req.size);
            void* data{};OK(vkMapMemory(device,imageMem,0,VK_WHOLE_SIZE,0,&data));
            auto* linear=static_cast<unsigned char*>(data)+layout.offset;
            for(unsigned y=0;y<5;++y)for(unsigned j=0;j<28;++j)
                linear[y*layout.rowPitch+j]=static_cast<unsigned char>(y*28+j);
            OK(vkBeginCommandBuffer(c[2],&begin));
            VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            ib.image=image;ib.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            ib.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;ib.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            ib.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;ib.dstAccessMask=read;
            ib.srcQueueFamilyIndex=ib.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            vkCmdPipelineBarrier(c[2],host,transfer,0,0,nullptr,0,nullptr,1,&ib);
            VkBufferImageCopy copy{};
            copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            copy.imageExtent={7,5,1};copy.bufferRowLength=13;copy.bufferOffset=0x4000;
            vkCmdCopyImageToBuffer(c[2],image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,b[1],1,&copy);
            barrier(c[2],transfer,host,write,VK_ACCESS_HOST_READ_BIT);
            OK(vkEndCommandBuffer(c[2]));
            OK(submit(c[2],VK_NULL_HANDLE));OK(vkQueueWaitIdle(queue));
            for(unsigned y=0;y<5;++y)for(unsigned j=0;j<52;++j)
                EXPECT(view[1][0x4000+y*52+j]==(j<28?y*28+j:0x5b));
            vkUnmapMemory(device,imageMem);
            std::printf("Mapped linear image row pitch %u, readback padding OK\n",unsigned(layout.rowPitch));
        } else std::printf("Mapped linear image skipped: no coherent type\n");
    } else std::printf("Mapped linear image unsupported\n");
    // Exercise the noncoherent path only on devices offering that memory.
    VkMemoryRequirements mr{};vkGetBufferMemoryRequirements(device,b[2],&mr);
    unsigned type=memory.memoryTypeCount;
    for(unsigned i=0;i<memory.memoryTypeCount;++i){
        auto mask=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if((mr.memoryTypeBits&(1u<<i))&&(memory.memoryTypes[i].propertyFlags&mask)==VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT){
            type=i;break;
        }
    }
    VkBuffer extra[2]{};
    VkDeviceMemory extraMem[2]{};
    if(type<memory.memoryTypeCount){
        void* data[2]{};
        for(unsigned i=0;i<2;++i){
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            OK(vkCreateBuffer(device,&bi,nullptr,&extra[i]));
            VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            alloc.memoryTypeIndex=type;alloc.allocationSize=mr.size;
            OK(vkAllocateMemory(device,&alloc,nullptr,&extraMem[i]));
            OK(vkBindBufferMemory(device,extra[i],extraMem[i],0));
            OK(vkMapMemory(device,extraMem[i],0,VK_WHOLE_SIZE,0,&data[i]));
        }
        std::memset(data[0],0x35,length);
        VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        r.memory=extraMem[0];r.offset=0;r.size=alignUp(length,atom);
        OK(vkFlushMappedMemoryRanges(device,1,&r));
        OK(vkResetCommandBuffer(c[2],0));OK(vkBeginCommandBuffer(c[2],&begin));
        VkBufferCopy copy{0,0,length};
        vkCmdCopyBuffer(c[2],extra[0],extra[1],1,&copy);
        barrier(c[2],transfer,host,write,VK_ACCESS_HOST_READ_BIT);
        OK(vkEndCommandBuffer(c[2]));
        OK(submit(c[2],VK_NULL_HANDLE));OK(vkQueueWaitIdle(queue));
        r.memory=extraMem[1];r.size=VK_WHOLE_SIZE;
        OK(vkInvalidateMappedMemoryRanges(device,1,&r));
        EXPECT(!std::memcmp(data[0],data[1],length));
        for(auto m:extraMem)vkUnmapMemory(device,m);
        std::printf("Mapped noncoherent flush and invalidate OK\n");
    } else std::printf("Mapped no noncoherent type\n");
    vkUnmapMemory(device,mem[1]);
    vkDestroyCommandPool(device,pool,nullptr);
    for(auto fence:f)vkDestroyFence(device,fence,nullptr);
    for(auto buffer:extra)if(buffer)vkDestroyBuffer(device,buffer,nullptr);
    for(auto allocation:extraMem)if(allocation)vkFreeMemory(device,allocation,nullptr);
    if(image)vkDestroyImage(device,image,nullptr);
    if(imageMem)vkFreeMemory(device,imageMem,nullptr);
    for(auto buffer:b)vkDestroyBuffer(device,buffer,nullptr);
    for(auto allocation:mem)vkFreeMemory(device,allocation,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Mapped persistent visibility OK\n");
    return 0;
}
