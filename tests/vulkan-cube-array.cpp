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
#include <array>
#include <algorithm>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

int main(int argc, char** argv) {
    const bool usePush = argc == 2 && !std::strcmp(argv[1], "push");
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
    const char* p2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    if (usePush) {
        ci.enabledExtensionCount = 1;
        ci.ppEnabledExtensionNames = &p2;
    }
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
    const char* pushExt = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    if (usePush) {
        di.enabledExtensionCount = 1;
        di.ppEnabledExtensionNames = &pushExt;
    }
    VkDevice device{};
    LOAD(vkGetPhysicalDeviceFeatures);
    VkPhysicalDeviceFeatures available{},enable{};
    vkGetPhysicalDeviceFeatures(pd,&available);
    std::printf("CubeArray GPU %s supported=%u indexing=%u layers=%u stage=%u set=%u\n",gpu.deviceName,
                available.imageCubeArray,available.shaderSampledImageArrayDynamicIndexing,
                gpu.limits.maxImageArrayLayers,gpu.limits.maxPerStageDescriptorSampledImages,
                gpu.limits.maxDescriptorSetSampledImages);
    enable.imageCubeArray=VK_TRUE;
    di.pEnabledFeatures=&enable;
    if(!available.imageCubeArray) {
        EXPECT(vkCreateDevice(pd,&di,nullptr,&device)==VK_ERROR_FEATURE_NOT_PRESENT);
        vkDestroyInstance(instance,nullptr);
        std::printf("CubeArray unsupported device rejected\n");
        return 0;
    }
    EXPECT(available.shaderSampledImageArrayDynamicIndexing);
    enable.shaderSampledImageArrayDynamicIndexing=VK_TRUE;
    constexpr auto cubeUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    VkFormat depth=VK_FORMAT_UNDEFINED;
    for(auto fmt:{VK_FORMAT_D16_UNORM,VK_FORMAT_D32_SFLOAT,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkImageFormatProperties info{};
        if(vkGetPhysicalDeviceImageFormatProperties(pd,fmt,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,cubeUsage,
            VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,&info)==VK_SUCCESS && info.maxArrayLayers>=30 && info.maxMipLevels>=3) {
            depth=fmt;
            break;
        }
    }
    EXPECT(depth!=VK_FORMAT_UNDEFINED);
    std::printf("Cube shadow GPU %s depth format %d\n",gpu.deviceName,int(depth));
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
    DEVICE(vkCmdDraw);DEVICE(vkCmdSetViewport);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);
    DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);
    DEVICE(vkAllocateDescriptorSets);DEVICE(vkUpdateDescriptorSets);DEVICE(vkCmdBindDescriptorSets);
    DEVICE(vkCreateSampler);DEVICE(vkDestroySampler);DEVICE(vkCmdClearDepthStencilImage);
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
//     const vec2 positions[3]=vec2[3](vec2(-1,-1),vec2(3,-1),vec2(-1,3));
//     gl_Position=vec4(positions[gl_VertexIndex],0,1);
// }
constexpr uint32_t vert_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000028,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0007000f,0x00000000,0x00000004,0x6e69616d,0x00000000,0x0000000d,0x0000001a,0x00030047,
    0x0000000b,0x00000002,0x00050048,0x0000000b,0x00000000,0x0000000b,0x00000000,0x00050048,
    0x0000000b,0x00000001,0x0000000b,0x00000001,0x00050048,0x0000000b,0x00000002,0x0000000b,
    0x00000003,0x00050048,0x0000000b,0x00000003,0x0000000b,0x00000004,0x00040047,0x0000001a,
    0x0000000b,0x0000002a,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,
    0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,0x00000004,0x00040015,0x00000008,
    0x00000020,0x00000000,0x0004002b,0x00000008,0x00000009,0x00000001,0x0004001c,0x0000000a,
    0x00000006,0x00000009,0x0006001e,0x0000000b,0x00000007,0x00000006,0x0000000a,0x0000000a,
    0x00040020,0x0000000c,0x00000003,0x0000000b,0x0004003b,0x0000000c,0x0000000d,0x00000003,
    0x00040015,0x0000000e,0x00000020,0x00000001,0x0004002b,0x0000000e,0x0000000f,0x00000000,
    0x00040017,0x00000010,0x00000006,0x00000002,0x0004002b,0x00000008,0x00000011,0x00000003,
    0x0004001c,0x00000012,0x00000010,0x00000011,0x0004002b,0x00000006,0x00000013,0xbf800000,
    0x0005002c,0x00000010,0x00000014,0x00000013,0x00000013,0x0004002b,0x00000006,0x00000015,
    0x40400000,0x0005002c,0x00000010,0x00000016,0x00000015,0x00000013,0x0005002c,0x00000010,
    0x00000017,0x00000013,0x00000015,0x0006002c,0x00000012,0x00000018,0x00000014,0x00000016,
    0x00000017,0x00040020,0x00000019,0x00000001,0x0000000e,0x0004003b,0x00000019,0x0000001a,
    0x00000001,0x00040020,0x0000001c,0x00000007,0x00000012,0x00040020,0x0000001e,0x00000007,
    0x00000010,0x0004002b,0x00000006,0x00000021,0x00000000,0x0004002b,0x00000006,0x00000022,
    0x3f800000,0x00040020,0x00000026,0x00000003,0x00000007,0x00050036,0x00000002,0x00000004,
    0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x0000001c,0x0000001d,0x00000007,
    0x0004003d,0x0000000e,0x0000001b,0x0000001a,0x0003003e,0x0000001d,0x00000018,0x00050041,
    0x0000001e,0x0000001f,0x0000001d,0x0000001b,0x0004003d,0x00000010,0x00000020,0x0000001f,
    0x00050051,0x00000006,0x00000023,0x00000020,0x00000000,0x00050051,0x00000006,0x00000024,
    0x00000020,0x00000001,0x00070050,0x00000007,0x00000025,0x00000023,0x00000024,0x00000021,
    0x00000022,0x00050041,0x00000026,0x00000027,0x0000000d,0x0000000f,0x0003003e,0x00000027,
    0x00000025,0x000100fd,0x00010038,
};
// glslangValidator -V --target-env vulkan1.0 -g0 -S frag
// #version 450
// layout(set=0,binding=1) uniform samplerCubeArrayShadow shadow[2];
// layout(set=1,binding=1) uniform samplerCubeArrayShadow otherShadow[2];
// layout(set=1,binding=4) uniform textureCubeArray separateTexture;
// layout(set=0,binding=7) uniform samplerShadow separateSampler;
// layout(set=0,binding=9) uniform samplerCubeArray plain;
// layout(push_constant) uniform Input { int pick; int mode; } pc;
// layout(location=0) out vec4 color;
// float inner(samplerCubeArrayShadow tex,vec4 p,float cmp) { return texture(tex,p,cmp); }
// float outer(samplerCubeArrayShadow tex,vec4 p,float cmp) { return inner(tex,p,cmp); }
// float separate(textureCubeArray tex,samplerShadow smp,vec4 p,float cmp,vec3 grad) {
//     return textureGrad(samplerCubeArrayShadow(tex,smp),p,cmp,vec3(0),grad);
// }
// void main() {
//     const vec3 dirs[6]=vec3[6](vec3(1,.1,0),vec3(-1,.1,0),vec3(0,1,.1),
//                                vec3(0,-1,.1),vec3(.1,0,1),vec3(.1,0,-1));
//     const vec3 edges[6]=vec3[6](vec3(1,0,-1),vec3(1,0,1),vec3(-1,0,1),
//                                 vec3(-1,0,-1),vec3(0,1,1),vec3(0,-1,-1));
//     const float indices[8]=float[8](-.9,0.0,.5,.9,1.49,1.5,2.0,3.5);
//     int x=int(gl_FragCoord.x);
//     vec3 dir=pc.mode==2?edges[(x/8)%6]:dirs[(x/8)%6];
//     vec3 tangent=abs(dir.x)>0.9?vec3(0,1,0):(abs(dir.y)>0.9?vec3(0,0,1):vec3(1,0,0));
//     vec3 grad=pc.mode==1?0.5*tangent:vec3(0);
//     dir+=grad*((int(gl_FragCoord.y)&1)!=0?0.5:-0.5);
//     float layer=indices[x%8];
//     float ref=(floor(gl_FragCoord.y/4.0)+0.5)/16.0;
//     vec4 position=vec4(dir,layer);
//     float a=0.75*outer(shadow[pc.pick],position,ref)+0.25*outer(otherShadow[pc.pick],position,ref);
//     float b=separate(separateTexture,separateSampler,position,1.0-ref,grad);
//     float c=dot(textureGather(shadow[pc.pick],position,ref),vec4(0.25));
//     float d=textureLod(plain,vec4(1,.1,0,layer),0).r;
//     color=vec4(a,b,c,textureSize(shadow[pc.pick],0).z==3?d:0.5);
// }
constexpr uint32_t frag_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000113,0x00000000,0x00020011,0x00000001,0x00020011,
    0x0000002d,0x00020011,0x00000032,0x0006000b,0x00000001,0x4c534c47,0x6474732e,0x3035342e,
    0x00000000,0x0003000e,0x00000000,0x00000001,0x0007000f,0x00000004,0x00000004,0x6e69616d,
    0x00000000,0x00000042,0x00000102,0x00030010,0x00000004,0x00000007,0x00040047,0x00000042,
    0x0000000b,0x0000000f,0x00030047,0x0000004a,0x00000002,0x00050048,0x0000004a,0x00000000,
    0x00000023,0x00000000,0x00050048,0x0000004a,0x00000001,0x00000023,0x00000004,0x00040047,
    0x000000cd,0x00000021,0x00000001,0x00040047,0x000000cd,0x00000022,0x00000000,0x00040047,
    0x000000d8,0x00000021,0x00000001,0x00040047,0x000000d8,0x00000022,0x00000001,0x00040047,
    0x000000e4,0x00000021,0x00000004,0x00040047,0x000000e4,0x00000022,0x00000001,0x00040047,
    0x000000e5,0x00000021,0x00000007,0x00040047,0x000000e5,0x00000022,0x00000000,0x00040047,
    0x000000fb,0x00000021,0x00000009,0x00040047,0x000000fb,0x00000022,0x00000000,0x00040047,
    0x00000102,0x0000001e,0x00000000,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,
    0x00030016,0x00000006,0x00000020,0x00090019,0x00000007,0x00000006,0x00000003,0x00000001,
    0x00000001,0x00000000,0x00000001,0x00000000,0x0003001b,0x00000008,0x00000007,0x00040020,
    0x00000009,0x00000000,0x00000008,0x00040017,0x0000000a,0x00000006,0x00000004,0x00040020,
    0x0000000b,0x00000007,0x0000000a,0x00040020,0x0000000c,0x00000007,0x00000006,0x00060021,
    0x0000000d,0x00000006,0x00000009,0x0000000b,0x0000000c,0x00090019,0x00000018,0x00000006,
    0x00000003,0x00000000,0x00000001,0x00000000,0x00000001,0x00000000,0x00040020,0x00000019,
    0x00000000,0x00000018,0x0002001a,0x0000001a,0x00040020,0x0000001b,0x00000000,0x0000001a,
    0x00040017,0x0000001c,0x00000006,0x00000003,0x00040020,0x0000001d,0x00000007,0x0000001c,
    0x00080021,0x0000001e,0x00000006,0x00000019,0x0000001b,0x0000000b,0x0000000c,0x0000001d,
    0x0004002b,0x00000006,0x00000038,0x00000000,0x0006002c,0x0000001c,0x00000039,0x00000038,
    0x00000038,0x00000038,0x00040015,0x0000003e,0x00000020,0x00000001,0x00040020,0x0000003f,
    0x00000007,0x0000003e,0x00040020,0x00000041,0x00000001,0x0000000a,0x0004003b,0x00000041,
    0x00000042,0x00000001,0x00040015,0x00000043,0x00000020,0x00000000,0x0004002b,0x00000043,
    0x00000044,0x00000000,0x00040020,0x00000045,0x00000001,0x00000006,0x0004001e,0x0000004a,
    0x0000003e,0x0000003e,0x00040020,0x0000004b,0x00000009,0x0000004a,0x0004003b,0x0000004b,
    0x0000004c,0x00000009,0x0004002b,0x0000003e,0x0000004d,0x00000001,0x00040020,0x0000004e,
    0x00000009,0x0000003e,0x0004002b,0x0000003e,0x00000051,0x00000002,0x00020014,0x00000052,
    0x0004002b,0x00000043,0x00000057,0x00000006,0x0004001c,0x00000058,0x0000001c,0x00000057,
    0x0004002b,0x00000006,0x00000059,0x3f800000,0x0004002b,0x00000006,0x0000005a,0xbf800000,
    0x0006002c,0x0000001c,0x0000005b,0x00000059,0x00000038,0x0000005a,0x0006002c,0x0000001c,
    0x0000005c,0x00000059,0x00000038,0x00000059,0x0006002c,0x0000001c,0x0000005d,0x0000005a,
    0x00000038,0x00000059,0x0006002c,0x0000001c,0x0000005e,0x0000005a,0x00000038,0x0000005a,
    0x0006002c,0x0000001c,0x0000005f,0x00000038,0x00000059,0x00000059,0x0006002c,0x0000001c,
    0x00000060,0x00000038,0x0000005a,0x0000005a,0x0009002c,0x00000058,0x00000061,0x0000005b,
    0x0000005c,0x0000005d,0x0000005e,0x0000005f,0x00000060,0x0004002b,0x0000003e,0x00000063,
    0x00000008,0x0004002b,0x0000003e,0x00000065,0x00000006,0x00040020,0x00000067,0x00000007,
    0x00000058,0x0004002b,0x00000006,0x0000006c,0x3dcccccd,0x0006002c,0x0000001c,0x0000006d,
    0x00000059,0x0000006c,0x00000038,0x0006002c,0x0000001c,0x0000006e,0x0000005a,0x0000006c,
    0x00000038,0x0006002c,0x0000001c,0x0000006f,0x00000038,0x00000059,0x0000006c,0x0006002c,
    0x0000001c,0x00000070,0x00000038,0x0000005a,0x0000006c,0x0006002c,0x0000001c,0x00000071,
    0x0000006c,0x00000038,0x00000059,0x0006002c,0x0000001c,0x00000072,0x0000006c,0x00000038,
    0x0000005a,0x0009002c,0x00000058,0x00000073,0x0000006d,0x0000006e,0x0000006f,0x00000070,
    0x00000071,0x00000072,0x0004002b,0x00000006,0x0000007f,0x3f666666,0x0006002c,0x0000001c,
    0x00000084,0x00000038,0x00000059,0x00000038,0x0004002b,0x00000043,0x00000086,0x00000001,
    0x0006002c,0x0000001c,0x0000008b,0x00000038,0x00000038,0x00000059,0x0006002c,0x0000001c,
    0x0000008c,0x00000059,0x00000038,0x00000038,0x00040017,0x0000008d,0x00000052,0x00000003,
    0x0004002b,0x00000006,0x00000098,0x3f000000,0x0004002b,0x0000003e,0x000000a2,0x00000000,
    0x0004002b,0x00000006,0x000000a4,0xbf000000,0x0004002b,0x00000043,0x000000aa,0x00000008,
    0x0004001c,0x000000ab,0x00000006,0x000000aa,0x0004002b,0x00000006,0x000000ac,0xbf666666,
    0x0004002b,0x00000006,0x000000ad,0x3fbeb852,0x0004002b,0x00000006,0x000000ae,0x3fc00000,
    0x0004002b,0x00000006,0x000000af,0x40000000,0x0004002b,0x00000006,0x000000b0,0x40600000,
    0x000b002c,0x000000ab,0x000000b1,0x000000ac,0x00000038,0x00000098,0x0000007f,0x000000ad,
    0x000000ae,0x000000af,0x000000b0,0x00040020,0x000000b4,0x00000007,0x000000ab,0x0004002b,
    0x00000006,0x000000bb,0x40800000,0x0004002b,0x00000006,0x000000bf,0x41800000,0x0004002b,
    0x00000006,0x000000c9,0x3f400000,0x0004002b,0x00000043,0x000000ca,0x00000002,0x0004001c,
    0x000000cb,0x00000008,0x000000ca,0x00040020,0x000000cc,0x00000000,0x000000cb,0x0004003b,
    0x000000cc,0x000000cd,0x00000000,0x0004002b,0x00000006,0x000000d7,0x3e800000,0x0004003b,
    0x000000cc,0x000000d8,0x00000000,0x0004003b,0x00000019,0x000000e4,0x00000000,0x0004003b,
    0x0000001b,0x000000e5,0x00000000,0x0007002c,0x0000000a,0x000000f6,0x000000d7,0x000000d7,
    0x000000d7,0x000000d7,0x0003001b,0x000000f9,0x00000018,0x00040020,0x000000fa,0x00000000,
    0x000000f9,0x0004003b,0x000000fa,0x000000fb,0x00000000,0x00040020,0x00000101,0x00000003,
    0x0000000a,0x0004003b,0x00000101,0x00000102,0x00000003,0x00040017,0x0000010b,0x0000003e,
    0x00000003,0x0004002b,0x0000003e,0x0000010e,0x00000003,0x00050036,0x00000002,0x00000004,
    0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x0000003f,0x00000040,0x00000007,
    0x0004003b,0x0000001d,0x00000049,0x00000007,0x0004003b,0x0000001d,0x00000054,0x00000007,
    0x0004003b,0x00000067,0x00000068,0x00000007,0x0004003b,0x00000067,0x00000077,0x00000007,
    0x0004003b,0x0000001d,0x0000007b,0x00000007,0x0004003b,0x0000001d,0x00000081,0x00000007,
    0x0004003b,0x0000001d,0x00000091,0x00000007,0x0004003b,0x0000001d,0x00000095,0x00000007,
    0x0004003b,0x0000000c,0x000000a9,0x00000007,0x0004003b,0x000000b4,0x000000b5,0x00000007,
    0x0004003b,0x0000000c,0x000000b8,0x00000007,0x0004003b,0x0000000b,0x000000c1,0x00000007,
    0x0004003b,0x0000000c,0x000000c8,0x00000007,0x0004003b,0x0000000b,0x000000d1,0x00000007,
    0x0004003b,0x0000000c,0x000000d3,0x00000007,0x0004003b,0x0000000b,0x000000dc,0x00000007,
    0x0004003b,0x0000000c,0x000000de,0x00000007,0x0004003b,0x0000000c,0x000000e3,0x00000007,
    0x0004003b,0x0000000b,0x000000e8,0x00000007,0x0004003b,0x0000000c,0x000000ea,0x00000007,
    0x0004003b,0x0000001d,0x000000eb,0x00000007,0x0004003b,0x0000000c,0x000000ee,0x00000007,
    0x0004003b,0x0000000c,0x000000f8,0x00000007,0x00050041,0x00000045,0x00000046,0x00000042,
    0x00000044,0x0004003d,0x00000006,0x00000047,0x00000046,0x0004006e,0x0000003e,0x00000048,
    0x00000047,0x0003003e,0x00000040,0x00000048,0x00050041,0x0000004e,0x0000004f,0x0000004c,
    0x0000004d,0x0004003d,0x0000003e,0x00000050,0x0000004f,0x000500aa,0x00000052,0x00000053,
    0x00000050,0x00000051,0x000300f7,0x00000056,0x00000000,0x000400fa,0x00000053,0x00000055,
    0x0000006b,0x000200f8,0x00000055,0x0004003d,0x0000003e,0x00000062,0x00000040,0x00050087,
    0x0000003e,0x00000064,0x00000062,0x00000063,0x0005008b,0x0000003e,0x00000066,0x00000064,
    0x00000065,0x0003003e,0x00000068,0x00000061,0x00050041,0x0000001d,0x00000069,0x00000068,
    0x00000066,0x0004003d,0x0000001c,0x0000006a,0x00000069,0x0003003e,0x00000054,0x0000006a,
    0x000200f9,0x00000056,0x000200f8,0x0000006b,0x0004003d,0x0000003e,0x00000074,0x00000040,
    0x00050087,0x0000003e,0x00000075,0x00000074,0x00000063,0x0005008b,0x0000003e,0x00000076,
    0x00000075,0x00000065,0x0003003e,0x00000077,0x00000073,0x00050041,0x0000001d,0x00000078,
    0x00000077,0x00000076,0x0004003d,0x0000001c,0x00000079,0x00000078,0x0003003e,0x00000054,
    0x00000079,0x000200f9,0x00000056,0x000200f8,0x00000056,0x0004003d,0x0000001c,0x0000007a,
    0x00000054,0x0003003e,0x00000049,0x0000007a,0x00050041,0x0000000c,0x0000007c,0x00000049,
    0x00000044,0x0004003d,0x00000006,0x0000007d,0x0000007c,0x0006000c,0x00000006,0x0000007e,
    0x00000001,0x00000004,0x0000007d,0x000500ba,0x00000052,0x00000080,0x0000007e,0x0000007f,
    0x000300f7,0x00000083,0x00000000,0x000400fa,0x00000080,0x00000082,0x00000085,0x000200f8,
    0x00000082,0x0003003e,0x00000081,0x00000084,0x000200f9,0x00000083,0x000200f8,0x00000085,
    0x00050041,0x0000000c,0x00000087,0x00000049,0x00000086,0x0004003d,0x00000006,0x00000088,
    0x00000087,0x0006000c,0x00000006,0x00000089,0x00000001,0x00000004,0x00000088,0x000500ba,
    0x00000052,0x0000008a,0x00000089,0x0000007f,0x00060050,0x0000008d,0x0000008e,0x0000008a,
    0x0000008a,0x0000008a,0x000600a9,0x0000001c,0x0000008f,0x0000008e,0x0000008b,0x0000008c,
    0x0003003e,0x00000081,0x0000008f,0x000200f9,0x00000083,0x000200f8,0x00000083,0x0004003d,
    0x0000001c,0x00000090,0x00000081,0x0003003e,0x0000007b,0x00000090,0x00050041,0x0000004e,
    0x00000092,0x0000004c,0x0000004d,0x0004003d,0x0000003e,0x00000093,0x00000092,0x000500aa,
    0x00000052,0x00000094,0x00000093,0x0000004d,0x000300f7,0x00000097,0x00000000,0x000400fa,
    0x00000094,0x00000096,0x0000009b,0x000200f8,0x00000096,0x0004003d,0x0000001c,0x00000099,
    0x0000007b,0x0005008e,0x0000001c,0x0000009a,0x00000099,0x00000098,0x0003003e,0x00000095,
    0x0000009a,0x000200f9,0x00000097,0x000200f8,0x0000009b,0x0003003e,0x00000095,0x00000039,
    0x000200f9,0x00000097,0x000200f8,0x00000097,0x0004003d,0x0000001c,0x0000009c,0x00000095,
    0x0003003e,0x00000091,0x0000009c,0x0004003d,0x0000001c,0x0000009d,0x00000091,0x00050041,
    0x00000045,0x0000009e,0x00000042,0x00000086,0x0004003d,0x00000006,0x0000009f,0x0000009e,
    0x0004006e,0x0000003e,0x000000a0,0x0000009f,0x000500c7,0x0000003e,0x000000a1,0x000000a0,
    0x0000004d,0x000500ab,0x00000052,0x000000a3,0x000000a1,0x000000a2,0x000600a9,0x00000006,
    0x000000a5,0x000000a3,0x00000098,0x000000a4,0x0005008e,0x0000001c,0x000000a6,0x0000009d,
    0x000000a5,0x0004003d,0x0000001c,0x000000a7,0x00000049,0x00050081,0x0000001c,0x000000a8,
    0x000000a7,0x000000a6,0x0003003e,0x00000049,0x000000a8,0x0004003d,0x0000003e,0x000000b2,
    0x00000040,0x0005008b,0x0000003e,0x000000b3,0x000000b2,0x00000063,0x0003003e,0x000000b5,
    0x000000b1,0x00050041,0x0000000c,0x000000b6,0x000000b5,0x000000b3,0x0004003d,0x00000006,
    0x000000b7,0x000000b6,0x0003003e,0x000000a9,0x000000b7,0x00050041,0x00000045,0x000000b9,
    0x00000042,0x00000086,0x0004003d,0x00000006,0x000000ba,0x000000b9,0x00050088,0x00000006,
    0x000000bc,0x000000ba,0x000000bb,0x0006000c,0x00000006,0x000000bd,0x00000001,0x00000008,
    0x000000bc,0x00050081,0x00000006,0x000000be,0x000000bd,0x00000098,0x00050088,0x00000006,
    0x000000c0,0x000000be,0x000000bf,0x0003003e,0x000000b8,0x000000c0,0x0004003d,0x0000001c,
    0x000000c2,0x00000049,0x0004003d,0x00000006,0x000000c3,0x000000a9,0x00050051,0x00000006,
    0x000000c4,0x000000c2,0x00000000,0x00050051,0x00000006,0x000000c5,0x000000c2,0x00000001,
    0x00050051,0x00000006,0x000000c6,0x000000c2,0x00000002,0x00070050,0x0000000a,0x000000c7,
    0x000000c4,0x000000c5,0x000000c6,0x000000c3,0x0003003e,0x000000c1,0x000000c7,0x00050041,
    0x0000004e,0x000000ce,0x0000004c,0x000000a2,0x0004003d,0x0000003e,0x000000cf,0x000000ce,
    0x00050041,0x00000009,0x000000d0,0x000000cd,0x000000cf,0x0004003d,0x0000000a,0x000000d2,
    0x000000c1,0x0003003e,0x000000d1,0x000000d2,0x0004003d,0x00000006,0x000000d4,0x000000b8,
    0x0003003e,0x000000d3,0x000000d4,0x00070039,0x00000006,0x000000d5,0x00000016,0x000000d0,
    0x000000d1,0x000000d3,0x00050085,0x00000006,0x000000d6,0x000000c9,0x000000d5,0x00050041,
    0x0000004e,0x000000d9,0x0000004c,0x000000a2,0x0004003d,0x0000003e,0x000000da,0x000000d9,
    0x00050041,0x00000009,0x000000db,0x000000d8,0x000000da,0x0004003d,0x0000000a,0x000000dd,
    0x000000c1,0x0003003e,0x000000dc,0x000000dd,0x0004003d,0x00000006,0x000000df,0x000000b8,
    0x0003003e,0x000000de,0x000000df,0x00070039,0x00000006,0x000000e0,0x00000016,0x000000db,
    0x000000dc,0x000000de,0x00050085,0x00000006,0x000000e1,0x000000d7,0x000000e0,0x00050081,
    0x00000006,0x000000e2,0x000000d6,0x000000e1,0x0003003e,0x000000c8,0x000000e2,0x0004003d,
    0x00000006,0x000000e6,0x000000b8,0x00050083,0x00000006,0x000000e7,0x00000059,0x000000e6,
    0x0004003d,0x0000000a,0x000000e9,0x000000c1,0x0003003e,0x000000e8,0x000000e9,0x0003003e,
    0x000000ea,0x000000e7,0x0004003d,0x0000001c,0x000000ec,0x00000091,0x0003003e,0x000000eb,
    0x000000ec,0x00090039,0x00000006,0x000000ed,0x00000024,0x000000e4,0x000000e5,0x000000e8,
    0x000000ea,0x000000eb,0x0003003e,0x000000e3,0x000000ed,0x00050041,0x0000004e,0x000000ef,
    0x0000004c,0x000000a2,0x0004003d,0x0000003e,0x000000f0,0x000000ef,0x00050041,0x00000009,
    0x000000f1,0x000000cd,0x000000f0,0x0004003d,0x00000008,0x000000f2,0x000000f1,0x0004003d,
    0x0000000a,0x000000f3,0x000000c1,0x0004003d,0x00000006,0x000000f4,0x000000b8,0x00060061,
    0x0000000a,0x000000f5,0x000000f2,0x000000f3,0x000000f4,0x00050094,0x00000006,0x000000f7,
    0x000000f5,0x000000f6,0x0003003e,0x000000ee,0x000000f7,0x0004003d,0x000000f9,0x000000fc,
    0x000000fb,0x0004003d,0x00000006,0x000000fd,0x000000a9,0x00070050,0x0000000a,0x000000fe,
    0x00000059,0x0000006c,0x00000038,0x000000fd,0x00070058,0x0000000a,0x000000ff,0x000000fc,
    0x000000fe,0x00000002,0x00000038,0x00050051,0x00000006,0x00000100,0x000000ff,0x00000000,
    0x0003003e,0x000000f8,0x00000100,0x0004003d,0x00000006,0x00000103,0x000000c8,0x0004003d,
    0x00000006,0x00000104,0x000000e3,0x0004003d,0x00000006,0x00000105,0x000000ee,0x00050041,
    0x0000004e,0x00000106,0x0000004c,0x000000a2,0x0004003d,0x0000003e,0x00000107,0x00000106,
    0x00050041,0x00000009,0x00000108,0x000000cd,0x00000107,0x0004003d,0x00000008,0x00000109,
    0x00000108,0x00040064,0x00000007,0x0000010a,0x00000109,0x00050067,0x0000010b,0x0000010c,
    0x0000010a,0x000000a2,0x00050051,0x0000003e,0x0000010d,0x0000010c,0x00000002,0x000500aa,
    0x00000052,0x0000010f,0x0000010d,0x0000010e,0x0004003d,0x00000006,0x00000110,0x000000f8,
    0x000600a9,0x00000006,0x00000111,0x0000010f,0x00000110,0x00000098,0x00070050,0x0000000a,
    0x00000112,0x00000103,0x00000104,0x00000105,0x00000111,0x0003003e,0x00000102,0x00000112,
    0x000100fd,0x00010038,0x00050036,0x00000006,0x00000011,0x00000000,0x0000000d,0x00030037,
    0x00000009,0x0000000e,0x00030037,0x0000000b,0x0000000f,0x00030037,0x0000000c,0x00000010,
    0x000200f8,0x00000012,0x0004003d,0x00000008,0x00000026,0x0000000e,0x0004003d,0x0000000a,
    0x00000027,0x0000000f,0x0004003d,0x00000006,0x00000028,0x00000010,0x00060059,0x00000006,
    0x00000029,0x00000026,0x00000027,0x00000028,0x000200fe,0x00000029,0x00010038,0x00050036,
    0x00000006,0x00000016,0x00000000,0x0000000d,0x00030037,0x00000009,0x00000013,0x00030037,
    0x0000000b,0x00000014,0x00030037,0x0000000c,0x00000015,0x000200f8,0x00000017,0x0004003b,
    0x0000000b,0x0000002c,0x00000007,0x0004003b,0x0000000c,0x0000002e,0x00000007,0x0004003d,
    0x0000000a,0x0000002d,0x00000014,0x0003003e,0x0000002c,0x0000002d,0x0004003d,0x00000006,
    0x0000002f,0x00000015,0x0003003e,0x0000002e,0x0000002f,0x00070039,0x00000006,0x00000030,
    0x00000011,0x00000013,0x0000002c,0x0000002e,0x000200fe,0x00000030,0x00010038,0x00050036,
    0x00000006,0x00000024,0x00000000,0x0000001e,0x00030037,0x00000019,0x0000001f,0x00030037,
    0x0000001b,0x00000020,0x00030037,0x0000000b,0x00000021,0x00030037,0x0000000c,0x00000022,
    0x00030037,0x0000001d,0x00000023,0x000200f8,0x00000025,0x0004003d,0x00000018,0x00000033,
    0x0000001f,0x0004003d,0x0000001a,0x00000034,0x00000020,0x00050056,0x00000008,0x00000035,
    0x00000033,0x00000034,0x0004003d,0x0000000a,0x00000036,0x00000021,0x0004003d,0x00000006,
    0x00000037,0x00000022,0x0004003d,0x0000001c,0x0000003a,0x00000023,0x0009005a,0x00000006,
    0x0000003b,0x00000035,0x00000036,0x00000037,0x00000004,0x00000039,0x0000003a,0x000200fe,
    0x0000003b,0x00010038,
};
    constexpr unsigned w=64,h=64,bytes=w*h*4;
    VkBuffer output{};
    VkDeviceMemory outMemory{},imgMemory{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryRequirements req{};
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
    VkImage cube{};
    VkDeviceMemory cubeMemory{};
    im.flags=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    im.extent={16,16,1};im.arrayLayers=30;im.mipLevels=3;im.format=depth;im.usage=cubeUsage;
    OK(vkCreateImage(device,&im,nullptr,&cube));
    vkGetImageMemoryRequirements(device,cube,&req);
    EXPECT(allocate(req,0,cubeMemory));
    OK(vkBindImageMemory(device,cube,cubeMemory,0));
    VkImageView cubeView[2]{};
    vi.image=cube;vi.viewType=VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;vi.format=depth;
    for(unsigned i=0;i<2;++i) {
        vi.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,1-i,2,6*(i+1),i?VK_REMAINING_ARRAY_LAYERS:18u};
        OK(vkCreateImageView(device,&vi,nullptr,&cubeView[i]));
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod=1;
    VkSampler plain{},sampler{};
    OK(vkCreateSampler(device,&si,nullptr,&plain));
    si.minFilter=si.magFilter=VK_FILTER_LINEAR;
    si.compareEnable=VK_TRUE;si.compareOp=VK_COMPARE_OP_LESS_OR_EQUAL;
    OK(vkCreateSampler(device,&si,nullptr,&sampler));
    constexpr auto combined=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    constexpr auto sampled=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    constexpr auto single=VK_DESCRIPTOR_TYPE_SAMPLER;
    constexpr auto fs=VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding bindings[]={{9,combined,1,fs,&plain},{4,sampled,1,fs,nullptr},
                                                    {7,single,1,fs,&sampler},{1,combined,2,fs,nullptr},{11,single,1,fs,&plain}};
    VkDescriptorSetLayoutCreateInfo dsl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dsl.bindingCount=4;dsl.pBindings=bindings;
    VkDescriptorSetLayout setLayout{};
    OK(vkCreateDescriptorSetLayout(device,&dsl,nullptr,&setLayout));
    VkDescriptorSetLayout secondLayout{};
    dsl.bindingCount=5;
    if (usePush) dsl.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    OK(vkCreateDescriptorSetLayout(device,&dsl,nullptr,&secondLayout));
    VkDescriptorPool descPool{};
    const VkDescriptorPoolSize sizes[]={{combined,6},{sampled,2},{single,3}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=2;dp.poolSizeCount=3;dp.pPoolSizes=sizes;
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&descPool));
    VkDescriptorSetAllocateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    const VkDescriptorSetLayout layouts[]={setLayout,secondLayout};
    ds.descriptorPool=descPool;ds.descriptorSetCount=usePush?1:2;ds.pSetLayouts=layouts;
    VkDescriptorSet sets[2]{};
    OK(vkAllocateDescriptorSets(device,&ds,sets));
    const auto read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo descriptors[]={{sampler,cubeView[0],read},{sampler,cubeView[1],read},
                                         {VK_NULL_HANDLE,cubeView[1],read},{VK_NULL_HANDLE,cubeView[0],read}};
    const VkWriteDescriptorSet updates[]={
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[0],1,0,2,combined,descriptors},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[0],4,0,1,sampled,descriptors+2},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,sets[0],9,0,1,combined,descriptors+3}};
    // The second set is either copied as a regular set or incrementally
    // pushed with reversed cube-array descriptors at command recording.
    const VkCopyDescriptorSet copies[]={
        {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,sets[0],1,0,sets[1],1,1,1},
        {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,sets[0],1,1,sets[1],1,0,1},
        {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,sets[0],4,0,sets[1],4,0,1},
        {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,nullptr,sets[0],9,0,sets[1],9,0,1}};
    vkUpdateDescriptorSets(device,3,updates,usePush?0:4,copies);
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount=2;layoutInfo.pSetLayouts=layouts;
    const VkPushConstantRange push{fs,0,8};
    layoutInfo.pushConstantRangeCount=1;layoutInfo.pPushConstantRanges=&push;
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device,&layoutInfo,nullptr,&layout));
    VkPipelineShaderStageCreateInfo stages[]={
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,vert,"main",nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,frag,"main",nullptr},
    };
    VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0,0,w,h,0,1};
    const VkRect2D scissor{{0,0},{w,h}};
    VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    views.viewportCount=1;views.scissorCount=1;views.pViewports=&viewport;views.pScissors=&scissor;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask=15;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount=1;blend.pAttachments=&blendAttachment;
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.stageCount=2;pi.pStages=stages;pi.layout=layout;pi.renderPass=pass;
    pi.pVertexInputState=&vertices;pi.pInputAssemblyState=&assembly;pi.pViewportState=&views;
    pi.pRasterizationState=&raster;pi.pMultisampleState=&samples;pi.pColorBlendState=&blend;
    VkPipeline pipeline{};
    OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline));
    vkDestroyShaderModule(device,vert,nullptr);vkDestroyShaderModule(device,frag,nullptr);
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&cp,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    auto number=[](unsigned index,unsigned face,unsigned mip) {return (index*5+face*3+mip*2)%14+1;};
    unsigned failures=0,channels[4]{};
    // For array selection Vulkan permits both roundTiesToEven and
    // floor(a+0.5). Require each sampling path to use a consistent
    // rule for the entire test, including every view and mip level.
    unsigned rounding[4]={3,3,3,3};
    for(unsigned round=0;round<12;++round) {
        const unsigned pick=round%2,swapped=(round/2)%2,mode=round/4;
        const unsigned input[]={pick,mode};
        if(round)OK(vkResetCommandPool(device,pool,0));
        if(round&&!pick) {
            std::swap(descriptors[0],descriptors[1]);
            descriptors[2].imageView=cubeView[1-swapped];
            vkUpdateDescriptorSets(device,3,updates,usePush?0:4,copies);
        }
        if(!usePush && round==10) {
            // The last update is complete. The original layout handles
            // need not survive binding, resubmission or descriptor teardown.
            vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
            vkDestroyDescriptorSetLayout(device,secondLayout,nullptr);
        }
        OK(vkBeginCommandBuffer(cmd,&begin));
        if(!round) {
            VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            ib.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            ib.srcQueueFamilyIndex=ib.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            ib.image=cube;ib.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,0,3,0,30};
            if(depth==VK_FORMAT_D24_UNORM_S8_UINT||depth==VK_FORMAT_D32_SFLOAT_S8_UINT)
                ib.subresourceRange.aspectMask|=VK_IMAGE_ASPECT_STENCIL_BIT;
            ib.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0,0,nullptr,0,nullptr,1,&ib);
            for(unsigned layer=0;layer<30;++layer) for(unsigned mip=0;mip<3;++mip) {
                const VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT,mip,1,layer,1};
                const VkClearDepthStencilValue value{float(number(layer/6,layer%6,mip))/16.f,0};
                vkCmdClearDepthStencilImage(cmd,cube,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&value,1,&range);
            }
            ib.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;ib.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
            ib.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;ib.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&ib);
        }
        VkClearValue bg{};bg.color.float32[2]=1;bg.color.float32[3]=1;
        VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        render.renderPass=pass;render.framebuffer=fb;render.renderArea.extent={w,h};render.clearValueCount=1;render.pClearValues=&bg;
        vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,usePush?1:2,sets,0,nullptr);
        if (usePush) {
            DEVICE(vkCmdPushDescriptorSetKHR);
            const VkWriteDescriptorSet ps[]={
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,VK_NULL_HANDLE,7,0,1,single,descriptors+3},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,VK_NULL_HANDLE,11,0,1,single,descriptors+3},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,VK_NULL_HANDLE,1,0,1,combined,descriptors+1},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,VK_NULL_HANDLE,1,1,1,combined,descriptors},
                updates[1],updates[2]};
            // All-immutable call, followed by incremental alias population.
            vkCmdPushDescriptorSetKHR(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,1,2,ps);
            vkCmdPushDescriptorSetKHR(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,1,1,ps+2);
            vkCmdPushDescriptorSetKHR(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,1,3,ps+3);
        }
        vkCmdPushConstants(cmd,layout,fs,0,8,input);
        vkCmdDraw(cmd,3,1,0,0);
        vkCmdEndRenderPass(cmd);
        VkBufferImageCopy copy{};
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={w,h,1};
        vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,output,1,&copy);
        VkMemoryBarrier dependency{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        dependency.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        dependency.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&dependency,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        void* data{};
        OK(vkMapMemory(device,outMemory,0,bytes,0,&data));
        unsigned bad=0;
        for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) {
            const auto* pixel=static_cast<const unsigned char*>(data)+4*(y*w+x);
            // 0.5 is the sole coordinate at which the rules differ.
            // At 1.5 both select layer 2. Clamp to the three-cube view.
            constexpr unsigned evenLayer[]={0,0,0,1,1,2,2,2};
            auto reference=[&](unsigned z) {
                const unsigned face=(x/8)%6,set=pick^swapped,level=mode==1;
                // A one-pixel change of 0.5 in the unprojected direction
                // selects mip one. At exact edges each cube face contributes
                // two of the four texels used for comparison filtering.
                constexpr unsigned sides[6][2]={{0,5},{0,4},{1,4},{1,5},{2,4},{3,5}};
                const auto pcf=[&](unsigned which,unsigned lod,unsigned ref) {
                    const auto depthAt=[&](unsigned f) {return number(1+which+z,f,1-which+lod);};
                    if(mode!=2)return (ref<depthAt(face))?2:0;
                    return int(ref<depthAt(sides[face][0]))+int(ref<depthAt(sides[face][1]));
                };
                const int ordinary=int(number(1+z,0,1)*255+8)/16;
                const int normal=(3*pcf(set,level,y/4)+pcf(1-set,level,y/4))*255/8;
                const int reverse=pcf(1-swapped,level,15-y/4)*255/2;
                const int gather=pcf(set,0,y/4)*255/2;
                return std::array<int,4>{normal,reverse,gather,ordinary};
            };
            auto even=reference(evenLayer[x%8]);
            auto up=(x%8==2)?reference(1):even;
            unsigned errors=0;
            for(unsigned k=0;k<4;++k) {
                unsigned match=std::abs(int(pixel[k])-even[k])<=1?1:0;
                if(std::abs(int(pixel[k])-up[k])<=1)match|=2;
                if(rounding[k]&match) {
                    rounding[k]&=match;
                } else {
                    if(!bad && !errors)
                        std::printf("Round %u mismatch at %u,%u channel %u got %u expected even %d up %d allowed %u\n",
                                    round,x,y,k,pixel[k],even[k],up[k],rounding[k]);
                    ++channels[k];
                    ++errors;
                }
            }
            if(errors) {
                ++bad;
            }
        }
        failures+=bad;
        vkUnmapMemory(device,outMemory);
    }
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipeline(device,pipeline,nullptr);vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorPool(device,descPool,nullptr);
    if (usePush) {
        vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
        vkDestroyDescriptorSetLayout(device,secondLayout,nullptr);
    }
    vkDestroySampler(device,sampler,nullptr);vkDestroySampler(device,plain,nullptr);
    for(auto item:cubeView)vkDestroyImageView(device,item,nullptr);
    vkDestroyImage(device,cube,nullptr);vkFreeMemory(device,cubeMemory,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyImageView(device,view,nullptr);vkDestroyImage(device,image,nullptr);
    vkDestroyBuffer(device,output,nullptr);
    vkFreeMemory(device,imgMemory,nullptr);vkFreeMemory(device,outMemory,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("CubeArray rounding (1 even, 2 up) implicit %u separate %u gather %u ordinary %u\n",
                rounding[0],rounding[1],rounding[2],rounding[3]);
    std::printf("CubeArray %u pixels, %u mismatches (implicit %u separate %u gather %u ordinary %u)\n",
                w*h*12,failures,channels[0],channels[1],channels[2],channels[3]);
    EXPECT(!failures);
    return 0;
}
