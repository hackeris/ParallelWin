// Compare core and extension queries, including Win32 output layout. Use
// genuine dedicated allocations and verify their contents through a transfer.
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
    const bool groups = argc > 1 && !std::strcmp(argv[1], "groups");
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
    const char* names[]={VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME,
                         VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    if (groups) {
        ci.enabledExtensionCount=2;
        ci.ppEnabledExtensionNames=names;
    }
    OK(vkCreateInstance(&ci,nullptr,&instance));
    LOAD(vkGetDeviceProcAddr);LOAD(vkCreateDevice);LOAD(vkDestroyInstance);LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkEnumerateDeviceExtensionProperties);LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);LOAD(vkGetPhysicalDeviceMemoryProperties);
    uint32_t n=1;
    VkPhysicalDevice pd{};
    auto rc=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT((rc==VK_SUCCESS || rc==VK_INCOMPLETE) && n==1 && pd);
    if (groups) {
        LOAD(vkEnumeratePhysicalDeviceGroupsKHR);
        OK(vkEnumeratePhysicalDevices(instance,&n,nullptr));
        std::vector<VkPhysicalDevice> devices(n);
        OK(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
        uint32_t count=0;
        OK(vkEnumeratePhysicalDeviceGroupsKHR(instance,&count,nullptr));
        EXPECT(count==n && n);
        std::vector<VkPhysicalDeviceGroupProperties> found(count);
        for (auto& group:found) group.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
        OK(vkEnumeratePhysicalDeviceGroupsKHR(instance,&count,found.data()));
        EXPECT(count==n);
        for (auto& group:found) {
            EXPECT(group.physicalDeviceCount==1 && !group.subsetAllocation);
            auto it=std::find(devices.begin(),devices.end(),group.physicalDevices[0]);
            EXPECT(it!=devices.end());
            devices.erase(it);
        }
        EXPECT(devices.empty());
        std::printf("Device groups %u singletons, all handles matched\n",count);
    }
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd,&props);
    EXPECT((props.apiVersion==VK_API_VERSION_1_0 || props.apiVersion==VK_API_VERSION_1_1));
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> extensions(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,extensions.data()));
    const char* required[]={VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
                            VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME};
    for (auto ext:required) {
        auto has=[&](const auto& e){ return !std::strcmp(e.extensionName,ext); };
        if (!std::any_of(extensions.begin(),extensions.end(),has)) {
            std::printf("Unsupported %s\n",ext);
            vkDestroyInstance(instance,nullptr);
            return 0;
        }
    }
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    di.enabledExtensionCount=2;di.ppEnabledExtensionNames=required;
    VkDeviceGroupDeviceCreateInfo groupInfo{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    if (groups) {
        groupInfo.physicalDeviceCount=1;
        groupInfo.pPhysicalDevices=&pd;
        groupInfo.pNext=&features;
        di.pNext=&groupInfo;
    }
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdCopyBufferToImage);DEVICE(vkCmdCopyImageToBuffer);
    DEVICE(vkGetBufferMemoryRequirements2KHR);DEVICE(vkGetImageMemoryRequirements2KHR);
    DEVICE(vkGetImageSparseMemoryRequirements2KHR);
    VkQueue queue{};vkGetDeviceQueue(device,0,0,&queue);
    EXPECT(queue);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(pd,&memory);
    constexpr unsigned w=64,h=64,words=w*h,bytes=words*4;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=bytes*2;
    bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    im.imageType=VK_IMAGE_TYPE_2D;im.format=VK_FORMAT_R8G8B8A8_UNORM;im.extent={w,h,1};im.mipLevels=1;
    im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
    im.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    VkImage image{};
    OK(vkCreateBuffer(device,&bi,nullptr,&buffer));
    OK(vkCreateImage(device,&im,nullptr,&image));
    constexpr uint64_t guard=0x01234567abcdef00ull;
    struct Requirements {
        uint64_t before=guard;
        VkMemoryRequirements2 result{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
        uint64_t middle=guard;
        VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        uint64_t after=guard;
        Requirements() {
            result.pNext=&dedicated;
            dedicated.prefersDedicatedAllocation=dedicated.requiresDedicatedAllocation=~0u;
        }
        bool valid(VkMemoryRequirements original) const {
            const auto& out=result.memoryRequirements;
            return before==guard && middle==guard && after==guard &&
                   result.sType==VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 && result.pNext==&dedicated &&
                   dedicated.sType==VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS && !dedicated.pNext &&
                   dedicated.prefersDedicatedAllocation<=1 && dedicated.requiresDedicatedAllocation<=1 &&
                   out.size && out.alignment && out.memoryTypeBits && out.size==original.size &&
                   out.alignment==original.alignment && out.memoryTypeBits==original.memoryTypeBits;
        }
    } b,i;
    VkMemoryRequirements br{},ir{};
    vkGetBufferMemoryRequirements(device,buffer,&br);
    VkImageMemoryRequirementsInfo2 iq{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
    iq.image=image;
    vkGetImageMemoryRequirements2KHR(device,&iq,&i.result);
    VkBufferMemoryRequirementsInfo2 bq{VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2};
    bq.buffer=buffer;
    vkGetBufferMemoryRequirements2KHR(device,&bq,&b.result);
    vkGetImageMemoryRequirements(device,image,&ir);
    EXPECT(b.valid(br) && i.valid(ir));
    std::printf("Memory2 %s dedicated preferred/required buffer %u/%u image %u/%u\n",props.deviceName,
                b.dedicated.prefersDedicatedAllocation,b.dedicated.requiresDedicatedAllocation,
                i.dedicated.prefersDedicatedAllocation,i.dedicated.requiresDedicatedAllocation);
    VkImageSparseMemoryRequirementsInfo2 sq{VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2};
    sq.image=image;
    uint32_t count=1;
    vkGetImageSparseMemoryRequirements2KHR(device,&sq,&count,nullptr);
    EXPECT(!count);
    VkSparseImageMemoryRequirements2 sparse{VK_STRUCTURE_TYPE_SPARSE_IMAGE_MEMORY_REQUIREMENTS_2};
    sparse.memoryRequirements.imageMipTailOffset=guard;
    count=1;
    vkGetImageSparseMemoryRequirements2KHR(device,&sq,&count,&sparse);
    EXPECT(!count && sparse.memoryRequirements.imageMipTailOffset==guard);
    auto allocate=[&](VkMemoryRequirements req,VkFlags flags,VkBuffer buf,VkImage img,VkDeviceMemory& out) {
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image=img;dedicated.buffer=buf;
        for (uint32_t t=0;t<memory.memoryTypeCount;++t) {
            if (!(req.memoryTypeBits&(1u<<t)) || (memory.memoryTypes[t].propertyFlags&flags)!=flags) continue;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.pNext=&dedicated;ai.allocationSize=req.size;ai.memoryTypeIndex=t;
            return vkAllocateMemory(device,&ai,nullptr,&out)==VK_SUCCESS;
        }
        return false;
    };
    constexpr VkFlags visible=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkDeviceMemory bm{},imm{};
    EXPECT(allocate(br,visible,buffer,VK_NULL_HANDLE,bm));
    EXPECT(allocate(ir,0,VK_NULL_HANDLE,image,imm));
    OK(vkBindBufferMemory(device,buffer,bm,0));
    OK(vkBindImageMemory(device,image,imm,0));
    if (!b.dedicated.requiresDedicatedAllocation) {
        // Both null selects ordinary memory even when the chain node exists.
        VkBuffer extra[2]{};
        for (auto& item:extra) OK(vkCreateBuffer(device,&bi,nullptr,&item));
        auto poolReq=br;
        const VkDeviceSize stride=(br.size+br.alignment-1)&~(br.alignment-1);
        poolReq.size+=stride;
        VkDeviceMemory shared{};
        EXPECT(allocate(poolReq,0,VK_NULL_HANDLE,VK_NULL_HANDLE,shared));
        for (unsigned j=0;j<2;++j) OK(vkBindBufferMemory(device,extra[j],shared,j*stride));
        for (auto item:extra) vkDestroyBuffer(device,item,nullptr);
        vkFreeMemory(device,shared,nullptr);
    }
    void* mapped{};
    OK(vkMapMemory(device,bm,0,VK_WHOLE_SIZE,0,&mapped));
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
    barrier.image=image;
    barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,transfer,0,0,nullptr,0,nullptr,1,&barrier);
    VkBufferImageCopy region{};
    region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    region.imageExtent={w,h,1};
    vkCmdCopyBufferToImage(cmd,buffer,image,barrier.newLayout,1,&region);
    barrier.oldLayout=barrier.newLayout;
    barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,transfer,transfer,0,0,nullptr,0,nullptr,1,&barrier);
    region.bufferOffset=bytes;
    vkCmdCopyImageToBuffer(cmd,image,barrier.newLayout,buffer,1,&region);
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,transfer,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    auto* data=static_cast<uint32_t*>(mapped);
    unsigned bad=0;
    for (unsigned round=0;round<2;++round) {
        auto pattern=[&](unsigned j){ return 0x12345678u*(round+1)+j*13u; };
        for (unsigned j=0;j<words;++j) {
            data[j]=pattern(j);
            data[words+j]=~pattern(j);
        }
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        for (unsigned j=0;j<words;++j)
            if (data[j]!=pattern(j) || data[words+j]!=pattern(j)) ++bad;
    }
    vkDestroyCommandPool(device,pool,nullptr);
    vkUnmapMemory(device,bm);
    vkDestroyBuffer(device,buffer,nullptr);
    vkDestroyImage(device,image,nullptr);
    vkFreeMemory(device,bm,nullptr);
    vkFreeMemory(device,imm,nullptr);
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::printf("Memory2 dedicated transfers %u pixels, %u mismatches\n",words*2,bad);
    EXPECT(!bad);
    return 0;
}
