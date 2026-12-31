// Test the installed driver through the standard Windows Vulkan loader.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstddef>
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
    const bool usePush = argc == 2 && !std::strcmp(argv[1], "push");
    const bool useTemplate = argc == 2 && !std::strcmp(argv[1], "template");
    std::setbuf(stdout,nullptr);
    const auto dll=LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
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
    std::printf("Texture gpu %s bindings %u attributes %u\n",gpu.deviceName,limits.maxVertexInputBindings,limits.maxVertexInputAttributes);
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    const char* extension = VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME;
    if (useTemplate) {
        di.enabledExtensionCount = 1;
        di.ppEnabledExtensionNames = &extension;
    }
    const char* pushExt = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    if (usePush) {
        di.enabledExtensionCount = 1;
        di.ppEnabledExtensionNames = &pushExt;
    }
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
    DEVICE(vkCmdBindVertexBuffers);DEVICE(vkCmdBindIndexBuffer);DEVICE(vkCmdDrawIndirect);DEVICE(vkCmdDrawIndexedIndirect);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);DEVICE(vkResetDescriptorPool);
    DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);
    DEVICE(vkAllocateDescriptorSets);DEVICE(vkFreeDescriptorSets);DEVICE(vkUpdateDescriptorSets);DEVICE(vkCmdBindDescriptorSets);
    DEVICE(vkCreateSampler);DEVICE(vkDestroySampler);DEVICE(vkCreateBufferView);DEVICE(vkDestroyBufferView);
    DEVICE(vkCmdCopyBufferToImage);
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
// layout(location=0) in vec2 position;
// layout(location=1) in vec4 color;
// layout(location=0) out vec4 vertex;
// void main() {
//     gl_Position=vec4(position,0.0,1.0);
//     vertex=color;
// }
constexpr uint32_t vert_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x0000001f,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0009000f,0x00000000,0x00000004,0x6e69616d,0x00000000,0x0000000d,0x00000012,0x0000001b,
    0x0000001d,0x00030047,0x0000000b,0x00000002,0x00050048,0x0000000b,0x00000000,0x0000000b,
    0x00000000,0x00050048,0x0000000b,0x00000001,0x0000000b,0x00000001,0x00050048,0x0000000b,
    0x00000002,0x0000000b,0x00000003,0x00050048,0x0000000b,0x00000003,0x0000000b,0x00000004,
    0x00040047,0x00000012,0x0000001e,0x00000000,0x00040047,0x0000001b,0x0000001e,0x00000000,
    0x00040047,0x0000001d,0x0000001e,0x00000001,0x00020013,0x00000002,0x00030021,0x00000003,
    0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,0x00000004,
    0x00040015,0x00000008,0x00000020,0x00000000,0x0004002b,0x00000008,0x00000009,0x00000001,
    0x0004001c,0x0000000a,0x00000006,0x00000009,0x0006001e,0x0000000b,0x00000007,0x00000006,
    0x0000000a,0x0000000a,0x00040020,0x0000000c,0x00000003,0x0000000b,0x0004003b,0x0000000c,
    0x0000000d,0x00000003,0x00040015,0x0000000e,0x00000020,0x00000001,0x0004002b,0x0000000e,
    0x0000000f,0x00000000,0x00040017,0x00000010,0x00000006,0x00000002,0x00040020,0x00000011,
    0x00000001,0x00000010,0x0004003b,0x00000011,0x00000012,0x00000001,0x0004002b,0x00000006,
    0x00000014,0x00000000,0x0004002b,0x00000006,0x00000015,0x3f800000,0x00040020,0x00000019,
    0x00000003,0x00000007,0x0004003b,0x00000019,0x0000001b,0x00000003,0x00040020,0x0000001c,
    0x00000001,0x00000007,0x0004003b,0x0000001c,0x0000001d,0x00000001,0x00050036,0x00000002,
    0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003d,0x00000010,0x00000013,
    0x00000012,0x00050051,0x00000006,0x00000016,0x00000013,0x00000000,0x00050051,0x00000006,
    0x00000017,0x00000013,0x00000001,0x00070050,0x00000007,0x00000018,0x00000016,0x00000017,
    0x00000014,0x00000015,0x00050041,0x00000019,0x0000001a,0x0000000d,0x0000000f,0x0003003e,
    0x0000001a,0x00000018,0x0004003d,0x00000007,0x0000001e,0x0000001d,0x0003003e,0x0000001b,
    0x0000001e,0x000100fd,0x00010038,
};
// glslangValidator -V --target-env vulkan1.0 -g0 -S frag
// #version 450
// layout(push_constant) uniform Constants { vec4 tint; } pc;
// layout(location=0) in vec4 vertex;
// layout(location=0) out vec4 color;
// layout(set=0,binding=0) uniform sampler2D tex;
// layout(set=0,binding=1) uniform Uniforms { vec4 multiplier; } params;
// layout(set=0,binding=2) uniform samplerBuffer lookup;
// layout(set=0,binding=3) uniform sampler2D otherTex;
// void main() {
//     vec2 uv=gl_FragCoord.xy/64.0;
//     vec4 average=(texture(tex,uv)+texture(otherTex,uv))*0.5;
//     color=vertex*pc.tint*params.multiplier*texelFetch(lookup,0)*average;
// }
constexpr uint32_t frag_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000040,0x00000000,0x00020011,0x00000001,0x00020011,
    0x0000002e,0x0006000b,0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,
    0x00000000,0x00000001,0x0008000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x0000000c,
    0x00000023,0x00000024,0x00030010,0x00000004,0x00000007,0x00040047,0x0000000c,0x0000000b,
    0x0000000f,0x00040047,0x00000017,0x00000021,0x00000000,0x00040047,0x00000017,0x00000022,
    0x00000000,0x00040047,0x0000001b,0x00000021,0x00000003,0x00040047,0x0000001b,0x00000022,
    0x00000000,0x00040047,0x00000023,0x0000001e,0x00000000,0x00040047,0x00000024,0x0000001e,
    0x00000000,0x00030047,0x00000026,0x00000002,0x00050048,0x00000026,0x00000000,0x00000023,
    0x00000000,0x00030047,0x0000002f,0x00000002,0x00050048,0x0000002f,0x00000000,0x00000023,
    0x00000000,0x00040047,0x00000031,0x00000021,0x00000001,0x00040047,0x00000031,0x00000022,
    0x00000000,0x00040047,0x00000039,0x00000021,0x00000002,0x00040047,0x00000039,0x00000022,
    0x00000000,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,0x00000006,
    0x00000020,0x00040017,0x00000007,0x00000006,0x00000002,0x00040020,0x00000008,0x00000007,
    0x00000007,0x00040017,0x0000000a,0x00000006,0x00000004,0x00040020,0x0000000b,0x00000001,
    0x0000000a,0x0004003b,0x0000000b,0x0000000c,0x00000001,0x0004002b,0x00000006,0x0000000f,
    0x42800000,0x00040020,0x00000012,0x00000007,0x0000000a,0x00090019,0x00000014,0x00000006,
    0x00000001,0x00000000,0x00000000,0x00000000,0x00000001,0x00000000,0x0003001b,0x00000015,
    0x00000014,0x00040020,0x00000016,0x00000000,0x00000015,0x0004003b,0x00000016,0x00000017,
    0x00000000,0x0004003b,0x00000016,0x0000001b,0x00000000,0x0004002b,0x00000006,0x00000020,
    0x3f000000,0x00040020,0x00000022,0x00000003,0x0000000a,0x0004003b,0x00000022,0x00000023,
    0x00000003,0x0004003b,0x0000000b,0x00000024,0x00000001,0x0003001e,0x00000026,0x0000000a,
    0x00040020,0x00000027,0x00000009,0x00000026,0x0004003b,0x00000027,0x00000028,0x00000009,
    0x00040015,0x00000029,0x00000020,0x00000001,0x0004002b,0x00000029,0x0000002a,0x00000000,
    0x00040020,0x0000002b,0x00000009,0x0000000a,0x0003001e,0x0000002f,0x0000000a,0x00040020,
    0x00000030,0x00000002,0x0000002f,0x0004003b,0x00000030,0x00000031,0x00000002,0x00040020,
    0x00000032,0x00000002,0x0000000a,0x00090019,0x00000036,0x00000006,0x00000005,0x00000000,
    0x00000000,0x00000000,0x00000001,0x00000000,0x0003001b,0x00000037,0x00000036,0x00040020,
    0x00000038,0x00000000,0x00000037,0x0004003b,0x00000038,0x00000039,0x00000000,0x00050036,
    0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x00000008,
    0x00000009,0x00000007,0x0004003b,0x00000012,0x00000013,0x00000007,0x0004003d,0x0000000a,
    0x0000000d,0x0000000c,0x0007004f,0x00000007,0x0000000e,0x0000000d,0x0000000d,0x00000000,
    0x00000001,0x00050050,0x00000007,0x00000010,0x0000000f,0x0000000f,0x00050088,0x00000007,
    0x00000011,0x0000000e,0x00000010,0x0003003e,0x00000009,0x00000011,0x0004003d,0x00000015,
    0x00000018,0x00000017,0x0004003d,0x00000007,0x00000019,0x00000009,0x00050057,0x0000000a,
    0x0000001a,0x00000018,0x00000019,0x0004003d,0x00000015,0x0000001c,0x0000001b,0x0004003d,
    0x00000007,0x0000001d,0x00000009,0x00050057,0x0000000a,0x0000001e,0x0000001c,0x0000001d,
    0x00050081,0x0000000a,0x0000001f,0x0000001a,0x0000001e,0x0005008e,0x0000000a,0x00000021,
    0x0000001f,0x00000020,0x0003003e,0x00000013,0x00000021,0x0004003d,0x0000000a,0x00000025,
    0x00000024,0x00050041,0x0000002b,0x0000002c,0x00000028,0x0000002a,0x0004003d,0x0000000a,
    0x0000002d,0x0000002c,0x00050085,0x0000000a,0x0000002e,0x00000025,0x0000002d,0x00050041,
    0x00000032,0x00000033,0x00000031,0x0000002a,0x0004003d,0x0000000a,0x00000034,0x00000033,
    0x00050085,0x0000000a,0x00000035,0x0000002e,0x00000034,0x0004003d,0x00000037,0x0000003a,
    0x00000039,0x00040064,0x00000036,0x0000003b,0x0000003a,0x0005005f,0x0000000a,0x0000003c,
    0x0000003b,0x0000002a,0x00050085,0x0000000a,0x0000003d,0x00000035,0x0000003c,0x0004003d,
    0x0000000a,0x0000003e,0x00000013,0x00050085,0x0000000a,0x0000003f,0x0000003d,0x0000003e,
    0x0003003e,0x00000023,0x0000003f,0x000100fd,0x00010038,
};
    constexpr unsigned w=64,h=64,bytes=w*h*4;
    struct Vertex {float x,y; uint32_t color;};
    struct Payload {
        Vertex vertices[3];
        uint32_t indices[3];
        VkDrawIndirectCommand draw;
        VkDrawIndexedIndirectCommand indexed;
    };
    Payload payload{{{-1,-1,0xffffffffu},{3,-1,0xffffffffu},{-1,3,0xffffffffu}},{0,1,2},{3,1,0,0},{3,1,0,0,0}};
    VkBuffer input{},output{};
    VkDeviceMemory inMemory{},outMemory{},imgMemory{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=sizeof(payload);
    bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&input));
    VkMemoryRequirements req{};vkGetBufferMemoryRequirements(device,input,&req);
    EXPECT(allocate(req,0,inMemory));
    OK(vkBindBufferMemory(device,input,inMemory,0));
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
    EXPECT(limits.maxDescriptorSetUniformBuffersDynamic && limits.maxTexelBufferElements);
    EXPECT(limits.maxPerStageDescriptorSampledImages>=3 && limits.minUniformBufferOffsetAlignment>0);
    EXPECT(limits.minUniformBufferOffsetAlignment<=256 && limits.minTexelBufferOffsetAlignment);
    vkGetPhysicalDeviceFormatProperties(pd,format,&properties);
    EXPECT(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
    EXPECT(properties.bufferFeatures & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT);

    // Texture payload, a texel view and a dynamically offset UBO in one buffer.
    const uint32_t dynamicOffset=std::max<uint32_t>(16,uint32_t(limits.minUniformBufferOffsetAlignment));
    const uint32_t pixelOffset=dynamicOffset+16;
    VkBuffer params{};
    VkDeviceMemory paramMemory{},textureMemory{};
    bi.size=pixelOffset+16;
    bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&params));
    vkGetBufferMemoryRequirements(device,params,&req);
    EXPECT(allocate(req,0,paramMemory));
    OK(vkBindBufferMemory(device,params,paramMemory,0));
    VkBufferView texel{};
    VkBufferViewCreateInfo bv{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    bv.buffer=params;bv.format=format;bv.range=4;
    OK(vkCreateBufferView(device,&bv,nullptr,&texel));
    VkImage texture{};
    im.extent={2,2,1};im.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImageFormatProperties ip{};
    OK(vkGetPhysicalDeviceImageFormatProperties(pd,format,im.imageType,im.tiling,im.usage,0,&ip));
    OK(vkCreateImage(device,&im,nullptr,&texture));
    vkGetImageMemoryRequirements(device,texture,&req);
    EXPECT(allocate(req,0,textureMemory));
    OK(vkBindImageMemory(device,texture,textureMemory,0));
    VkImageView sampledView{};
    vi.image=texture;
    vi.components={VK_COMPONENT_SWIZZLE_B,VK_COMPONENT_SWIZZLE_G,VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_A};
    OK(vkCreateImageView(device,&vi,nullptr,&sampledView));
    VkSampler sampler{};
    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.addressModeU=samplerInfo.addressModeV=samplerInfo.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxLod=1;samplerInfo.maxAnisotropy=1;
    OK(vkCreateSampler(device,&samplerInfo,nullptr,&sampler));
    const VkDescriptorSetLayoutBinding bindings[]={
        {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,&sampler},
        {1,usePush ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
        {2,VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
        {3,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}
    };
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    if (usePush) sl.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    sl.bindingCount=4;sl.pBindings=bindings;
    VkDescriptorSetLayout setLayout{};
    OK(vkCreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
    VkDescriptorPool descriptorPool{};
    VkDescriptorSet sets[2]{};
    if (!usePush) {
        VkDescriptorPoolSize sizes[]={
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,4},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,2},
            {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,2},
        };
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.flags=VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dp.maxSets=2;dp.poolSizeCount=3;dp.pPoolSizes=sizes;
        OK(vkCreateDescriptorPool(device,&dp,nullptr,&descriptorPool));
        VkDescriptorSetLayout allocationLayouts[2]{setLayout,setLayout};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=descriptorPool;ai.descriptorSetCount=2;ai.pSetLayouts=allocationLayouts;
        VkDescriptorSet oldSets[2]{};
        OK(vkAllocateDescriptorSets(device,&ai,oldSets));
        OK(vkFreeDescriptorSets(device,descriptorPool,1,oldSets));
        OK(vkResetDescriptorPool(device,descriptorPool,0));
        OK(vkAllocateDescriptorSets(device,&ai,sets));
        EXPECT(sets[0]&&sets[1]&&sets[0]!=sets[1]);
        for(auto s:sets)for(auto old:oldSets)EXPECT(s!=old);
    }
    VkDescriptorImageInfo immutable{VK_NULL_HANDLE,sampledView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo ordinary{sampler,sampledView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo uniform{params,usePush ? dynamicOffset : 0,16};
    VkWriteDescriptorSet writes[4]{};
    VkCopyDescriptorSet copies[4]{};
    for(unsigned i=0;i<4;++i){
        writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet=sets[0];writes[i].dstBinding=i;
        writes[i].descriptorCount=1;writes[i].descriptorType=bindings[i].descriptorType;
        copies[i].sType=VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
        copies[i].srcSet=sets[0];copies[i].dstSet=sets[1];copies[i].srcBinding=i;copies[i].dstBinding=i;
        copies[i].descriptorCount=1;
    }
    writes[0].pImageInfo=&immutable;
    writes[1].pBufferInfo=&uniform;
    writes[2].pTexelBufferView=&texel;
    writes[3].pImageInfo=&ordinary;
    if (useTemplate) {
        DEVICE(vkCreateDescriptorUpdateTemplateKHR);
        DEVICE(vkUpdateDescriptorSetWithTemplateKHR);
        DEVICE(vkDestroyDescriptorUpdateTemplateKHR);
        struct Payload {
            VkBufferView texel;
            VkDescriptorImageInfo ordinary;
            VkDescriptorBufferInfo uniform;
            VkDescriptorImageInfo immutable;
        };
        const Payload data{texel, ordinary, uniform, immutable};
        const size_t offsets[]{offsetof(Payload, immutable), offsetof(Payload, uniform),
                               offsetof(Payload, texel), offsetof(Payload, ordinary)};
        // Keep the same cross-packet write sequence and copy from its
        // result immediately after the template has been destroyed.
        const VkDescriptorUpdateTemplateEntryKHR repeat{1, 0, 1, bindings[1].descriptorType, offsets[1], 0};
        std::vector<VkDescriptorUpdateTemplateEntryKHR> entries(1500, repeat);
        for (unsigned i = 0; i < 4; ++i)
            entries.push_back({i, 0, 1, bindings[i].descriptorType, offsets[i], 0});
        VkDescriptorUpdateTemplateCreateInfoKHR info{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO_KHR};
        info.descriptorSetLayout = setLayout;
        info.descriptorUpdateEntryCount = uint32_t(entries.size());
        info.pDescriptorUpdateEntries = entries.data();
        VkDescriptorUpdateTemplateKHR handle{};
        OK(vkCreateDescriptorUpdateTemplateKHR(device, &info, nullptr, &handle));
        vkUpdateDescriptorSetWithTemplateKHR(device, sets[0], handle, &data);
        vkDestroyDescriptorUpdateTemplateKHR(device, handle, nullptr);
        vkUpdateDescriptorSets(device, 0, nullptr, 4, copies);
    } else if (!usePush) {
        std::vector<VkWriteDescriptorSet> many(1500,writes[1]);
        many.insert(many.end(),writes,writes+4);
        vkUpdateDescriptorSets(device,uint32_t(many.size()),many.data(),4,copies);
    }
    if (!usePush) OK(vkFreeDescriptorSets(device,descriptorPool,1,sets));
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount=1;layoutInfo.pSetLayouts=&setLayout;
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
    VkPipelineColorBlendAttachmentState blendAttachment{VK_FALSE,VK_BLEND_FACTOR_CONSTANT_COLOR,VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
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
    const float multiplier[4]{0.5f,1.0f,0.25f,1.0f};
    const uint32_t texelValue=0xffff80ff;
    const uint32_t textureData[4]{0xff0000ff,0xff00ff00,0xffff0000,0xffffffff};
    vkCmdUpdateBuffer(cmd,params,0,sizeof(texelValue),&texelValue);
    vkCmdUpdateBuffer(cmd,params,dynamicOffset,sizeof(multiplier),multiplier);
    vkCmdUpdateBuffer(cmd,params,pixelOffset,sizeof(textureData),textureData);
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex=ib.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    ib.image=texture;ib.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    ib.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    dependency.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_UNIFORM_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0,1,&dependency,0,nullptr,1,&ib);
    VkBufferImageCopy upload{};
    upload.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};upload.imageExtent={2,2,1};upload.bufferOffset=pixelOffset;
    vkCmdCopyBufferToImage(cmd,params,texture,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&upload);
    ib.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;ib.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    ib.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;ib.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&ib);
    VkClearValue bg{};bg.color.float32[2]=1;bg.color.float32[3]=1;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass=pass;render.framebuffer=fb;render.renderArea.extent={w,h};render.clearValueCount=1;render.pClearValues=&bg;
    vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[0]);
    VkDeviceSize offset=0;
    vkCmdBindVertexBuffers(cmd,0,1,&input,&offset);
    vkCmdBindIndexBuffer(cmd,input,offsetof(Payload,indices),VK_INDEX_TYPE_UINT32);
    VkViewport viewport{0,0,w,h,0,1};VkRect2D rect{{0,0},{w,h}};
    vkCmdSetViewport(cmd,0,1,&viewport);
    vkCmdSetScissor(cmd,0,1,&rect);
    vkCmdSetLineWidth(cmd,1);
    vkCmdSetDepthBias(cmd,0,0,0);
    float constants[]{0.5f,0.5f,0.5f,0.5f};
    vkCmdSetBlendConstants(cmd,constants);
    std::memset(constants,0,sizeof(constants));
    float tint[]{1,1,1,1};
    if (usePush) {
        DEVICE(vkCmdPushDescriptorSetKHR);
        vkCmdPushDescriptorSetKHR(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,2,writes);
        vkCmdPushDescriptorSetKHR(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,2,writes+2);
        immutable={};ordinary={};uniform={};
    } else {
        uint32_t dynamicCopy=dynamicOffset;
        VkDescriptorSet bound=sets[1];
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&bound,1,&dynamicCopy);
        dynamicCopy=0;bound=VK_NULL_HANDLE;
    }
    vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(tint),tint);
    vkCmdDrawIndirect(cmd,input,offsetof(Payload,draw),1,sizeof(VkDrawIndirectCommand));
    vkCmdEndRenderPass(cmd);
    VkBufferImageCopy copy{};
    copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={w,h,1};
    vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,output,1,&copy);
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
    for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x){
        const auto* pixel=static_cast<const unsigned char*>(data)+4*(y*w+x);
        int r=(y>=32)?128:0;
        int g=(x>=32)?128:0;
        int b=((x<32)==(y<32))?64:0;
        if(std::abs(pixel[0]-r)>1||std::abs(pixel[1]-g)>1||std::abs(pixel[2]-b)>1||pixel[3]!=255){
            if(!bad)std::printf("First mismatch at %u,%u: %u %u %u %u, expected %d %d %d 255\n",x,y,pixel[0],pixel[1],pixel[2],pixel[3],r,g,b);
            ++bad;
        }
    }
    vkUnmapMemory(device,outMemory);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipeline(device,pipelines[0],nullptr);vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    if (!usePush) vkDestroyDescriptorPool(device,descriptorPool,nullptr);
    vkDestroySampler(device,sampler,nullptr);
    vkDestroyBufferView(device,texel,nullptr);vkDestroyBuffer(device,params,nullptr);
    vkDestroyImageView(device,sampledView,nullptr);vkDestroyImage(device,texture,nullptr);
    vkFreeMemory(device,paramMemory,nullptr);vkFreeMemory(device,textureMemory,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyImageView(device,view,nullptr);vkDestroyImage(device,image,nullptr);
    vkDestroyBuffer(device,input,nullptr);vkDestroyBuffer(device,output,nullptr);
    vkFreeMemory(device,imgMemory,nullptr);vkFreeMemory(device,inMemory,nullptr);vkFreeMemory(device,outMemory,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Texture %u pixels, %u mismatches, granularity %ux%u, immutable sampler, texel view, %s\n",
                w*h,bad,granularity.width,granularity.height,
                usePush ? "incremental push and UBO" : "dynamic UBO, 1504 writes and 4 copies");
    EXPECT(!bad);
    return 0;
}
