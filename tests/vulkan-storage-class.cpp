// Exercise the Vulkan 1.0 device extension through the unmodified loader.
// StorageBuffer + Block are distinct from Vulkan 1.0's Uniform + BufferBlock.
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
    LOAD(vkEnumerateDeviceExtensionProperties);LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);LOAD(vkGetPhysicalDeviceMemoryProperties);
    uint32_t n=1;
    VkPhysicalDevice pd{};
    auto rc=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT((rc==VK_SUCCESS || rc==VK_INCOMPLETE) && n==1 && pd);
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd,&props);
    EXPECT((props.apiVersion==VK_API_VERSION_1_0 || props.apiVersion==VK_API_VERSION_1_1));
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> extensions(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,extensions.data()));
    const char* ext=VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME;
    auto has=[&](const auto& e){ return !std::strcmp(e.extensionName,ext) && e.specVersion>=1; };
    bool supported=std::any_of(extensions.begin(),extensions.end(),has);
    VkQueueFamilyProperties q{};
    n=1;
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,&q);
    std::printf("Storage class GPU %s, supported %d, queue flags %u\n",props.deviceName,int(supported),q.queueFlags);
    if (!supported || !(q.queueFlags & VK_QUEUE_COMPUTE_BIT)) {
        vkDestroyInstance(instance,nullptr);
        return 0;
    }
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&ext;
    VkDevice device{};
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    DEVICE(vkDestroyDevice);DEVICE(vkGetDeviceQueue);DEVICE(vkQueueSubmit);DEVICE(vkQueueWaitIdle);
    DEVICE(vkCreateBuffer);DEVICE(vkDestroyBuffer);DEVICE(vkGetBufferMemoryRequirements);DEVICE(vkBindBufferMemory);
    DEVICE(vkAllocateMemory);DEVICE(vkFreeMemory);DEVICE(vkMapMemory);DEVICE(vkUnmapMemory);
    DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);DEVICE(vkUpdateDescriptorSets);
    DEVICE(vkCreateDescriptorPool);DEVICE(vkDestroyDescriptorPool);DEVICE(vkAllocateDescriptorSets);
    DEVICE(vkCreatePipelineLayout);DEVICE(vkDestroyPipelineLayout);DEVICE(vkCreateShaderModule);DEVICE(vkDestroyShaderModule);
    DEVICE(vkCreateComputePipelines);DEVICE(vkDestroyPipeline);DEVICE(vkCreateCommandPool);DEVICE(vkDestroyCommandPool);
    DEVICE(vkAllocateCommandBuffers);DEVICE(vkBeginCommandBuffer);DEVICE(vkEndCommandBuffer);
    DEVICE(vkCmdBindPipeline);DEVICE(vkCmdBindDescriptorSets);DEVICE(vkCmdDispatch);DEVICE(vkCmdPipelineBarrier);
    VkQueue queue{};
    vkGetDeviceQueue(device,0,0,&queue);

    // SPIR-V 1.0 with OpExtension "SPV_KHR_storage_buffer_storage_class".
    // #version 450
    // layout(local_size_x=8) in;
    // layout(set=0,binding=0,std430) readonly buffer Input { uint data[]; } src;
    // layout(set=0,binding=1,std430) buffer Output { uint sum; uint data[]; } dst;
    // void main() {
    //     uint i = gl_GlobalInvocationID.x;
    //     uint v = src.data[i] * 7u + uint(src.data.length()) * 3u + uint(dst.data.length());
    //     atomicAdd(dst.sum, v);
    //     dst.data[i] = v;
    // }
    constexpr uint32_t shader[]={
        0x07230203,0x00010000,0x00070000,0x0000002a,0x00000000,0x00020011,0x00000001,0x000b000a,
        0x5f565053,0x5f52484b,0x726f7473,0x5f656761,0x66667562,0x735f7265,0x61726f74,0x635f6567,
        0x7373616c,0x00000000,0x0006000b,0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,
        0x0003000e,0x00000000,0x00000001,0x0006000f,0x00000005,0x00000002,0x6e69616d,0x00000000,
        0x00000003,0x00060010,0x00000002,0x00000011,0x00000008,0x00000001,0x00000001,0x00040047,
        0x00000003,0x0000000b,0x0000001c,0x00040047,0x00000004,0x00000006,0x00000004,0x00030047,
        0x00000005,0x00000002,0x00040048,0x00000005,0x00000000,0x00000018,0x00050048,0x00000005,
        0x00000000,0x00000023,0x00000000,0x00030047,0x00000006,0x00000018,0x00040047,0x00000006,
        0x00000021,0x00000000,0x00040047,0x00000006,0x00000022,0x00000000,0x00040047,0x00000007,
        0x00000006,0x00000004,0x00030047,0x00000008,0x00000002,0x00050048,0x00000008,0x00000000,
        0x00000023,0x00000000,0x00050048,0x00000008,0x00000001,0x00000023,0x00000004,0x00040047,
        0x00000009,0x00000021,0x00000001,0x00040047,0x00000009,0x00000022,0x00000000,0x00040047,
        0x0000000a,0x0000000b,0x00000019,0x00020013,0x0000000b,0x00030021,0x0000000c,0x0000000b,
        0x00040015,0x0000000d,0x00000020,0x00000000,0x00040017,0x0000000e,0x0000000d,0x00000003,
        0x00040020,0x0000000f,0x00000001,0x0000000e,0x0004003b,0x0000000f,0x00000003,0x00000001,
        0x0004002b,0x0000000d,0x00000010,0x00000000,0x00040020,0x00000011,0x00000001,0x0000000d,
        0x0003001d,0x00000004,0x0000000d,0x0003001e,0x00000005,0x00000004,0x00040020,0x00000012,
        0x0000000c,0x00000005,0x0004003b,0x00000012,0x00000006,0x0000000c,0x00040015,0x00000013,
        0x00000020,0x00000001,0x0004002b,0x00000013,0x00000014,0x00000000,0x00040020,0x00000015,
        0x0000000c,0x0000000d,0x0004002b,0x0000000d,0x00000016,0x00000007,0x0004002b,0x0000000d,
        0x00000017,0x00000003,0x0003001d,0x00000007,0x0000000d,0x0004001e,0x00000008,0x0000000d,
        0x00000007,0x00040020,0x00000018,0x0000000c,0x00000008,0x0004003b,0x00000018,0x00000009,
        0x0000000c,0x0004002b,0x0000000d,0x00000019,0x00000001,0x0004002b,0x00000013,0x0000001a,
        0x00000001,0x0004002b,0x0000000d,0x0000001b,0x00000008,0x0006002c,0x0000000e,0x0000000a,
        0x0000001b,0x00000019,0x00000019,0x00050036,0x0000000b,0x00000002,0x00000000,0x0000000c,
        0x000200f8,0x0000001c,0x00050041,0x00000011,0x0000001d,0x00000003,0x00000010,0x0004003d,
        0x0000000d,0x0000001e,0x0000001d,0x00060041,0x00000015,0x0000001f,0x00000006,0x00000014,
        0x0000001e,0x0004003d,0x0000000d,0x00000020,0x0000001f,0x00050084,0x0000000d,0x00000021,
        0x00000020,0x00000016,0x00050044,0x0000000d,0x00000022,0x00000006,0x00000000,0x00050084,
        0x0000000d,0x00000023,0x00000022,0x00000017,0x00050080,0x0000000d,0x00000024,0x00000021,
        0x00000023,0x00050044,0x0000000d,0x00000025,0x00000009,0x00000001,0x00050080,0x0000000d,
        0x00000026,0x00000024,0x00000025,0x00050041,0x00000015,0x00000027,0x00000009,0x00000014,
        0x000700ea,0x0000000d,0x00000028,0x00000027,0x00000019,0x00000010,0x00000026,0x00060041,
        0x00000015,0x00000029,0x00000009,0x0000001a,0x0000001e,0x0003003e,0x00000029,0x00000026,
        0x000100fd,0x00010038,
    };
    // Neither descriptor spans the allocation. Their lengths differ and the
    // output's runtime array starts one word past its atomic accumulator.
    constexpr unsigned count=2048,srcLen=count+3,dstLen=count+7,base=4096;
    constexpr unsigned total=base*2;
    constexpr uint32_t guard=0xcdb45792;
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size=total*sizeof(uint32_t);bc.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buffer{};
    OK(vkCreateBuffer(device,&bc,nullptr,&buffer));
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(device,buffer,&mr);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(pd,&memory);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ma.allocationSize=mr.size;
    constexpr auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (; ma.memoryTypeIndex<memory.memoryTypeCount; ++ma.memoryTypeIndex) {
        if ((mr.memoryTypeBits&(1u<<ma.memoryTypeIndex)) &&
            (memory.memoryTypes[ma.memoryTypeIndex].propertyFlags&flags)==flags) break;
    }
    EXPECT(ma.memoryTypeIndex<memory.memoryTypeCount);
    VkDeviceMemory mem{};
    OK(vkAllocateMemory(device,&ma,nullptr,&mem));
    OK(vkBindBufferMemory(device,buffer,mem,0));
    constexpr auto type=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
    VkDescriptorSetLayoutBinding bindings[]={{0,type,1,VK_SHADER_STAGE_COMPUTE_BIT},{1,type,1,VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount=2;sl.pBindings=bindings;
    VkDescriptorSetLayout setLayout{};
    OK(vkCreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
    VkDescriptorPoolSize poolSize{type,2};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=1;dp.poolSizeCount=1;dp.pPoolSizes=&poolSize;
    VkDescriptorPool descriptors{};
    OK(vkCreateDescriptorPool(device,&dp,nullptr,&descriptors));
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool=descriptors;da.descriptorSetCount=1;da.pSetLayouts=&setLayout;
    VkDescriptorSet set{};
    OK(vkAllocateDescriptorSets(device,&da,&set));
    VkDescriptorBufferInfo info[]={{buffer,0,srcLen*4},{buffer,0,(dstLen+1)*4}};
    VkWriteDescriptorSet writes[2]{};
    for (unsigned i=0;i<2;++i) {
        writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet=set;writes[i].dstBinding=i;
        writes[i].descriptorType=type;writes[i].descriptorCount=1;
        writes[i].pBufferInfo=&info[i];
    }
    vkUpdateDescriptorSets(device,2,writes,0,nullptr);
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount=1;li.pSetLayouts=&setLayout;
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device,&li,nullptr,&layout));
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.pCode=shader;sm.codeSize=sizeof(shader);
    VkShaderModule module{};
    OK(vkCreateShaderModule(device,&sm,nullptr,&module));
    VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipelineInfo.layout=layout;
    pipelineInfo.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipelineInfo.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
    pipelineInfo.stage.module=module;pipelineInfo.stage.pName="main";
    VkPipeline pipeline{};
    OK(vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&pipelineInfo,nullptr,&pipeline));
    vkDestroyShaderModule(device,module,nullptr);
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device,&cp,nullptr,&pool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool=pool;ca.commandBufferCount=1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device,&ca,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd,&begin));
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    const uint32_t offsets[]={0,base*4};
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,2,offsets);
    vkCmdDispatch(cmd,count/8,1,1);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                         0,1,&barrier,0,nullptr,0,nullptr);
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    void* ptr{};
    OK(vkMapMemory(device,mem,0,VK_WHOLE_SIZE,0,&ptr));
    auto* data=static_cast<uint32_t*>(ptr);
    unsigned bad=0;
    for (unsigned round=0;round<3;++round) {
        auto input=[&](unsigned i){ return round*0x31415926u+i*13u; };
        std::fill(data,data+total,guard);
        for (unsigned i=0;i<count;++i) data[i]=input(i);
        data[base]=round;
        OK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        uint32_t sum=round;
        for (unsigned i=0;i<count;++i) {
            const auto expected=input(i)*7u+srcLen*3u+dstLen;
            sum+=expected;
            if (data[base+1+i]!=expected || data[i]!=input(i)) {
                if (!bad) std::printf("Storage class first mismatch %u %u got %u expected %u\n",
                                      round,i,data[base+1+i],expected);
                ++bad;
            }
        }
        std::printf("Storage class round %u sum %u expected %u\n",round,data[base],sum);
        EXPECT(data[base]==sum);
        for (unsigned i=count;i<base;++i) EXPECT(data[i]==guard);
        for (unsigned i=base+1+count;i<total;++i) EXPECT(data[i]==guard);
    }
    vkUnmapMemory(device,mem);
    vkDestroyCommandPool(device,pool,nullptr);
    vkDestroyPipeline(device,pipeline,nullptr);
    vkDestroyPipelineLayout(device,layout,nullptr);
    vkDestroyDescriptorPool(device,descriptors,nullptr);
    vkDestroyDescriptorSetLayout(device,setLayout,nullptr);
    vkDestroyBuffer(device,buffer,nullptr);
    vkFreeMemory(device,mem,nullptr);
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::printf("Storage class %u results, %u mismatches, descriptor lengths and atomics OK\n",count*3,bad);
    EXPECT(!bad);
    return 0;
}
