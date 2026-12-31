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
    const auto srcUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    VkImageFormatProperties props{};
    OK(vkGetPhysicalDeviceImageFormatProperties(pd,format,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
                                                srcUsage,0,&props));
    EXPECT(props.sampleCounts&VK_SAMPLE_COUNT_1_BIT);
    std::printf("Subpass GPU %s, input attachments stage %u set %u\n",gpu.deviceName,
                gpu.limits.maxPerStageDescriptorInputAttachments,gpu.limits.maxDescriptorSetInputAttachments);
    EXPECT(gpu.limits.maxPerStageDescriptorInputAttachments>=2&&gpu.limits.maxDescriptorSetInputAttachments>=2);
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
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdNextSubpass);DEVICE(vkCmdExecuteCommands);DEVICE(vkCmdCopyImageToBuffer);
    DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);DEVICE(vkAllocateDescriptorSets);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);DEVICE(vkUpdateDescriptorSets);DEVICE(vkCmdBindDescriptorSets);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateFramebuffer);DEVICE(vkDestroyFramebuffer);
    DEVICE(vkCreateRenderPass);DEVICE(vkDestroyRenderPass);DEVICE(vkCmdBeginRenderPass);DEVICE(vkCmdEndRenderPass);
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);
    DEVICE(vkCreateGraphicsPipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCmdBindPipeline);DEVICE(vkCmdPushConstants);
    DEVICE(vkCmdDraw);DEVICE(vkCmdSetScissor);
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
// glslangValidator -V --target-env vulkan1.0 -g0 -S frag
// #version 450
// layout(input_attachment_index=0, set=0, binding=0) uniform subpassInput a;
// layout(input_attachment_index=1, set=0, binding=1) uniform subpassInput b;
// layout(location=0) out vec4 result;
// void main() {
//     result = vec4(subpassLoad(a).r, subpassLoad(b).g, subpassLoad(a).b, 1.0);
// }
constexpr uint32_t input_shader[] = {
    0x07230203,0x00010000,0x0008000b,0x00000021,0x00000000,0x00020011,0x00000001,0x00020011,
    0x00000028,0x0006000b,0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,
    0x00000000,0x00000001,0x0006000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00000009,
    0x00030010,0x00000004,0x00000007,0x00040047,0x00000009,0x0000001e,0x00000000,0x00040047,
    0x0000000c,0x00000021,0x00000000,0x00040047,0x0000000c,0x00000022,0x00000000,0x00040047,
    0x0000000c,0x0000002b,0x00000000,0x00040047,0x00000016,0x00000021,0x00000001,0x00040047,
    0x00000016,0x00000022,0x00000000,0x00040047,0x00000016,0x0000002b,0x00000001,0x00020013,
    0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,
    0x00000007,0x00000006,0x00000004,0x00040020,0x00000008,0x00000003,0x00000007,0x0004003b,
    0x00000008,0x00000009,0x00000003,0x00090019,0x0000000a,0x00000006,0x00000006,0x00000000,
    0x00000000,0x00000000,0x00000002,0x00000000,0x00040020,0x0000000b,0x00000000,0x0000000a,
    0x0004003b,0x0000000b,0x0000000c,0x00000000,0x00040015,0x0000000e,0x00000020,0x00000001,
    0x0004002b,0x0000000e,0x0000000f,0x00000000,0x00040017,0x00000010,0x0000000e,0x00000002,
    0x0005002c,0x00000010,0x00000011,0x0000000f,0x0000000f,0x00040015,0x00000013,0x00000020,
    0x00000000,0x0004002b,0x00000013,0x00000014,0x00000000,0x0004003b,0x0000000b,0x00000016,
    0x00000000,0x0004002b,0x00000013,0x00000019,0x00000001,0x0004002b,0x00000013,0x0000001d,
    0x00000002,0x0004002b,0x00000006,0x0000001f,0x3f800000,0x00050036,0x00000002,0x00000004,
    0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003d,0x0000000a,0x0000000d,0x0000000c,
    0x00050062,0x00000007,0x00000012,0x0000000d,0x00000011,0x00050051,0x00000006,0x00000015,
    0x00000012,0x00000000,0x0004003d,0x0000000a,0x00000017,0x00000016,0x00050062,0x00000007,
    0x00000018,0x00000017,0x00000011,0x00050051,0x00000006,0x0000001a,0x00000018,0x00000001,
    0x0004003d,0x0000000a,0x0000001b,0x0000000c,0x00050062,0x00000007,0x0000001c,0x0000001b,
    0x00000011,0x00050051,0x00000006,0x0000001e,0x0000001c,0x00000002,0x00070050,0x00000007,
    0x00000020,0x00000015,0x0000001a,0x0000001e,0x0000001f,0x0003003e,0x00000009,0x00000020,
    0x000100fd,0x00010038,
};
    constexpr uint32_t width=64, height=64, pixels=width*height;
    constexpr uint32_t total=4*pixels;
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
    VkShaderModule input{};
    module.codeSize=sizeof(input_shader);module.pCode=input_shader;
    OK(vkCreateShaderModule(device,&module,nullptr,&input));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType=stages[1].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].pName=stages[1].pName="main";
    stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;stages[0].module=vert;
    stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;stages[1].module=frag;
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};
    VkPipelineLayoutCreateInfo loi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    loi.pushConstantRangeCount=1;loi.pPushConstantRanges=&push;
    VkDescriptorSetLayoutBinding bindings[2]{};
    for(uint32_t i=0;i<2;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount=2;sl.pBindings=bindings;
    VkDescriptorSetLayout setLayout{};
    OK(vkCreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
    loi.setLayoutCount=1;loi.pSetLayouts=&setLayout;
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device,&loi,nullptr,&layout));
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&poolInfo,nullptr,&pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=pool;alloc.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&alloc,&cmd));

    VkCommandBuffer secondary{};
    alloc.level=VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    OK(vkAllocateCommandBuffers(device,&alloc,&secondary));
    VkImage images[3]{};
    VkImageView views[3]{};
    VkDeviceMemory allocations[3]{};
    VkAttachmentDescription descriptions[3]{};
    VkAttachmentReference colors[3]{},inputs[2]{};
    for(uint32_t i=0;i<3;++i) {
        VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        im.imageType=VK_IMAGE_TYPE_2D;im.format=format;im.extent={width,height,1};
        im.mipLevels=im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
        im.usage=i==2 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT : srcUsage;
        OK(vkCreateImage(device,&im,nullptr,&images[i]));
        vkGetImageMemoryRequirements(device,images[i],&req);
        EXPECT(allocate(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,allocations[i]));
        OK(vkBindImageMemory(device,images[i],allocations[i],0));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=images[i];vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        OK(vkCreateImageView(device,&vi,nullptr,&views[i]));
        descriptions[i]={0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                         i==2?VK_ATTACHMENT_STORE_OP_STORE:VK_ATTACHMENT_STORE_OP_DONT_CARE,
                         VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,
                         i==2?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        colors[i]={i,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        if(i<2)inputs[i]={i,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    VkSubpassDescription sub[3]{};
    for(uint32_t i=0;i<3;++i) {
        sub[i].pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub[i].colorAttachmentCount=1;sub[i].pColorAttachments=colors+i;
    }
    const uint32_t preserved=0;
    sub[1].preserveAttachmentCount=1;sub[1].pPreserveAttachments=&preserved;
    sub[2].inputAttachmentCount=2;sub[2].pInputAttachments=inputs;
    constexpr VkSubpassDependency deps[]={
        {0,1,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_DEPENDENCY_BY_REGION_BIT},
        {0,2,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_INPUT_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_DEPENDENCY_BY_REGION_BIT},
        {1,2,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_INPUT_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_DEPENDENCY_BY_REGION_BIT},
        {2,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,0}};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount=3;rp.pAttachments=descriptions;rp.subpassCount=3;rp.pSubpasses=sub;
    rp.dependencyCount=4;rp.pDependencies=deps;
    VkRenderPass pass{};
    OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass=pass;fi.attachmentCount=3;fi.pAttachments=views;
    fi.width=width;fi.height=height;fi.layers=1;
    VkFramebuffer fb{};
    OK(vkCreateFramebuffer(device,&fi,nullptr,&fb));
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,2};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=1;dp.poolSizeCount=1;dp.pPoolSizes=&size;
    VkDescriptorPool descriptors{};
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&descriptors));
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool=descriptors;ai.descriptorSetCount=1;ai.pSetLayouts=&setLayout;
    VkDescriptorSet set{};
    OK(vkAllocateDescriptorSets(device,&ai,&set));
    VkDescriptorImageInfo info[2]{};
    for(uint32_t i=0;i<2;++i) info[i]={VK_NULL_HANDLE,views[i],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet=set;write.descriptorType=VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    write.descriptorCount=2;write.pImageInfo=info;
    vkUpdateDescriptorSets(device,1,&write,0,nullptr);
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
    VkPipeline pipelines[3]{};
    for(uint32_t i=0;i<3;++i) {
        pi.subpass=i;
        if(i==2)stages[1].module=input;
        OK(vkCreateGraphicsPipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipelines[i]));
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkCommandBufferInheritanceInfo inherit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    inherit.renderPass=pass;inherit.subpass=2;inherit.framebuffer=fb;
    begin.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;begin.pInheritanceInfo=&inherit;
    OK(vkBeginCommandBuffer(secondary,&begin));
    vkCmdBindPipeline(secondary,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[2]);
    vkCmdBindDescriptorSets(secondary,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,nullptr);
    VkRect2D full{{0,0},{width,height}};
    vkCmdSetScissor(secondary,0,1,&full);
    vkCmdDraw(secondary,3,1,0,0);
    OK(vkEndCommandBuffer(secondary));
    begin.flags=0;begin.pInheritanceInfo=nullptr;
    OK(vkBeginCommandBuffer(cmd,&begin));
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.framebuffer=fb;render.renderPass=pass;render.renderArea=full;
    vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
    auto draw=[&](VkRect2D area,float red,float green,float blue) {
        const float rgba[]{red,green,blue,1};
        vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,rgba);
        vkCmdSetScissor(cmd,0,1,&area);
        vkCmdDraw(cmd,3,1,0,0);
    };
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[0]);
    draw({{0,0},{width/2,height}},1,0,0);
    draw({{width/2,0},{width/2,height}},0,0,1);
    vkCmdNextSubpass(cmd,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[1]);
    draw({{0,0},{width,height/2}},0,1,0);
    draw({{0,height/2},{width,height/2}},0,0,0);
    vkCmdNextSubpass(cmd,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    vkCmdExecuteCommands(cmd,1,&secondary);
    vkCmdEndRenderPass(cmd);
    VkBufferImageCopy copy{};
    copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    copy.imageExtent={width,height,1};
    vkCmdCopyImageToBuffer(cmd,images[2],VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,output,1,&copy);
    VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    done.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;done.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&done,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    unsigned bad=0;
    for(unsigned i=0;i<pixels;++i) {
        const auto actual=static_cast<const uint32_t*>(mapped)[i];
        const auto expected=(i%width<width/2 ? 0xff0000ffu : 0xffff0000u)|(i/width<height/2 ? 0xff00u : 0u);
        if(actual!=expected && !bad++)std::printf("First mismatch %u actual %08x expected %08x\n",i,actual,expected);
    }
    std::printf("Subpass 3 passes, preserved attachment, two input reads and secondary, %u pixels, %u mismatches\n",pixels,bad);
    EXPECT(!bad);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyDescriptorPool(device,descriptors,nullptr);
    vkDestroyFramebuffer(device,fb,nullptr);vkDestroyRenderPass(device,pass,nullptr);
    for(unsigned i=0;i<3;++i) {
        vkDestroyPipeline(device,pipelines[i],nullptr);
        vkDestroyImageView(device,views[i],nullptr);
        vkDestroyImage(device,images[i],nullptr);
        vkFreeMemory(device,allocations[i],nullptr);
    }
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    vkDestroyShaderModule(device,input,nullptr);
    vkDestroyShaderModule(device,vert,nullptr);vkDestroyShaderModule(device,frag,nullptr);
    vkUnmapMemory(device,host);
    vkDestroyBuffer(device,output,nullptr);vkFreeMemory(device,host,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    return 0;
}
