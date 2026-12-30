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
    LOAD(vkGetPhysicalDeviceFeatures);LOAD(vkGetPhysicalDeviceFormatProperties);LOAD(vkGetPhysicalDeviceImageFormatProperties);
    LOAD(vkGetPhysicalDeviceMemoryProperties);LOAD(vkGetPhysicalDeviceProperties);
    uint32_t n=1;
    VkPhysicalDevice pd{};
    auto rc=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT((rc==VK_INCOMPLETE||rc==VK_SUCCESS)&&n==1&&pd);
    VkPhysicalDeviceProperties gpu{};
    vkGetPhysicalDeviceProperties(pd,&gpu);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    VkQueueFamilyProperties family{};n=1;
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,&family);
    EXPECT(n==1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    VkPhysicalDeviceFeatures features{},use{};
    vkGetPhysicalDeviceFeatures(pd,&features);
    use.shaderStorageImageExtendedFormats=features.shaderStorageImageExtendedFormats;
    const bool computeQueue=family.queueFlags&VK_QUEUE_COMPUTE_BIT;
    std::printf("Storage GPU %s extended %u compute %u\n",gpu.deviceName,
                use.shaderStorageImageExtendedFormats,unsigned(computeQueue));
    if(!computeQueue) {
        EXPECT(!use.shaderStorageImageExtendedFormats);
        vkDestroyInstance(instance,nullptr);
        std::printf("Storage formats unavailable without compute\n");
        return 0;
    }
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    di.pEnabledFeatures=&use;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkResetCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdCopyImageToBuffer);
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
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);
    DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);DEVICE(vkCreateComputePipelines);DEVICE(vkDestroyPipeline);
    DEVICE(vkAllocateDescriptorSets);DEVICE(vkUpdateDescriptorSets);DEVICE(vkCmdBindDescriptorSets);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateBufferView);DEVICE(vkDestroyBufferView);
    DEVICE(vkCmdBindPipeline);DEVICE(vkCmdDispatch);
    // glslangValidator -V --target-env vulkan1.0 -g0 -S comp
    // #version 450
    // layout(local_size_x=8) in;
    // layout(set=0,binding=0,r16f) uniform writeonly image2D target;
    // layout(set=0,binding=1,r16f) uniform writeonly imageBuffer table;
    // void main() {
    //     int i = int(gl_GlobalInvocationID.x);
    //     imageStore(target,ivec2(i & 15,i >> 4),vec4(i & 1));
    //     imageStore(table,i,vec4((i+1) & 1));
    // }
    static constexpr uint32_t shader0[]={
        0x7230203,0x10000,0x8000b,0x32,0x0,0x20011,0x1,0x20011,0x2f,0x20011,
        0x31,0x6000b,0x1,0x4c534c47,0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,
        0x6000f,0x5,0x4,0x6e69616d,0x0,0xc,0x60010,0x4,0x11,0x8,
        0x1,0x1,0x40047,0xc,0xb,0x1c,0x30047,0x15,0x19,0x40047,
        0x15,0x21,0x0,0x40047,0x15,0x22,0x0,0x30047,0x27,0x19,
        0x40047,0x27,0x21,0x1,0x40047,0x27,0x22,0x0,0x40047,0x31,
        0xb,0x19,0x20013,0x2,0x30021,0x3,0x2,0x40015,0x6,0x20,
        0x1,0x40020,0x7,0x7,0x6,0x40015,0x9,0x20,0x0,0x40017,
        0xa,0x9,0x3,0x40020,0xb,0x1,0xa,0x4003b,0xb,0xc,
        0x1,0x4002b,0x9,0xd,0x0,0x40020,0xe,0x1,0x9,0x30016,
        0x12,0x20,0x90019,0x13,0x12,0x1,0x0,0x0,0x0,0x2,
        0x9,0x40020,0x14,0x0,0x13,0x4003b,0x14,0x15,0x0,0x4002b,
        0x6,0x18,0xf,0x4002b,0x6,0x1b,0x4,0x40017,0x1d,0x6,
        0x2,0x4002b,0x6,0x20,0x1,0x40017,0x23,0x12,0x4,0x90019,
        0x25,0x12,0x5,0x0,0x0,0x0,0x2,0x9,0x40020,0x26,
        0x0,0x25,0x4003b,0x26,0x27,0x0,0x4002b,0x9,0x2f,0x8,
        0x4002b,0x9,0x30,0x1,0x6002c,0xa,0x31,0x2f,0x30,0x30,
        0x50036,0x2,0x4,0x0,0x3,0x200f8,0x5,0x4003b,0x7,0x8,
        0x7,0x50041,0xe,0xf,0xc,0xd,0x4003d,0x9,0x10,0xf,
        0x4007c,0x6,0x11,0x10,0x3003e,0x8,0x11,0x4003d,0x13,0x16,
        0x15,0x4003d,0x6,0x17,0x8,0x500c7,0x6,0x19,0x17,0x18,
        0x4003d,0x6,0x1a,0x8,0x500c3,0x6,0x1c,0x1a,0x1b,0x50050,
        0x1d,0x1e,0x19,0x1c,0x4003d,0x6,0x1f,0x8,0x500c7,0x6,
        0x21,0x1f,0x20,0x4006f,0x12,0x22,0x21,0x70050,0x23,0x24,
        0x22,0x22,0x22,0x22,0x40063,0x16,0x1e,0x24,0x4003d,0x25,
        0x28,0x27,0x4003d,0x6,0x29,0x8,0x4003d,0x6,0x2a,0x8,
        0x50080,0x6,0x2b,0x2a,0x20,0x500c7,0x6,0x2c,0x2b,0x20,
        0x4006f,0x12,0x2d,0x2c,0x70050,0x23,0x2e,0x2d,0x2d,0x2d,
        0x2d,0x40063,0x28,0x29,0x2e,0x100fd,0x10038,
    };
    // glslangValidator -V --target-env vulkan1.0 -g0 -S comp
    // #version 450
    // layout(local_size_x=8) in;
    // layout(set=0,binding=0,r16i) uniform writeonly iimage2D target;
    // layout(set=0,binding=1,r16i) uniform writeonly iimageBuffer table;
    // void main() {
    //     int i = int(gl_GlobalInvocationID.x);
    //     imageStore(target,ivec2(i & 15,i >> 4),ivec4(i & 1));
    //     imageStore(table,i,ivec4((i+1) & 1));
    // }
    static constexpr uint32_t shader1[]={
        0x7230203,0x10000,0x8000b,0x2f,0x0,0x20011,0x1,0x20011,0x2f,0x20011,
        0x31,0x6000b,0x1,0x4c534c47,0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,
        0x6000f,0x5,0x4,0x6e69616d,0x0,0xc,0x60010,0x4,0x11,0x8,
        0x1,0x1,0x40047,0xc,0xb,0x1c,0x30047,0x14,0x19,0x40047,
        0x14,0x21,0x0,0x40047,0x14,0x22,0x0,0x30047,0x25,0x19,
        0x40047,0x25,0x21,0x1,0x40047,0x25,0x22,0x0,0x40047,0x2e,
        0xb,0x19,0x20013,0x2,0x30021,0x3,0x2,0x40015,0x6,0x20,
        0x1,0x40020,0x7,0x7,0x6,0x40015,0x9,0x20,0x0,0x40017,
        0xa,0x9,0x3,0x40020,0xb,0x1,0xa,0x4003b,0xb,0xc,
        0x1,0x4002b,0x9,0xd,0x0,0x40020,0xe,0x1,0x9,0x90019,
        0x12,0x6,0x1,0x0,0x0,0x0,0x2,0x1c,0x40020,0x13,
        0x0,0x12,0x4003b,0x13,0x14,0x0,0x4002b,0x6,0x17,0xf,
        0x4002b,0x6,0x1a,0x4,0x40017,0x1c,0x6,0x2,0x4002b,0x6,
        0x1f,0x1,0x40017,0x21,0x6,0x4,0x90019,0x23,0x6,0x5,
        0x0,0x0,0x0,0x2,0x1c,0x40020,0x24,0x0,0x23,0x4003b,
        0x24,0x25,0x0,0x4002b,0x9,0x2c,0x8,0x4002b,0x9,0x2d,
        0x1,0x6002c,0xa,0x2e,0x2c,0x2d,0x2d,0x50036,0x2,0x4,
        0x0,0x3,0x200f8,0x5,0x4003b,0x7,0x8,0x7,0x50041,0xe,
        0xf,0xc,0xd,0x4003d,0x9,0x10,0xf,0x4007c,0x6,0x11,
        0x10,0x3003e,0x8,0x11,0x4003d,0x12,0x15,0x14,0x4003d,0x6,
        0x16,0x8,0x500c7,0x6,0x18,0x16,0x17,0x4003d,0x6,0x19,
        0x8,0x500c3,0x6,0x1b,0x19,0x1a,0x50050,0x1c,0x1d,0x18,
        0x1b,0x4003d,0x6,0x1e,0x8,0x500c7,0x6,0x20,0x1e,0x1f,
        0x70050,0x21,0x22,0x20,0x20,0x20,0x20,0x40063,0x15,0x1d,
        0x22,0x4003d,0x23,0x26,0x25,0x4003d,0x6,0x27,0x8,0x4003d,
        0x6,0x28,0x8,0x50080,0x6,0x29,0x28,0x1f,0x500c7,0x6,
        0x2a,0x29,0x1f,0x70050,0x21,0x2b,0x2a,0x2a,0x2a,0x2a,
        0x40063,0x26,0x27,0x2b,0x100fd,0x10038,
    };
    // glslangValidator -V --target-env vulkan1.0 -g0 -S comp
    // #version 450
    // layout(local_size_x=8) in;
    // layout(set=0,binding=0,r16ui) uniform writeonly uimage2D target;
    // layout(set=0,binding=1,r16ui) uniform writeonly uimageBuffer table;
    // void main() {
    //     int i = int(gl_GlobalInvocationID.x);
    //     imageStore(target,ivec2(i & 15,i >> 4),uvec4(i & 1));
    //     imageStore(table,i,uvec4((i+1) & 1));
    // }
    static constexpr uint32_t shader2[]={
        0x7230203,0x10000,0x8000b,0x31,0x0,0x20011,0x1,0x20011,0x2f,0x20011,
        0x31,0x6000b,0x1,0x4c534c47,0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,
        0x6000f,0x5,0x4,0x6e69616d,0x0,0xc,0x60010,0x4,0x11,0x8,
        0x1,0x1,0x40047,0xc,0xb,0x1c,0x30047,0x14,0x19,0x40047,
        0x14,0x21,0x0,0x40047,0x14,0x22,0x0,0x30047,0x26,0x19,
        0x40047,0x26,0x21,0x1,0x40047,0x26,0x22,0x0,0x40047,0x30,
        0xb,0x19,0x20013,0x2,0x30021,0x3,0x2,0x40015,0x6,0x20,
        0x1,0x40020,0x7,0x7,0x6,0x40015,0x9,0x20,0x0,0x40017,
        0xa,0x9,0x3,0x40020,0xb,0x1,0xa,0x4003b,0xb,0xc,
        0x1,0x4002b,0x9,0xd,0x0,0x40020,0xe,0x1,0x9,0x90019,
        0x12,0x9,0x1,0x0,0x0,0x0,0x2,0x26,0x40020,0x13,
        0x0,0x12,0x4003b,0x13,0x14,0x0,0x4002b,0x6,0x17,0xf,
        0x4002b,0x6,0x1a,0x4,0x40017,0x1c,0x6,0x2,0x4002b,0x6,
        0x1f,0x1,0x40017,0x22,0x9,0x4,0x90019,0x24,0x9,0x5,
        0x0,0x0,0x0,0x2,0x26,0x40020,0x25,0x0,0x24,0x4003b,
        0x25,0x26,0x0,0x4002b,0x9,0x2e,0x8,0x4002b,0x9,0x2f,
        0x1,0x6002c,0xa,0x30,0x2e,0x2f,0x2f,0x50036,0x2,0x4,
        0x0,0x3,0x200f8,0x5,0x4003b,0x7,0x8,0x7,0x50041,0xe,
        0xf,0xc,0xd,0x4003d,0x9,0x10,0xf,0x4007c,0x6,0x11,
        0x10,0x3003e,0x8,0x11,0x4003d,0x12,0x15,0x14,0x4003d,0x6,
        0x16,0x8,0x500c7,0x6,0x18,0x16,0x17,0x4003d,0x6,0x19,
        0x8,0x500c3,0x6,0x1b,0x19,0x1a,0x50050,0x1c,0x1d,0x18,
        0x1b,0x4003d,0x6,0x1e,0x8,0x500c7,0x6,0x20,0x1e,0x1f,
        0x4007c,0x9,0x21,0x20,0x70050,0x22,0x23,0x21,0x21,0x21,
        0x21,0x40063,0x15,0x1d,0x23,0x4003d,0x24,0x27,0x26,0x4003d,
        0x6,0x28,0x8,0x4003d,0x6,0x29,0x8,0x50080,0x6,0x2a,
        0x29,0x1f,0x500c7,0x6,0x2b,0x2a,0x1f,0x4007c,0x9,0x2c,
        0x2b,0x70050,0x22,0x2d,0x2c,0x2c,0x2c,0x2c,0x40063,0x27,
        0x28,0x2d,0x100fd,0x10038,
    };
    // glslangValidator -V --target-env vulkan1.0 -g0 -S comp
    // #version 450
    // layout(local_size_x=8) in;
    // layout(set=0,binding=0,r32ui) uniform writeonly uimage2D target;
    // layout(set=0,binding=1) uniform readonly writeonly imageBuffer table;
    // void main() {
    //     int i = int(gl_GlobalInvocationID.x);
    //     imageStore(target,ivec2(i & 15,i >> 4),uvec4(imageSize(table)));
    // }
    static constexpr uint32_t query[]={
        0x7230203,0x10000,0x8000b,0x2a,0x0,0x20011,0x1,0x20011,0x2f,0x20011,
        0x32,0x6000b,0x1,0x4c534c47,0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,
        0x6000f,0x5,0x4,0x6e69616d,0x0,0xc,0x60010,0x4,0x11,0x8,
        0x1,0x1,0x40047,0xc,0xb,0x1c,0x30047,0x14,0x19,0x40047,
        0x14,0x21,0x0,0x40047,0x14,0x22,0x0,0x30047,0x21,0x18,
        0x30047,0x21,0x19,0x40047,0x21,0x21,0x1,0x40047,0x21,0x22,
        0x0,0x40047,0x29,0xb,0x19,0x20013,0x2,0x30021,0x3,0x2,
        0x40015,0x6,0x20,0x1,0x40020,0x7,0x7,0x6,0x40015,0x9,
        0x20,0x0,0x40017,0xa,0x9,0x3,0x40020,0xb,0x1,0xa,
        0x4003b,0xb,0xc,0x1,0x4002b,0x9,0xd,0x0,0x40020,0xe,
        0x1,0x9,0x90019,0x12,0x9,0x1,0x0,0x0,0x0,0x2,
        0x21,0x40020,0x13,0x0,0x12,0x4003b,0x13,0x14,0x0,0x4002b,
        0x6,0x17,0xf,0x4002b,0x6,0x1a,0x4,0x40017,0x1c,0x6,
        0x2,0x30016,0x1e,0x20,0x90019,0x1f,0x1e,0x5,0x0,0x0,
        0x0,0x2,0x0,0x40020,0x20,0x0,0x1f,0x4003b,0x20,0x21,
        0x0,0x40017,0x25,0x9,0x4,0x4002b,0x9,0x27,0x8,0x4002b,
        0x9,0x28,0x1,0x6002c,0xa,0x29,0x27,0x28,0x28,0x50036,
        0x2,0x4,0x0,0x3,0x200f8,0x5,0x4003b,0x7,0x8,0x7,
        0x50041,0xe,0xf,0xc,0xd,0x4003d,0x9,0x10,0xf,0x4007c,
        0x6,0x11,0x10,0x3003e,0x8,0x11,0x4003d,0x12,0x15,0x14,
        0x4003d,0x6,0x16,0x8,0x500c7,0x6,0x18,0x16,0x17,0x4003d,
        0x6,0x19,0x8,0x500c3,0x6,0x1b,0x19,0x1a,0x50050,0x1c,
        0x1d,0x18,0x1b,0x4003d,0x1f,0x22,0x21,0x40068,0x6,0x23,
        0x22,0x4007c,0x9,0x24,0x23,0x70050,0x25,0x26,0x24,0x24,
        0x24,0x24,0x40063,0x15,0x1d,0x26,0x100fd,0x10038,
    };
    struct StorageFormat {
        VkFormat format;
        uint32_t kind,operand,bytes;
        uint64_t one;
    };
    // SPIR-V Image Format operand and the exact texel for vec4(1).
    constexpr StorageFormat fallback[]={
        {VK_FORMAT_R32_SFLOAT,0,3,4,0x3f800000ull},
        {VK_FORMAT_R32_SINT,1,24,4,0x1ull},
        {VK_FORMAT_R32_UINT,2,33,4,0x1ull},
    };
    constexpr StorageFormat formats[]={
        {VK_FORMAT_R32G32_SFLOAT,0,6,8,0x3f8000003f800000ull},
        {VK_FORMAT_R32G32_UINT,2,35,8,0x100000001ull},
        {VK_FORMAT_R32G32_SINT,1,25,8,0x100000001ull},
        {VK_FORMAT_R16G16_SFLOAT,0,7,4,0x3c003c00ull},
        {VK_FORMAT_B10G11R11_UFLOAT_PACK32,0,8,4,0x781e03c0ull},
        {VK_FORMAT_R16_SFLOAT,0,9,2,0x3c00ull},
        {VK_FORMAT_R16G16B16A16_UNORM,0,10,8,0xffffffffffffffffull},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32,0,11,4,0xffffffffull},
        {VK_FORMAT_R16G16_UNORM,0,12,4,0xffffffffull},
        {VK_FORMAT_R8G8_UNORM,0,13,2,0xffffull},
        {VK_FORMAT_R16_UNORM,0,14,2,0xffffull},
        {VK_FORMAT_R8_UNORM,0,15,1,0xffull},
        {VK_FORMAT_R16G16B16A16_SNORM,0,16,8,0x7fff7fff7fff7fffull},
        {VK_FORMAT_R16G16_SNORM,0,17,4,0x7fff7fffull},
        {VK_FORMAT_R8G8_SNORM,0,18,2,0x7f7full},
        {VK_FORMAT_R16_SNORM,0,19,2,0x7fffull},
        {VK_FORMAT_R8_SNORM,0,20,1,0x7full},
        {VK_FORMAT_R16G16_SINT,1,26,4,0x10001ull},
        {VK_FORMAT_R8G8_SINT,1,27,2,0x101ull},
        {VK_FORMAT_R16_SINT,1,28,2,0x1ull},
        {VK_FORMAT_R8_SINT,1,29,1,0x1ull},
        {VK_FORMAT_A2B10G10R10_UINT_PACK32,2,34,4,0x40100401ull},
        {VK_FORMAT_R16G16_UINT,2,36,4,0x10001ull},
        {VK_FORMAT_R8G8_UINT,2,37,2,0x101ull},
        {VK_FORMAT_R16_UINT,2,38,2,0x1ull},
        {VK_FORMAT_R8_UINT,2,39,1,0x1ull},
        // Packed ABGR has no typed SPIR-V storage image format. Use
        // OpImageQuerySize on the storage view without untyped reads/writes.
        {VK_FORMAT_A8B8G8R8_UNORM_PACK32,0,0,4,0},
        {VK_FORMAT_A8B8G8R8_SNORM_PACK32,0,0,4,0},
        {VK_FORMAT_A8B8G8R8_SINT_PACK32,1,0,4,0},
        {VK_FORMAT_A8B8G8R8_UINT_PACK32,2,0,4,0},
    };
    constexpr uint32_t width=16,height=16,count=width*height,bytes=4096;
    VkBuffer buffer{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=2*bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&buffer));
    VkMemoryRequirements mr{};
    VkDeviceMemory bufferMem{};
    vkGetBufferMemoryRequirements(device,buffer,&mr);
    EXPECT(allocate(mr,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,bufferMem));
    OK(vkBindBufferMemory(device,buffer,bufferMem,0));
    void* mapped{};
    OK(vkMapMemory(device,bufferMem,0,bi.size,0,&mapped));
    const VkDescriptorSetLayoutBinding bindings[]={
        {0,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
    VkDescriptorSetLayout setLayout{};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount=2;sl.pBindings=bindings;
    OK(vkCreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
    VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,1},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1}};
    VkDescriptorPool pool{};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=1;dp.poolSizeCount=2;dp.pPoolSizes=sizes;
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&pool));
    VkDescriptorSet set{};
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool=pool;da.descriptorSetCount=1;da.pSetLayouts=&setLayout;
    OK(vkAllocateDescriptorSets(device,&da,&set));
    VkPipelineLayout layout{};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount=1;li.pSetLayouts=&setLayout;
    OK(vkCreatePipelineLayout(device,&li,nullptr,&layout));
    VkCommandPool commands{};
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    OK(vkCreateCommandPool(device,&cp,nullptr,&commands));
    VkCommandBuffer cmd{};
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=commands;ai.commandBufferCount=1;
    OK(vkAllocateCommandBuffers(device,&ai,&cmd));
    uint32_t images=0,texels=0,bad=0,results=0;
    for(const auto& f:formats) {
        VkFormatProperties caps{};
        vkGetPhysicalDeviceFormatProperties(pd,f.format,&caps);
        const bool hasImage=caps.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
        const bool hasTexel=caps.bufferFeatures&VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
        const bool packed=!f.operand;
        if(packed)EXPECT(hasTexel);
        else if(&f<formats+3 || use.shaderStorageImageExtendedFormats)EXPECT(hasImage);
        images+=hasImage;texels+=hasTexel;
        if(!hasImage && !hasTexel)continue;
        // Use a core R32 type on the unsupported side. The two feature
        // bits are independent, even for the same VkFormat.
        const auto& img=packed?fallback[2]:hasImage?f:fallback[f.kind];
        const auto& buf=hasTexel?f:fallback[f.kind];
        std::memset(mapped,0xad,2*bytes);
        OK(vkResetCommandPool(device,commands,0));
        VkBufferView texel{};
        VkBufferViewCreateInfo bv{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
        bv.buffer=buffer;bv.format=buf.format;
        const uint32_t viewCount=packed ? count-uint32_t(f.format) : count;
        bv.range=viewCount*buf.bytes;
        OK(vkCreateBufferView(device,&bv,nullptr,&texel));
        VkImage image{};
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        im.imageType=VK_IMAGE_TYPE_2D;im.format=img.format;im.extent={width,height,1};
        im.mipLevels=1;im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
        im.usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImageFormatProperties ip{};
        OK(vkGetPhysicalDeviceImageFormatProperties(pd,img.format,im.imageType,im.tiling,im.usage,0,&ip));
        OK(vkCreateImage(device,&im,nullptr,&image));
        VkDeviceMemory imageMem{};
        vkGetImageMemoryRequirements(device,image,&mr);EXPECT(allocate(mr,0,imageMem));
        OK(vkBindImageMemory(device,image,imageMem,0));
        VkImageView view{};
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=image;vi.format=img.format;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        OK(vkCreateImageView(device,&vi,nullptr,&view));
        VkDescriptorImageInfo storage{VK_NULL_HANDLE,view,VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[2]{};
        for(unsigned i=0;i<2;++i){
            writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet=set;writes[i].dstBinding=i;
            writes[i].descriptorType=bindings[i].descriptorType;writes[i].descriptorCount=1;
        }
        writes[0].pImageInfo=&storage;writes[1].pTexelBufferView=&texel;
        vkUpdateDescriptorSets(device,2,writes,0,nullptr);
        // glslang emits identical code within each numeric class except
        // the two Image Format operands in OpTypeImage (opcode 25).
        const uint32_t* sources[]={shader0,shader1,shader2};
        const size_t lengths[]={sizeof(shader0),sizeof(shader1),sizeof(shader2)};
        auto* code=sources[f.kind];
        std::vector<uint32_t> words(code,code+lengths[f.kind]/4);
        if(packed)words.assign(query,query+sizeof(query)/4);
        uint32_t changed=0,scalar[3]{};
        for(size_t i=5;i<words.size();i+=words[i]>>16) {
            EXPECT(words[i]>>16);
            if((words[i]&0xffffu)==21 && words[i+2]==32) // OpTypeInt
                scalar[words[i+3]?1:2]=words[i+1];
            if((words[i]&0xffffu)!=25)continue;
            EXPECT((words[i]>>16)==9 && i+8<words.size());
            EXPECT(words[i+3]==1 || words[i+3]==5); // Dim2D or DimBuffer
            words[i+8]=words[i+3]==1?img.operand:buf.operand;
            if(packed && words[i+3]==5 && f.kind) {
                EXPECT(scalar[f.kind]);
                words[i+2]=scalar[f.kind];
            }
            ++changed;
        }
        EXPECT(changed==2);
        VkShaderModule module{};
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize=words.size()*4;info.pCode=words.data();
        OK(vkCreateShaderModule(device,&info,nullptr,&module));
        VkComputePipelineCreateInfo ciCompute{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ciCompute.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ciCompute.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
        ciCompute.stage.module=module;ciCompute.stage.pName="main";ciCompute.layout=layout;
        VkPipeline pipeline{};
        OK(vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&ciCompute,nullptr,&pipeline));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cmd,&begin));
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.image=image;ib.subresourceRange=vi.subresourceRange;
        ib.srcQueueFamilyIndex=ib.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        ib.newLayout=VK_IMAGE_LAYOUT_GENERAL;ib.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        constexpr auto compute=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,compute,0,0,nullptr,0,nullptr,1,&ib);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        vkCmdDispatch(cmd,count/8,1,1);
        ib.oldLayout=VK_IMAGE_LAYOUT_GENERAL;ib.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ib.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;ib.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,compute,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&ib);
        VkBufferImageCopy copy{};copy.imageExtent=im.extent;copy.bufferOffset=bytes;
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buffer,1,&copy);
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,compute|VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.pCommandBuffers=&cmd;submit.commandBufferCount=1;
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        for(uint32_t part=0;part<2;++part) {
            const auto& target=part?img:buf;
            const auto* data=static_cast<uint8_t*>(mapped)+part*bytes;
            for(uint32_t i=0;i<count;++i) {
                uint64_t actual=0;
                std::memcpy(&actual,data+i*target.bytes,target.bytes);
                const auto expected=packed ? (part ? viewCount : 0xadadadadu)
                                           : ((i+part)&1) ? 0 : target.one;
                if(actual!=expected && bad++<6)
                    std::printf("Mismatch format %u %s index %u got %llx expected %llx\n",target.format,
                                part?"image":"texel",i,static_cast<unsigned long long>(actual),
                                static_cast<unsigned long long>(expected));
                ++results;
            }
            EXPECT(data[count*target.bytes]==0xad);
        }
        vkDestroyPipeline(device,pipeline,nullptr);
        vkDestroyShaderModule(device,module,nullptr);
        vkDestroyBufferView(device,texel,nullptr);
        vkDestroyImageView(device,view,nullptr);
        vkDestroyImage(device,image,nullptr);
        vkFreeMemory(device,imageMem,nullptr);
    }
    vkDestroyCommandPool(device,commands,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorPool(device,pool,nullptr);
    vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    vkUnmapMemory(device,bufferMem);
    vkDestroyBuffer(device,buffer,nullptr);
    vkFreeMemory(device,bufferMem,nullptr);
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::printf("Storage formats %u images, %u texels, %u values, %u mismatches\n",images,texels,results,bad);
    return int(bad!=0);
}
