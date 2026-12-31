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
    VkPhysicalDeviceFeatures features{},use{};
    vkGetPhysicalDeviceFeatures(pd,&features);
    use.vertexPipelineStoresAndAtomics=features.vertexPipelineStoresAndAtomics;
    use.fragmentStoresAndAtomics=features.fragmentStoresAndAtomics;
    std::printf("Graphics storage GPU %s vertex %u fragment %u\n",gpu.deviceName,
                use.vertexPipelineStoresAndAtomics,use.fragmentStoresAndAtomics);
    if(!use.vertexPipelineStoresAndAtomics && !use.fragmentStoresAndAtomics) {
        vkDestroyInstance(instance,nullptr);
        std::printf("Graphics storage unavailable, 0 results, 0 mismatches\n");
        return 0;
    }
    for(auto format:{VK_FORMAT_R32_UINT,VK_FORMAT_R32_SINT}) {
        VkFormatProperties f{};
        vkGetPhysicalDeviceFormatProperties(pd,format,&f);
        EXPECT(f.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT);
        EXPECT(f.bufferFeatures&VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT);
    }
    EXPECT(gpu.limits.framebufferNoAttachmentsSampleCounts&VK_SAMPLE_COUNT_1_BIT);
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
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdClearColorImage);DEVICE(vkCmdCopyImageToBuffer);
    DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);DEVICE(vkAllocateDescriptorSets);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);DEVICE(vkUpdateDescriptorSets);DEVICE(vkCmdBindDescriptorSets);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateFramebuffer);DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass);DEVICE(vkDestroyRenderPass);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);
    DEVICE(vkCreateGraphicsPipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCmdBindPipeline);
    DEVICE(vkCmdDraw);DEVICE(vkCreateBufferView);DEVICE(vkDestroyBufferView);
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
    // glslangValidator -V --target-env vulkan1.0 -g0 -S vert
    // #version 450
    // void main() {
    //     vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    //     gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    // }
    static constexpr uint32_t vertex[]={
        0x07230203,0x00010000,0x0008000b,0x0000002b,0x00000000,0x00020011,0x00000001,0x0006000b,
        0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
        0x0007000f,0x00000000,0x00000004,0x6e69616d,0x00000000,0x0000000c,0x0000001d,0x00040047,
        0x0000000c,0x0000000b,0x0000002a,0x00030047,0x0000001b,0x00000002,0x00050048,0x0000001b,
        0x00000000,0x0000000b,0x00000000,0x00050048,0x0000001b,0x00000001,0x0000000b,0x00000001,
        0x00050048,0x0000001b,0x00000002,0x0000000b,0x00000003,0x00050048,0x0000001b,0x00000003,
        0x0000000b,0x00000004,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,
        0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,0x00000002,0x00040020,0x00000008,
        0x00000007,0x00000007,0x00040015,0x0000000a,0x00000020,0x00000001,0x00040020,0x0000000b,
        0x00000001,0x0000000a,0x0004003b,0x0000000b,0x0000000c,0x00000001,0x0004002b,0x0000000a,
        0x0000000e,0x00000001,0x0004002b,0x0000000a,0x00000010,0x00000002,0x00040017,0x00000017,
        0x00000006,0x00000004,0x00040015,0x00000018,0x00000020,0x00000000,0x0004002b,0x00000018,
        0x00000019,0x00000001,0x0004001c,0x0000001a,0x00000006,0x00000019,0x0006001e,0x0000001b,
        0x00000017,0x00000006,0x0000001a,0x0000001a,0x00040020,0x0000001c,0x00000003,0x0000001b,
        0x0004003b,0x0000001c,0x0000001d,0x00000003,0x0004002b,0x0000000a,0x0000001e,0x00000000,
        0x0004002b,0x00000006,0x00000020,0x40000000,0x0004002b,0x00000006,0x00000022,0x3f800000,
        0x0004002b,0x00000006,0x00000025,0x00000000,0x00040020,0x00000029,0x00000003,0x00000017,
        0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,
        0x00000008,0x00000009,0x00000007,0x0004003d,0x0000000a,0x0000000d,0x0000000c,0x000500c4,
        0x0000000a,0x0000000f,0x0000000d,0x0000000e,0x000500c7,0x0000000a,0x00000011,0x0000000f,
        0x00000010,0x0004006f,0x00000006,0x00000012,0x00000011,0x0004003d,0x0000000a,0x00000013,
        0x0000000c,0x000500c7,0x0000000a,0x00000014,0x00000013,0x00000010,0x0004006f,0x00000006,
        0x00000015,0x00000014,0x00050050,0x00000007,0x00000016,0x00000012,0x00000015,0x0003003e,
        0x00000009,0x00000016,0x0004003d,0x00000007,0x0000001f,0x00000009,0x0005008e,0x00000007,
        0x00000021,0x0000001f,0x00000020,0x00050050,0x00000007,0x00000023,0x00000022,0x00000022,
        0x00050083,0x00000007,0x00000024,0x00000021,0x00000023,0x00050051,0x00000006,0x00000026,
        0x00000024,0x00000000,0x00050051,0x00000006,0x00000027,0x00000024,0x00000001,0x00070050,
        0x00000017,0x00000028,0x00000026,0x00000027,0x00000025,0x00000022,0x00050041,0x00000029,
        0x0000002a,0x0000001d,0x0000001e,0x0003003e,0x0000002a,0x00000028,0x000100fd,0x00010038,
    };
    // glslangValidator -V --target-env vulkan1.0 -g0 -S vert
    // #version 450
    // layout(std430,binding=3) buffer Vertices { uint ids[]; };
    // void main() {
    //     atomicExchange(ids[gl_VertexIndex], 100u + uint(gl_VertexIndex));
    //     vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    //     gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    // }
    static constexpr uint32_t vertexWrites[]={
        0x07230203,0x00010000,0x0008000b,0x00000038,0x00000000,0x00020011,0x00000001,0x0006000b,
        0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
        0x0007000f,0x00000000,0x00000004,0x6e69616d,0x00000000,0x0000000e,0x0000002b,0x00040047,
        0x00000007,0x00000006,0x00000004,0x00030047,0x00000008,0x00000003,0x00050048,0x00000008,
        0x00000000,0x00000023,0x00000000,0x00040047,0x0000000a,0x00000021,0x00000003,0x00040047,
        0x0000000a,0x00000022,0x00000000,0x00040047,0x0000000e,0x0000000b,0x0000002a,0x00030047,
        0x00000029,0x00000002,0x00050048,0x00000029,0x00000000,0x0000000b,0x00000000,0x00050048,
        0x00000029,0x00000001,0x0000000b,0x00000001,0x00050048,0x00000029,0x00000002,0x0000000b,
        0x00000003,0x00050048,0x00000029,0x00000003,0x0000000b,0x00000004,0x00020013,0x00000002,
        0x00030021,0x00000003,0x00000002,0x00040015,0x00000006,0x00000020,0x00000000,0x0003001d,
        0x00000007,0x00000006,0x0003001e,0x00000008,0x00000007,0x00040020,0x00000009,0x00000002,
        0x00000008,0x0004003b,0x00000009,0x0000000a,0x00000002,0x00040015,0x0000000b,0x00000020,
        0x00000001,0x0004002b,0x0000000b,0x0000000c,0x00000000,0x00040020,0x0000000d,0x00000001,
        0x0000000b,0x0004003b,0x0000000d,0x0000000e,0x00000001,0x00040020,0x00000010,0x00000002,
        0x00000006,0x0004002b,0x00000006,0x00000012,0x00000064,0x0004002b,0x00000006,0x00000016,
        0x00000001,0x0004002b,0x00000006,0x00000017,0x00000000,0x00030016,0x00000019,0x00000020,
        0x00040017,0x0000001a,0x00000019,0x00000002,0x00040020,0x0000001b,0x00000007,0x0000001a,
        0x0004002b,0x0000000b,0x0000001e,0x00000001,0x0004002b,0x0000000b,0x00000020,0x00000002,
        0x00040017,0x00000027,0x00000019,0x00000004,0x0004001c,0x00000028,0x00000019,0x00000016,
        0x0006001e,0x00000029,0x00000027,0x00000019,0x00000028,0x00000028,0x00040020,0x0000002a,
        0x00000003,0x00000029,0x0004003b,0x0000002a,0x0000002b,0x00000003,0x0004002b,0x00000019,
        0x0000002d,0x40000000,0x0004002b,0x00000019,0x0000002f,0x3f800000,0x0004002b,0x00000019,
        0x00000032,0x00000000,0x00040020,0x00000036,0x00000003,0x00000027,0x00050036,0x00000002,
        0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x0000001b,0x0000001c,
        0x00000007,0x0004003d,0x0000000b,0x0000000f,0x0000000e,0x00060041,0x00000010,0x00000011,
        0x0000000a,0x0000000c,0x0000000f,0x0004003d,0x0000000b,0x00000013,0x0000000e,0x0004007c,
        0x00000006,0x00000014,0x00000013,0x00050080,0x00000006,0x00000015,0x00000012,0x00000014,
        0x000700e5,0x00000006,0x00000018,0x00000011,0x00000016,0x00000017,0x00000015,0x0004003d,
        0x0000000b,0x0000001d,0x0000000e,0x000500c4,0x0000000b,0x0000001f,0x0000001d,0x0000001e,
        0x000500c7,0x0000000b,0x00000021,0x0000001f,0x00000020,0x0004006f,0x00000019,0x00000022,
        0x00000021,0x0004003d,0x0000000b,0x00000023,0x0000000e,0x000500c7,0x0000000b,0x00000024,
        0x00000023,0x00000020,0x0004006f,0x00000019,0x00000025,0x00000024,0x00050050,0x0000001a,
        0x00000026,0x00000022,0x00000025,0x0003003e,0x0000001c,0x00000026,0x0004003d,0x0000001a,
        0x0000002c,0x0000001c,0x0005008e,0x0000001a,0x0000002e,0x0000002c,0x0000002d,0x00050050,
        0x0000001a,0x00000030,0x0000002f,0x0000002f,0x00050083,0x0000001a,0x00000031,0x0000002e,
        0x00000030,0x00050051,0x00000019,0x00000033,0x00000031,0x00000000,0x00050051,0x00000019,
        0x00000034,0x00000031,0x00000001,0x00070050,0x00000027,0x00000035,0x00000033,0x00000034,
        0x00000032,0x0000002f,0x00050041,0x00000036,0x00000037,0x0000002b,0x0000000c,0x0003003e,
        0x00000037,0x00000035,0x000100fd,0x00010038,
    };
    // glslangValidator -V --target-env vulkan1.0 -g0 -S frag
    // #version 450
    // void main() {}
    static constexpr uint32_t fragment[]={
        0x07230203,0x00010000,0x0008000b,0x00000006,0x00000000,0x00020011,0x00000001,0x0006000b,
        0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
        0x0005000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00030010,0x00000004,0x00000007,
        0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00050036,0x00000002,0x00000004,
        0x00000000,0x00000003,0x000200f8,0x00000005,0x000100fd,0x00010038,
    };
    // glslangValidator -V --target-env vulkan1.0 -g0 -S frag
    // #version 450
    // layout(std430,binding=0) buffer Data { uint total; uint values[]; };
    // layout(binding=1,r32ui) uniform uimageBuffer texels;
    // layout(binding=2,r32ui) uniform uimage2D pixels;
    // void main() {
    //     ivec2 p = ivec2(gl_FragCoord.xy);
    //     uint i = uint(p.y * 64 + p.x);
    //     atomicAdd(total, 1u);
    //     values[i] = 17u * i + 4u;
    //     imageAtomicAdd(texels, int(i), 5u + i);
    //     imageAtomicAdd(pixels, p, 9u + i);
    // }
    static constexpr uint32_t fragmentWrites[]={
        0x07230203,0x00010000,0x0008000b,0x00000044,0x00000000,0x00020011,0x00000001,0x00020011,
        0x0000002f,0x0006000b,0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,
        0x00000000,0x00000001,0x0006000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x0000000d,
        0x00030010,0x00000004,0x00000007,0x00040047,0x0000000d,0x0000000b,0x0000000f,0x00040047,
        0x00000020,0x00000006,0x00000004,0x00030047,0x00000021,0x00000003,0x00050048,0x00000021,
        0x00000000,0x00000023,0x00000000,0x00050048,0x00000021,0x00000001,0x00000023,0x00000004,
        0x00040047,0x00000023,0x00000021,0x00000000,0x00040047,0x00000023,0x00000022,0x00000000,
        0x00040047,0x00000032,0x00000021,0x00000001,0x00040047,0x00000032,0x00000022,0x00000000,
        0x00040047,0x0000003d,0x00000021,0x00000002,0x00040047,0x0000003d,0x00000022,0x00000000,
        0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00040015,0x00000006,0x00000020,
        0x00000001,0x00040017,0x00000007,0x00000006,0x00000002,0x00040020,0x00000008,0x00000007,
        0x00000007,0x00030016,0x0000000a,0x00000020,0x00040017,0x0000000b,0x0000000a,0x00000004,
        0x00040020,0x0000000c,0x00000001,0x0000000b,0x0004003b,0x0000000c,0x0000000d,0x00000001,
        0x00040017,0x0000000e,0x0000000a,0x00000002,0x00040015,0x00000012,0x00000020,0x00000000,
        0x00040020,0x00000013,0x00000007,0x00000012,0x0004002b,0x00000012,0x00000015,0x00000001,
        0x00040020,0x00000016,0x00000007,0x00000006,0x0004002b,0x00000006,0x00000019,0x00000040,
        0x0004002b,0x00000012,0x0000001b,0x00000000,0x0003001d,0x00000020,0x00000012,0x0004001e,
        0x00000021,0x00000012,0x00000020,0x00040020,0x00000022,0x00000002,0x00000021,0x0004003b,
        0x00000022,0x00000023,0x00000002,0x0004002b,0x00000006,0x00000024,0x00000000,0x00040020,
        0x00000025,0x00000002,0x00000012,0x0004002b,0x00000006,0x00000028,0x00000001,0x0004002b,
        0x00000012,0x0000002a,0x00000011,0x0004002b,0x00000012,0x0000002d,0x00000004,0x00090019,
        0x00000030,0x00000012,0x00000005,0x00000000,0x00000000,0x00000000,0x00000002,0x00000021,
        0x00040020,0x00000031,0x00000000,0x00000030,0x0004003b,0x00000031,0x00000032,0x00000000,
        0x0004002b,0x00000012,0x00000035,0x00000005,0x00040020,0x00000038,0x0000000b,0x00000012,
        0x00090019,0x0000003b,0x00000012,0x00000001,0x00000000,0x00000000,0x00000000,0x00000002,
        0x00000021,0x00040020,0x0000003c,0x00000000,0x0000003b,0x0004003b,0x0000003c,0x0000003d,
        0x00000000,0x0004002b,0x00000012,0x0000003f,0x00000009,0x00050036,0x00000002,0x00000004,
        0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x00000008,0x00000009,0x00000007,
        0x0004003b,0x00000013,0x00000014,0x00000007,0x0004003d,0x0000000b,0x0000000f,0x0000000d,
        0x0007004f,0x0000000e,0x00000010,0x0000000f,0x0000000f,0x00000000,0x00000001,0x0004006e,
        0x00000007,0x00000011,0x00000010,0x0003003e,0x00000009,0x00000011,0x00050041,0x00000016,
        0x00000017,0x00000009,0x00000015,0x0004003d,0x00000006,0x00000018,0x00000017,0x00050084,
        0x00000006,0x0000001a,0x00000018,0x00000019,0x00050041,0x00000016,0x0000001c,0x00000009,
        0x0000001b,0x0004003d,0x00000006,0x0000001d,0x0000001c,0x00050080,0x00000006,0x0000001e,
        0x0000001a,0x0000001d,0x0004007c,0x00000012,0x0000001f,0x0000001e,0x0003003e,0x00000014,
        0x0000001f,0x00050041,0x00000025,0x00000026,0x00000023,0x00000024,0x000700ea,0x00000012,
        0x00000027,0x00000026,0x00000015,0x0000001b,0x00000015,0x0004003d,0x00000012,0x00000029,
        0x00000014,0x0004003d,0x00000012,0x0000002b,0x00000014,0x00050084,0x00000012,0x0000002c,
        0x0000002a,0x0000002b,0x00050080,0x00000012,0x0000002e,0x0000002c,0x0000002d,0x00060041,
        0x00000025,0x0000002f,0x00000023,0x00000028,0x00000029,0x0003003e,0x0000002f,0x0000002e,
        0x0004003d,0x00000012,0x00000033,0x00000014,0x0004007c,0x00000006,0x00000034,0x00000033,
        0x0004003d,0x00000012,0x00000036,0x00000014,0x00050080,0x00000012,0x00000037,0x00000035,
        0x00000036,0x0006003c,0x00000038,0x00000039,0x00000032,0x00000034,0x0000001b,0x000700ea,
        0x00000012,0x0000003a,0x00000039,0x00000015,0x0000001b,0x00000037,0x0004003d,0x00000007,
        0x0000003e,0x00000009,0x0004003d,0x00000012,0x00000040,0x00000014,0x00050080,0x00000012,
        0x00000041,0x0000003f,0x00000040,0x0006003c,0x00000038,0x00000042,0x0000003d,0x0000003e,
        0x0000001b,0x000700ea,0x00000012,0x00000043,0x00000042,0x00000015,0x0000001b,0x00000041,
        0x000100fd,0x00010038,
    };
    // Two dynamic SSBO slices, a texel view, an image readback and vertex
    // outputs all share a persistent mapping. Guard regions stay untouched.
    constexpr uint32_t width=64,height=64,count=width*height,slot=8192,bytes=slot*4;
    constexpr uint32_t guard=0xbaddf00d;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=6*bytes;
    bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    VkMemoryRequirements req{};
    VkDeviceMemory host{};
    OK(vkCreateBuffer(device,&bi,nullptr,&buffer));
    vkGetBufferMemoryRequirements(device,buffer,&req);
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,host));
    OK(vkBindBufferMemory(device,buffer,host,0));
    void* mapped{};
    OK(vkMapMemory(device,host,0,bi.size,0,&mapped));
    auto* data=static_cast<uint32_t*>(mapped);
    std::fill_n(data,6*slot,guard);
    VkBufferViewCreateInfo bv{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    bv.buffer=buffer;bv.format=VK_FORMAT_R32_UINT;bv.offset=3*bytes;bv.range=count*4;
    VkBufferView texels{};
    OK(vkCreateBufferView(device,&bv,nullptr,&texels));
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType=VK_IMAGE_TYPE_2D;ii.format=VK_FORMAT_R32_UINT;
    ii.extent={width,height,1};ii.mipLevels=ii.arrayLayers=1;
    ii.samples=VK_SAMPLE_COUNT_1_BIT;
    ii.usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image{};
    VkDeviceMemory backing{};
    OK(vkCreateImage(device,&ii,nullptr,&image));
    vkGetImageMemoryRequirements(device,image,&req);
    EXPECT(allocate(req,0,backing));
    OK(vkBindImageMemory(device,image,backing,0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.image=image;vi.format=ii.format;
    vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageView pixels{};
    OK(vkCreateImageView(device,&vi,nullptr,&pixels));
    VkDescriptorSetLayoutBinding bindings[]={
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
        {2,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
        {3,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr}};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.bindingCount=4;si.pBindings=bindings;
    VkDescriptorSetLayout setLayout{};
    OK(vkCreateDescriptorSetLayout(device,&si,nullptr,&setLayout));
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount=1;li.pSetLayouts=&setLayout;
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device,&li,nullptr,&layout));
    VkDescriptorPoolSize sizes[4]{};
    for(uint32_t i=0;i<4;++i) sizes[i]={bindings[i].descriptorType,2};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=2;dp.poolSizeCount=4;dp.pPoolSizes=sizes;
    VkDescriptorPool pool{};
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&pool));
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorSetLayout layouts[]={setLayout,setLayout};
    ai.descriptorPool=pool;ai.descriptorSetCount=2;ai.pSetLayouts=layouts;
    VkDescriptorSet sets[2]{};
    OK(vkAllocateDescriptorSets(device,&ai,sets));
    VkDescriptorBufferInfo values{buffer,0,4*(count+1)},ids{buffer,5*bytes,3*4};
    VkDescriptorImageInfo img{VK_NULL_HANDLE,pixels,VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet writes[4]{};
    VkCopyDescriptorSet copies[4]{};
    for(uint32_t i=0;i<4;++i) {
        auto& w=writes[i];
        w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet=sets[0];w.descriptorCount=1;w.dstBinding=i;w.descriptorType=bindings[i].descriptorType;
        auto& c=copies[i];
        c.sType=VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
        c.srcSet=sets[0];c.dstSet=sets[1];c.srcBinding=c.dstBinding=i;c.descriptorCount=1;
    }
    writes[0].pBufferInfo=&values;writes[1].pTexelBufferView=&texels;
    writes[2].pImageInfo=&img;writes[3].pBufferInfo=&ids;
    vkUpdateDescriptorSets(device,4,writes,4,copies);
    // All shader results are side effects, including on a tile-based GPU.
    VkSubpassDescription sub{};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.subpassCount=1;rp.pSubpasses=&sub;
    VkRenderPass pass{};
    OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass=pass;fi.width=width;fi.height=height;fi.layers=1;
    VkFramebuffer fb{};
    OK(vkCreateFramebuffer(device,&fi,nullptr,&fb));
    VkPipelineShaderStageCreateInfo stages[2]{};
    for(uint32_t i=0;i<2;++i) {
        auto& stage=stages[i];
        stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;stage.pName="main";
        VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        if(i) {
            module.pCode=use.fragmentStoresAndAtomics?fragmentWrites:fragment;
            module.codeSize=use.fragmentStoresAndAtomics?sizeof(fragmentWrites):sizeof(fragment);
        } else {
            module.pCode=use.vertexPipelineStoresAndAtomics?vertexWrites:vertex;
            module.codeSize=use.vertexPipelineStoresAndAtomics?sizeof(vertexWrites):sizeof(vertex);
        }
        OK(vkCreateShaderModule(device,&module,nullptr,&stage.module));
    }
    VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0,0,width,height,0,1};
    VkRect2D full{{0,0},{width,height}};
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount=vp.scissorCount=1;vp.pViewports=&viewport;vp.pScissors=&full;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.stageCount=2;pi.pStages=stages;pi.layout=layout;pi.renderPass=pass;
    pi.pVertexInputState=&vertices;pi.pInputAssemblyState=&assembly;pi.pViewportState=&vp;
    pi.pRasterizationState=&raster;pi.pMultisampleState=&ms;
    VkPipeline pipeline{};
    OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline));
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool commands{};
    OK(vkCreateCommandPool(device,&cp,nullptr,&commands));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=commands;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.image=image;barrier.subresourceRange=vi.subresourceRange;
    auto transition=[&](VkImageLayout before,VkImageLayout after,VkFlags src,VkFlags dst,VkFlags read,VkFlags write){
        barrier.oldLayout=before;barrier.newLayout=after;
        barrier.srcAccessMask=read;barrier.dstAccessMask=write;
        vkCmdPipelineBarrier(cmd,src,dst,0,0,nullptr,0,nullptr,1,&barrier);
    };
    uint32_t bad=0,results=0;
    for(uint32_t round=0;round<2;++round) {
        OK(vkResetCommandPool(device,commands,0));
        const uint32_t base=slot*(1+round),offset=4*base;
        data[base]=round;
        std::fill_n(data+3*slot,count,round+1);
        std::fill_n(data+5*slot,3,guard);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cmd,&begin));
        transition(VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        VkClearColorValue clear{};
        clear.uint32[0]=3+round;
        vkCmdClearColorImage(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&clear,1,&vi.subresourceRange);
        transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
        VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        render.framebuffer=fb;render.renderPass=pass;render.renderArea=full;
        vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&sets[round],1,&offset);
        vkCmdDraw(cmd,3,1,0,0);
        vkCmdEndRenderPass(cmd);
        transition(VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferImageCopy copy{};
        copy.bufferOffset=4*bytes;copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        copy.imageExtent=ii.extent;
        vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buffer,1,&copy);
        VkMemoryBarrier hostRead{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        hostRead.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
        hostRead.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,
                             1,&hostRead,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        auto check=[&](uint32_t index,uint32_t expected){
            ++results;
            if(data[index]!=expected && bad++<4)
                std::printf("Round %u slot %u offset %u: %u expected %u\n",round,index/slot,index%slot,data[index],expected);
        };
        const bool fragmentActive=use.fragmentStoresAndAtomics;
        check(base,round+(fragmentActive?count:0));
        for(uint32_t i=0;i<count;++i) {
            check(base+1+i,fragmentActive?17*i+4:guard);
            check(3*slot+i,round+1+(fragmentActive?5+i:0));
            check(4*slot+i,round+3+(fragmentActive?9+i:0));
        }
        for(uint32_t i=0;i<3;++i)check(5*slot+i,use.vertexPipelineStoresAndAtomics?100+i:guard);
        EXPECT(data[0]==guard && data[base-1]==guard && data[base+count+1]==guard);
        EXPECT(data[3*slot+count]==guard && data[4*slot+count]==guard && data[5*slot+3]==guard);
        if(round==1)EXPECT(data[slot]==(fragmentActive?count:0));
    }
    vkDestroyCommandPool(device,commands,nullptr);
    vkDestroyPipeline(device,pipeline,nullptr);
    for(auto& stage:stages)vkDestroyShaderModule(device,stage.module,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyDescriptorPool(device,pool,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    vkDestroyImageView(device,pixels,nullptr);vkDestroyImage(device,image,nullptr);
    vkFreeMemory(device,backing,nullptr);
    vkDestroyBufferView(device,texels,nullptr);vkUnmapMemory(device,host);
    vkDestroyBuffer(device,buffer,nullptr);vkFreeMemory(device,host,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Graphics storage %u results, %u mismatches\n",results,bad);
    return int(bad!=0);
}
