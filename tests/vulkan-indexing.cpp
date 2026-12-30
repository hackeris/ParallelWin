// Fixed descriptor arrays with dynamically uniform indices. Each shader
// uses exactly one array kind. Compare against a fixed-index reference.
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
    if (auto path = std::getenv("PNT_TEST_MANIFEST")) EXPECT(!setenv("VK_DRIVER_FILES", path, 1));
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
    LOAD(vkGetPhysicalDeviceFeatures);
    LOAD(vkGetPhysicalDeviceProperties);
    uint32_t n=1;
    VkPhysicalDevice pd{};
    auto rc=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT((rc==VK_INCOMPLETE||rc==VK_SUCCESS)&&n==1&&pd);
    VkPhysicalDeviceProperties gpu{};
    vkGetPhysicalDeviceProperties(pd,&gpu);
    LOAD(vkGetPhysicalDeviceFeatures2KHR);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    VkPhysicalDeviceFeatures available{};
    vkGetPhysicalDeviceFeatures(pd,&available);
    VkPhysicalDeviceFeatures2 queried{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    vkGetPhysicalDeviceFeatures2KHR(pd,&queried);
    EXPECT(!std::memcmp(&available,&queried.features,sizeof(available)));
    VkPhysicalDeviceFeatures use{};
    use.robustBufferAccess=available.robustBufferAccess;
    use.shaderUniformBufferArrayDynamicIndexing=available.shaderUniformBufferArrayDynamicIndexing;
    use.shaderStorageBufferArrayDynamicIndexing=available.shaderStorageBufferArrayDynamicIndexing;
    use.shaderStorageImageArrayDynamicIndexing=available.shaderStorageImageArrayDynamicIndexing;
    use.shaderSampledImageArrayDynamicIndexing=available.shaderSampledImageArrayDynamicIndexing;
    std::printf("Indexing %s robust=%u uniform=%u storage=%u image=%u sampled=%u\n",gpu.deviceName,
                use.robustBufferAccess,use.shaderUniformBufferArrayDynamicIndexing,
                use.shaderStorageBufferArrayDynamicIndexing,use.shaderStorageImageArrayDynamicIndexing,
                use.shaderSampledImageArrayDynamicIndexing);
    constexpr float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;di.pEnabledFeatures=&use;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkDestroyDevice);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateSampler);DEVICE(vkDestroySampler);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);DEVICE(vkAllocateDescriptorSets);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);DEVICE(vkUpdateDescriptorSets);
    DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);
    DEVICE(vkCreateComputePipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCreateCommandPool);DEVICE(vkDestroyCommandPool);
    DEVICE(vkAllocateCommandBuffers);DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkCmdPipelineBarrier);
    DEVICE(vkCmdCopyBufferToImage);DEVICE(vkCmdBindDescriptorSets);DEVICE(vkCmdBindPipeline);
    DEVICE(vkCmdPushConstants);DEVICE(vkCmdDispatch);
    VkQueue queue{};vkGetDeviceQueue(device,0,0,&queue);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(pd,&memory);
    auto allocate=[&](VkMemoryRequirements req,VkMemoryPropertyFlags flags,VkDeviceMemory& out) {
        for (unsigned i=0;i<memory.memoryTypeCount;++i) {
            if (!(req.memoryTypeBits&(1u<<i)) || (memory.memoryTypes[i].propertyFlags&flags)!=flags) continue;
            VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            info.allocationSize=req.size;info.memoryTypeIndex=i;
            return vkAllocateMemory(device,&info,nullptr,&out)==VK_SUCCESS;
        }
        return false;
    };

    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S comp, then spirv-opt --compact-ids
    // #version 450
    // layout(local_size_x=64) in;
    // layout(push_constant) uniform Choice { uint index; uint base; } pc;
    // layout(binding=0,std430) writeonly buffer Result { uint value[]; } dst;
    // layout(binding=1,std430) readonly buffer Storage {uint v[];} src[2];
    // void main() {
    //     uint i=gl_GlobalInvocationID.x;
    //     dst.value[pc.base+i]=src[0].v[i] + src[1].v[i];
    // }
    static constexpr uint32_t fixedCode[]={
        0x7230203,0x10000,0x8000b,44,0,0x20011,1,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,
        0x3000e,0,1,0x6000f,5,2,0x6e69616d,0,3,0x60010,2,17,64,
        1,1,0x40047,3,11,28,0x40047,4,6,4,0x30047,5,3,
        0x40048,5,0,25,0x50048,5,0,35,0,0x30047,6,25,0x40047,
        6,33,0,0x40047,6,34,0,0x30047,7,2,0x50048,7,0,
        35,0,0x50048,7,1,35,4,0x40047,8,6,4,0x30047,9,
        3,0x40048,9,0,24,0x50048,9,0,35,0,0x30047,10,24,
        0x40047,10,33,1,0x40047,10,34,0,0x40047,11,11,25,0x20013,
        12,0x30021,13,12,0x40015,14,32,0,0x40017,15,14,3,0x40020,
        16,1,15,0x4003b,16,3,1,0x4002b,14,17,0,0x40020,18,
        1,14,0x3001d,4,14,0x3001e,5,4,0x40020,19,2,5,0x4003b,
        19,6,2,0x40015,20,32,1,0x4002b,20,21,0,0x4001e,7,
        14,14,0x40020,22,9,7,0x4003b,22,23,9,0x4002b,20,24,
        1,0x40020,25,9,14,0x3001d,8,14,0x3001e,9,8,0x4002b,14,
        26,2,0x4001c,27,9,26,0x40020,28,2,27,0x4003b,28,10,
        2,0x40020,29,2,14,0x4002b,14,30,64,0x4002b,14,31,1,
        0x6002c,15,11,30,31,31,0x50036,12,2,0,13,0x200f8,32,
        0x50041,18,33,3,17,0x4003d,14,34,33,0x50041,25,35,23,
        24,0x4003d,14,36,35,0x50080,14,37,36,34,0x70041,29,38,
        10,21,21,34,0x4003d,14,39,38,0x70041,29,40,10,24,
        21,34,0x4003d,14,41,40,0x50080,14,42,39,41,0x60041,29,
        43,6,21,37,0x3003e,43,42,0x100fd,0x10038,
    };

    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S comp, then spirv-opt --compact-ids
    // #version 450
    // layout(local_size_x=64) in;
    // layout(push_constant) uniform Choice { uint index; uint base; } pc;
    // layout(binding=0,std430) writeonly buffer Result { uint value[]; } dst;
    // layout(binding=2,std140) uniform Params {uvec4 v[64];} src[2];
    // void main() {
    //     uint i=gl_GlobalInvocationID.x;
    //     dst.value[pc.base+i]=src[pc.index].v[i/4][i%4];
    // }
    static constexpr uint32_t uboCode[]={
        0x7230203,0x10000,0x8000b,47,0,0x20011,1,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,
        0x3000e,0,1,0x6000f,5,2,0x6e69616d,0,3,0x60010,2,17,64,
        1,1,0x40047,3,11,28,0x40047,4,6,4,0x30047,5,3,
        0x40048,5,0,25,0x50048,5,0,35,0,0x30047,6,25,0x40047,
        6,33,0,0x40047,6,34,0,0x30047,7,2,0x50048,7,0,
        35,0,0x50048,7,1,35,4,0x40047,8,6,16,0x30047,9,
        2,0x50048,9,0,35,0,0x40047,10,33,2,0x40047,10,34,
        0,0x40047,11,11,25,0x20013,12,0x30021,13,12,0x40015,14,32,
        0,0x40017,15,14,3,0x40020,16,1,15,0x4003b,16,3,1,
        0x4002b,14,17,0,0x40020,18,1,14,0x3001d,4,14,0x3001e,5,
        4,0x40020,19,2,5,0x4003b,19,6,2,0x40015,20,32,1,
        0x4002b,20,21,0,0x4001e,7,14,14,0x40020,22,9,7,0x4003b,
        22,23,9,0x4002b,20,24,1,0x40020,25,9,14,0x40017,26,
        14,4,0x4002b,14,27,64,0x4001c,8,26,27,0x3001e,9,8,
        0x4002b,14,28,2,0x4001c,29,9,28,0x40020,30,2,29,0x4003b,
        30,10,2,0x4002b,14,31,4,0x40020,32,2,14,0x4002b,14,
        33,1,0x6002c,15,11,27,33,33,0x50036,12,2,0,13,
        0x200f8,34,0x50041,18,35,3,17,0x4003d,14,36,35,0x50041,25,
        37,23,24,0x4003d,14,38,37,0x50080,14,39,38,36,0x50041,
        25,40,23,21,0x4003d,14,41,40,0x50086,14,42,36,31,
        0x50089,14,43,36,31,0x80041,32,44,10,41,21,42,43,
        0x4003d,14,45,44,0x60041,32,46,6,21,39,0x3003e,46,45,
        0x100fd,0x10038,
    };

    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S comp, then spirv-opt --compact-ids
    // #version 450
    // layout(local_size_x=64) in;
    // layout(push_constant) uniform Choice { uint index; uint base; } pc;
    // layout(binding=0,std430) writeonly buffer Result { uint value[]; } dst;
    // layout(binding=1,std430) readonly buffer Storage {uint v[];} src[2];
    // void main() {
    //     uint i=gl_GlobalInvocationID.x;
    //     dst.value[pc.base+i]=src[pc.index].v[i];
    // }
    static constexpr uint32_t ssboCode[]={
        0x7230203,0x10000,0x8000b,43,0,0x20011,1,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,
        0x3000e,0,1,0x6000f,5,2,0x6e69616d,0,3,0x60010,2,17,64,
        1,1,0x40047,3,11,28,0x40047,4,6,4,0x30047,5,3,
        0x40048,5,0,25,0x50048,5,0,35,0,0x30047,6,25,0x40047,
        6,33,0,0x40047,6,34,0,0x30047,7,2,0x50048,7,0,
        35,0,0x50048,7,1,35,4,0x40047,8,6,4,0x30047,9,
        3,0x40048,9,0,24,0x50048,9,0,35,0,0x30047,10,24,
        0x40047,10,33,1,0x40047,10,34,0,0x40047,11,11,25,0x20013,
        12,0x30021,13,12,0x40015,14,32,0,0x40017,15,14,3,0x40020,
        16,1,15,0x4003b,16,3,1,0x4002b,14,17,0,0x40020,18,
        1,14,0x3001d,4,14,0x3001e,5,4,0x40020,19,2,5,0x4003b,
        19,6,2,0x40015,20,32,1,0x4002b,20,21,0,0x4001e,7,
        14,14,0x40020,22,9,7,0x4003b,22,23,9,0x4002b,20,24,
        1,0x40020,25,9,14,0x3001d,8,14,0x3001e,9,8,0x4002b,14,
        26,2,0x4001c,27,9,26,0x40020,28,2,27,0x4003b,28,10,
        2,0x40020,29,2,14,0x4002b,14,30,64,0x4002b,14,31,1,
        0x6002c,15,11,30,31,31,0x50036,12,2,0,13,0x200f8,32,
        0x50041,18,33,3,17,0x4003d,14,34,33,0x50041,25,35,23,
        24,0x4003d,14,36,35,0x50080,14,37,36,34,0x50041,25,38,
        23,21,0x4003d,14,39,38,0x70041,29,40,10,39,21,34,
        0x4003d,14,41,40,0x60041,29,42,6,21,37,0x3003e,42,41,
        0x100fd,0x10038,
    };

    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S comp, then spirv-opt --compact-ids
    // #version 450
    // layout(local_size_x=64) in;
    // layout(push_constant) uniform Choice { uint index; uint base; } pc;
    // layout(binding=0,std430) writeonly buffer Result { uint value[]; } dst;
    // layout(binding=3,r32ui) readonly uniform uimage2D src[2];
    // void main() {
    //     uint i=gl_GlobalInvocationID.x;
    //     dst.value[pc.base+i]=imageLoad(src[pc.index],ivec2(i%16,i/16)).r;
    // }
    static constexpr uint32_t imageCode[]={
        0x7230203,0x10000,0x8000b,53,0,0x20011,1,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,
        0x3000e,0,1,0x6000f,5,2,0x6e69616d,0,3,0x60010,2,17,64,
        1,1,0x40047,3,11,28,0x40047,4,6,4,0x30047,5,3,
        0x40048,5,0,25,0x50048,5,0,35,0,0x30047,6,25,0x40047,
        6,33,0,0x40047,6,34,0,0x30047,7,2,0x50048,7,0,
        35,0,0x50048,7,1,35,4,0x30047,8,24,0x40047,8,33,
        3,0x40047,8,34,0,0x40047,9,11,25,0x20013,10,0x30021,11,
        10,0x40015,12,32,0,0x40017,13,12,3,0x40020,14,1,13,
        0x4003b,14,3,1,0x4002b,12,15,0,0x40020,16,1,12,0x3001d,
        4,12,0x3001e,5,4,0x40020,17,2,5,0x4003b,17,6,2,
        0x40015,18,32,1,0x4002b,18,19,0,0x4001e,7,12,12,0x40020,
        20,9,7,0x4003b,20,21,9,0x4002b,18,22,1,0x40020,23,
        9,12,0x90019,24,12,1,0,0,0,2,33,0x4002b,12,
        25,2,0x4001c,26,24,25,0x40020,27,0,26,0x4003b,27,8,
        0,0x40020,28,0,24,0x4002b,12,29,16,0x40017,30,18,2,
        0x40017,31,12,4,0x40020,32,2,12,0x4002b,12,33,64,0x4002b,
        12,34,1,0x6002c,13,9,33,34,34,0x50036,10,2,0,
        11,0x200f8,35,0x50041,16,36,3,15,0x4003d,12,37,36,0x50041,
        23,38,21,22,0x4003d,12,39,38,0x50080,12,40,39,37,
        0x50041,23,41,21,19,0x4003d,12,42,41,0x50041,28,43,8,
        42,0x4003d,24,44,43,0x50089,12,45,37,29,0x4007c,18,46,
        45,0x50086,12,47,37,29,0x4007c,18,48,47,0x50050,30,49,
        46,48,0x50062,31,50,44,49,0x50051,12,51,50,0,0x60041,
        32,52,6,19,40,0x3003e,52,51,0x100fd,0x10038,
    };

    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S comp, then spirv-opt --compact-ids
    // #version 450
    // layout(local_size_x=64) in;
    // layout(push_constant) uniform Choice { uint index; uint base; } pc;
    // layout(binding=0,std430) writeonly buffer Result { uint value[]; } dst;
    // layout(binding=4) uniform usampler2D src[2];
    // void main() {
    //     uint i=gl_GlobalInvocationID.x;
    //     dst.value[pc.base+i]=texelFetch(src[pc.index],ivec2(i%16,i/16),0).r;
    // }
    static constexpr uint32_t sampledCode[]={
        0x7230203,0x10000,0x8000b,55,0,0x20011,1,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,
        0x3000e,0,1,0x6000f,5,2,0x6e69616d,0,3,0x60010,2,17,64,
        1,1,0x40047,3,11,28,0x40047,4,6,4,0x30047,5,3,
        0x40048,5,0,25,0x50048,5,0,35,0,0x30047,6,25,0x40047,
        6,33,0,0x40047,6,34,0,0x30047,7,2,0x50048,7,0,
        35,0,0x50048,7,1,35,4,0x40047,8,33,4,0x40047,8,
        34,0,0x40047,9,11,25,0x20013,10,0x30021,11,10,0x40015,12,
        32,0,0x40017,13,12,3,0x40020,14,1,13,0x4003b,14,3,
        1,0x4002b,12,15,0,0x40020,16,1,12,0x3001d,4,12,0x3001e,
        5,4,0x40020,17,2,5,0x4003b,17,6,2,0x40015,18,32,
        1,0x4002b,18,19,0,0x4001e,7,12,12,0x40020,20,9,7,
        0x4003b,20,21,9,0x4002b,18,22,1,0x40020,23,9,12,0x90019,
        24,12,1,0,0,0,1,0,0x3001b,25,24,0x4002b,12,
        26,2,0x4001c,27,25,26,0x40020,28,0,27,0x4003b,28,8,
        0,0x40020,29,0,25,0x4002b,12,30,16,0x40017,31,18,2,
        0x40017,32,12,4,0x40020,33,2,12,0x4002b,12,34,64,0x4002b,
        12,35,1,0x6002c,13,9,34,35,35,0x50036,10,2,0,
        11,0x200f8,36,0x50041,16,37,3,15,0x4003d,12,38,37,0x50041,
        23,39,21,22,0x4003d,12,40,39,0x50080,12,41,40,38,
        0x50041,23,42,21,19,0x4003d,12,43,42,0x50041,29,44,8,
        43,0x4003d,25,45,44,0x50089,12,46,38,30,0x4007c,18,47,
        46,0x50086,12,48,38,30,0x4007c,18,49,48,0x50050,31,50,
        47,49,0x40064,24,51,45,0x7005f,32,52,51,50,2,19,
        0x50051,12,53,52,0,0x60041,33,54,6,19,41,0x3003e,54,
        53,0x100fd,0x10038,
    };

    struct Test {
        VkBool32 enabled;
        const uint32_t* code;
        size_t bytes;
    };
    const Test tests[]={
        {VK_TRUE,fixedCode,sizeof(fixedCode)},
        {use.shaderUniformBufferArrayDynamicIndexing,uboCode,sizeof(uboCode)},
        {use.shaderStorageBufferArrayDynamicIndexing,ssboCode,sizeof(ssboCode)},
        {use.shaderStorageImageArrayDynamicIndexing,imageCode,sizeof(imageCode)},
        {use.shaderSampledImageArrayDynamicIndexing,sampledCode,sizeof(sampledCode)}};
    constexpr unsigned count=sizeof(tests)/sizeof(tests[0]), words=256;
    constexpr VkDeviceSize bytes=words*sizeof(uint32_t), outputBytes=2*count*bytes;
    const auto stride=std::max({bytes,gpu.limits.minUniformBufferOffsetAlignment,gpu.limits.minStorageBufferOffsetAlignment});
    const auto outputOffset=3*stride;
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size=outputOffset+outputBytes+stride;
    bc.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer buffer{};
    OK(vkCreateBuffer(device,&bc,nullptr,&buffer));
    VkMemoryRequirements req{};
    VkDeviceMemory data{};
    vkGetBufferMemoryRequirements(device,buffer,&req);
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,data));
    OK(vkBindBufferMemory(device,buffer,data,0));
    void* mapped{};
    OK(vkMapMemory(device,data,0,bc.size,0,&mapped));
    std::memset(mapped,0xa7,size_t(bc.size));
    auto at=[&](VkDeviceSize offset){return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(mapped)+offset);};
    auto source=[](unsigned j,unsigned i){return (i+1)*0x9e3779b9u^(j+5)*0x712aaf7du;};
    for(unsigned j=0;j<2;++j)
        for(unsigned i=0;i<words;++i)at(j*stride)[i]=source(j,i);

    VkImage image{};
    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    im.imageType=VK_IMAGE_TYPE_2D;im.format=VK_FORMAT_R32_UINT;im.extent={16,16,1};
    im.mipLevels=1;im.arrayLayers=2;im.samples=VK_SAMPLE_COUNT_1_BIT;
    im.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT;
    OK(vkCreateImage(device,&im,nullptr,&image));
    VkDeviceMemory imageMemory{};
    vkGetImageMemoryRequirements(device,image,&req);
    EXPECT(allocate(req,0,imageMemory));
    OK(vkBindImageMemory(device,image,imageMemory,0));
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.maxAnisotropy=1;si.borderColor=VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
    VkSampler sampler{};
    OK(vkCreateSampler(device,&si,nullptr,&sampler));
    VkDescriptorImageInfo views[2]{};
    VkBufferImageCopy copies[2]{};
    VkDescriptorBufferInfo inputs[2]{};
    for(unsigned j=0;j<2;++j) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=image;vi.format=im.format;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,j,1};
        OK(vkCreateImageView(device,&vi,nullptr,&views[j].imageView));
        views[j].sampler=sampler;views[j].imageLayout=VK_IMAGE_LAYOUT_GENERAL;
        copies[j].imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,j,1};
        copies[j].bufferOffset=j*stride;copies[j].imageExtent=im.extent;
        inputs[j]={buffer,j*stride,bytes};
    }

    constexpr auto compute=VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[]={
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,compute,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2,compute,nullptr},
        {2,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,2,compute,nullptr},
        {3,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,2,compute,nullptr},
        {4,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2,compute,nullptr}};
    VkDescriptorSetLayout setLayout{};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount=5;sl.pBindings=bindings;
    OK(vkCreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
    VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,2},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,2},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2}};
    VkDescriptorPool pool{};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=1;dp.poolSizeCount=4;dp.pPoolSizes=sizes;
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&pool));
    VkDescriptorSet set{};
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool=pool;da.descriptorSetCount=1;da.pSetLayouts=&setLayout;
    OK(vkAllocateDescriptorSets(device,&da,&set));
    VkDescriptorBufferInfo result{buffer,outputOffset,outputBytes};
    VkWriteDescriptorSet writes[5]{};
    for(unsigned i=0;i<5;++i) {
        auto& w=writes[i];
        w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w.dstSet=set;w.dstBinding=i;
        w.descriptorType=bindings[i].descriptorType;w.descriptorCount=bindings[i].descriptorCount;
        if(i<3)w.pBufferInfo=i?inputs:&result;
        else w.pImageInfo=views;
    }
    vkUpdateDescriptorSets(device,5,writes,0,nullptr);
    VkPipelineLayout layout{};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkPushConstantRange range{compute,0,8};
    li.setLayoutCount=1;li.pSetLayouts=&setLayout;li.pushConstantRangeCount=1;li.pPushConstantRanges=&range;
    OK(vkCreatePipelineLayout(device,&li,nullptr,&layout));
    VkCommandPool commands{};
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    OK(vkCreateCommandPool(device,&cp,nullptr,&commands));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=commands;ai.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&ai,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd,&begin));
    VkImageMemoryBarrier imageBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    imageBarrier.image=image;imageBarrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,2};
    imageBarrier.srcQueueFamilyIndex=imageBarrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    imageBarrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    imageBarrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,
                         0,nullptr,0,nullptr,1,&imageBarrier);
    vkCmdCopyBufferToImage(cmd,buffer,image,imageBarrier.newLayout,2,copies);
    imageBarrier.oldLayout=imageBarrier.newLayout;imageBarrier.newLayout=VK_IMAGE_LAYOUT_GENERAL;
    imageBarrier.srcAccessMask=imageBarrier.dstAccessMask;imageBarrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,
                         0,nullptr,0,nullptr,1,&imageBarrier);
    constexpr auto bind=VK_PIPELINE_BIND_POINT_COMPUTE;
    vkCmdBindDescriptorSets(cmd,bind,layout,0,1,&set,0,nullptr);
    VkPipeline pipelines[count]{};
    for(unsigned i=0;i<count;++i) {
        if(!tests[i].enabled)continue;
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm.codeSize=tests[i].bytes;sm.pCode=tests[i].code;
        VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pi.layout=layout;pi.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pi.stage.pName="main";pi.stage.stage=compute;
        OK(vkCreateShaderModule(device,&sm,nullptr,&pi.stage.module));
        OK(vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,pipelines+i));
        vkDestroyShaderModule(device,pi.stage.module,nullptr);
        vkCmdBindPipeline(cmd,bind,pipelines[i]);
        for(uint32_t j=0;j<2;++j) {
            const uint32_t selection[]{j,(i*2+j)*words};
            vkCmdPushConstants(cmd,layout,compute,0,sizeof(selection),selection);
            vkCmdDispatch(cmd,words/64,1,1);
        }
    }
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,
                         1,&host,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    unsigned checked=0;
    auto output=at(outputOffset);
    for(unsigned i=0;i<count;++i) {
        for(unsigned j=0;j<2;++j)for(unsigned k=0;k<words;++k) {
            const auto got=output[(2*i+j)*words+k];
            const auto expected=tests[i].enabled?(i?source(j,k):source(0,k)+source(1,k)):0xa7a7a7a7u;
            if(got!=expected) std::printf("case %u index %u element %u observed %08x expected %08x\n",i,j,k,got,expected);
            EXPECT(got==expected);
            checked+=tests[i].enabled;
        }
        if(pipelines[i])vkDestroyPipeline(device,pipelines[i],nullptr);
    }
    EXPECT(output[-1]==0xa7a7a7a7u && output[outputBytes/4]==0xa7a7a7a7u);
    vkDestroyCommandPool(device,commands,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorPool(device,pool,nullptr);
    vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    vkDestroySampler(device,sampler,nullptr);
    for(auto& view:views)vkDestroyImageView(device,view.imageView,nullptr);
    vkDestroyImage(device,image,nullptr);
    vkFreeMemory(device,imageMemory,nullptr);
    vkUnmapMemory(device,data);vkDestroyBuffer(device,buffer,nullptr);vkFreeMemory(device,data,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Indexing %u checked values, 0 mismatches, guards OK\n",checked);
    return 0;
}
