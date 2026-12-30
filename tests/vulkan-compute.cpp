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
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    VkQueueFamilyProperties family{};n=1;
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,&family);
    EXPECT(n==1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    std::printf("Compute gpu %s queue %u max invocations %u\n",gpu.deviceName,family.queueFlags,gpu.limits.maxComputeWorkGroupInvocations);
    if(!(family.queueFlags & VK_QUEUE_COMPUTE_BIT)) {
        EXPECT(!gpu.limits.maxComputeWorkGroupInvocations && !gpu.limits.maxPerStageDescriptorStorageImages);
        vkDestroyInstance(instance,nullptr);
        std::printf("Compute not available on the graphics queue\n");
        return 0;
    }
    EXPECT(gpu.limits.maxComputeWorkGroupSize[0]>=8 && gpu.limits.maxComputeWorkGroupCount[0]>=128);
    EXPECT(gpu.limits.maxComputeWorkGroupInvocations>=8 && gpu.limits.maxPerStageDescriptorStorageImages>=2);
    const auto format=VK_FORMAT_R32_UINT;
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(pd,format,&properties);
    EXPECT(properties.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
    EXPECT(properties.bufferFeatures&VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT);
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
    DEVICE(vkCmdPipelineBarrier);DEVICE(vkCmdFillBuffer);DEVICE(vkCmdUpdateBuffer);DEVICE(vkCmdCopyBuffer);
    DEVICE(vkCmdCopyBufferToImage);DEVICE(vkCmdCopyImage);DEVICE(vkCmdBlitImage);DEVICE(vkCmdClearColorImage);DEVICE(vkCmdCopyImageToBuffer);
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
    // glslangValidator -V --target-env vulkan1.0 -g0 -e compute_kernel --source-entrypoint main -S comp
    // #version 450
    // layout(local_size_x=8) in;
    // layout(constant_id=3) const uint factor=1;
    // layout(set=0,binding=0,std430) readonly buffer InputData { uint inputValues[]; };
    // layout(set=0,binding=1,std430) writeonly buffer OutputData { uint outputValues[]; };
    // layout(set=0,binding=2,r32ui) uniform writeonly uimage2D target;
    // layout(set=0,binding=3,r32ui) uniform writeonly uimageBuffer table;
    // layout(push_constant) uniform Push { uint base; uint bias; } pc;
    // void main() {
    //     uint i=pc.base+gl_GlobalInvocationID.x;
    //     uint value=inputValues[i]*factor+pc.bias+i;
    //     outputValues[i]=value;
    //     imageStore(target,ivec2(int(i%32),int(i/32)),uvec4(value^0x35a34052u));
    //     imageStore(table,int(i),uvec4(value+0x1035u));
    // }
    constexpr uint32_t shader[] = {
        0x07230203,0x00010000,0x0008000b,0x00000050,0x00000000,0x00020011,0x00000001,0x00020011,
        0x0000002f,0x0006000b,0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,
        0x00000000,0x00000001,0x0008000f,0x00000005,0x00000004,0x706d6f63,0x5f657475,0x6e72656b,
        0x00006c65,0x00000013,0x00060010,0x00000004,0x00000011,0x00000008,0x00000001,0x00000001,
        0x00030047,0x00000009,0x00000002,0x00050048,0x00000009,0x00000000,0x00000023,0x00000000,
        0x00050048,0x00000009,0x00000001,0x00000023,0x00000004,0x00040047,0x00000013,0x0000000b,
        0x0000001c,0x00040047,0x0000001a,0x00000006,0x00000004,0x00030047,0x0000001b,0x00000003,
        0x00040048,0x0000001b,0x00000000,0x00000018,0x00050048,0x0000001b,0x00000000,0x00000023,
        0x00000000,0x00030047,0x0000001d,0x00000018,0x00040047,0x0000001d,0x00000021,0x00000000,
        0x00040047,0x0000001d,0x00000022,0x00000000,0x00040047,0x00000022,0x00000001,0x00000003,
        0x00040047,0x0000002a,0x00000006,0x00000004,0x00030047,0x0000002b,0x00000003,0x00040048,
        0x0000002b,0x00000000,0x00000019,0x00050048,0x0000002b,0x00000000,0x00000023,0x00000000,
        0x00030047,0x0000002d,0x00000019,0x00040047,0x0000002d,0x00000021,0x00000001,0x00040047,
        0x0000002d,0x00000022,0x00000000,0x00030047,0x00000033,0x00000019,0x00040047,0x00000033,
        0x00000021,0x00000002,0x00040047,0x00000033,0x00000022,0x00000000,0x00030047,0x00000045,
        0x00000019,0x00040047,0x00000045,0x00000021,0x00000003,0x00040047,0x00000045,0x00000022,
        0x00000000,0x00040047,0x0000004f,0x0000000b,0x00000019,0x00020013,0x00000002,0x00030021,
        0x00000003,0x00000002,0x00040015,0x00000006,0x00000020,0x00000000,0x00040020,0x00000007,
        0x00000007,0x00000006,0x0004001e,0x00000009,0x00000006,0x00000006,0x00040020,0x0000000a,
        0x00000009,0x00000009,0x0004003b,0x0000000a,0x0000000b,0x00000009,0x00040015,0x0000000c,
        0x00000020,0x00000001,0x0004002b,0x0000000c,0x0000000d,0x00000000,0x00040020,0x0000000e,
        0x00000009,0x00000006,0x00040017,0x00000011,0x00000006,0x00000003,0x00040020,0x00000012,
        0x00000001,0x00000011,0x0004003b,0x00000012,0x00000013,0x00000001,0x0004002b,0x00000006,
        0x00000014,0x00000000,0x00040020,0x00000015,0x00000001,0x00000006,0x0003001d,0x0000001a,
        0x00000006,0x0003001e,0x0000001b,0x0000001a,0x00040020,0x0000001c,0x00000002,0x0000001b,
        0x0004003b,0x0000001c,0x0000001d,0x00000002,0x00040020,0x0000001f,0x00000002,0x00000006,
        0x00040032,0x00000006,0x00000022,0x00000001,0x0004002b,0x0000000c,0x00000024,0x00000001,
        0x0003001d,0x0000002a,0x00000006,0x0003001e,0x0000002b,0x0000002a,0x00040020,0x0000002c,
        0x00000002,0x0000002b,0x0004003b,0x0000002c,0x0000002d,0x00000002,0x00090019,0x00000031,
        0x00000006,0x00000001,0x00000000,0x00000000,0x00000000,0x00000002,0x00000021,0x00040020,
        0x00000032,0x00000000,0x00000031,0x0004003b,0x00000032,0x00000033,0x00000000,0x0004002b,
        0x00000006,0x00000036,0x00000020,0x00040017,0x0000003c,0x0000000c,0x00000002,0x0004002b,
        0x00000006,0x0000003f,0x35a34052,0x00040017,0x00000041,0x00000006,0x00000004,0x00090019,
        0x00000043,0x00000006,0x00000005,0x00000000,0x00000000,0x00000000,0x00000002,0x00000021,
        0x00040020,0x00000044,0x00000000,0x00000043,0x0004003b,0x00000044,0x00000045,0x00000000,
        0x0004002b,0x00000006,0x0000004a,0x00001035,0x0004002b,0x00000006,0x0000004d,0x00000008,
        0x0004002b,0x00000006,0x0000004e,0x00000001,0x0006002c,0x00000011,0x0000004f,0x0000004d,
        0x0000004e,0x0000004e,0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,
        0x00000005,0x0004003b,0x00000007,0x00000008,0x00000007,0x0004003b,0x00000007,0x00000019,
        0x00000007,0x00050041,0x0000000e,0x0000000f,0x0000000b,0x0000000d,0x0004003d,0x00000006,
        0x00000010,0x0000000f,0x00050041,0x00000015,0x00000016,0x00000013,0x00000014,0x0004003d,
        0x00000006,0x00000017,0x00000016,0x00050080,0x00000006,0x00000018,0x00000010,0x00000017,
        0x0003003e,0x00000008,0x00000018,0x0004003d,0x00000006,0x0000001e,0x00000008,0x00060041,
        0x0000001f,0x00000020,0x0000001d,0x0000000d,0x0000001e,0x0004003d,0x00000006,0x00000021,
        0x00000020,0x00050084,0x00000006,0x00000023,0x00000021,0x00000022,0x00050041,0x0000000e,
        0x00000025,0x0000000b,0x00000024,0x0004003d,0x00000006,0x00000026,0x00000025,0x00050080,
        0x00000006,0x00000027,0x00000023,0x00000026,0x0004003d,0x00000006,0x00000028,0x00000008,
        0x00050080,0x00000006,0x00000029,0x00000027,0x00000028,0x0003003e,0x00000019,0x00000029,
        0x0004003d,0x00000006,0x0000002e,0x00000008,0x0004003d,0x00000006,0x0000002f,0x00000019,
        0x00060041,0x0000001f,0x00000030,0x0000002d,0x0000000d,0x0000002e,0x0003003e,0x00000030,
        0x0000002f,0x0004003d,0x00000031,0x00000034,0x00000033,0x0004003d,0x00000006,0x00000035,
        0x00000008,0x00050089,0x00000006,0x00000037,0x00000035,0x00000036,0x0004007c,0x0000000c,
        0x00000038,0x00000037,0x0004003d,0x00000006,0x00000039,0x00000008,0x00050086,0x00000006,
        0x0000003a,0x00000039,0x00000036,0x0004007c,0x0000000c,0x0000003b,0x0000003a,0x00050050,
        0x0000003c,0x0000003d,0x00000038,0x0000003b,0x0004003d,0x00000006,0x0000003e,0x00000019,
        0x000500c6,0x00000006,0x00000040,0x0000003e,0x0000003f,0x00070050,0x00000041,0x00000042,
        0x00000040,0x00000040,0x00000040,0x00000040,0x00040063,0x00000034,0x0000003d,0x00000042,
        0x0004003d,0x00000043,0x00000046,0x00000045,0x0004003d,0x00000006,0x00000047,0x00000008,
        0x0004007c,0x0000000c,0x00000048,0x00000047,0x0004003d,0x00000006,0x00000049,0x00000019,
        0x00050080,0x00000006,0x0000004b,0x00000049,0x0000004a,0x00070050,0x00000041,0x0000004c,
        0x0000004b,0x0000004b,0x0000004b,0x0000004b,0x00040063,0x00000046,0x00000048,0x0000004c,
        0x000100fd,0x00010038,
    };
    DEVICE(vkCreatePipelineCache);DEVICE(vkDestroyPipelineCache);
    DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);
    DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);DEVICE(vkCreateComputePipelines);DEVICE(vkDestroyPipeline);
    DEVICE(vkAllocateDescriptorSets);DEVICE(vkUpdateDescriptorSets);DEVICE(vkCmdBindDescriptorSets);
    DEVICE(vkCreateImageView);DEVICE(vkDestroyImageView);DEVICE(vkCreateBufferView);DEVICE(vkDestroyBufferView);
    DEVICE(vkCmdBindPipeline);DEVICE(vkCmdPushConstants);DEVICE(vkCmdDispatch);DEVICE(vkCmdDispatchIndirect);
    constexpr unsigned w=32,h=64,count=w*h,bytes=count*sizeof(uint32_t),argsOffset=4*bytes;
    EXPECT(bytes%gpu.limits.minStorageBufferOffsetAlignment==0 && bytes%gpu.limits.minTexelBufferOffsetAlignment==0);
    VkBuffer buffer{};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=argsOffset+sizeof(VkDispatchIndirectCommand);
    bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|
        VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    OK(vkCreateBuffer(device,&bi,nullptr,&buffer));
    VkMemoryRequirements mr{};vkGetBufferMemoryRequirements(device,buffer,&mr);
    VkDeviceMemory bufferMem{},imageMem{};
    EXPECT(allocate(mr,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,bufferMem));
    OK(vkBindBufferMemory(device,buffer,bufferMem,0));
    VkBufferView texel{};
    VkBufferViewCreateInfo bv{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    bv.buffer=buffer;bv.format=format;bv.offset=2*bytes;bv.range=bytes;
    OK(vkCreateBufferView(device,&bv,nullptr,&texel));
    VkImage image{};
    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    im.imageType=VK_IMAGE_TYPE_2D;im.format=format;im.extent={w,h,1};im.mipLevels=1;
    im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;im.usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageFormatProperties ip{};
    OK(vkGetPhysicalDeviceImageFormatProperties(pd,format,im.imageType,im.tiling,im.usage,0,&ip));
    OK(vkCreateImage(device,&im,nullptr,&image));
    vkGetImageMemoryRequirements(device,image,&mr);EXPECT(allocate(mr,0,imageMem));
    OK(vkBindImageMemory(device,image,imageMem,0));
    VkImageView view{};
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image=image;vi.format=format;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;
    vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    OK(vkCreateImageView(device,&vi,nullptr,&view));
    VkDescriptorSetLayoutBinding bindings[]{
        {3,VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {2,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}
    };
    VkDescriptorSetLayout setLayout{};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount=4;sl.pBindings=bindings;
    OK(vkCreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
    VkDescriptorPoolSize sizes[]{
        {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,1},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,2},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1},
    };
    VkDescriptorPool descriptorPool{};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=1;dp.poolSizeCount=3;dp.pPoolSizes=sizes;
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&descriptorPool));
    VkDescriptorSet set{};
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool=descriptorPool;da.descriptorSetCount=1;da.pSetLayouts=&setLayout;
    OK(vkAllocateDescriptorSets(device,&da,&set));
    VkDescriptorImageInfo storage{VK_NULL_HANDLE,view,VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo data{buffer,0,bytes};
    VkWriteDescriptorSet writes[4]{};
    for(unsigned i=0;i<4;++i){
        writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet=set;writes[i].dstBinding=bindings[i].binding;
        writes[i].descriptorType=bindings[i].descriptorType;writes[i].descriptorCount=1;
    }
    writes[0].pTexelBufferView=&texel;
    writes[1].pBufferInfo=&data;
    writes[2].pImageInfo=&storage;
    writes[3].pBufferInfo=&data;
    vkUpdateDescriptorSets(device,4,writes,0,nullptr);
    VkPipelineCache cache{};
    VkPipelineCacheCreateInfo cacheInfo{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    OK(vkCreatePipelineCache(device,&cacheInfo,nullptr,&cache));
    VkPipelineLayout layout{};
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,8};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount=1;li.pSetLayouts=&setLayout;li.pushConstantRangeCount=1;li.pPushConstantRanges=&range;
    OK(vkCreatePipelineLayout(device,&li,nullptr,&layout));
    VkShaderModule module{};
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.codeSize=sizeof(shader);sm.pCode=shader;
    OK(vkCreateShaderModule(device,&sm,nullptr,&module));
    VkSpecializationMapEntry entry{3,4,sizeof(uint32_t)};
    uint32_t first[]{27,5},second[]{43,7};
    VkSpecializationInfo params[]={{1,&entry,sizeof(first),first},{1,&entry,sizeof(second),second}};
    VkComputePipelineCreateInfo ciCompute[2]{};
    for(unsigned i=0;i<2;++i){
        auto& p=ciCompute[i];
        p.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;p.layout=layout;
        p.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        p.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;p.stage.module=module;
        p.stage.pName="compute_kernel";p.stage.pSpecializationInfo=params+i;
        p.flags=i?VK_PIPELINE_CREATE_DERIVATIVE_BIT:VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT;
        p.basePipelineIndex=i?0:-1;
    }
    VkPipeline pipelines[2]{};
    OK(vkCreateComputePipelines(device,cache,2,ciCompute,nullptr,pipelines));
    vkDestroyPipelineCache(device,cache,nullptr);vkDestroyShaderModule(device,module,nullptr);
    VkCommandPool pool{};
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    OK(vkCreateCommandPool(device,&pi,nullptr,&pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=pool;ai.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&ai,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd,&begin));
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.image=image;ib.subresourceRange=vi.subresourceRange;
    ib.srcQueueFamilyIndex=ib.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    ib.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;ib.newLayout=VK_IMAGE_LAYOUT_GENERAL;
    ib.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
    constexpr auto compute=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,compute,0,0,nullptr,0,nullptr,1,&ib);
    uint32_t offsets[2]{0,bytes};
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,2,offsets);
    offsets[1]=0;
    uint32_t push[2]{0,13};
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipelines[0]);
    vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,8,push);
    vkCmdDispatch(cmd,count/16,1,1);
    VkMemoryBarrier memoryBarrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memoryBarrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;memoryBarrier.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,compute,compute,0,1,&memoryBarrier,0,nullptr,0,nullptr);
    push[0]=count/2;push[1]=17;
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipelines[1]);
    vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,8,push);
    vkCmdDispatchIndirect(cmd,buffer,argsOffset);
    ib.oldLayout=VK_IMAGE_LAYOUT_GENERAL;ib.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    ib.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;ib.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,compute,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&ib);
    VkBufferImageCopy readback{};readback.imageExtent={w,h,1};readback.bufferOffset=3*bytes;
    readback.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buffer,1,&readback);
    memoryBarrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT;
    memoryBarrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,compute|VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&memoryBarrier,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.pCommandBuffers=&cmd;submit.commandBufferCount=1;
    void* ptr{};
    OK(vkMapMemory(device,bufferMem,0,VK_WHOLE_SIZE,0,&ptr));
    auto* values=static_cast<uint32_t*>(ptr);
    unsigned bad=0;
    for(unsigned pass=0;pass<3;++pass){
        VkDispatchIndirectCommand args{count/16,1,1};
        std::memcpy(values+4*count,&args,sizeof(args));
        for(unsigned i=0;i<count;++i)values[i]=pass*12345+i*18;
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));OK(vkQueueWaitIdle(queue));
        for(unsigned i=0;i<count;++i){
            auto expected=(pass*12345+i*18)*(i<count/2?5:7)+(i<count/2?13:17)+i;
            if(values[count+i]!=expected||values[2*count+i]!=expected+0x1035u||values[3*count+i]!=(expected^0x35a34052u)){
                if(!bad)std::printf("First mismatch pass %u index %u got %u %u %u expected %u\n",
                    pass,i,values[count+i],values[2*count+i],values[3*count+i],expected);
                ++bad;
            }
        }
    }
    vkUnmapMemory(device,bufferMem);
    vkDestroyCommandPool(device,pool,nullptr);
    for(auto p:pipelines)vkDestroyPipeline(device,p,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorPool(device,descriptorPool,nullptr);vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    vkDestroyBufferView(device,texel,nullptr);vkDestroyImageView(device,view,nullptr);
    vkDestroyImage(device,image,nullptr);vkDestroyBuffer(device,buffer,nullptr);
    vkFreeMemory(device,imageMem,nullptr);vkFreeMemory(device,bufferMem,nullptr);
    vkDestroyDevice(device,nullptr);vkDestroyInstance(instance,nullptr);
    std::printf("Compute %u results, %u mismatches, direct, indirect, specialization, dynamic SSBO, storage image and texel\n",
                count*3,bad);
    EXPECT(!bad);
    return 0;
}
