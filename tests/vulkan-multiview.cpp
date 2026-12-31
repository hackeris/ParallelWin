// Sparse multiview masks, a nonzero base layer and view offsets. Render
// two inputs in primary subpasses, combine them in a secondary and
// verify the actual layers, including both vertex and fragment ViewIndex.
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
    const bool pass2=argc>1&&!std::strcmp(argv[1],"renderpass2");
    std::setbuf(stdout,nullptr);
#ifdef _WIN32
    const auto dll=LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
#else
    if (auto path = std::getenv("PNT_TEST_MANIFEST")) EXPECT(!setenv("VK_DRIVER_FILES", path, 1));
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
    const char* properties2=VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    ci.enabledExtensionCount=1;ci.ppEnabledExtensionNames=&properties2;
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
    LOAD(vkGetPhysicalDeviceFeatures2KHR);LOAD(vkGetPhysicalDeviceProperties2KHR);
    LOAD(vkEnumerateDeviceExtensionProperties);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> exts(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,exts.data()));
    auto has=[&](const char* name) {
        for(const auto& e:exts) if(!std::strcmp(e.extensionName,name))return true;
        return false;
    };
    VkPhysicalDeviceMultiviewFeatures mv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&mv};
    vkGetPhysicalDeviceFeatures2KHR(pd,&f);
    if(!mv.multiview) {
        EXPECT(!has(VK_KHR_MULTIVIEW_EXTENSION_NAME));
        std::puts("Multiview OK (extension unavailable)");
        vkDestroyInstance(instance,nullptr);
        return 0;
    }
    EXPECT(has(VK_KHR_MULTIVIEW_EXTENSION_NAME));
    VkPhysicalDeviceMultiviewProperties limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&limits};
    vkGetPhysicalDeviceProperties2KHR(pd,&props);
    std::printf("Multiview GPU %s, views %u, precise %u\n",gpu.deviceName,limits.maxMultiviewViewCount,
                f.features.occlusionQueryPrecise);
    EXPECT(limits.maxMultiviewViewCount>=6);
    const VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
    const auto srcUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const bool maintenance=has(VK_KHR_MAINTENANCE_2_EXTENSION_NAME);
    if(pass2&&!maintenance) {
        EXPECT(!has(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME));
        std::puts("Multiview OK (render pass 2 unavailable)");
        vkDestroyInstance(instance,nullptr);
        return 0;
    }
    if(pass2)EXPECT(has(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME));
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    const char* extensions[]={VK_KHR_MULTIVIEW_EXTENSION_NAME,VK_KHR_MAINTENANCE_2_EXTENSION_NAME,
                              VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME};
    di.enabledExtensionCount=pass2?3:maintenance?2:1;di.ppEnabledExtensionNames=extensions;
    VkPhysicalDeviceFeatures enabled{};
    enabled.occlusionQueryPrecise=f.features.occlusionQueryPrecise;
    mv.multiviewGeometryShader=mv.multiviewTessellationShader=VK_FALSE;
    di.pNext=&mv;di.pEnabledFeatures=&enabled;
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
    DEVICE(vkCreateQueryPool);DEVICE(vkDestroyQueryPool);DEVICE(vkCmdResetQueryPool);
    DEVICE(vkCmdBeginQuery);DEVICE(vkCmdEndQuery);DEVICE(vkGetQueryPoolResults);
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
    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S vert, then spirv-opt --compact-ids
    // #version 450
    // #extension GL_EXT_multiview : require
    // layout(location=0) flat out int v;
    // void main() {
    //     gl_Position=vec4(4*(gl_VertexIndex&1)-1,2*(gl_VertexIndex&2)-1,0,1);
    //     v=gl_ViewIndex;
    // }
    static constexpr uint32_t vert_shader[]={
        0x7230203,0x10000,0x8000b,39,0,0x20011,1,0x20011,0x1157,0x6000a,0x5f565053,0x5f52484b,0x746c756d,
        0x65697669,119,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,0x3000e,0,1,0x9000f,0,
        2,0x6e69616d,0,3,4,5,6,0x30047,7,2,0x50048,7,0,
        11,0,0x50048,7,1,11,1,0x50048,7,2,11,3,0x50048,
        7,3,11,4,0x40047,4,11,42,0x30047,5,14,0x40047,5,
        30,0,0x40047,6,11,0x1158,0x20013,8,0x30021,9,8,0x30016,10,
        32,0x40017,11,10,4,0x40015,12,32,0,0x4002b,12,13,1,
        0x4001c,14,10,13,0x6001e,7,11,10,14,14,0x40020,15,3,
        7,0x4003b,15,3,3,0x40015,16,32,1,0x4002b,16,17,0,
        0x4002b,16,18,4,0x40020,19,1,16,0x4003b,19,4,1,0x4002b,
        16,20,1,0x4002b,16,21,2,0x4002b,10,22,0,0x4002b,10,
        23,0x3f800000,0x40020,24,3,11,0x40020,25,3,16,0x4003b,25,5,
        3,0x4003b,19,6,1,0x50036,8,2,0,9,0x200f8,26,0x4003d,
        16,27,4,0x500c7,16,28,27,20,0x50084,16,29,18,28,
        0x50082,16,30,29,20,0x4006f,10,31,30,0x500c7,16,32,27,
        21,0x50084,16,33,21,32,0x50082,16,34,33,20,0x4006f,10,
        35,34,0x70050,11,36,31,35,22,23,0x50041,24,37,3,
        17,0x3003e,37,36,0x4003d,16,38,6,0x3003e,5,38,0x100fd,0x10038,
    };

    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S frag, then spirv-opt --compact-ids
    // #version 450
    // #extension GL_EXT_multiview : require
    // layout(location=0) flat in int v;
    // layout(push_constant) uniform Params { vec4 color; } pc;
    // layout(location=0) out vec4 color;
    // void main() {
    //     color=vec4(pc.color.rgb,(11+32*v+5*gl_ViewIndex)/255.0);
    // }
    static constexpr uint32_t frag_shader[]={
        0x7230203,0x10000,0x8000b,37,0,0x20011,1,0x20011,0x1157,0x6000a,0x5f565053,0x5f52484b,0x746c756d,
        0x65697669,119,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,0x3000e,0,1,0x8000f,4,
        2,0x6e69616d,0,3,4,5,0x30010,2,7,0x40047,3,30,0,
        0x30047,6,2,0x50048,6,0,35,0,0x30047,4,14,0x40047,4,
        30,0,0x40047,5,11,0x1158,0x30047,5,14,0x20013,7,0x30021,8,
        7,0x30016,9,32,0x40017,10,9,4,0x40020,11,3,10,0x4003b,
        11,3,3,0x3001e,6,10,0x40020,12,9,6,0x4003b,12,13,
        9,0x40015,14,32,1,0x4002b,14,15,0,0x40020,16,9,10,
        0x4002b,14,17,11,0x4002b,14,18,32,0x40020,19,1,14,0x4003b,
        19,4,1,0x4002b,14,20,5,0x4003b,19,5,1,0x4002b,9,
        21,0x3b808081,0x50036,7,2,0,8,0x200f8,22,0x50041,16,23,13,
        15,0x4003d,10,24,23,0x4003d,14,25,4,0x50084,14,26,18,
        25,0x50080,14,27,17,26,0x4003d,14,28,5,0x50084,14,29,
        20,28,0x50080,14,30,27,29,0x4006f,9,31,30,0x50085,9,
        32,31,21,0x50051,9,33,24,0,0x50051,9,34,24,1,
        0x50051,9,35,24,2,0x70050,10,36,33,34,35,32,0x3003e,
        3,36,0x100fd,0x10038,
    };

    // glslangValidator -V --target-env vulkan1.0 -Os -g0 -S frag, then spirv-opt --compact-ids
    // #version 450
    // #extension GL_EXT_multiview : require
    // layout(location=0) flat in int v;
    // layout(input_attachment_index=0,binding=0) uniform subpassInput a;
    // layout(input_attachment_index=1,binding=1) uniform subpassInput b;
    // layout(location=0) out vec4 color;
    // void main() {
    //     vec4 x=subpassLoad(a), y=subpassLoad(b);
    //     color=vec4(x.r,y.g,x.b,(x.a+y.a)/2.0+(v-gl_ViewIndex)/10.0);
    // }
    static constexpr uint32_t input_shader[]={
        0x7230203,0x10000,0x8000b,41,0,0x20011,1,0x20011,40,0x20011,0x1157,0x6000a,0x5f565053,
        0x5f52484b,0x746c756d,0x65697669,119,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,0x3000e,0,1,
        0x8000f,4,2,0x6e69616d,0,3,4,5,0x30010,2,7,0x40047,6,
        33,0,0x40047,6,34,0,0x40047,6,43,0,0x40047,7,33,
        1,0x40047,7,34,0,0x40047,7,43,1,0x40047,3,30,0,
        0x30047,4,14,0x40047,4,30,0,0x40047,5,11,0x1158,0x30047,5,
        14,0x20013,8,0x30021,9,8,0x30016,10,32,0x40017,11,10,4,
        0x90019,12,10,6,0,0,0,2,0,0x40020,13,0,12,
        0x4003b,13,6,0,0x40015,14,32,1,0x4002b,14,15,0,0x40017,
        16,14,2,0x5002c,16,17,15,15,0x4003b,13,7,0,0x40020,
        18,3,11,0x4003b,18,3,3,0x40020,19,1,14,0x4003b,19,
        4,1,0x4003b,19,5,1,0x4002b,10,20,0x3f000000,0x4002b,10,21,
        0x3dcccccd,0x50036,8,2,0,9,0x200f8,22,0x4003d,12,23,6,0x50062,
        11,24,23,17,0x4003d,12,25,7,0x50062,11,26,25,17,
        0x50051,10,27,24,0,0x50051,10,28,26,1,0x50051,10,29,
        24,2,0x50051,10,30,24,3,0x50051,10,31,26,3,0x50081,
        10,32,30,31,0x50085,10,33,32,20,0x4003d,14,34,4,
        0x4003d,14,35,5,0x50082,14,36,34,35,0x4006f,10,37,36,
        0x50085,10,38,37,21,0x50081,10,39,33,38,0x70050,11,40,
        27,28,29,39,0x3003e,3,40,0x100fd,0x10038,
    };

    constexpr uint32_t width=64, height=64, pixels=width*height;
    constexpr uint32_t viewMasks[]={0x25,0x5,0x5};  // views {0,2,5}, {0,2}, {0,2}
    constexpr uint32_t baseLayer=1, slots=7, total=4*pixels*slots;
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
        im.mipLevels=1;im.arrayLayers=baseLayer+(i?3:6);im.samples=VK_SAMPLE_COUNT_1_BIT;
        im.usage=i==2 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT : srcUsage;
        OK(vkCreateImage(device,&im,nullptr,&images[i]));
        vkGetImageMemoryRequirements(device,images[i],&req);
        EXPECT(allocate(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,allocations[i]));
        OK(vkBindImageMemory(device,images[i],allocations[i],0));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=images[i];vi.viewType=VK_IMAGE_VIEW_TYPE_2D_ARRAY;vi.format=format;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,baseLayer,i?3u:VK_REMAINING_ARRAY_LAYERS};
        OK(vkCreateImageView(device,&vi,nullptr,&views[i]));
        descriptions[i]={0,format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                         VK_ATTACHMENT_STORE_OP_STORE,
                         VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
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
    constexpr auto local=VK_DEPENDENCY_VIEW_LOCAL_BIT|VK_DEPENDENCY_BY_REGION_BIT;
    constexpr VkSubpassDependency deps[]={
        {0,1,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,local},
        {0,2,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_INPUT_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,local},
        {1,2,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_INPUT_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,local},
        {2,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
         VK_ACCESS_TRANSFER_READ_BIT,0}};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    VkInputAttachmentAspectReference masks[]={{2,0,VK_IMAGE_ASPECT_COLOR_BIT},{2,1,VK_IMAGE_ASPECT_COLOR_BIT}};
    VkRenderPassInputAttachmentAspectCreateInfo aspects{VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO};
    aspects.aspectReferenceCount=2;aspects.pAspectReferences=masks;
    constexpr int32_t offsets[]={-2,0,0,0};
    constexpr uint32_t correlations[]={0x21,0x4};
    VkRenderPassMultiviewCreateInfo multi{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
    multi.subpassCount=3;multi.pViewMasks=viewMasks;
    multi.dependencyCount=4;multi.pViewOffsets=offsets;
    multi.correlationMaskCount=2;multi.pCorrelationMasks=correlations;
    if(maintenance)multi.pNext=&aspects;
    rp.pNext=&multi;
    rp.attachmentCount=3;rp.pAttachments=descriptions;rp.subpassCount=3;rp.pSubpasses=sub;
    rp.dependencyCount=4;rp.pDependencies=deps;
    VkRenderPass pass{};
    auto getProc=[&](const char* name) {return vkGetDeviceProcAddr(device,name);};
    auto begin2=reinterpret_cast<PFN_vkCmdBeginRenderPass2KHR>(getProc("vkCmdBeginRenderPass2KHR"));
    auto next2=reinterpret_cast<PFN_vkCmdNextSubpass2KHR>(getProc("vkCmdNextSubpass2KHR"));
    auto end2=reinterpret_cast<PFN_vkCmdEndRenderPass2KHR>(getProc("vkCmdEndRenderPass2KHR"));
    if(pass2) {
        DEVICE(vkCreateRenderPass2KHR);
        EXPECT(begin2&&next2&&end2);
        VkAttachmentDescription2 a[3]{};
        VkAttachmentReference2 c[3]{},in[2]{};
        VkSubpassDescription2 sp[3]{};
        for(uint32_t i=0;i<3;++i) {
            const auto& d=descriptions[i];
            a[i]={VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,nullptr,d.flags,d.format,d.samples,d.loadOp,d.storeOp,
                  d.stencilLoadOp,d.stencilStoreOp,d.initialLayout,d.finalLayout};
            c[i]={VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,nullptr,i,colors[i].layout,0};
            sp[i].sType=VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
            sp[i].viewMask=viewMasks[i];
            sp[i].colorAttachmentCount=1;sp[i].pColorAttachments=&c[i];
            if(i<2) in[i]={VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,nullptr,i,inputs[i].layout,VK_IMAGE_ASPECT_COLOR_BIT};
        }
        sp[1].preserveAttachmentCount=1;sp[1].pPreserveAttachments=&preserved;
        sp[2].inputAttachmentCount=2;sp[2].pInputAttachments=in;
        VkSubpassDependency2 dependencies[4]{};
        for(uint32_t i=0;i<4;++i) {
            const auto& d=deps[i];
            dependencies[i]={VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2,nullptr,d.srcSubpass,d.dstSubpass,d.srcStageMask,
                             d.dstStageMask,d.srcAccessMask,d.dstAccessMask,d.dependencyFlags,offsets[i]};
        }
        VkRenderPassCreateInfo2 rp2{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
        rp2.attachmentCount=3;rp2.pAttachments=a;rp2.subpassCount=3;rp2.pSubpasses=sp;
        rp2.dependencyCount=4;rp2.pDependencies=dependencies;
        rp2.correlatedViewMaskCount=2;rp2.pCorrelatedViewMasks=correlations;
        OK(vkCreateRenderPass2KHR(device,&rp2,nullptr,&pass));
    } else OK(vkCreateRenderPass(device,&rp,nullptr,&pass));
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
    VkQueryPoolCreateInfo oq{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    oq.queryType=VK_QUERY_TYPE_OCCLUSION;oq.queryCount=slots;
    VkQueryPool occlusion{};
    OK(vkCreateQueryPool(device,&oq,nullptr,&occlusion));
    const VkQueryControlFlags precise=enabled.occlusionQueryPrecise?VK_QUERY_CONTROL_PRECISE_BIT:0;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkCommandBufferInheritanceInfo inherit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    inherit.renderPass=pass;inherit.subpass=2;inherit.framebuffer=fb;
    begin.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;begin.pInheritanceInfo=&inherit;
    OK(vkBeginCommandBuffer(secondary,&begin));
    vkCmdBindPipeline(secondary,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[2]);
    vkCmdBindDescriptorSets(secondary,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,nullptr);
    VkRect2D full{{0,0},{width,height}};
    vkCmdSetScissor(secondary,0,1,&full);
    vkCmdBeginQuery(secondary,occlusion,5,precise);
    vkCmdDraw(secondary,3,1,0,0);
    vkCmdEndQuery(secondary,occlusion,5);
    OK(vkEndCommandBuffer(secondary));
    begin.flags=0;begin.pInheritanceInfo=nullptr;
    OK(vkBeginCommandBuffer(cmd,&begin));
    vkCmdResetQueryPool(cmd,occlusion,0,slots);
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.framebuffer=fb;render.renderPass=pass;render.renderArea=full;
    VkSubpassBeginInfo start{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO};
    VkSubpassEndInfo end{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
    if(pass2)begin2(cmd,&render,&start);
    else vkCmdBeginRenderPass(cmd,&render,VK_SUBPASS_CONTENTS_INLINE);
    auto draw=[&](VkRect2D area,float red,float green,float blue) {
        const float rgba[]{red,green,blue,1};
        vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,rgba);
        vkCmdSetScissor(cmd,0,1,&area);
        vkCmdDraw(cmd,3,1,0,0);
    };
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[0]);
    vkCmdBeginQuery(cmd,occlusion,0,precise);
    draw({{0,0},{width/2,height}},1,0,0);
    draw({{width/2,0},{width/2,height}},0,0,1);
    vkCmdEndQuery(cmd,occlusion,0);
    if(pass2)next2(cmd,&start,&end);
    else vkCmdNextSubpass(cmd,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelines[1]);
    vkCmdBeginQuery(cmd,occlusion,3,precise);
    draw({{0,0},{width,height/2}},0,1,0);
    draw({{0,height/2},{width,height/2}},0,0,0);
    vkCmdEndQuery(cmd,occlusion,3);
    start.contents=VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
    if(pass2)next2(cmd,&start,&end);
    else vkCmdNextSubpass(cmd,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    vkCmdExecuteCommands(cmd,1,&secondary);
    if(pass2)end2(cmd,&end);
    else vkCmdEndRenderPass(cmd);
    // Layers outside each mask never participate in the pass. Only copy
    // active layers, keeping the image-view base distinct from ViewIndex.
    VkBufferImageCopy copy{};
    copy.imageExtent={width,height,1};
    for(unsigned i=0;i<3;++i)for(unsigned v=0;v<6;++v) {
        if(!(viewMasks[i]&(1u<<v)))continue;
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,baseLayer+v,1};
        vkCmdCopyImageToBuffer(cmd,images[i],VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,output,1,&copy);
        copy.bufferOffset+=4*pixels;
    }
    EXPECT(copy.bufferOffset==total);
    VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    done.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;done.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&done,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    unsigned bad=0,nRead=0;
    for(unsigned i=0;i<3;++i)for(unsigned v=0;v<6;++v) {
        if(!(viewMasks[i]&(1u<<v)))continue;
        for(unsigned p=0;p<pixels;++p) {
            const uint32_t first=p%width<width/2 ? 0xffu : 0xff0000u;
            const uint32_t second=p/width<height/2 ? 0xff00u : 0u;
            const uint32_t expected=((11+37*v)<<24)|(i==0?first:i==1?second:first|second);
            const auto actual=static_cast<const uint32_t*>(mapped)[nRead++];
            if(actual!=expected && !bad++)
                std::printf("First mismatch attachment %u view %u px %u actual %08x expected %08x\n",i,v,p,actual,expected);
        }
    }
    std::printf("Multiview %u pixels, %u mismatches\n",nRead,bad);
    EXPECT(!bad && nRead==slots*pixels);
    // A driver may concentrate the sum into one slot or distribute it.
    // WaitIdle above finished all work. No result should need a host wait.
    uint64_t results[slots][2]{};
    const auto queryResult=vkGetQueryPoolResults(device,occlusion,0,slots,sizeof(results),results,sizeof(results[0]),
                                                VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    constexpr uint32_t firstSlot[]={0,3,5,slots};
    std::printf("Occlusion status %d:",int(queryResult));
    for(const auto& r:results) std::printf(" %llu/%llu",static_cast<unsigned long long>(r[0]),
                                          static_cast<unsigned long long>(r[1]));
    std::puts("");
    EXPECT(queryResult==VK_SUCCESS);
    for(unsigned i=0;i<3;++i) {
        uint64_t sum=0;
        for(unsigned j=firstSlot[i];j<firstSlot[i+1];++j) {
            EXPECT(results[j][1]);
            sum+=results[j][0];
        }
        EXPECT(precise ? sum==pixels*(firstSlot[i+1]-firstSlot[i]) : sum>0);
    }
    std::puts(pass2?"Multiview OK (render pass 2)":"Multiview OK");
    vkDestroyQueryPool(device,occlusion,nullptr);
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
