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
    EXPECT(gpu.limits.framebufferDepthSampleCounts & VK_SAMPLE_COUNT_1_BIT);
    EXPECT(gpu.limits.framebufferStencilSampleCounts & VK_SAMPLE_COUNT_1_BIT);
    std::printf("Secondary GPU %s\n", gpu.deviceName);
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkCreateImage);DEVICE(vkDestroyImage);DEVICE(vkGetImageMemoryRequirements);DEVICE(vkBindImageMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool);DEVICE(vkResetCommandPool);DEVICE(vkDestroyCommandPool);DEVICE(vkAllocateCommandBuffers);
    DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);DEVICE(vkResetCommandBuffer);
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdClearDepthStencilImage);DEVICE(vkCmdCopyImageToBuffer);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateFramebuffer);DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass);DEVICE(vkDestroyRenderPass);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);
    DEVICE(vkCreateGraphicsPipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCmdBindPipeline);DEVICE(vkCmdPushConstants);
    DEVICE(vkCmdSetStencilCompareMask);DEVICE(vkCmdSetStencilReference);DEVICE(vkCmdSetStencilWriteMask);
    DEVICE(vkCmdDraw);DEVICE(vkCmdSetScissor);DEVICE(vkCmdClearAttachments);
    DEVICE(vkCmdExecuteCommands);DEVICE(vkFreeCommandBuffers);DEVICE(vkCmdCopyBuffer);
    DEVICE(vkCreateEvent);DEVICE(vkDestroyEvent);DEVICE(vkGetEventStatus);DEVICE(vkResetEvent);
    DEVICE(vkCmdSetEvent);DEVICE(vkCmdWaitEvents);
    VkEvent event{};
    VkEventCreateInfo eventInfo{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    OK(vkCreateEvent(device,&eventInfo,nullptr,&event));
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
// layout(push_constant) uniform Color { vec4 rgba; } color;
// layout(location = 0) out vec4 result;
// void main() {
//     result = color.rgba;
// }
constexpr uint32_t frag_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000012,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0006000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00000009,0x00030010,0x00000004,
    0x00000007,0x00040047,0x00000009,0x0000001e,0x00000000,0x00030047,0x0000000a,0x00000002,
    0x00050048,0x0000000a,0x00000000,0x00000023,0x00000000,0x00020013,0x00000002,0x00030021,
    0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,
    0x00000004,0x00040020,0x00000008,0x00000003,0x00000007,0x0004003b,0x00000008,0x00000009,
    0x00000003,0x0003001e,0x0000000a,0x00000007,0x00040020,0x0000000b,0x00000009,0x0000000a,
    0x0004003b,0x0000000b,0x0000000c,0x00000009,0x00040015,0x0000000d,0x00000020,0x00000001,
    0x0004002b,0x0000000d,0x0000000e,0x00000000,0x00040020,0x0000000f,0x00000009,0x00000007,
    0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x00050041,
    0x0000000f,0x00000010,0x0000000c,0x0000000e,0x0004003d,0x00000007,0x00000011,0x00000010,
    0x0003003e,0x00000009,0x00000011,0x000100fd,0x00010038,
};
    constexpr uint32_t width=64, height=64, pixels=width*height;
    constexpr uint32_t stride=width+8, depthOffset=4*pixels+stride*height;
    constexpr uint32_t cpuOffset=depthOffset+4*pixels,total=cpuOffset+512;
    VkBuffer output{};
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size=total;buffer.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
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
    OK(vkCreateShaderModule(device,&module,nullptr,&vert));
    module.codeSize=sizeof(frag_shader);module.pCode=frag_shader;
    OK(vkCreateShaderModule(device,&module,nullptr,&frag));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType=stages[1].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].pName=stages[1].pName="main";
    stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;stages[0].module=vert;
    stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;stages[1].module=frag;
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};
    VkPipelineLayoutCreateInfo loi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    loi.pushConstantRangeCount=1;loi.pPushConstantRanges=&push;
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device,&loi,nullptr,&layout));
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&poolInfo,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));

    VkCommandPool childPool{};
    poolInfo.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    OK(vkCreateCommandPool(device,&poolInfo,nullptr,&childPool));
    alloc.commandPool=childPool;alloc.level=VK_COMMAND_BUFFER_LEVEL_SECONDARY;alloc.commandBufferCount=6;
    VkCommandBuffer children[6]{};
    OK(vkAllocateCommandBuffers(device,&alloc,children));
    uint32_t tested=0;
    for (auto depthFormat : {VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D24_UNORM_S8_UINT}) {
        constexpr VkImageAspectFlags ds=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        constexpr VkImageUsageFlags depthUsage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkImageFormatProperties props{};
        if (vkGetPhysicalDeviceImageFormatProperties(pd,depthFormat,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
                                                     depthUsage,0,&props)!=VK_SUCCESS) continue;
        VkFormatProperties fmt{};
        vkGetPhysicalDeviceFormatProperties(pd,depthFormat,&fmt);
        EXPECT(fmt.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
        EXPECT(!(fmt.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT));
        std::memset(mapped,0xa7,total);
        VkImage images[2]{};
        VkImageView views[2]{};
        VkDeviceMemory mem[2]{};
        for (uint32_t i=0;i<2;++i) {
            VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            im.imageType=VK_IMAGE_TYPE_2D;im.format=i?format:depthFormat;
            im.extent={width,height,1};im.mipLevels=im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
            im.usage=i ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT : depthUsage;
            OK(vkCreateImage(device,&im,nullptr,&images[i]));
            vkGetImageMemoryRequirements(device,images[i],&req);
            EXPECT(allocate(req,0,mem[i]));
            OK(vkBindImageMemory(device,images[i],mem[i],0));
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image=images[i];vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=im.format;
            vi.subresourceRange={i ? VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT) : ds,0,1,0,1};
            OK(vkCreateImageView(device,&vi,nullptr,&views[i]));
        }
        constexpr auto depthLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        constexpr auto readLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        constexpr auto depthStages=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto depthWrites=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        constexpr auto depthAccess=depthWrites|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        VkAttachmentDescription attachments[]{
            {0,depthFormat,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
             VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,depthLayout,depthLayout},
            {0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,
             VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,readLayout}
        };
        VkAttachmentReference depth{0,depthLayout},color{1,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkRenderPass passes[2]{};
        VkFramebuffer framebuffers[2]{};
        for (uint32_t i=0;i<2;++i) {
            VkSubpassDescription sub{};
            sub.pDepthStencilAttachment=&depth;
            if (i) {
                sub.colorAttachmentCount=1;sub.pColorAttachments=&color;
                attachments[0].finalLayout=readLayout;
            }
            VkSubpassDependency dep{
                0,VK_SUBPASS_EXTERNAL,depthStages|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VkPipelineStageFlags(i?VK_PIPELINE_STAGE_TRANSFER_BIT:depthStages),depthWrites|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VkAccessFlags(i?VK_ACCESS_TRANSFER_READ_BIT:depthAccess),0};
            VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            rp.attachmentCount=i+1;rp.pAttachments=attachments;rp.subpassCount=1;rp.pSubpasses=&sub;
            rp.dependencyCount=1;rp.pDependencies=&dep;
            OK(vkCreateRenderPass(device,&rp,nullptr,&passes[i]));
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass=passes[i];fb.attachmentCount=i+1;fb.pAttachments=views;
            fb.width=width;fb.height=height;fb.layers=1;
            OK(vkCreateFramebuffer(device,&fb,nullptr,&framebuffers[i]));
        }
        VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0,0,width,height,0,1};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=vp.scissorCount=1;vp.pViewports=&viewport;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState colorState{};
        colorState.colorWriteMask=15;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=1;blend.pAttachments=&colorState;
        const VkDynamicState states[]={VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
            VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount=4;dynamic.pDynamicStates=states;
        VkPipeline pipelines[3]{};
        for (uint32_t i=0;i<3;++i) {
            VkPipelineDepthStencilStateCreateInfo test{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            test.depthTestEnable=test.stencilTestEnable=VK_TRUE;
            test.depthWriteEnable=i==0;
            test.depthCompareOp=i==2?VK_COMPARE_OP_EQUAL:VK_COMPARE_OP_LESS;
            test.front.failOp=VK_STENCIL_OP_ZERO;
            test.front.passOp=i?VK_STENCIL_OP_KEEP:VK_STENCIL_OP_REPLACE;
            test.front.depthFailOp=i==1?VK_STENCIL_OP_INCREMENT_AND_CLAMP:VK_STENCIL_OP_ZERO;
            test.front.compareOp=i?VK_COMPARE_OP_EQUAL:VK_COMPARE_OP_ALWAYS;
            test.back=test.front;
            VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            pi.stageCount=i?2:1;pi.pStages=stages;pi.layout=layout;pi.renderPass=passes[i?1:0];
            pi.pVertexInputState=&vertices;pi.pInputAssemblyState=&assembly;pi.pViewportState=&vp;
            pi.pRasterizationState=&raster;pi.pMultisampleState=&samples;pi.pColorBlendState=i?&blend:nullptr;
            pi.pDepthStencilState=&test;pi.pDynamicState=&dynamic;
            OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipelines[i]));
        }

        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cmd,&begin));
        VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo childBegin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        childBegin.pInheritanceInfo=&inheritance;
        childBegin.flags=VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        OK(vkBeginCommandBuffer(children[0],&childBegin));
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.image=images[0];barrier.subresourceRange={ds,0,1,0,1};
        barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        vkCmdPipelineBarrier(children[0],VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,0,nullptr,0,nullptr,1,&barrier);
        VkClearDepthStencilValue initial{0.5f,0xb0};
        vkCmdClearDepthStencilImage(children[0],images[0],barrier.newLayout,&initial,1,&barrier.subresourceRange);
        initial={};
        barrier.srcAccessMask=barrier.dstAccessMask;barrier.dstAccessMask=depthAccess;
        barrier.oldLayout=barrier.newLayout;barrier.newLayout=depthLayout;
        vkCmdPipelineBarrier(children[0],VK_PIPELINE_STAGE_TRANSFER_BIT,depthStages,0,0,nullptr,0,nullptr,1,&barrier);
        vkCmdSetEvent(children[0],event,VK_PIPELINE_STAGE_TRANSFER_BIT);
        OK(vkEndCommandBuffer(children[0]));
        OK(vkBeginCommandBuffer(children[1],&childBegin));
        vkCmdWaitEvents(children[1],1,&event,VK_PIPELINE_STAGE_TRANSFER_BIT,depthStages,0,nullptr,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(children[1]));
        VkCommandBuffer group[]{children[0],children[1]};
        vkCmdExecuteCommands(cmd,2,group);
        std::memset(group,0,sizeof(group));
        childBegin.flags|=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
        VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        render.renderPass=passes[0];render.framebuffer=framebuffers[0];render.renderArea.extent={width,height};
        vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        inheritance.renderPass=passes[0];inheritance.framebuffer=framebuffers[0];
        OK(vkBeginCommandBuffer(children[2],&childBegin));
        VkRect2D scissor{{0,0},{width,height}};
        vkCmdSetScissor(children[2],0,1,&scissor);
        vkCmdSetStencilCompareMask(children[2],VK_STENCIL_FACE_FRONT_BIT,15);
        vkCmdSetStencilCompareMask(children[2],VK_STENCIL_FACE_BACK_BIT,15);
        vkCmdSetStencilWriteMask(children[2],VK_STENCIL_FACE_FRONT_AND_BACK,15);
        vkCmdSetStencilReference(children[2],VK_STENCIL_FACE_FRONT_AND_BACK,0x5a);
        vkCmdBindPipeline(children[2],VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[0]);
        vkCmdDraw(children[2],3,1,0,0);  // write depth 0 and update stencil low nibble to 0xa
        OK(vkEndCommandBuffer(children[2]));
        vkCmdExecuteCommands(cmd,1,&children[2]);
        vkCmdEndRenderPass(cmd);
        VkClearValue clears[2]{};
        clears[1].color.float32[2]=clears[1].color.float32[3]=1;
        render.renderPass=passes[1];render.framebuffer=framebuffers[1];
        render.clearValueCount=2;render.pClearValues=clears;
        vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        inheritance.renderPass=passes[1];inheritance.framebuffer=VK_NULL_HANDLE;
        OK(vkBeginCommandBuffer(children[3],&childBegin));
        vkCmdSetScissor(children[3],0,1,&scissor);
        vkCmdSetStencilCompareMask(children[3],VK_STENCIL_FACE_FRONT_AND_BACK,15);
        vkCmdSetStencilWriteMask(children[3],VK_STENCIL_FACE_FRONT_AND_BACK,15);
        vkCmdSetStencilReference(children[3],VK_STENCIL_FACE_FRONT_AND_BACK,0x5a);
        clears[1]={};
        vkCmdBindPipeline(children[3],VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[1]);
        const float red[]{1,0,0,1},green[]{0,1,0,1};
        vkCmdPushConstants(children[3],layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,red);
        vkCmdDraw(children[3],3,1,0,0);  // depth fail increments stencil to 0xbb
        vkCmdSetStencilReference(children[3],VK_STENCIL_FACE_FRONT_AND_BACK,0x0b);
        vkCmdBindPipeline(children[3],VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[2]);
        scissor.extent.width=width/2;
        vkCmdSetScissor(children[3],0,1,&scissor);
        vkCmdPushConstants(children[3],layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,green);
        vkCmdDraw(children[3],3,1,0,0);
        VkClearAttachment clear[2]{};
        clear[0].aspectMask=ds;clear[0].clearValue.depthStencil={1,0x95};
        clear[1].aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
        clear[1].clearValue.color.float32[0]=clear[1].clearValue.color.float32[3]=1;
        VkClearRect rect{{{16,40},{32,16}},0,1};
        vkCmdClearAttachments(children[3],2,clear,1,&rect);
        std::memset(clear,0,sizeof(clear));
        OK(vkEndCommandBuffer(children[3]));
        vkCmdExecuteCommands(cmd,1,&children[3]);
        vkCmdEndRenderPass(cmd);
        childBegin.flags=VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        inheritance.renderPass=VK_NULL_HANDLE;
        OK(vkBeginCommandBuffer(children[4],&childBegin));
        VkBufferImageCopy copy{};
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        copy.imageExtent={width,height,1};
        vkCmdCopyImageToBuffer(children[4],images[1],readLayout,output,1,&copy);
        VkBufferImageCopy regions[2]{copy,copy};
        regions[0].bufferOffset=pixels*4;regions[0].bufferRowLength=stride;
        regions[0].imageSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;
        regions[1].bufferOffset=depthOffset;regions[1].imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
        vkCmdCopyImageToBuffer(children[4],images[0],readLayout,output,2,regions);
        OK(vkEndCommandBuffer(children[4]));
        OK(vkBeginCommandBuffer(children[5],&childBegin));
        VkBufferCopy mirror{cpuOffset,cpuOffset+256,256};
        vkCmdCopyBuffer(children[5],output,output,1,&mirror);
        OK(vkEndCommandBuffer(children[5]));
        vkCmdExecuteCommands(cmd,2,children+4);
        VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        done.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;done.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&done,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
        for(unsigned round=0;round<3;++round) {
            auto* src=static_cast<uint8_t*>(mapped)+cpuOffset;
            for(unsigned i=0;i<256;++i)src[i]=uint8_t(i+round*31);
            OK(vkResetEvent(device,event));
            OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
            OK(vkQueueWaitIdle(queue));
            EXPECT(vkGetEventStatus(device,event)==VK_EVENT_SET);
            EXPECT(!std::memcmp(src,src+256,256));
        }
        const auto* data=static_cast<const uint8_t*>(mapped);
        uint32_t mismatch=0;
        for (uint32_t y=0;y<height;++y) {
            for (uint32_t x=0;x<width;++x) {
                const uint32_t index=y*width+x;
                const bool reset=x>=16&&x<48&&y>=40&&y<56;
                uint32_t rgba,z;
                std::memcpy(&rgba,data+index*4,4);
                std::memcpy(&z,data+depthOffset+index*4,4);
                uint32_t zmax=0x3f800000;
                if (depthFormat==VK_FORMAT_D24_UNORM_S8_UINT) { zmax=0xffffff;z&=zmax; }
                const uint32_t stencil=data[4*pixels+y*stride+x];
                const uint32_t expected=reset?0xff0000ff:(x<width/2?0xff00ff00:0xffff0000);
                if (rgba!=expected || stencil!=(reset?0x95:0xbb) || z!=(reset?zmax:0)) {
                    if (!mismatch++) std::printf("First mismatch %u,%u rgba %08x depth %08x stencil %02x\n",x,y,rgba,z,stencil);
                }
            }
            for (uint32_t x=width;x<stride;++x) EXPECT(data[4*pixels+y*stride+x]==0xa7);
        }
        std::printf("Secondary format %d, %u pixels, %u mismatches, six buffers, two passes, three mapped submissions\n",
                    int(depthFormat), pixels, mismatch);
        EXPECT(!mismatch);
        ++tested;
        OK(vkResetCommandPool(device,childPool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT));
        OK(vkResetCommandPool(device,pool,0));
        for (auto pipeline : pipelines) vkDestroyPipeline(device,pipeline,nullptr);
        for (auto fb : framebuffers) vkDestroyFramebuffer(device,fb,nullptr);
        for (auto pass : passes) vkDestroyRenderPass(device,pass,nullptr);
        for (auto view : views) vkDestroyImageView(device,view,nullptr);
        for (auto im : images) vkDestroyImage(device,im,nullptr);
        for (auto allocation : mem) vkFreeMemory(device,allocation,nullptr);
    }
    EXPECT(tested);
    vkFreeCommandBuffers(device,childPool,6,children);
    vkDestroyCommandPool(device,childPool,nullptr);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyEvent(device,event,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyShaderModule(device,vert,nullptr);vkDestroyShaderModule(device,frag,nullptr);
    vkUnmapMemory(device,host);
    vkDestroyBuffer(device,output,nullptr);vkFreeMemory(device,host,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    return 0;
}
