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

int main(int argc,char** argv) {
    const bool requestCount=argc>1&&!std::strcmp(argv[1],"count");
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
    LOAD(vkEnumerateDeviceExtensionProperties);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> advertised(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,advertised.data()));
    const char* extension=VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME;
    const auto hasDraw=[&](const auto& e){return !std::strcmp(e.extensionName,extension);};
    if(!std::any_of(advertised.begin(),advertised.end(),hasDraw)) {
        std::printf("DrawParams VK_KHR_shader_draw_parameters unavailable\n");
        vkDestroyInstance(instance,nullptr);
        return 0;
    }
    const char* countExt=VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME;
    const bool counted=requestCount&&std::any_of(advertised.begin(),advertised.end(),[&](const auto& e) {
        return !std::strcmp(e.extensionName,countExt);
    });
    if(requestCount)std::printf("VK_KHR_draw_indirect_count %s\n",counted?"enabled":"unavailable, using ordinary draws");
    VkPhysicalDeviceProperties gpu{};
    vkGetPhysicalDeviceProperties(pd,&gpu);
    const VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties properties{};
    const auto &limits=gpu.limits;
    EXPECT(limits.maxVertexInputBindings && limits.maxVertexInputAttributes>=2);
    EXPECT(limits.maxVertexInputBindingStride>=12 && limits.maxVertexInputAttributeOffset>=8);
    EXPECT(limits.maxPushConstantsSize>=16 && limits.maxColorAttachments>=1 && limits.maxViewports==1);
    EXPECT(limits.maxDrawIndirectCount>=1 && limits.maxViewportDimensions[0]>=64);
    vkGetPhysicalDeviceFormatProperties(pd,format,&properties);
    EXPECT(properties.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
    EXPECT(properties.bufferFeatures&VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    vkGetPhysicalDeviceFormatProperties(pd,VK_FORMAT_R32G32_SFLOAT,&properties);
    EXPECT(properties.bufferFeatures&VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    std::printf("DrawParams gpu %s bindings %u attributes %u\n",gpu.deviceName,limits.maxVertexInputBindings,limits.maxVertexInputAttributes);
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    LOAD(vkGetPhysicalDeviceFeatures);
    VkPhysicalDeviceFeatures support{},enabled{};
    vkGetPhysicalDeviceFeatures(pd,&support);
    enabled.multiDrawIndirect=support.multiDrawIndirect;
    enabled.drawIndirectFirstInstance=support.drawIndirectFirstInstance;
    di.pEnabledFeatures=&enabled;
    const char* namesExt[]={extension,countExt};
    di.enabledExtensionCount=counted?2:1;
    di.ppEnabledExtensionNames=namesExt;
    const uint32_t draws=support.multiDrawIndirect&&limits.maxDrawIndirectCount>=1001?1001:1;
    const uint32_t stride=4128;
    const uint32_t start=32,indexStart=start+draws*stride;
    const uint32_t argSize=indexStart+draws*sizeof(VkDrawIndexedIndirectCommand);
    std::printf("DrawParams multi %u first %u limit %u draws %u stride %u\n",support.multiDrawIndirect,
                support.drawIndirectFirstInstance,limits.maxDrawIndirectCount,draws,stride);
    VkDevice device{};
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
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);
    DEVICE(vkCreateGraphicsPipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCmdBindPipeline);DEVICE(vkCmdPushConstants);
    DEVICE(vkCmdSetViewport);DEVICE(vkCmdSetScissor);DEVICE(vkCmdSetLineWidth);DEVICE(vkCmdSetDepthBias);
    DEVICE(vkCmdSetBlendConstants);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);DEVICE(vkCmdClearAttachments);
    auto drawCount=reinterpret_cast<PFN_vkCmdDrawIndirectCountKHR>(vkGetDeviceProcAddr(device,"vkCmdDrawIndirectCountKHR"));
    auto indexedCount=reinterpret_cast<PFN_vkCmdDrawIndexedIndirectCountKHR>(vkGetDeviceProcAddr(device,"vkCmdDrawIndexedIndirectCountKHR"));
    if(counted)EXPECT(drawCount&&indexedCount);
    DEVICE(vkCmdBindVertexBuffers);DEVICE(vkCmdBindIndexBuffer);DEVICE(vkCmdDrawIndirect);DEVICE(vkCmdDrawIndexedIndirect);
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
// #extension GL_ARB_shader_draw_parameters : require
// layout(location=0) in vec2 position;
// layout(location=1) in vec4 color;
// layout(location=0) out vec4 vertex;
// void main() {
//     gl_Position=vec4(position,0.0,1.0);
//     vertex=color;
//     if (gl_BaseVertexARB != 1) vertex.r=0.0;
//     if (gl_BaseVertexARB != -1 && gl_BaseVertexARB != 1) vertex.g=0.0;
//     if (gl_BaseVertexARB == 1) vertex.g *= 0.25;
//     if (gl_BaseInstanceARB == 7) vertex.g *= 0.5;
//     else if (gl_BaseInstanceARB != 0) vertex.g=0.0;
//     vertex.b = gl_DrawIDARB == 1000 ? 0.25 : gl_DrawIDARB == 333 ? 0.5 :
//                gl_DrawIDARB == 0 ? 0.75 : 1.0;
// }
constexpr uint32_t vert_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000067,0x00000000,0x00020011,0x00000001,0x00020011,
    0x0000114b,0x0009000a,0x5f565053,0x5f52484b,0x64616873,0x645f7265,0x5f776172,0x61726170,
    0x6574656d,0x00007372,0x0006000b,0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,
    0x0003000e,0x00000000,0x00000001,0x000c000f,0x00000000,0x00000004,0x6e69616d,0x00000000,
    0x0000000d,0x00000012,0x0000001b,0x0000001d,0x00000020,0x0000003e,0x0000004f,0x00030047,
    0x0000000b,0x00000002,0x00050048,0x0000000b,0x00000000,0x0000000b,0x00000000,0x00050048,
    0x0000000b,0x00000001,0x0000000b,0x00000001,0x00050048,0x0000000b,0x00000002,0x0000000b,
    0x00000003,0x00050048,0x0000000b,0x00000003,0x0000000b,0x00000004,0x00040047,0x00000012,
    0x0000001e,0x00000000,0x00040047,0x0000001b,0x0000001e,0x00000000,0x00040047,0x0000001d,
    0x0000001e,0x00000001,0x00040047,0x00000020,0x0000000b,0x00001148,0x00040047,0x0000003e,
    0x0000000b,0x00001149,0x00040047,0x0000004f,0x0000000b,0x0000114a,0x00020013,0x00000002,
    0x00030021,0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,0x00000007,
    0x00000006,0x00000004,0x00040015,0x00000008,0x00000020,0x00000000,0x0004002b,0x00000008,
    0x00000009,0x00000001,0x0004001c,0x0000000a,0x00000006,0x00000009,0x0006001e,0x0000000b,
    0x00000007,0x00000006,0x0000000a,0x0000000a,0x00040020,0x0000000c,0x00000003,0x0000000b,
    0x0004003b,0x0000000c,0x0000000d,0x00000003,0x00040015,0x0000000e,0x00000020,0x00000001,
    0x0004002b,0x0000000e,0x0000000f,0x00000000,0x00040017,0x00000010,0x00000006,0x00000002,
    0x00040020,0x00000011,0x00000001,0x00000010,0x0004003b,0x00000011,0x00000012,0x00000001,
    0x0004002b,0x00000006,0x00000014,0x00000000,0x0004002b,0x00000006,0x00000015,0x3f800000,
    0x00040020,0x00000019,0x00000003,0x00000007,0x0004003b,0x00000019,0x0000001b,0x00000003,
    0x00040020,0x0000001c,0x00000001,0x00000007,0x0004003b,0x0000001c,0x0000001d,0x00000001,
    0x00040020,0x0000001f,0x00000001,0x0000000e,0x0004003b,0x0000001f,0x00000020,0x00000001,
    0x0004002b,0x0000000e,0x00000022,0x00000001,0x00020014,0x00000023,0x0004002b,0x00000008,
    0x00000027,0x00000000,0x00040020,0x00000028,0x00000003,0x00000006,0x0004002b,0x0000000e,
    0x0000002b,0xffffffff,0x0004002b,0x00000006,0x00000039,0x3e800000,0x0004003b,0x0000001f,
    0x0000003e,0x00000001,0x0004002b,0x0000000e,0x00000040,0x00000007,0x0004002b,0x00000006,
    0x00000044,0x3f000000,0x0004003b,0x0000001f,0x0000004f,0x00000001,0x0004002b,0x0000000e,
    0x00000051,0x000003e8,0x00040020,0x00000053,0x00000007,0x00000006,0x0004002b,0x0000000e,
    0x00000059,0x0000014d,0x0004002b,0x00000006,0x00000061,0x3f400000,0x0004002b,0x00000008,
    0x00000065,0x00000002,0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,
    0x00000005,0x0004003b,0x00000053,0x00000054,0x00000007,0x0004003b,0x00000053,0x0000005b,
    0x00000007,0x0004003d,0x00000010,0x00000013,0x00000012,0x00050051,0x00000006,0x00000016,
    0x00000013,0x00000000,0x00050051,0x00000006,0x00000017,0x00000013,0x00000001,0x00070050,
    0x00000007,0x00000018,0x00000016,0x00000017,0x00000014,0x00000015,0x00050041,0x00000019,
    0x0000001a,0x0000000d,0x0000000f,0x0003003e,0x0000001a,0x00000018,0x0004003d,0x00000007,
    0x0000001e,0x0000001d,0x0003003e,0x0000001b,0x0000001e,0x0004003d,0x0000000e,0x00000021,
    0x00000020,0x000500ab,0x00000023,0x00000024,0x00000021,0x00000022,0x000300f7,0x00000026,
    0x00000000,0x000400fa,0x00000024,0x00000025,0x00000026,0x000200f8,0x00000025,0x00050041,
    0x00000028,0x00000029,0x0000001b,0x00000027,0x0003003e,0x00000029,0x00000014,0x000200f9,
    0x00000026,0x000200f8,0x00000026,0x0004003d,0x0000000e,0x0000002a,0x00000020,0x000500ab,
    0x00000023,0x0000002c,0x0000002a,0x0000002b,0x000300f7,0x0000002e,0x00000000,0x000400fa,
    0x0000002c,0x0000002d,0x0000002e,0x000200f8,0x0000002d,0x0004003d,0x0000000e,0x0000002f,
    0x00000020,0x000500ab,0x00000023,0x00000030,0x0000002f,0x00000022,0x000200f9,0x0000002e,
    0x000200f8,0x0000002e,0x000700f5,0x00000023,0x00000031,0x0000002c,0x00000026,0x00000030,
    0x0000002d,0x000300f7,0x00000033,0x00000000,0x000400fa,0x00000031,0x00000032,0x00000033,
    0x000200f8,0x00000032,0x00050041,0x00000028,0x00000034,0x0000001b,0x00000009,0x0003003e,
    0x00000034,0x00000014,0x000200f9,0x00000033,0x000200f8,0x00000033,0x0004003d,0x0000000e,
    0x00000035,0x00000020,0x000500aa,0x00000023,0x00000036,0x00000035,0x00000022,0x000300f7,
    0x00000038,0x00000000,0x000400fa,0x00000036,0x00000037,0x00000038,0x000200f8,0x00000037,
    0x00050041,0x00000028,0x0000003a,0x0000001b,0x00000009,0x0004003d,0x00000006,0x0000003b,
    0x0000003a,0x00050085,0x00000006,0x0000003c,0x0000003b,0x00000039,0x00050041,0x00000028,
    0x0000003d,0x0000001b,0x00000009,0x0003003e,0x0000003d,0x0000003c,0x000200f9,0x00000038,
    0x000200f8,0x00000038,0x0004003d,0x0000000e,0x0000003f,0x0000003e,0x000500aa,0x00000023,
    0x00000041,0x0000003f,0x00000040,0x000300f7,0x00000043,0x00000000,0x000400fa,0x00000041,
    0x00000042,0x00000049,0x000200f8,0x00000042,0x00050041,0x00000028,0x00000045,0x0000001b,
    0x00000009,0x0004003d,0x00000006,0x00000046,0x00000045,0x00050085,0x00000006,0x00000047,
    0x00000046,0x00000044,0x00050041,0x00000028,0x00000048,0x0000001b,0x00000009,0x0003003e,
    0x00000048,0x00000047,0x000200f9,0x00000043,0x000200f8,0x00000049,0x0004003d,0x0000000e,
    0x0000004a,0x0000003e,0x000500ab,0x00000023,0x0000004b,0x0000004a,0x0000000f,0x000300f7,
    0x0000004d,0x00000000,0x000400fa,0x0000004b,0x0000004c,0x0000004d,0x000200f8,0x0000004c,
    0x00050041,0x00000028,0x0000004e,0x0000001b,0x00000009,0x0003003e,0x0000004e,0x00000014,
    0x000200f9,0x0000004d,0x000200f8,0x0000004d,0x000200f9,0x00000043,0x000200f8,0x00000043,
    0x0004003d,0x0000000e,0x00000050,0x0000004f,0x000500aa,0x00000023,0x00000052,0x00000050,
    0x00000051,0x000300f7,0x00000056,0x00000000,0x000400fa,0x00000052,0x00000055,0x00000057,
    0x000200f8,0x00000055,0x0003003e,0x00000054,0x00000039,0x000200f9,0x00000056,0x000200f8,
    0x00000057,0x0004003d,0x0000000e,0x00000058,0x0000004f,0x000500aa,0x00000023,0x0000005a,
    0x00000058,0x00000059,0x000300f7,0x0000005d,0x00000000,0x000400fa,0x0000005a,0x0000005c,
    0x0000005e,0x000200f8,0x0000005c,0x0003003e,0x0000005b,0x00000044,0x000200f9,0x0000005d,
    0x000200f8,0x0000005e,0x0004003d,0x0000000e,0x0000005f,0x0000004f,0x000500aa,0x00000023,
    0x00000060,0x0000005f,0x0000000f,0x000600a9,0x00000006,0x00000062,0x00000060,0x00000061,
    0x00000015,0x0003003e,0x0000005b,0x00000062,0x000200f9,0x0000005d,0x000200f8,0x0000005d,
    0x0004003d,0x00000006,0x00000063,0x0000005b,0x0003003e,0x00000054,0x00000063,0x000200f9,
    0x00000056,0x000200f8,0x00000056,0x0004003d,0x00000006,0x00000064,0x00000054,0x00050041,
    0x00000028,0x00000066,0x0000001b,0x00000065,0x0003003e,0x00000066,0x00000064,0x000100fd,
    0x00010038,
};
// glslangValidator -V --target-env vulkan1.0 -g0 -S frag
// #version 450
// layout(push_constant) uniform Constants { vec4 tint; } pc;
// layout(location=0) in vec4 vertex;
// layout(location=0) out vec4 color;
// void main() {
//     color=vertex*pc.tint;
// }
constexpr uint32_t frag_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000016,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0007000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00000009,0x0000000b,0x00030010,
    0x00000004,0x00000007,0x00040047,0x00000009,0x0000001e,0x00000000,0x00040047,0x0000000b,
    0x0000001e,0x00000000,0x00030047,0x0000000d,0x00000002,0x00050048,0x0000000d,0x00000000,
    0x00000023,0x00000000,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,
    0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,0x00000004,0x00040020,0x00000008,
    0x00000003,0x00000007,0x0004003b,0x00000008,0x00000009,0x00000003,0x00040020,0x0000000a,
    0x00000001,0x00000007,0x0004003b,0x0000000a,0x0000000b,0x00000001,0x0003001e,0x0000000d,
    0x00000007,0x00040020,0x0000000e,0x00000009,0x0000000d,0x0004003b,0x0000000e,0x0000000f,
    0x00000009,0x00040015,0x00000010,0x00000020,0x00000001,0x0004002b,0x00000010,0x00000011,
    0x00000000,0x00040020,0x00000012,0x00000009,0x00000007,0x00050036,0x00000002,0x00000004,
    0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003d,0x00000007,0x0000000c,0x0000000b,
    0x00050041,0x00000012,0x00000013,0x0000000f,0x00000011,0x0004003d,0x00000007,0x00000014,
    0x00000013,0x00050085,0x00000007,0x00000015,0x0000000c,0x00000014,0x0003003e,0x00000009,
    0x00000015,0x000100fd,0x00010038,
};
    constexpr unsigned w=64,h=64,bytes=w*h*4;
    struct Vertex {float x,y; uint32_t color;};
    struct Payload {
        Vertex vertices[4];
        uint32_t indices[3];
    };
    Payload payload{{{0,0,0},{-1,-1,0xffffffffu},{3,-1,0xffffffffu},{-1,3,0xffffffffu}},{2,3,4}};
    VkBuffer input{},output{},args{};
    VkDeviceMemory inMemory{},outMemory{},imgMemory{},argMemory{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=sizeof(payload);
    bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&input));
    VkMemoryRequirements req{};vkGetBufferMemoryRequirements(device,input,&req);
    EXPECT(allocate(req,0,inMemory));
    OK(vkBindBufferMemory(device,input,inMemory,0));
    bi.size=argSize;bi.usage=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&args));
    vkGetBufferMemoryRequirements(device,args,&req);
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,argMemory));
    OK(vkBindBufferMemory(device,args,argMemory,0));
    void* mappedArgs{};
    OK(vkMapMemory(device,argMemory,0,VK_WHOLE_SIZE,0,&mappedArgs));
    std::memset(mappedArgs,0,argSize);
    auto* address=static_cast<uint8_t*>(mappedArgs);
    bi.size=bytes;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&output));
    vkGetBufferMemoryRequirements(device,output,&req);
    EXPECT(allocate(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,outMemory));
    OK(vkBindBufferMemory(device,output,outMemory,0));
    VkImage image{};
    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    im.imageType=VK_IMAGE_TYPE_2D;im.format=format;im.extent={w,h,1};im.mipLevels=1;
    im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
    im.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    OK(vkCreateImage(device,&im,nullptr,&image));
    vkGetImageMemoryRequirements(device,image,&req);
    EXPECT(allocate(req,0,imgMemory));
    OK(vkBindImageMemory(device,image,imgMemory,0));
    VkImageView view{};
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image=image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    OK(vkCreateImageView(device,&vi,nullptr,&view));
    VkRenderPass pass{};
    VkAttachmentDescription attachment{0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    VkAttachmentReference reference{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount=1;sub.pColorAttachments=&reference;
    constexpr auto colorStage=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr auto colorWrite=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkSubpassDependency dependencies[]={
        {VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,colorStage,0,colorWrite,0},
        {0,VK_SUBPASS_EXTERNAL,colorStage,VK_PIPELINE_STAGE_TRANSFER_BIT,colorWrite,VK_ACCESS_TRANSFER_READ_BIT,0},
    };
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount=1;rp.pAttachments=&attachment;
    rp.subpassCount=1;rp.pSubpasses=&sub;
    rp.dependencyCount=2;rp.pDependencies=dependencies;
    OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
    VkExtent2D granularity{};vkGetRenderAreaGranularity(device,pass,&granularity);
    EXPECT(granularity.width && granularity.height);
    VkFramebuffer fb{};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass=pass;fi.attachmentCount=1;fi.pAttachments=&view;fi.width=w;fi.height=h;fi.layers=1;
    OK(vkCreateFramebuffer(device,&fi,nullptr,&fb));
    VkShaderModule vert{},frag{};
    VkShaderModuleCreateInfo mod{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mod.codeSize=sizeof(vert_shader);mod.pCode=vert_shader;
    OK(vkCreateShaderModule(device,&mod,nullptr,&vert));
    mod.codeSize=sizeof(frag_shader);mod.pCode=frag_shader;
    OK(vkCreateShaderModule(device,&mod,nullptr,&frag));
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount=1;layoutInfo.pPushConstantRanges=&range;
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device,&layoutInfo,nullptr,&layout));
    VkPipelineShaderStageCreateInfo stages[]={
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vert,"main",nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,frag,"main",nullptr},
    };
    const VkVertexInputBindingDescription binding{0,sizeof(Vertex),VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[]={{0,0,VK_FORMAT_R32G32_SFLOAT,0},{1,0,format,8}};
    VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertices.vertexBindingDescriptionCount=1;vertices.pVertexBindingDescriptions=&binding;
    vertices.vertexAttributeDescriptionCount=2;vertices.pVertexAttributeDescriptions=attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    views.viewportCount=1;views.scissorCount=1; // ignored pointers stay null
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth=1;raster.depthBiasEnable=VK_TRUE;
    const VkSampleMask mask=1;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;samples.pSampleMask=&mask;
    VkPipelineColorBlendAttachmentState blendAttachment{VK_TRUE,VK_BLEND_FACTOR_CONSTANT_COLOR,VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        VK_BLEND_OP_ADD,VK_BLEND_FACTOR_ONE,VK_BLEND_FACTOR_ZERO,VK_BLEND_OP_ADD,0xf};
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount=1;blend.pAttachments=&blendAttachment;
    const VkDynamicState modes[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_LINE_WIDTH,
        VK_DYNAMIC_STATE_DEPTH_BIAS,VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount=5;dynamic.pDynamicStates=modes;
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.stageCount=2;pi.pStages=stages;pi.layout=layout;pi.renderPass=pass;
    pi.pVertexInputState=&vertices;pi.pInputAssemblyState=&assembly;pi.pViewportState=&views;
    pi.pRasterizationState=&raster;pi.pMultisampleState=&samples;pi.pColorBlendState=&blend;pi.pDynamicState=&dynamic;
    VkGraphicsPipelineCreateInfo infos[]{pi,pi};
    VkPipeline pipelines[2]{};
    OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,2,infos,nullptr,pipelines));
    EXPECT(pipelines[0] && pipelines[1]);
    vkDestroyShaderModule(device,vert,nullptr);vkDestroyShaderModule(device,frag,nullptr);
    vkDestroyPipeline(device,pipelines[1],nullptr);
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&cp,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd,&begin));
    vkCmdUpdateBuffer(cmd,input,0,sizeof(payload),&payload);
    std::memset(&payload,0,sizeof(payload));
    VkMemoryBarrier dependency{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    dependency.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    dependency.dstAccessMask=VK_ACCESS_INDEX_READ_BIT|VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                         0,1,&dependency,0,nullptr,0,nullptr);
    VkClearValue bg{};bg.color.float32[2]=1;bg.color.float32[3]=1;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass=pass;render.framebuffer=fb;render.renderArea.extent={w,h};render.clearValueCount=1;render.pClearValues=&bg;
    vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[0]);
    VkDeviceSize offset=0;
    vkCmdBindVertexBuffers(cmd,0,1,&input,&offset);
    vkCmdBindIndexBuffer(cmd,input,offsetof(Payload,indices),VK_INDEX_TYPE_UINT32);
    VkViewport viewport{0,0,w,h,0,1};VkRect2D rect{{0,0},{32,h}};
    vkCmdSetViewport(cmd,0,1,&viewport);
    vkCmdSetScissor(cmd,0,1,&rect);
    vkCmdSetLineWidth(cmd,1);
    vkCmdSetDepthBias(cmd,0,0,0);
    float constants[]{0.5f,0.5f,0.5f,0.5f};
    vkCmdSetBlendConstants(cmd,constants);
    std::memset(constants,0,sizeof(constants));
    float tint[]{1,1,1,1};
    vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(tint),tint);
    if(counted)drawCount(cmd,args,start,args,4,draws,stride);
    else vkCmdDrawIndirect(cmd,args,start,draws,stride);
    rect={{32,0},{16,h}};
    vkCmdSetScissor(cmd,0,1,&rect);
    tint[0]=0;tint[1]=1;
    vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(tint),tint);
    std::memset(tint,0,sizeof(tint));
    if(counted)indexedCount(cmd,args,indexStart,args,28,draws,sizeof(VkDrawIndexedIndirectCommand));
    else vkCmdDrawIndexedIndirect(cmd,args,indexStart,draws,sizeof(VkDrawIndexedIndirectCommand));
    VkClearAttachment clear{VK_IMAGE_ASPECT_COLOR_BIT,0,{}};
    clear.clearValue.color.float32[0]=1;clear.clearValue.color.float32[3]=1;
    VkClearRect patch{{{27,26},{10,12}},0,1};
    vkCmdClearAttachments(cmd,1,&clear,1,&patch);
    patch={};
    vkCmdEndRenderPass(cmd);
    VkBufferImageCopy copy{};
    copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={w,h,1};
    vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,output,1,&copy);
    dependency.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&dependency,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    unsigned bad=0;
    for(unsigned round=0;round<2;++round) {
        const auto slot=round?draws/3:draws-1;
        const uint32_t first=support.drawIndirectFirstInstance&&!round?7:0;
        if(counted) {
            // Both counts sit in the mapped prefix, outside the strided
            // argument ranges. Resubmit the same recorded commands. The
            // earlier high slot must stay invisible as the counts shrink.
            const uint32_t visible=slot+1;
            std::memcpy(address+4,&visible,sizeof(visible));
            std::memcpy(address+28,&visible,sizeof(visible));
        }
        VkDrawIndirectCommand draw{3,1,1,first};
        VkDrawIndexedIndirectCommand indexed{3,1,0,-1,first};
        std::memcpy(address+start+slot*stride,&draw,sizeof(draw));
        std::memcpy(address+indexStart+slot*sizeof(indexed),&indexed,sizeof(indexed));
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        void* data{};
        OK(vkMapMemory(device,outMemory,0,bytes,0,&data));
        for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x){
            const auto* pixel=static_cast<const unsigned char*>(data)+4*(y*w+x);
            bool red=x>=27&&x<37&&y>=26&&y<38;
            int r=red?255:x<32?128:0;
            int g=red?0:x<32?(first?16:32):x<48?(first?64:128):0;
            int b=red?0:x<48?(slot==1000?159:slot==333?191:223):255;
            if(std::abs(pixel[0]-r)>1||std::abs(pixel[1]-g)>1||std::abs(pixel[2]-b)>1||pixel[3]!=255){
                if(!bad)std::printf("First mismatch at %u,%u: %u %u %u %u, expected %d %d %d 255\n",x,y,pixel[0],pixel[1],pixel[2],pixel[3],r,g,b);
                ++bad;
            }
        }
        vkUnmapMemory(device,outMemory);
        if(counted)continue;
        std::memset(address+start+slot*stride,0,sizeof(draw));
        std::memset(address+indexStart+slot*sizeof(indexed),0,sizeof(indexed));
    }
    vkUnmapMemory(device,argMemory);
    vkDestroyBuffer(device,args,nullptr);
    vkFreeMemory(device,argMemory,nullptr);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipeline(device,pipelines[0],nullptr);vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyImageView(device,view,nullptr);vkDestroyImage(device,image,nullptr);
    vkDestroyBuffer(device,input,nullptr);vkDestroyBuffer(device,output,nullptr);
    vkFreeMemory(device,imgMemory,nullptr);vkFreeMemory(device,inMemory,nullptr);vkFreeMemory(device,outMemory,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("DrawParams %u pixels, %u mismatches, granularity %ux%u, DrawID, signed BaseVertex and BaseInstance\n",
                2*w*h,bad,granularity.width,granularity.height);
    EXPECT(!bad);
    return 0;
}
