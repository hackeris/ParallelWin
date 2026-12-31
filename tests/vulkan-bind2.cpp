// Exercise a bind batch longer than two control packets. Verify nonzero
// memory offsets and contents shared by two identically bound image aliases.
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
    LOAD(vkEnumerateDeviceExtensionProperties);LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);LOAD(vkGetPhysicalDeviceMemoryProperties);
    uint32_t n=1;
    VkPhysicalDevice pd{};
    auto rc=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT((rc==VK_SUCCESS || rc==VK_INCOMPLETE) && n==1 && pd);
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd,&props);
    EXPECT((props.apiVersion==VK_API_VERSION_1_0 || props.apiVersion==VK_API_VERSION_1_1));
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> extensions(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,extensions.data()));
    const char* ext=VK_KHR_BIND_MEMORY_2_EXTENSION_NAME;
    auto has=[&](const auto& e){ return !std::strcmp(e.extensionName,ext); };
    if (!std::any_of(extensions.begin(),extensions.end(),has)) {
        std::printf("Unsupported %s\n",ext);
        vkDestroyInstance(instance,nullptr);
        return 0;
    }
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&ext;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdCopyBufferToImage);DEVICE(vkCmdCopyImageToBuffer);
    LOAD(vkGetPhysicalDeviceImageFormatProperties);
    DEVICE(vkBindBufferMemory2KHR);DEVICE(vkBindImageMemory2KHR);
    DEVICE(vkCmdCopyBuffer);DEVICE(vkCmdFillBuffer);
    VkQueue queue{};vkGetDeviceQueue(device,0,0,&queue);
    EXPECT(queue);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(pd,&memory);
    auto allocate=[&](VkMemoryRequirements req,VkFlags flags,VkDeviceSize size,VkDeviceMemory& out) {
        for (uint32_t t=0;t<memory.memoryTypeCount;++t) {
            if (!(req.memoryTypeBits&(1u<<t)) || (memory.memoryTypes[t].propertyFlags&flags)!=flags) continue;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize=size;ai.memoryTypeIndex=t;
            return vkAllocateMemory(device,&ai,nullptr,&out)==VK_SUCCESS;
        }
        return false;
    };
    constexpr unsigned w=16,h=16,words=w*h,bytes=words*4,count=4097;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=bytes;
    bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    std::vector<VkBuffer> buffers(count);
    for (auto& buffer:buffers) OK(vkCreateBuffer(device,&bi,nullptr,&buffer));
    VkMemoryRequirements br{};
    vkGetBufferMemoryRequirements(device,buffers[0],&br);
    EXPECT(br.size>=bytes && br.alignment);
    const VkDeviceSize stride=(br.size+br.alignment-1)&~(br.alignment-1);
    const VkDeviceSize total=stride*(count+1);
    VkDeviceMemory bm{};
    constexpr VkFlags visible=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    EXPECT(allocate(br,visible,total,bm));
    std::vector<VkBindBufferMemoryInfo> batch(count);
    for (unsigned j=0;j<count;++j) {
        batch[j].sType=VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO;
        batch[j].buffer=buffers[j];batch[j].memory=bm;
        batch[j].memoryOffset=stride*(j+1);
    }
    OK(vkBindBufferMemory2KHR(device,count,batch.data()));
    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    im.flags=VK_IMAGE_CREATE_ALIAS_BIT_KHR;
    im.imageType=VK_IMAGE_TYPE_2D;im.format=VK_FORMAT_R8G8B8A8_UNORM;im.extent={w,h,1};im.mipLevels=1;
    im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
    im.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageFormatProperties supported{};
    OK(vkGetPhysicalDeviceImageFormatProperties(pd,im.format,im.imageType,im.tiling,im.usage,im.flags,&supported));
    VkImage images[2]{};
    for (auto& image:images) OK(vkCreateImage(device,&im,nullptr,&image));
    VkMemoryRequirements ir{};
    vkGetImageMemoryRequirements(device,images[0],&ir);
    EXPECT(ir.size>=bytes && ir.alignment);
    VkDeviceMemory imm{};
    EXPECT(allocate(ir,0,ir.size+ir.alignment,imm));
    VkBindImageMemoryInfo aliases[2]{};
    for (unsigned j=0;j<2;++j) {
        aliases[j].sType=VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
        aliases[j].image=images[j];aliases[j].memory=imm;aliases[j].memoryOffset=ir.alignment;
    }
    OK(vkBindImageMemory2KHR(device,2,aliases));
    std::printf("Bind2 GPU %s stride %llu image offset %llu\n",props.deviceName,
                (unsigned long long)stride,(unsigned long long)ir.alignment);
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
    barrier.image=images[0];
    barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,transfer,0,0,nullptr,0,nullptr,1,&barrier);
    VkBufferImageCopy region{};
    region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    region.imageExtent={w,h,1};
    vkCmdCopyBufferToImage(cmd,buffers[0],images[0],barrier.newLayout,1,&region);
    barrier.oldLayout=barrier.newLayout;
    barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    VkMemoryBarrier alias{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    alias.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;alias.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,transfer,transfer,0,1,&alias,0,nullptr,1,&barrier);
    vkCmdCopyImageToBuffer(cmd,images[1],barrier.newLayout,buffers[4096],1,&region);
    VkBufferCopy copy{0,0,bytes};
    vkCmdCopyBuffer(cmd,buffers[2047],buffers[2048],1,&copy);
    vkCmdFillBuffer(cmd,buffers[4095],0,bytes,0x22334455u);
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,transfer,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    void* mapped{};
    OK(vkMapMemory(device,bm,0,VK_WHOLE_SIZE,0,&mapped));
    auto data=[&](unsigned j) {
        return reinterpret_cast<uint32_t*>(static_cast<unsigned char*>(mapped)+stride*(j+1));
    };
    auto first=[](unsigned i){ return 0x10293847u+i*11u; };
    auto second=[](unsigned i){ return 0x88334455u+i*13u; };
    std::memset(mapped,0xab,size_t(total));
    for (unsigned i=0;i<words;++i) {
        data(0)[i]=first(i);
        data(2047)[i]=second(i);
    }
    OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    unsigned bad=0;
    for (unsigned j=0;j<count;++j) for (unsigned i=0;i<words;++i) {
        const uint32_t expected=(j==0 || j==4096) ? first(i) : (j==2047 || j==2048) ? second(i) :
                                j==4095 ? 0x22334455u : 0xababababu;
        if (data(j)[i]!=expected) {
            if (!bad) std::printf("First mismatch buffer %u word %u got %08x expected %08x\n",j,i,data(j)[i],expected);
            ++bad;
        }
    }
    for (unsigned j=0;j<stride;++j) EXPECT(static_cast<unsigned char*>(mapped)[j]==0xab);
    vkUnmapMemory(device,bm);
    vkDestroyCommandPool(device,pool,nullptr);
    for (auto buffer:buffers) vkDestroyBuffer(device,buffer,nullptr);
    for (auto image:images) vkDestroyImage(device,image,nullptr);
    vkFreeMemory(device,bm,nullptr);
    vkFreeMemory(device,imm,nullptr);
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::printf("Bind2 %u buffers, 2 aliased images, %u mismatches\n",count,bad);
    EXPECT(!bad);
    return 0;
}
