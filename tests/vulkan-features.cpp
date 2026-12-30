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
#include <cmath>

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
    const auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageFormatProperties props{};
    OK(vkGetPhysicalDeviceImageFormatProperties(pd,format,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
                                                usage,0,&props));
    EXPECT(props.sampleCounts&VK_SAMPLE_COUNT_1_BIT);
    std::printf("MRT GPU %s, colors %u outputs %u combined %u\n",gpu.deviceName,gpu.limits.maxColorAttachments,
                gpu.limits.maxFragmentOutputAttachments,gpu.limits.maxFragmentCombinedOutputResources);
    EXPECT(gpu.limits.maxColorAttachments>=4&&gpu.limits.maxFragmentOutputAttachments>=4&&
           gpu.limits.maxFragmentCombinedOutputResources>=4);
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    LOAD(vkGetPhysicalDeviceFeatures);
    VkPhysicalDeviceFeatures f{};
    vkGetPhysicalDeviceFeatures(pd,&f);
    std::printf("Features index %u blend %u sample %u depth clamp %u bias %u fill %u bounds %u alpha %u sampler %u precise %u\n",
                f.fullDrawIndexUint32,f.independentBlend,f.sampleRateShading,f.depthClamp,f.depthBiasClamp,
                f.fillModeNonSolid,f.depthBounds,f.alphaToOne,f.samplerAnisotropy,f.occlusionQueryPrecise);
    const auto& limits=gpu.limits;
    if (!f.largePoints) EXPECT(limits.pointSizeGranularity==0);
    if (!f.wideLines) EXPECT(limits.lineWidthGranularity==0);
    if (f.sampleRateShading) {
        const auto bits=limits.subPixelInterpolationOffsetBits;
        std::printf("Interpolation %.6f to %.6f, %u bits\n",limits.minInterpolationOffset,
                    limits.maxInterpolationOffset,bits);
        EXPECT(bits>=4 && limits.minInterpolationOffset<=-0.5f);
        EXPECT(limits.maxInterpolationOffset>=0.5-std::ldexp(1.0,-int(std::min(bits,32u))));
    }
    di.pEnabledFeatures=&f;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkCmdSetDepthBounds);
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkResetCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkResetCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdCopyImageToBuffer);DEVICE(vkCmdClearAttachments);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateFramebuffer);DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass);DEVICE(vkDestroyRenderPass);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);
    DEVICE(vkCreateGraphicsPipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCmdBindPipeline);
    DEVICE(vkCmdDraw);DEVICE(vkCmdSetScissor);
    DEVICE(vkCmdSetDepthBias);DEVICE(vkCreateSampler);DEVICE(vkDestroySampler);
    DEVICE(vkCreateQueryPool);DEVICE(vkDestroyQueryPool);DEVICE(vkGetQueryPoolResults);
    DEVICE(vkCmdBeginQuery);DEVICE(vkCmdEndQuery);DEVICE(vkCmdResetQueryPool);
    VkQueryPool query{};
    VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    queryInfo.queryType=VK_QUERY_TYPE_OCCLUSION;queryInfo.queryCount=1;
    OK(vkCreateQueryPool(device,&queryInfo,nullptr,&query));
    if(f.samplerAnisotropy) {
        EXPECT(gpu.limits.maxSamplerAnisotropy>=1.0f);
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter=si.minFilter=VK_FILTER_LINEAR;
        si.anisotropyEnable=VK_TRUE;si.maxAnisotropy=std::min(4.0f,gpu.limits.maxSamplerAnisotropy);
        VkSampler sampler{};
        OK(vkCreateSampler(device,&si,nullptr,&sampler));
        vkDestroySampler(device,sampler,nullptr);
    }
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
constexpr uint32_t vert_shader[] = {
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
// glslangValidator -V --target-env vulkan1.0 -g0 -S frag
// #version 450
// layout(location=0) out vec4 a;
// layout(location=1) out vec4 b;
// layout(location=2) out vec4 c;
// layout(location=3) out vec4 d;
// void main() {
//     a = vec4(1.0, 0.0, 0.0, 1.0);
//     b = vec4(0.0, 1.0, 0.0, 1.0);
//     c = vec4(0.0, 0.0, 1.0, 1.0);
//     d = vec4(1.0, 1.0, 0.0, 1.0);
// }
constexpr uint32_t frag_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000013,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0009000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00000009,0x0000000d,0x0000000f,
    0x00000011,0x00030010,0x00000004,0x00000007,0x00040047,0x00000009,0x0000001e,0x00000000,
    0x00040047,0x0000000d,0x0000001e,0x00000001,0x00040047,0x0000000f,0x0000001e,0x00000002,
    0x00040047,0x00000011,0x0000001e,0x00000003,0x00020013,0x00000002,0x00030021,0x00000003,
    0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,0x00000004,
    0x00040020,0x00000008,0x00000003,0x00000007,0x0004003b,0x00000008,0x00000009,0x00000003,
    0x0004002b,0x00000006,0x0000000a,0x3f800000,0x0004002b,0x00000006,0x0000000b,0x00000000,
    0x0007002c,0x00000007,0x0000000c,0x0000000a,0x0000000b,0x0000000b,0x0000000a,0x0004003b,
    0x00000008,0x0000000d,0x00000003,0x0007002c,0x00000007,0x0000000e,0x0000000b,0x0000000a,
    0x0000000b,0x0000000a,0x0004003b,0x00000008,0x0000000f,0x00000003,0x0007002c,0x00000007,
    0x00000010,0x0000000b,0x0000000b,0x0000000a,0x0000000a,0x0004003b,0x00000008,0x00000011,
    0x00000003,0x0007002c,0x00000007,0x00000012,0x0000000a,0x0000000a,0x0000000b,0x0000000a,
    0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0003003e,
    0x00000009,0x0000000c,0x0003003e,0x0000000d,0x0000000e,0x0003003e,0x0000000f,0x00000010,
    0x0003003e,0x00000011,0x00000012,0x000100fd,0x00010038,
};
// glslangValidator -V --target-env vulkan1.0 -g0 -S vert
// #version 450
// layout(location=0) out vec2 pixel;
// void main() {
//     vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
//     gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
//     pixel = p * 64.0;
// }
static constexpr uint32_t sample_vert[]={
    0x7230203,0x10000,0x8000b,0x30,0x0,0x20011,0x1,0x6000b,0x1,0x4c534c47,
    0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,0x8000f,0x0,0x4,0x6e69616d,
    0x0,0xc,0x1d,0x2c,0x40047,0xc,0xb,0x2a,0x30047,0x1b,
    0x2,0x50048,0x1b,0x0,0xb,0x0,0x50048,0x1b,0x1,0xb,
    0x1,0x50048,0x1b,0x2,0xb,0x3,0x50048,0x1b,0x3,0xb,
    0x4,0x40047,0x2c,0x1e,0x0,0x20013,0x2,0x30021,0x3,0x2,
    0x30016,0x6,0x20,0x40017,0x7,0x6,0x2,0x40020,0x8,0x7,
    0x7,0x40015,0xa,0x20,0x1,0x40020,0xb,0x1,0xa,0x4003b,
    0xb,0xc,0x1,0x4002b,0xa,0xe,0x1,0x4002b,0xa,0x10,
    0x2,0x40017,0x17,0x6,0x4,0x40015,0x18,0x20,0x0,0x4002b,
    0x18,0x19,0x1,0x4001c,0x1a,0x6,0x19,0x6001e,0x1b,0x17,
    0x6,0x1a,0x1a,0x40020,0x1c,0x3,0x1b,0x4003b,0x1c,0x1d,
    0x3,0x4002b,0xa,0x1e,0x0,0x4002b,0x6,0x20,0x40000000,0x4002b,
    0x6,0x22,0x3f800000,0x4002b,0x6,0x25,0x0,0x40020,0x29,0x3,
    0x17,0x40020,0x2b,0x3,0x7,0x4003b,0x2b,0x2c,0x3,0x4002b,
    0x6,0x2e,0x42800000,0x50036,0x2,0x4,0x0,0x3,0x200f8,0x5,
    0x4003b,0x8,0x9,0x7,0x4003d,0xa,0xd,0xc,0x500c4,0xa,
    0xf,0xd,0xe,0x500c7,0xa,0x11,0xf,0x10,0x4006f,0x6,
    0x12,0x11,0x4003d,0xa,0x13,0xc,0x500c7,0xa,0x14,0x13,
    0x10,0x4006f,0x6,0x15,0x14,0x50050,0x7,0x16,0x12,0x15,
    0x3003e,0x9,0x16,0x4003d,0x7,0x1f,0x9,0x5008e,0x7,0x21,
    0x1f,0x20,0x50050,0x7,0x23,0x22,0x22,0x50083,0x7,0x24,
    0x21,0x23,0x50051,0x6,0x26,0x24,0x0,0x50051,0x6,0x27,
    0x24,0x1,0x70050,0x17,0x28,0x26,0x27,0x25,0x22,0x50041,
    0x29,0x2a,0x1d,0x1e,0x3003e,0x2a,0x28,0x4003d,0x7,0x2d,
    0x9,0x5008e,0x7,0x2f,0x2d,0x2e,0x3003e,0x2c,0x2f,0x100fd,
    0x10038,
};
// glslangValidator -V --target-env vulkan1.0 -g0 -S frag
// #version 450
// layout(location=0) in vec2 pixel;
// layout(location=0) out vec4 a;
// layout(location=1) out vec4 b;
// layout(location=2) out vec4 c;
// layout(location=3) out vec4 d;
// void main() {
//     vec2 center = floor(gl_FragCoord.xy) + 0.5;
//     vec2 u = interpolateAtOffset(pixel, vec2(0.25, -0.25));
//     vec2 v = interpolateAtOffset(pixel, vec2(-0.375, 0.375));
//     a = vec4(all(lessThan(abs(u - center - vec2(0.25, -0.25)), vec2(0.03125))), 0.0, 0.0, 1.0);
//     b = vec4(0.0, all(lessThan(abs(v - center - vec2(-0.375, 0.375)), vec2(0.03125))), 0.0, 1.0);
//     c = vec4(0.0, 0.0, 1.0, 1.0);
//     d = vec4(1.0, 1.0, 0.0, 1.0);
// }
static constexpr uint32_t sample_frag[]={
    0x7230203,0x10000,0x8000b,0x3e,0x0,0x20011,0x1,0x20011,0x34,0x6000b,
    0x1,0x4c534c47,0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,0xb000f,0x4,
    0x4,0x6e69616d,0x0,0xc,0x15,0x20,0x30,0x3a,0x3c,0x30010,
    0x4,0x7,0x40047,0xc,0xb,0xf,0x40047,0x15,0x1e,0x0,
    0x40047,0x20,0x1e,0x0,0x40047,0x30,0x1e,0x1,0x40047,0x3a,
    0x1e,0x2,0x40047,0x3c,0x1e,0x3,0x20013,0x2,0x30021,0x3,
    0x2,0x30016,0x6,0x20,0x40017,0x7,0x6,0x2,0x40020,0x8,
    0x7,0x7,0x40017,0xa,0x6,0x4,0x40020,0xb,0x1,0xa,
    0x4003b,0xb,0xc,0x1,0x4002b,0x6,0x10,0x3f000000,0x40020,0x14,
    0x1,0x7,0x4003b,0x14,0x15,0x1,0x4002b,0x6,0x16,0x3e800000,
    0x4002b,0x6,0x17,0xbe800000,0x5002c,0x7,0x18,0x16,0x17,0x4002b,
    0x6,0x1b,0xbec00000,0x4002b,0x6,0x1c,0x3ec00000,0x5002c,0x7,0x1d,
    0x1b,0x1c,0x40020,0x1f,0x3,0xa,0x4003b,0x1f,0x20,0x3,
    0x4002b,0x6,0x26,0x3d000000,0x5002c,0x7,0x27,0x26,0x26,0x20014,
    0x28,0x40017,0x29,0x28,0x2,0x4002b,0x6,0x2c,0x0,0x4002b,
    0x6,0x2d,0x3f800000,0x4003b,0x1f,0x30,0x3,0x4003b,0x1f,0x3a,
    0x3,0x7002c,0xa,0x3b,0x2c,0x2c,0x2d,0x2d,0x4003b,0x1f,
    0x3c,0x3,0x7002c,0xa,0x3d,0x2d,0x2d,0x2c,0x2d,0x50036,
    0x2,0x4,0x0,0x3,0x200f8,0x5,0x4003b,0x8,0x9,0x7,
    0x4003b,0x8,0x13,0x7,0x4003b,0x8,0x1a,0x7,0x4003d,0xa,
    0xd,0xc,0x7004f,0x7,0xe,0xd,0xd,0x0,0x1,0x6000c,
    0x7,0xf,0x1,0x8,0xe,0x50050,0x7,0x11,0x10,0x10,
    0x50081,0x7,0x12,0xf,0x11,0x3003e,0x9,0x12,0x7000c,0x7,
    0x19,0x1,0x4e,0x15,0x18,0x3003e,0x13,0x19,0x7000c,0x7,
    0x1e,0x1,0x4e,0x15,0x1d,0x3003e,0x1a,0x1e,0x4003d,0x7,
    0x21,0x13,0x4003d,0x7,0x22,0x9,0x50083,0x7,0x23,0x21,
    0x22,0x50083,0x7,0x24,0x23,0x18,0x6000c,0x7,0x25,0x1,
    0x4,0x24,0x500b8,0x29,0x2a,0x25,0x27,0x4009b,0x28,0x2b,
    0x2a,0x600a9,0x6,0x2e,0x2b,0x2d,0x2c,0x70050,0xa,0x2f,
    0x2e,0x2c,0x2c,0x2d,0x3003e,0x20,0x2f,0x4003d,0x7,0x31,
    0x1a,0x4003d,0x7,0x32,0x9,0x50083,0x7,0x33,0x31,0x32,
    0x50083,0x7,0x34,0x33,0x1d,0x6000c,0x7,0x35,0x1,0x4,
    0x34,0x500b8,0x29,0x36,0x35,0x27,0x4009b,0x28,0x37,0x36,
    0x600a9,0x6,0x38,0x37,0x2d,0x2c,0x70050,0xa,0x39,0x2c,
    0x38,0x2c,0x2d,0x3003e,0x30,0x39,0x3003e,0x3a,0x3b,0x3003e,
    0x3c,0x3d,0x100fd,0x10038,
};
    constexpr uint32_t width=64, height=64, pixels=width*height;
    constexpr uint32_t total=4*4*pixels;
    VkBuffer output{};
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size=total;buffer.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    OK(vkCreateBuffer(device,&buffer,nullptr,&output));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device,output,&req);
    VkDeviceMemory host{};
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,host));
    OK(vkBindBufferMemory(device,output,host,0));
    void* mapped{};
    OK(vkMapMemory(device,host,0,VK_WHOLE_SIZE,0,&mapped));

    VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    VkShaderModule vert{},frag{};
    module.codeSize=sizeof(vert_shader);module.pCode=vert_shader;
    if(f.sampleRateShading) {module.codeSize=sizeof(sample_vert);module.pCode=sample_vert;}
    OK(vkCreateShaderModule(device,&module,nullptr,&vert));
    module.codeSize=sizeof(frag_shader);module.pCode=frag_shader;
    if(f.sampleRateShading) {module.codeSize=sizeof(sample_frag);module.pCode=sample_frag;}
    OK(vkCreateShaderModule(device,&module,nullptr,&frag));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType=stages[1].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].pName=stages[1].pName="main";
    stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;stages[0].module=vert;
    stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;stages[1].module=frag;
    VkPipelineLayoutCreateInfo loi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device,&loi,nullptr,&layout));
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&poolInfo,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));

    for(auto samples:{VK_SAMPLE_COUNT_1_BIT,VK_SAMPLE_COUNT_2_BIT,VK_SAMPLE_COUNT_4_BIT}) {
        if(!(props.sampleCounts&gpu.limits.framebufferColorSampleCounts&samples))continue;
        const bool resolve=samples!=VK_SAMPLE_COUNT_1_BIT;
        const unsigned count=resolve?8:4;
        VkImage images[8]{};
        VkImageView views[8]{};
        VkDeviceMemory allocations[8]{};
        VkAttachmentDescription descriptions[8]{};
        VkAttachmentReference colors[8]{};
        for(uint32_t i=0;i<count;++i) {
            const bool outputImage=i>=count-4;
            VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            im.imageType=VK_IMAGE_TYPE_2D;im.format=format;im.extent={width,height,1};
            im.mipLevels=im.arrayLayers=1;im.samples=outputImage?VK_SAMPLE_COUNT_1_BIT:samples;
            im.usage=usage;
            OK(vkCreateImage(device,&im,nullptr,&images[i]));
            vkGetImageMemoryRequirements(device,images[i],&req);
            EXPECT(allocate(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,allocations[i]));
            OK(vkBindImageMemory(device,images[i],allocations[i],0));
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image=images[i];vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;
            vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            OK(vkCreateImageView(device,&vi,nullptr,&views[i]));
            descriptions[i]={0,format,im.samples,VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                             outputImage?VK_ATTACHMENT_STORE_OP_STORE:VK_ATTACHMENT_STORE_OP_DONT_CARE,
                             VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,
                             outputImage?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            colors[i]={i,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=4;sub.pColorAttachments=colors;
        sub.pResolveAttachments=resolve?colors+4:nullptr;
        VkSubpassDependency dep{0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,0};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=count;rp.pAttachments=descriptions;rp.subpassCount=1;rp.pSubpasses=&sub;
        rp.dependencyCount=1;rp.pDependencies=&dep;
        VkRenderPass pass{};
        OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass=pass;fi.attachmentCount=count;fi.pAttachments=views;
        fi.width=width;fi.height=height;fi.layers=1;
        VkFramebuffer fb{};
        OK(vkCreateFramebuffer(device,&fi,nullptr,&fb));
        VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0,0,width,height,0,1};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=vp.scissorCount=1;vp.pViewports=&viewport;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth=1;
        raster.depthClampEnable=f.depthClamp;
        raster.depthBiasEnable=VK_TRUE;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=samples;
        ms.sampleShadingEnable=f.sampleRateShading;ms.minSampleShading=1.0f;
        ms.alphaToOneEnable=f.alphaToOne;
        VkPipelineColorBlendAttachmentState colorState[4]{};
        for(auto& target:colorState)target.colorWriteMask=15;
        if(f.independentBlend) {
            colorState[3].blendEnable=VK_TRUE;
            colorState[3].srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        }
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=4;blend.pAttachments=colorState;
        const VkDynamicState modes[]={VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_DEPTH_BIAS};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount=2;dynamic.pDynamicStates=modes;
        VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pi.stageCount=2;pi.pStages=stages;pi.layout=layout;pi.renderPass=pass;
        pi.pVertexInputState=&vertices;pi.pInputAssemblyState=&assembly;pi.pViewportState=&vp;
        pi.pRasterizationState=&raster;pi.pMultisampleState=&ms;pi.pColorBlendState=&blend;
        pi.pDynamicState=&dynamic;
        VkPipeline pipeline{};
        OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline));
        if(f.fillModeNonSolid) {
            VkPipeline line{};
            raster.polygonMode=VK_POLYGON_MODE_LINE;
            OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&line));
            vkDestroyPipeline(device,line,nullptr);
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cmd,&begin));
        VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        VkRect2D full{{0,0},{width,height}};
        render.framebuffer=fb;render.renderPass=pass;render.renderArea=full;
        vkCmdResetQueryPool(cmd,query,0,1);
        vkCmdSetDepthBounds(cmd,0.0f,1.0f);
        vkCmdSetDepthBias(cmd,0.0f,f.depthBiasClamp?0.25f:0.0f,0.0f);
        vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        vkCmdSetScissor(cmd,0,1,&full);
        vkCmdBeginQuery(cmd,query,0,f.occlusionQueryPrecise?VK_QUERY_CONTROL_PRECISE_BIT:0);
        vkCmdDraw(cmd,3,1,0,0);
        vkCmdEndQuery(cmd,query,0);
        VkClearAttachment clear{};
        clear.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;clear.colorAttachment=2;
        clear.clearValue.color={{1,0,1,1}};
        VkClearRect region{{{0,0},{width/2,height/2}},0,1};
        vkCmdClearAttachments(cmd,1,&clear,1,&region);
        vkCmdEndRenderPass(cmd);
        for(unsigned i=0;i<4;++i) {
            VkBufferImageCopy copy{};
            copy.bufferOffset=i*4*pixels;
            copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            copy.imageExtent={width,height,1};
            vkCmdCopyImageToBuffer(cmd,images[count-4+i],VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,output,1,&copy);
        }
        VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        done.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;done.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&done,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        uint64_t visible=0;
        OK(vkGetQueryPoolResults(device,query,0,1,sizeof(visible),&visible,sizeof(visible),
                                 VK_QUERY_RESULT_WAIT_BIT|VK_QUERY_RESULT_64_BIT));
        std::printf("Features %ux occlusion %llu\n",samples,static_cast<unsigned long long>(visible));
        EXPECT(visible&&(!f.occlusionQueryPrecise||visible==samples*pixels));
        unsigned bad=0;
        const uint32_t targets[]{0xff0000ff,0xff00ff00,0xffff0000,f.independentBlend?0xff000000u:0xff00ffffu};
        for(unsigned i=0;i<4*pixels;++i) {
            const auto actual=static_cast<const uint32_t*>(mapped)[i];
            const auto expected=(i/pixels==2&&i%width<width/2&&i%pixels/width<height/2)?0xffff00ffu:targets[i/pixels];
            if(actual!=expected && !bad++)std::printf("First mismatch %u actual %08x expected %08x\n",i,actual,expected);
        }
        std::printf("Features %ux, four targets, clear index 2, %u pixels, %u mismatches\n",samples,4*pixels,bad);
        EXPECT(!bad);
        OK(vkResetCommandPool(device,pool,0));
        vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
        vkDestroyPipeline(device,pipeline,nullptr);
        for(unsigned i=0;i<count;++i) {
            vkDestroyImageView(device,views[i],nullptr);
            vkDestroyImage(device,images[i],nullptr);
            vkFreeMemory(device,allocations[i],nullptr);
        }
    }
    vkDestroyQueryPool(device,query,nullptr);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyShaderModule(device,vert,nullptr);vkDestroyShaderModule(device,frag,nullptr);
    vkUnmapMemory(device,host);
    vkDestroyBuffer(device,output,nullptr);vkFreeMemory(device,host,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    return 0;
}
