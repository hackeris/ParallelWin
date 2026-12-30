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
#include <chrono>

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
    const char* manifest=std::getenv("PNT_TEST_MANIFEST");
    EXPECT(manifest && *manifest && !setenv("VK_DRIVER_FILES",manifest,1));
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
    std::printf("Submit gpu %s alignment %u atom %u\n",gpu.deviceName,unsigned(alignment),unsigned(atom));
    DEVICE(vkCreateSemaphore);DEVICE(vkDestroySemaphore);
    constexpr unsigned bytes=4096;
    VkBuffer b[2]{};
    VkDeviceMemory mem[2]{};
    for(unsigned i=0;i<2;++i){
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        OK(vkCreateBuffer(device,&bi,nullptr,&b[i]));
        VkMemoryRequirements mr{};vkGetBufferMemoryRequirements(device,b[i],&mr);
        EXPECT(allocate(mr,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,mem[i]));
        OK(vkBindBufferMemory(device,b[i],mem[i],0));
    }
    void* data{};
    OK(vkMapMemory(device,mem[1],0,VK_WHOLE_SIZE,0,&data));
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};OK(vkCreateCommandPool(device,&pi,nullptr,&pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=pool;ai.commandBufferCount=4;
    VkCommandBuffer c[4]{};
    OK(vkAllocateCommandBuffers(device,&ai,c));
    VkFence f[2]{};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for(auto& fence:f)OK(vkCreateFence(device,&fi,nullptr,&fence));
    VkSemaphore sem[3]{};
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for(auto& s:sem)OK(vkCreateSemaphore(device,&si,nullptr,&s));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    visible.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    visible.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    for(unsigned i=0;i<2;++i){
        OK(vkBeginCommandBuffer(c[i],&begin));
        vkCmdFillBuffer(c[i],b[0],i*bytes/2,bytes/2,i?0x43434343:0x29292929);
        OK(vkEndCommandBuffer(c[i]));
    }
    OK(vkBeginCommandBuffer(c[2],&begin));
    VkBufferCopy copy{0,0,bytes};
    vkCmdCopyBuffer(c[2],b[0],b[1],1,&copy);
    vkCmdPipelineBarrier(c[2],VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&visible,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(c[2]));
    OK(vkBeginCommandBuffer(c[3],&begin));
    vkCmdFillBuffer(c[3],b[1],bytes-64,64,0x27272727);
    vkCmdPipelineBarrier(c[3],VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&visible,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(c[3]));
    VkSubmitInfo submits[3]{};
    for(auto& info:submits)info.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
    VkPipelineStageFlags stages[]{VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT};
    submits[0].commandBufferCount=2;submits[0].pCommandBuffers=c;
    submits[0].signalSemaphoreCount=2;submits[0].pSignalSemaphores=sem;
    submits[1].waitSemaphoreCount=2;submits[1].pWaitSemaphores=sem;submits[1].pWaitDstStageMask=stages;
    submits[1].commandBufferCount=1;submits[1].pCommandBuffers=c+2;
    submits[1].signalSemaphoreCount=1;submits[1].pSignalSemaphores=sem+2;
    submits[2].waitSemaphoreCount=1;submits[2].pWaitSemaphores=sem+2;submits[2].pWaitDstStageMask=stages;
    constexpr uint64_t timeout=5'000'000'000ull;
    const auto* dst=static_cast<const unsigned char*>(data);
    VkFence initial{};
    fi.flags=VK_FENCE_CREATE_SIGNALED_BIT;
    OK(vkCreateFence(device,&fi,nullptr,&initial));
    VkFence mixed[]{f[0],initial};
    OK(vkWaitForFences(device,2,mixed,VK_FALSE,0));
    EXPECT(vkWaitForFences(device,2,mixed,VK_TRUE,0)==VK_TIMEOUT);
    // Check the first read after wait-any, before another query can publish
    // a missing readback. Alternate fence order and poison every byte.
    constexpr unsigned rounds=256;
    for(unsigned round=0;round<rounds;++round) {
        if(round) OK(vkResetFences(device,1,f+1));
        const VkFence order[]{f[round&1],f[1-(round&1)]};
        std::memset(data,0x80+(round&63),bytes);
        EXPECT(vkWaitForFences(device,2,order,VK_FALSE,0)==VK_TIMEOUT);
        OK(vkQueueSubmit(queue,3,submits,f[1]));
        if(round==1) {
            const VkFence signaled[]{f[1],initial};
            OK(vkWaitForFences(device,2,signaled,VK_FALSE,0));
        }
        OK(vkWaitForFences(device,2,order,VK_FALSE,timeout));
        for(unsigned i=0;i<bytes;++i) {
            if(dst[i]==(i<bytes/2?0x29:0x43))continue;
            std::printf("FAIL wait-any round %u byte %u value %02x\n",round,i,dst[i]);
            return 1;
        }
        // Confirm the specific fence for validation layers before recycling
        // its command buffers. This check must follow the data comparison.
        OK(vkWaitForFences(device,1,f+1,VK_TRUE,0));
        EXPECT(vkGetFenceStatus(device,f[0])==VK_NOT_READY);
        EXPECT(vkWaitForFences(device,2,order,VK_TRUE,0)==VK_TIMEOUT);
    }
    OK(vkResetFences(device,1,&initial));
    EXPECT(vkWaitForFences(device,2,mixed,VK_FALSE,0)==VK_TIMEOUT);
    vkDestroyFence(device,initial,nullptr);
    std::printf("Wait-any %u alternating persistent readbacks and signaled reset OK\n",rounds);
    OK(vkQueueSubmit(queue,0,nullptr,f[0]));
    OK(vkWaitForFences(device,2,f,VK_TRUE,timeout));
    OK(vkResetFences(device,2,f));
    EXPECT(vkWaitForFences(device,2,f,VK_FALSE,0)==VK_TIMEOUT);
    std::printf("Submit 3 batches, 3 commands, 3 semaphores, wait-any/all, fence-only and reset OK\n");
    VkSubmitInfo noCommands[2]{};
    noCommands[0].sType=noCommands[1].sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
    noCommands[0].signalSemaphoreCount=2;noCommands[0].pSignalSemaphores=sem;
    noCommands[1].waitSemaphoreCount=2;noCommands[1].pWaitSemaphores=sem;noCommands[1].pWaitDstStageMask=stages;
    OK(vkQueueSubmit(queue,2,noCommands,f[0]));
    // More than one 64 KiB bridge packet, one actual queue submission.
    std::vector<VkSubmitInfo> many(4100);
    for(auto& info:many)info.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
    many.front().signalSemaphoreCount=1;many.front().pSignalSemaphores=sem+2;
    many.back().waitSemaphoreCount=1;many.back().pWaitSemaphores=sem+2;many.back().pWaitDstStageMask=stages;
    many.back().commandBufferCount=1;many.back().pCommandBuffers=c+3;
    OK(vkQueueSubmit(queue,uint32_t(many.size()),many.data(),f[1]));
    const VkFence reverseOrder[]{f[1],f[0]};
    OK(vkWaitForFences(device,2,reverseOrder,VK_FALSE,timeout));
    OK(vkWaitForFences(device,2,f,VK_TRUE,timeout));
    for(unsigned i=0;i<bytes;++i)EXPECT(dst[i]==(i<bytes/2?0x29:i<bytes-64?0x43:0x27));
    vkUnmapMemory(device,mem[1]);
    vkDestroyCommandPool(device,pool,nullptr);
    for(auto s:sem)vkDestroySemaphore(device,s,nullptr);
    for(auto fence:f)vkDestroyFence(device,fence,nullptr);
    for(auto buffer:b)vkDestroyBuffer(device,buffer,nullptr);
    for(auto allocation:mem)vkFreeMemory(device,allocation,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Submit 4100 batches, cross-packet semaphore and persistent readback OK\n");
    return 0;
}
