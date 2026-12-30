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
    LOAD(vkEnumerateDeviceExtensionProperties);
    const char* ext=VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&ext;
    uint32_t count{};
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&count,nullptr));
    std::vector<VkExtensionProperties> exts(count);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&count,exts.data()));
    bool present=false;
    for(const auto& e:exts) if(!std::strcmp(e.extensionName,ext)) {
        EXPECT(e.specVersion==VK_KHR_MAINTENANCE1_SPEC_VERSION);
        present=true;
    }
    if(!present) {
        EXPECT(vkCreateDevice(pd,&di,nullptr,&device)==VK_ERROR_EXTENSION_NOT_PRESENT);
        vkDestroyInstance(instance,nullptr);
        std::printf("maintenance1 unavailable, unsupported request rejected\n");
        return 0;
    }
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(pd,format,&properties);
    constexpr auto required=VK_FORMAT_FEATURE_TRANSFER_SRC_BIT_KHR|VK_FORMAT_FEATURE_TRANSFER_DST_BIT_KHR;
    EXPECT((properties.optimalTilingFeatures&required)==required);
    std::printf("maintenance1 %s transfers %x\n",gpu.deviceName,properties.optimalTilingFeatures);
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
    DEVICE(vkTrimCommandPoolKHR);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);
    DEVICE(vkCreateGraphicsPipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCmdBindPipeline);DEVICE(vkCmdPushConstants);
    DEVICE(vkCmdDraw);DEVICE(vkCmdSetViewport);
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
// layout(location=0) out float y;
// void main() {
//     const vec2 positions[3]=vec2[3](vec2(-1,-1),vec2(3,-1),vec2(-1,3));
//     vec2 pos=positions[gl_VertexIndex];
//     gl_Position=vec4(pos,0,1);
//     y=pos.y;
// }
constexpr uint32_t vert_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x0000002f,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0008000f,0x00000000,0x00000004,0x6e69616d,0x00000000,0x00000015,0x00000020,0x0000002b,
    0x00040047,0x00000015,0x0000000b,0x0000002a,0x00030047,0x0000001e,0x00000002,0x00050048,
    0x0000001e,0x00000000,0x0000000b,0x00000000,0x00050048,0x0000001e,0x00000001,0x0000000b,
    0x00000001,0x00050048,0x0000001e,0x00000002,0x0000000b,0x00000003,0x00050048,0x0000001e,
    0x00000003,0x0000000b,0x00000004,0x00040047,0x0000002b,0x0000001e,0x00000000,0x00020013,
    0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,
    0x00000007,0x00000006,0x00000002,0x00040020,0x00000008,0x00000007,0x00000007,0x00040015,
    0x0000000a,0x00000020,0x00000000,0x0004002b,0x0000000a,0x0000000b,0x00000003,0x0004001c,
    0x0000000c,0x00000007,0x0000000b,0x0004002b,0x00000006,0x0000000d,0xbf800000,0x0005002c,
    0x00000007,0x0000000e,0x0000000d,0x0000000d,0x0004002b,0x00000006,0x0000000f,0x40400000,
    0x0005002c,0x00000007,0x00000010,0x0000000f,0x0000000d,0x0005002c,0x00000007,0x00000011,
    0x0000000d,0x0000000f,0x0006002c,0x0000000c,0x00000012,0x0000000e,0x00000010,0x00000011,
    0x00040015,0x00000013,0x00000020,0x00000001,0x00040020,0x00000014,0x00000001,0x00000013,
    0x0004003b,0x00000014,0x00000015,0x00000001,0x00040020,0x00000017,0x00000007,0x0000000c,
    0x00040017,0x0000001b,0x00000006,0x00000004,0x0004002b,0x0000000a,0x0000001c,0x00000001,
    0x0004001c,0x0000001d,0x00000006,0x0000001c,0x0006001e,0x0000001e,0x0000001b,0x00000006,
    0x0000001d,0x0000001d,0x00040020,0x0000001f,0x00000003,0x0000001e,0x0004003b,0x0000001f,
    0x00000020,0x00000003,0x0004002b,0x00000013,0x00000021,0x00000000,0x0004002b,0x00000006,
    0x00000023,0x00000000,0x0004002b,0x00000006,0x00000024,0x3f800000,0x00040020,0x00000028,
    0x00000003,0x0000001b,0x00040020,0x0000002a,0x00000003,0x00000006,0x0004003b,0x0000002a,
    0x0000002b,0x00000003,0x00040020,0x0000002c,0x00000007,0x00000006,0x00050036,0x00000002,
    0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x00000008,0x00000009,
    0x00000007,0x0004003b,0x00000017,0x00000018,0x00000007,0x0004003d,0x00000013,0x00000016,
    0x00000015,0x0003003e,0x00000018,0x00000012,0x00050041,0x00000008,0x00000019,0x00000018,
    0x00000016,0x0004003d,0x00000007,0x0000001a,0x00000019,0x0003003e,0x00000009,0x0000001a,
    0x0004003d,0x00000007,0x00000022,0x00000009,0x00050051,0x00000006,0x00000025,0x00000022,
    0x00000000,0x00050051,0x00000006,0x00000026,0x00000022,0x00000001,0x00070050,0x0000001b,
    0x00000027,0x00000025,0x00000026,0x00000023,0x00000024,0x00050041,0x00000028,0x00000029,
    0x00000020,0x00000021,0x0003003e,0x00000029,0x00000027,0x00050041,0x0000002c,0x0000002d,
    0x00000009,0x0000001c,0x0004003d,0x00000006,0x0000002e,0x0000002d,0x0003003e,0x0000002b,
    0x0000002e,0x000100fd,0x00010038,
};
// glslangValidator -V --target-env vulkan1.0 -g0 -S frag
// #version 450
// layout(location=0) in float y;
// layout(location=0) out vec4 color;
// void main() {
//     color=vec4(y<0 ? 1 : 0,y<0 ? 0 : 1,gl_FrontFacing ? 1 : 0,1);
// }
constexpr uint32_t frag_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000020,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0008000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00000009,0x0000000b,0x0000001a,
    0x00030010,0x00000004,0x00000007,0x00040047,0x00000009,0x0000001e,0x00000000,0x00040047,
    0x0000000b,0x0000001e,0x00000000,0x00040047,0x0000001a,0x0000000b,0x00000011,0x00020013,
    0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,
    0x00000007,0x00000006,0x00000004,0x00040020,0x00000008,0x00000003,0x00000007,0x0004003b,
    0x00000008,0x00000009,0x00000003,0x00040020,0x0000000a,0x00000001,0x00000006,0x0004003b,
    0x0000000a,0x0000000b,0x00000001,0x0004002b,0x00000006,0x0000000d,0x00000000,0x00020014,
    0x0000000e,0x00040015,0x00000010,0x00000020,0x00000001,0x0004002b,0x00000010,0x00000011,
    0x00000001,0x0004002b,0x00000010,0x00000012,0x00000000,0x00040020,0x00000019,0x00000001,
    0x0000000e,0x0004003b,0x00000019,0x0000001a,0x00000001,0x0004002b,0x00000006,0x0000001e,
    0x3f800000,0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,
    0x0004003d,0x00000006,0x0000000c,0x0000000b,0x000500b8,0x0000000e,0x0000000f,0x0000000c,
    0x0000000d,0x000600a9,0x00000010,0x00000013,0x0000000f,0x00000011,0x00000012,0x0004006f,
    0x00000006,0x00000014,0x00000013,0x0004003d,0x00000006,0x00000015,0x0000000b,0x000500b8,
    0x0000000e,0x00000016,0x00000015,0x0000000d,0x000600a9,0x00000010,0x00000017,0x00000016,
    0x00000012,0x00000011,0x0004006f,0x00000006,0x00000018,0x00000017,0x0004003d,0x0000000e,
    0x0000001b,0x0000001a,0x000600a9,0x00000010,0x0000001c,0x0000001b,0x00000011,0x00000012,
    0x0004006f,0x00000006,0x0000001d,0x0000001c,0x00070050,0x00000007,0x0000001f,0x00000014,
    0x00000018,0x0000001d,0x0000001e,0x0003003e,0x00000009,0x0000001f,0x000100fd,0x00010038,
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
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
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

    const VkViewport cases[]={{0,0,64,64,0,1},{0,64,64,-64,0,1},{8,48,48,-32,0,1},{0,32,64,0,0,1}};
    const VkDynamicState state=VK_DYNAMIC_STATE_VIEWPORT;
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount=1;dynamic.pDynamicStates=&state;
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&cp,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    unsigned results=0,failures=0;
    for(unsigned dyn=0;dyn<2;++dyn) for(unsigned k=0;k<4;++k) {
        viewport=cases[k];
        views.pViewports=dyn?nullptr:&viewport;
        pi.pDynamicState=dyn?&dynamic:nullptr;
        VkPipeline pipeline{};
        OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline));
        OK(vkResetCommandPool(device,pool,0));
        OK(vkBeginCommandBuffer(cmd,&begin));
        VkClearValue bg{};bg.color.float32[2]=1;bg.color.float32[3]=1;
        VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        render.renderPass=pass;render.framebuffer=fb;render.renderArea.extent={w,h};render.clearValueCount=1;render.pClearValues=&bg;
        vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        if(dyn)vkCmdSetViewport(cmd,0,1,&viewport);
        // Trimming a pool cannot reset live command buffers in any state.
        vkTrimCommandPoolKHR(device,pool,0);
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
        for(unsigned repeat=0;repeat<2;++repeat) {
            vkTrimCommandPoolKHR(device,pool,0);
            OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
            OK(vkQueueWaitIdle(queue));
            void* data{};
            OK(vkMapMemory(device,outMemory,0,bytes,0,&data));
            unsigned bad=0;
            for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x){
                const auto* pixel=static_cast<const unsigned char*>(data)+4*(y*w+x);
                const bool inside=k!=3&&(k!=2||(x>=8&&x<56&&y>=16&&y<48));
                const bool flipped=viewport.height<0;
                const bool red=(y<32)!=flipped;
                const int r=inside&&red?255:0;
                const int g=inside&&!red?255:0;
                const int b=!inside||flipped?255:0;
                if(std::abs(pixel[0]-r)>1||std::abs(pixel[1]-g)>1||std::abs(pixel[2]-b)>1||pixel[3]!=255){
                    if(!bad)std::printf("First mismatch at %u,%u: %u %u %u %u, expected %d %d %d 255\n",x,y,pixel[0],pixel[1],pixel[2],pixel[3],r,g,b);
                    ++bad;
                }
            }
            std::memset(data,0x5a,bytes);
            vkUnmapMemory(device,outMemory);
            if(bad)std::printf("Viewport dynamic=%u k=%u repeat=%u mismatches=%u\n",dyn,k,repeat,bad);
            failures+=bad;
            results+=w*h;
        }
        vkDestroyPipeline(device,pipeline,nullptr);
    }
    vkDestroyShaderModule(device,vert,nullptr);vkDestroyShaderModule(device,frag,nullptr);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyImageView(device,view,nullptr);vkDestroyImage(device,image,nullptr);
    vkDestroyBuffer(device,output,nullptr);
    vkFreeMemory(device,imgMemory,nullptr);vkFreeMemory(device,outMemory,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Viewport, winding and trim replay %u pixels, %u mismatches\n",results,failures);
    EXPECT(!failures);
    return 0;
}
