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
    std::printf("Query GPU %s\n", gpu.deviceName);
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
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    VkQueueFamilyProperties family{};
    n=1;vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,&family);
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCreateQueryPool);DEVICE(vkDestroyQueryPool);DEVICE(vkGetQueryPoolResults);
    DEVICE(vkCmdBeginQuery);DEVICE(vkCmdEndQuery);DEVICE(vkCmdResetQueryPool);
    DEVICE(vkCmdWriteTimestamp);DEVICE(vkCmdCopyQueryPoolResults);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateFramebuffer);DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass);DEVICE(vkDestroyRenderPass);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);
    DEVICE(vkCreateGraphicsPipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCmdBindPipeline);DEVICE(vkCmdPushConstants);
    DEVICE(vkCmdSetStencilCompareMask);DEVICE(vkCmdSetStencilReference);DEVICE(vkCmdSetStencilWriteMask);
    DEVICE(vkCmdDraw);DEVICE(vkCmdSetScissor);DEVICE(vkCmdClearAttachments);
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
    constexpr uint32_t total=64*1024;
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

    VkImage image{};VkImageView view{};VkDeviceMemory imMemory{};
    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    im.imageType=VK_IMAGE_TYPE_2D;im.format=format;im.extent={width,height,1};
    im.mipLevels=im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;im.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    OK(vkCreateImage(device,&im,nullptr,&image));
    vkGetImageMemoryRequirements(device,image,&req);EXPECT(allocate(req,0,imMemory));
    OK(vkBindImageMemory(device,image,imMemory,0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image=image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;
    vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    OK(vkCreateImageView(device,&vi,nullptr,&view));
    VkAttachmentDescription desc{0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.colorAttachmentCount=1;sub.pColorAttachments=&color;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount=1;rp.pAttachments=&desc;rp.subpassCount=1;rp.pSubpasses=&sub;
    VkRenderPass pass{};
    OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass=pass;fi.attachmentCount=1;fi.pAttachments=&view;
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
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState colorState{};
    colorState.colorWriteMask=15;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount=1;blend.pAttachments=&colorState;
    const VkDynamicState mode=VK_DYNAMIC_STATE_SCISSOR;
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount=1;dynamic.pDynamicStates=&mode;
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.stageCount=2;pi.pStages=stages;pi.layout=layout;pi.renderPass=pass;
    pi.pVertexInputState=&vertices;pi.pInputAssemblyState=&assembly;pi.pViewportState=&vp;
    pi.pRasterizationState=&raster;pi.pMultisampleState=&ms;pi.pColorBlendState=&blend;
    pi.pDynamicState=&dynamic;
    VkPipeline pipeline{};
    OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline));
    constexpr uint32_t entries=4100;
    VkQueryPool occ{},timestamps{};
    VkQueryPoolCreateInfo create{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    create.queryType=VK_QUERY_TYPE_OCCLUSION;create.queryCount=entries;
    OK(vkCreateQueryPool(device,&create,nullptr,&occ));
    if(family.timestampValidBits) {
        EXPECT(gpu.limits.timestampPeriod>0);
        create.queryType=VK_QUERY_TYPE_TIMESTAMP;create.queryCount=6;
        OK(vkCreateQueryPool(device,&create,nullptr,&timestamps));
    }
    std::printf("Query timestamp bits %u period %.6f\n",family.timestampValidBits,gpu.limits.timestampPeriod);
    constexpr VkQueryResultFlags wide=VK_QUERY_RESULT_64_BIT, wait=VK_QUERY_RESULT_WAIT_BIT, avail=VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    constexpr uint64_t sentinel=0xa7a7a7a7a7a7a7a7ull;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    struct Result{uint64_t value,ready,pad;};
    for(unsigned round=0;round<2;++round) {
        std::memset(mapped,0xa7,total);
        OK(vkBeginCommandBuffer(cmd,&begin));
        vkCmdResetQueryPool(cmd,occ,0,entries);
        if(timestamps)vkCmdResetQueryPool(cmd,timestamps,0,6);
        OK(vkEndCommandBuffer(cmd));
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));OK(vkQueueWaitIdle(queue));
        OK(vkResetCommandPool(device,pool,0));
        Result unset{sentinel,sentinel,sentinel};
        EXPECT(vkGetQueryPoolResults(device,occ,1,1,sizeof(unset),&unset,sizeof(unset),wide|avail)==VK_NOT_READY);
        EXPECT(unset.value==sentinel && unset.ready==0 && unset.pad==sentinel);
        OK(vkBeginCommandBuffer(cmd,&begin));
        if(timestamps) {
            vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,timestamps,0);
            vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,timestamps,1);
        }
        VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        render.renderPass=pass;render.framebuffer=fb;render.renderArea.extent={width,height};
        vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
        VkRect2D scissor{{0,0},{width,height}};
        vkCmdSetScissor(cmd,0,1,&scissor);vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        const float rgba[]{1,0,0,1};vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,rgba);
        vkCmdBeginQuery(cmd,occ,0,0);vkCmdDraw(cmd,3,1,0,0);vkCmdEndQuery(cmd,occ,0);
        vkCmdBeginQuery(cmd,occ,1,0);vkCmdEndQuery(cmd,occ,1);
        vkCmdBeginQuery(cmd,occ,entries-1,0);vkCmdDraw(cmd,3,1,0,0);vkCmdEndQuery(cmd,occ,entries-1);
        vkCmdEndRenderPass(cmd);
        if(timestamps) {
            for(uint32_t i=2;i<6;++i)vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,timestamps,i);
            vkCmdCopyQueryPoolResults(cmd,timestamps,1,4,output,0,8,wide|wait);
            vkCmdCopyQueryPoolResults(cmd,timestamps,0,6,output,256,24,wide|wait|avail);
            vkCmdCopyQueryPoolResults(cmd,timestamps,0,6,output,1536,12,wait|avail);
            vkCmdCopyQueryPoolResults(cmd,timestamps,0,6,output,3080,16,wide|wait|avail);
        }
        vkCmdCopyQueryPoolResults(cmd,occ,0,2,output,1024,24,wide|wait|avail);
        vkCmdCopyQueryPoolResults(cmd,occ,5,1,output,2048,16,wide|avail);
        VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        done.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;done.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&done,0,nullptr,0,nullptr);
        OK(vkEndCommandBuffer(cmd));
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        Result first[2]{{sentinel,sentinel,sentinel},{sentinel,sentinel,sentinel}};
        OK(vkGetQueryPoolResults(device,occ,0,2,sizeof(first)-8,first,24,wide|wait|avail));
        OK(vkQueueWaitIdle(queue));
        EXPECT(first[0].value && !first[1].value && first[0].ready && first[1].ready);
        EXPECT(first[0].pad==sentinel && first[1].pad==sentinel);
        uint32_t small[5]{0,0,0xa7a7a7a7,0,0};
        OK(vkGetQueryPoolResults(device,occ,0,2,sizeof(small),small,12,avail));
        EXPECT(small[0] && small[1] && small[2]==0xa7a7a7a7 && !small[3] && small[4]);
        std::vector<Result> results(entries,Result{sentinel,sentinel,sentinel});
        rc=vkGetQueryPoolResults(device,occ,0,entries,results.size()*sizeof(Result),results.data(),24,wide|avail);
        EXPECT(rc==VK_NOT_READY);
        for(uint32_t i=0;i<entries;++i) {
            const auto r=results[i];
            EXPECT(r.pad==sentinel);
            if(i==0||i==entries-1)EXPECT(r.ready && r.value);
            else if(i==1)EXPECT(r.ready && !r.value);
            else EXPECT(!r.ready && r.value==sentinel);
        }
        const auto* data=static_cast<const uint8_t*>(mapped);
        for(unsigned i=0;i<2;++i) {
            Result r{};std::memcpy(&r,data+1024+i*24,24);
            EXPECT(r.value==first[i].value && r.ready && r.pad==sentinel);
        }
        Result skipped{};std::memcpy(&skipped,data+2048,24);
        // Availability zero leaves the GPU result payload unspecified.
        EXPECT(skipped.ready==0 && skipped.pad==sentinel);
        if(timestamps) {
            Result ticks[6];std::memset(ticks,0xa7,sizeof(ticks));
            OK(vkGetQueryPoolResults(device,timestamps,0,6,sizeof(ticks),ticks,24,wide|avail|wait));
            uint32_t words[6][3];std::memset(words,0xa7,sizeof(words));
            OK(vkGetQueryPoolResults(device,timestamps,0,6,sizeof(words),words,12,wait|avail));
            for(unsigned i=0;i<6;++i) {
                Result r{};std::memcpy(&r,data+256+24*i,24);
                EXPECT(ticks[i].ready && ticks[i].pad==sentinel);
                EXPECT(r.value==ticks[i].value && r.ready && r.pad==sentinel);
                uint32_t gpu[3];std::memcpy(gpu,data+1536+i*12,sizeof(gpu));
                // Vulkan 1.0 permits either saturation or wrap on 32-bit overflow.
                auto valid=[&](uint32_t v) {return v==uint32_t(ticks[i].value) || (v==UINT32_MAX && ticks[i].value>UINT32_MAX);};
                EXPECT(valid(gpu[0]) && valid(words[i][0]) && gpu[1] && words[i][1]);
                EXPECT(gpu[2]==0xa7a7a7a7 && words[i][2]==0xa7a7a7a7);
                uint64_t offset[2];std::memcpy(offset,data+3080+i*16,sizeof(offset));
                EXPECT(offset[0]==ticks[i].value && offset[1]);
            }
            for(unsigned i=0;i<4;++i) {
                uint64_t value;std::memcpy(&value,data+i*8,8);
                EXPECT(value==ticks[i+1].value);
            }
            EXPECT(ticks[5].value!=ticks[0].value);
        }
        std::printf("Query round %u visible %llu empty %llu %u results, padding, unavailable, 32/64-bit timestamps and GPU copy OK\n",
                    round,(unsigned long long)first[0].value,(unsigned long long)first[1].value,entries);
        OK(vkResetCommandPool(device,pool,0));
    }
    if(timestamps)vkDestroyQueryPool(device,timestamps,nullptr);
    vkDestroyQueryPool(device,occ,nullptr);
    vkDestroyPipeline(device,pipeline,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    vkDestroyImageView(device,view,nullptr);vkDestroyImage(device,image,nullptr);
    vkFreeMemory(device,imMemory,nullptr);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyShaderModule(device,vert,nullptr);vkDestroyShaderModule(device,frag,nullptr);
    vkUnmapMemory(device,host);
    vkDestroyBuffer(device,output,nullptr);vkFreeMemory(device,host,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    return 0;
}
