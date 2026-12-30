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
    const VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    VkDevice device{};
    constexpr auto cubeUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    VkFormat depth=VK_FORMAT_UNDEFINED;
    for(auto fmt:{VK_FORMAT_D16_UNORM,VK_FORMAT_D32_SFLOAT,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkImageFormatProperties info{};
        if(vkGetPhysicalDeviceImageFormatProperties(pd,fmt,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,cubeUsage,
            VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,&info)==VK_SUCCESS && info.maxArrayLayers>=6) {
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
// layout(set=0,binding=0) uniform samplerCubeShadow shadow;
// layout(location=0) out vec4 color;
// void main() {
//     const vec3 dirs[6]=vec3[6](vec3(1,.1,0),vec3(-1,.1,0),vec3(0,1,.1),
//                                vec3(0,-1,.1),vec3(.1,0,1),vec3(.1,0,-1));
//     vec3 dir=dirs[(int(gl_FragCoord.x)/8)%6];
//     float ref=(floor(gl_FragCoord.y/8.0)+0.5)/8.0;
//     float a=texture(shadow,vec4(dir,ref));
//     float b=textureGrad(shadow,vec4(dir,1.0-ref),vec3(0),vec3(0));
//     vec4 gather=textureGather(shadow,dir,ref);
//     color=vec4(a,b,gather.r,gather.a);
// }
// The reference must be independent of coordinate W. Assemble a valid
// SPIR-V 1.0 variant with the following changes to the source above.
// The implicit instruction uses the original vec3 and a separate Dref.
// The explicit instruction uses vec4(dir,ref), with a Dref of 1-ref.
// The gather instruction remains unmodified.
constexpr uint32_t frag_shader[] = {
    0x07230203,0x00010000,0x00070000,0x0000005e,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0007000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x0000001a,0x00000055,0x00030010,
    0x00000004,0x00000007,0x00040047,0x0000001a,0x0000000b,0x0000000f,0x00040047,0x00000038,
    0x00000021,0x00000000,0x00040047,0x00000038,0x00000022,0x00000000,0x00040047,0x00000055,
    0x0000001e,0x00000000,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,
    0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,0x00000003,0x00040020,0x00000008,
    0x00000007,0x00000007,0x00040015,0x0000000a,0x00000020,0x00000000,0x0004002b,0x0000000a,
    0x0000000b,0x00000006,0x0004001c,0x0000000c,0x00000007,0x0000000b,0x0004002b,0x00000006,
    0x0000000d,0x3f800000,0x0004002b,0x00000006,0x0000000e,0x3dcccccd,0x0004002b,0x00000006,
    0x0000000f,0x00000000,0x0006002c,0x00000007,0x00000010,0x0000000d,0x0000000e,0x0000000f,
    0x0004002b,0x00000006,0x00000011,0xbf800000,0x0006002c,0x00000007,0x00000012,0x00000011,
    0x0000000e,0x0000000f,0x0006002c,0x00000007,0x00000013,0x0000000f,0x0000000d,0x0000000e,
    0x0006002c,0x00000007,0x00000014,0x0000000f,0x00000011,0x0000000e,0x0006002c,0x00000007,
    0x00000015,0x0000000e,0x0000000f,0x0000000d,0x0006002c,0x00000007,0x00000016,0x0000000e,
    0x0000000f,0x00000011,0x0009002c,0x0000000c,0x00000017,0x00000010,0x00000012,0x00000013,
    0x00000014,0x00000015,0x00000016,0x00040017,0x00000018,0x00000006,0x00000004,0x00040020,
    0x00000019,0x00000001,0x00000018,0x0004003b,0x00000019,0x0000001a,0x00000001,0x0004002b,
    0x0000000a,0x0000001b,0x00000000,0x00040020,0x0000001c,0x00000001,0x00000006,0x00040015,
    0x0000001f,0x00000020,0x00000001,0x0004002b,0x0000001f,0x00000021,0x00000008,0x0004002b,
    0x0000001f,0x00000023,0x00000006,0x00040020,0x00000025,0x00000007,0x0000000c,0x00040020,
    0x00000029,0x00000007,0x00000006,0x0004002b,0x0000000a,0x0000002b,0x00000001,0x0004002b,
    0x00000006,0x0000002e,0x41000000,0x0004002b,0x00000006,0x00000031,0x3f000000,0x00090019,
    0x00000035,0x00000006,0x00000003,0x00000001,0x00000000,0x00000000,0x00000001,0x00000000,
    0x0003001b,0x00000036,0x00000035,0x00040020,0x00000037,0x00000000,0x00000036,0x0004003b,
    0x00000037,0x00000038,0x00000000,0x0006002c,0x00000007,0x0000004b,0x0000000f,0x0000000f,
    0x0000000f,0x00040020,0x0000004e,0x00000007,0x00000018,0x00040020,0x00000054,0x00000003,
    0x00000018,0x0004003b,0x00000054,0x00000055,0x00000003,0x0004002b,0x0000000a,0x0000005a,
    0x00000003,0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,
    0x0004003b,0x00000008,0x00000009,0x00000007,0x0004003b,0x00000025,0x00000026,0x00000007,
    0x0004003b,0x00000029,0x0000002a,0x00000007,0x0004003b,0x00000029,0x00000034,0x00000007,
    0x0004003b,0x00000029,0x00000042,0x00000007,0x0004003b,0x0000004e,0x0000004f,0x00000007,
    0x00050041,0x0000001c,0x0000001d,0x0000001a,0x0000001b,0x0004003d,0x00000006,0x0000001e,
    0x0000001d,0x0004006e,0x0000001f,0x00000020,0x0000001e,0x00050087,0x0000001f,0x00000022,
    0x00000020,0x00000021,0x0005008b,0x0000001f,0x00000024,0x00000022,0x00000023,0x0003003e,
    0x00000026,0x00000017,0x00050041,0x00000008,0x00000027,0x00000026,0x00000024,0x0004003d,
    0x00000007,0x00000028,0x00000027,0x0003003e,0x00000009,0x00000028,0x00050041,0x0000001c,
    0x0000002c,0x0000001a,0x0000002b,0x0004003d,0x00000006,0x0000002d,0x0000002c,0x00050088,
    0x00000006,0x0000002f,0x0000002d,0x0000002e,0x0006000c,0x00000006,0x00000030,0x00000001,
    0x00000008,0x0000002f,0x00050081,0x00000006,0x00000032,0x00000030,0x00000031,0x00050088,
    0x00000006,0x00000033,0x00000032,0x0000002e,0x0003003e,0x0000002a,0x00000033,0x0004003d,
    0x00000036,0x00000039,0x00000038,0x0004003d,0x00000007,0x0000003a,0x00000009,0x0004003d,
    0x00000006,0x0000003b,0x0000002a,0x00050051,0x00000006,0x0000003c,0x0000003a,0x00000000,
    0x00050051,0x00000006,0x0000003d,0x0000003a,0x00000001,0x00050051,0x00000006,0x0000003e,
    0x0000003a,0x00000002,0x00070050,0x00000018,0x0000003f,0x0000003c,0x0000003d,0x0000003e,
    0x0000003b,0x00050051,0x00000006,0x00000040,0x0000003f,0x00000003,0x00060059,0x00000006,
    0x00000041,0x00000039,0x0000003a,0x00000040,0x0003003e,0x00000034,0x00000041,0x0004003d,
    0x00000036,0x00000043,0x00000038,0x0004003d,0x00000007,0x00000044,0x00000009,0x0004003d,
    0x00000006,0x00000045,0x0000002a,0x00050083,0x00000006,0x00000046,0x0000000d,0x00000045,
    0x00050051,0x00000006,0x00000047,0x00000044,0x00000000,0x00050051,0x00000006,0x00000048,
    0x00000044,0x00000001,0x00050051,0x00000006,0x00000049,0x00000044,0x00000002,0x00070050,
    0x00000018,0x0000004a,0x00000047,0x00000048,0x00000049,0x00000045,0x00050051,0x00000006,
    0x0000004c,0x0000004a,0x00000003,0x0009005a,0x00000006,0x0000004d,0x00000043,0x0000004a,
    0x00000046,0x00000004,0x0000004b,0x0000004b,0x0003003e,0x00000042,0x0000004d,0x0004003d,
    0x00000036,0x00000050,0x00000038,0x0004003d,0x00000007,0x00000051,0x00000009,0x0004003d,
    0x00000006,0x00000052,0x0000002a,0x00060061,0x00000018,0x00000053,0x00000050,0x00000051,
    0x00000052,0x0003003e,0x0000004f,0x00000053,0x0004003d,0x00000006,0x00000056,0x00000034,
    0x0004003d,0x00000006,0x00000057,0x00000042,0x00050041,0x00000029,0x00000058,0x0000004f,
    0x0000001b,0x0004003d,0x00000006,0x00000059,0x00000058,0x00050041,0x00000029,0x0000005b,
    0x0000004f,0x0000005a,0x0004003d,0x00000006,0x0000005c,0x0000005b,0x00070050,0x00000018,
    0x0000005d,0x00000056,0x00000057,0x00000059,0x0000005c,0x0003003e,0x00000055,0x0000005d,
    0x000100fd,0x00010038,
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
    im.extent={8,8,1};im.arrayLayers=6;im.format=depth;im.usage=cubeUsage;
    OK(vkCreateImage(device,&im,nullptr,&cube));
    vkGetImageMemoryRequirements(device,cube,&req);
    EXPECT(allocate(req,0,cubeMemory));
    OK(vkBindImageMemory(device,cube,cubeMemory,0));
    VkImageView cubeView{};
    vi.image=cube;vi.viewType=VK_IMAGE_VIEW_TYPE_CUBE;vi.format=depth;
    vi.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,6};
    OK(vkCreateImageView(device,&vi,nullptr,&cubeView));
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.compareEnable=VK_TRUE;si.compareOp=VK_COMPARE_OP_LESS_OR_EQUAL;
    VkSampler sampler{};
    OK(vkCreateSampler(device,&si,nullptr,&sampler));
    constexpr auto combined=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorSetLayoutBinding binding{0,combined,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo dsl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dsl.bindingCount=1;dsl.pBindings=&binding;
    VkDescriptorSetLayout setLayout{};
    OK(vkCreateDescriptorSetLayout(device,&dsl,nullptr,&setLayout));
    VkDescriptorPool descPool{};
    const VkDescriptorPoolSize size{combined,1};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=1;dp.poolSizeCount=1;dp.pPoolSizes=&size;
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&descPool));
    VkDescriptorSetAllocateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ds.descriptorPool=descPool;ds.descriptorSetCount=1;ds.pSetLayouts=&setLayout;
    VkDescriptorSet set{};
    OK(vkAllocateDescriptorSets(device,&ds,&set));
    const VkDescriptorImageInfo shadow{sampler,cubeView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet update{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    update.dstSet=set;update.descriptorCount=1;update.descriptorType=combined;update.pImageInfo=&shadow;
    vkUpdateDescriptorSets(device,1,&update,0,nullptr);
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount=1;layoutInfo.pSetLayouts=&setLayout;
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
    OK(vkBeginCommandBuffer(cmd,&begin));
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex=ib.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    ib.image=cube;ib.subresourceRange=vi.subresourceRange;
    if(depth==VK_FORMAT_D24_UNORM_S8_UINT||depth==VK_FORMAT_D32_SFLOAT_S8_UINT)
        ib.subresourceRange.aspectMask|=VK_IMAGE_ASPECT_STENCIL_BIT;
    ib.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0,0,nullptr,0,nullptr,1,&ib);
    for(unsigned face=0;face<6;++face) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT,0,1,face,1};
        const VkClearDepthStencilValue value{float(face+1)/8.f,0};
        vkCmdClearDepthStencilImage(cmd,cube,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&value,1,&range);
    }
    ib.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;ib.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    ib.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;ib.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&ib);
    VkClearValue bg{};bg.color.float32[2]=1;bg.color.float32[3]=1;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass=pass;render.framebuffer=fb;render.renderArea.extent={w,h};render.clearValueCount=1;render.pClearValues=&bg;
    vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,nullptr);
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
    unsigned bad=0, channels[4]{};
    for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x){
        const auto* pixel=static_cast<const unsigned char*>(data)+4*(y*w+x);
        const unsigned face=(x/8)%6;
        const unsigned char normal=y/8<=face?255:0;
        const unsigned char reverse=7-y/8<=face?255:0;
        const unsigned char expected[]={normal,reverse,normal,normal};
        if(std::memcmp(pixel,expected,4)!=0){
            if(!bad)std::printf("First mismatch at %u,%u: %u %u %u %u, expected %u %u %u %u\n",x,y,
                                pixel[0],pixel[1],pixel[2],pixel[3],normal,reverse,normal,normal);
            ++bad;
            for(unsigned k=0;k<4;++k)if(pixel[k]!=expected[k])++channels[k];
        }
    }
    vkUnmapMemory(device,outMemory);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipeline(device,pipeline,nullptr);vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorPool(device,descPool,nullptr);vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    vkDestroySampler(device,sampler,nullptr);vkDestroyImageView(device,cubeView,nullptr);
    vkDestroyImage(device,cube,nullptr);vkFreeMemory(device,cubeMemory,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyImageView(device,view,nullptr);vkDestroyImage(device,image,nullptr);
    vkDestroyBuffer(device,output,nullptr);
    vkFreeMemory(device,imgMemory,nullptr);vkFreeMemory(device,outMemory,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Cube shadow %u pixels, %u mismatches (implicit %u explicit %u gather %u/%u)\n",
                w*h,bad,channels[0],channels[1],channels[2],channels[3]);
    EXPECT(!bad);
    return 0;
}
