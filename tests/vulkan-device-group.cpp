// Vulkan 1.0 Windows loader. A singleton device group still has nonzero
// workgroup bases, a device index, and a distinct command submission mask.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto rc = (call); if (rc != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(rc)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

/*
#version 450
#extension GL_EXT_device_group : require
layout(local_size_x=2) in;
layout(set=0, binding=0, std430) buffer Result { uint values[]; };
void main() {
    uvec3 p=gl_GlobalInvocationID;
    uint index=p.x+32*(p.y+8*p.z);
    values[index]=0x10000000u+uint(gl_DeviceIndex)*0x01000000u + gl_NumWorkGroups.x*0x00100000u +
        gl_NumWorkGroups.y*0x00010000u + gl_NumWorkGroups.z*0x00001000u + index;
}
*/
static constexpr uint32_t shader[]{
    0x7230203,0x10000,0x8000b,0x43,0x0,0x20011,0x1,0x20011,0x1155,0x7000a,
    0x5f565053,0x5f52484b,0x69766564,0x675f6563,0x70756f72,0x0,0x6000b,0x1,0x4c534c47,0x6474732e,
    0x3035342e,0x0,0x3000e,0x0,0x1,0x8000f,0x5,0x4,0x6e69616d,0x0,
    0xb,0x27,0x2d,0x60010,0x4,0x11,0x2,0x1,0x1,0x40047,
    0xb,0xb,0x1c,0x40047,0x1e,0x6,0x4,0x30047,0x1f,0x3,
    0x50048,0x1f,0x0,0x23,0x0,0x40047,0x21,0x21,0x0,0x40047,
    0x21,0x22,0x0,0x40047,0x27,0xb,0x1156,0x40047,0x2d,0xb,
    0x18,0x40047,0x42,0xb,0x19,0x20013,0x2,0x30021,0x3,0x2,
    0x40015,0x6,0x20,0x0,0x40017,0x7,0x6,0x3,0x40020,0xa,
    0x1,0x7,0x4003b,0xa,0xb,0x1,0x4002b,0x6,0xf,0x0,
    0x4002b,0x6,0x12,0x20,0x4002b,0x6,0x13,0x1,0x4002b,0x6,
    0x16,0x8,0x4002b,0x6,0x17,0x2,0x3001d,0x1e,0x6,0x3001e,
    0x1f,0x1e,0x40020,0x20,0x2,0x1f,0x4003b,0x20,0x21,0x2,
    0x40015,0x22,0x20,0x1,0x4002b,0x22,0x23,0x0,0x4002b,0x6,
    0x25,0x10000000,0x40020,0x26,0x1,0x22,0x4003b,0x26,0x27,0x1,
    0x4002b,0x6,0x2a,0x1000000,0x4003b,0xa,0x2d,0x1,0x40020,0x2e,
    0x1,0x6,0x4002b,0x6,0x31,0x100000,0x4002b,0x6,0x36,0x10000,
    0x4002b,0x6,0x3b,0x1000,0x40020,0x40,0x2,0x6,0x6002c,0x7,
    0x42,0x17,0x13,0x13,0x50036,0x2,0x4,0x0,0x3,0x200f8,
    0x5,0x4003d,0x7,0xc,0xb,0x50051,0x6,0x11,0xc,0x0,
    0x50051,0x6,0x15,0xc,0x1,0x50051,0x6,0x19,0xc,0x2,
    0x50084,0x6,0x1a,0x16,0x19,0x50080,0x6,0x1b,0x15,0x1a,
    0x50084,0x6,0x1c,0x12,0x1b,0x50080,0x6,0x1d,0x11,0x1c,
    0x4003d,0x22,0x28,0x27,0x4007c,0x6,0x29,0x28,0x50084,0x6,
    0x2b,0x29,0x2a,0x50080,0x6,0x2c,0x25,0x2b,0x50041,0x2e,
    0x2f,0x2d,0xf,0x4003d,0x6,0x30,0x2f,0x50084,0x6,0x32,
    0x30,0x31,0x50080,0x6,0x33,0x2c,0x32,0x50041,0x2e,0x34,
    0x2d,0x13,0x4003d,0x6,0x35,0x34,0x50084,0x6,0x37,0x35,
    0x36,0x50080,0x6,0x38,0x33,0x37,0x50041,0x2e,0x39,0x2d,
    0x17,0x4003d,0x6,0x3a,0x39,0x50084,0x6,0x3c,0x3a,0x3b,
    0x50080,0x6,0x3d,0x38,0x3c,0x50080,0x6,0x3f,0x3d,0x1d,
    0x60041,0x40,0x41,0x21,0x23,0x1d,0x3003e,0x41,0x3f,0x100fd,
    0x10038,
};

int main() {
#ifdef _WIN32
    const auto dll = LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
#else
    const char* manifest = std::getenv("PNT_TEST_MANIFEST");
    EXPECT(manifest && *manifest && !setenv("VK_DRIVER_FILES", manifest, 1));
    HMODULE dll = RTLD_DEFAULT;
#endif
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    const char* groupName = VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME;
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = &groupName;
    OK(vkCreateInstance(&ci, nullptr, &instance));
    LOAD(vkDestroyInstance);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkCreateDevice);
    LOAD(vkGetDeviceProcAddr);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(vkEnumerateDeviceExtensionProperties);
    uint32_t count = 1;
    VkPhysicalDevice gpu{};
    const auto status = vkEnumeratePhysicalDevices(instance, &count, &gpu);
    EXPECT((status == VK_SUCCESS || status == VK_INCOMPLETE) && count == 1 && gpu);
    VkQueueFamilyProperties queueInfo{};
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, &queueInfo);
    EXPECT(count == 1 && (queueInfo.queueFlags & VK_QUEUE_COMPUTE_BIT));
    OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> extensions(count);
    OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data()));
    const char* names[]{VK_KHR_DEVICE_GROUP_EXTENSION_NAME, VK_KHR_BIND_MEMORY_2_EXTENSION_NAME};
    for (auto name : names) {
        bool found = false;
        for (const auto& ext : extensions)
            if (!std::strcmp(ext.extensionName, name)) found = true;
        EXPECT(found);
    }

    const float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceGroupDeviceCreateInfo selected{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
    selected.physicalDeviceCount = 1;
    selected.pPhysicalDevices = &gpu;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &selected};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 2;
    di.ppEnabledExtensionNames = names;
    VkDevice device{};
    OK(vkCreateDevice(gpu, &di, nullptr, &device));
    DEVICE(vkGetDeviceQueue); DEVICE(vkQueueSubmit); DEVICE(vkDestroyDevice);
    DEVICE(vkCreateBuffer); DEVICE(vkDestroyBuffer); DEVICE(vkGetBufferMemoryRequirements);
    DEVICE(vkBindBufferMemory2KHR); DEVICE(vkAllocateMemory); DEVICE(vkFreeMemory); DEVICE(vkMapMemory); DEVICE(vkUnmapMemory);
    DEVICE(vkCreateCommandPool); DEVICE(vkResetCommandPool); DEVICE(vkDestroyCommandPool);
    DEVICE(vkAllocateCommandBuffers); DEVICE(vkBeginCommandBuffer); DEVICE(vkEndCommandBuffer);
    DEVICE(vkCreateDescriptorSetLayout); DEVICE(vkCreateDescriptorPool); DEVICE(vkAllocateDescriptorSets);
    DEVICE(vkDestroyDescriptorSetLayout); DEVICE(vkDestroyDescriptorPool); DEVICE(vkUpdateDescriptorSets);
    DEVICE(vkCreatePipelineLayout); DEVICE(vkDestroyPipelineLayout); DEVICE(vkCreateShaderModule); DEVICE(vkDestroyShaderModule);
    DEVICE(vkCreateComputePipelines); DEVICE(vkDestroyPipeline); DEVICE(vkCmdBindPipeline); DEVICE(vkCmdBindDescriptorSets);
    DEVICE(vkCmdPipelineBarrier); DEVICE(vkCmdFillBuffer);
    DEVICE(vkCreateFence); DEVICE(vkDestroyFence); DEVICE(vkWaitForFences); DEVICE(vkResetFences);
    DEVICE(vkCmdSetDeviceMaskKHR); DEVICE(vkCmdDispatchBaseKHR); DEVICE(vkGetDeviceGroupPeerMemoryFeaturesKHR);
    // There is no valid pair of distinct physical device indices to query.
    VkQueue queue{};
    vkGetDeviceQueue(device, 0, 0, &queue);
    constexpr uint32_t length = 32 * 8 * 8, guard = 0xacf1733b;
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    b.size = sizeof(uint32_t) * length;
    b.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    OK(vkCreateBuffer(device, &b, nullptr, &buffer));
    VkMemoryRequirements need{};
    vkGetBufferMemoryRequirements(device, buffer, &need);
    VkPhysicalDeviceMemoryProperties memoryInfo{};
    vkGetPhysicalDeviceMemoryProperties(gpu, &memoryInfo);
    VkMemoryAllocateFlagsInfo mask{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    mask.flags = VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT;
    mask.deviceMask = 1;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &mask};
    ai.allocationSize = need.size;
    constexpr auto visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (; ai.memoryTypeIndex < memoryInfo.memoryTypeCount; ++ai.memoryTypeIndex)
        if ((need.memoryTypeBits & (1u << ai.memoryTypeIndex)) &&
            (memoryInfo.memoryTypes[ai.memoryTypeIndex].propertyFlags & visible) == visible) break;
    EXPECT(ai.memoryTypeIndex < memoryInfo.memoryTypeCount);
    VkDeviceMemory memory{};
    OK(vkAllocateMemory(device, &ai, nullptr, &memory));
    const uint32_t zero = 0;
    VkBindBufferMemoryDeviceGroupInfo where{VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_DEVICE_GROUP_INFO};
    where.deviceIndexCount = 1;
    where.pDeviceIndices = &zero;
    VkBindBufferMemoryInfo bind{VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO, &where};
    bind.buffer = buffer;
    bind.memory = memory;
    OK(vkBindBufferMemory2KHR(device, 1, &bind));
    void* mapped{};
    OK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    auto* values = static_cast<uint32_t*>(mapped);

    constexpr auto type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const VkDescriptorSetLayoutBinding binding{0, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 1;
    setInfo.pBindings = &binding;
    VkDescriptorSetLayout setLayout{};
    OK(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout));
    const VkDescriptorPoolSize size{type, 1};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = dp.poolSizeCount = 1;
    dp.pPoolSizes = &size;
    VkDescriptorPool pool{};
    OK(vkCreateDescriptorPool(device, &dp, nullptr, &pool));
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = pool;
    da.descriptorSetCount = 1;
    da.pSetLayouts = &setLayout;
    VkDescriptorSet set{};
    OK(vkAllocateDescriptorSets(device, &da, &set));
    const VkDescriptorBufferInfo output{buffer, 0, b.size};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pBufferInfo = &output;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout;
    VkPipelineLayout layout{};
    OK(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout));
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.pCode = shader;
    moduleInfo.codeSize = sizeof(shader);
    VkShaderModule module{};
    OK(vkCreateShaderModule(device, &moduleInfo, nullptr, &module));
    VkComputePipelineCreateInfo compute{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    compute.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
    compute.layout = layout;
    compute.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    compute.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    compute.stage.pName = "main";
    compute.stage.module = module;
    VkPipeline pipeline{};
    OK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &compute, nullptr, &pipeline));
    vkDestroyShaderModule(device, module, nullptr);
    VkCommandPoolCreateInfo create{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool commands{};
    OK(vkCreateCommandPool(device, &create, nullptr, &commands));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = commands;
    alloc.commandBufferCount = 2;
    VkCommandBuffer cmd[2]{};
    OK(vkAllocateCommandBuffers(device, &alloc, cmd));
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence{};
    OK(vkCreateFence(device, &fenceInfo, nullptr, &fence));
    unsigned bad = 0;
    for (unsigned round = 0; round < 3; ++round) {
        if (round) OK(vkResetCommandPool(device, commands, 0));
        VkDeviceGroupCommandBufferBeginInfo groupBegin{VK_STRUCTURE_TYPE_DEVICE_GROUP_COMMAND_BUFFER_BEGIN_INFO};
        groupBegin.deviceMask = 1;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, &groupBegin};
        for (auto command : cmd) {
            OK(vkBeginCommandBuffer(command, &begin));
            vkCmdSetDeviceMaskKHR(command, 1);
            if (command == cmd[0]) {
                vkCmdFillBuffer(command, buffer, 0, b.size, 0xfeed1234);
            } else {
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
                vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
                vkCmdDispatchBaseKHR(command, 0, 0, 0, 3, 2, 1);
                vkCmdDispatchBaseKHR(command, 2 + round, 3, 4, 4, 2, 3);
                vkCmdDispatchBaseKHR(command, 12, 1, 1, 0, 1, 1);
            }
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, VK_DEPENDENCY_DEVICE_GROUP_BIT, 1, &barrier, 0, nullptr, 0, nullptr);
            OK(vkEndCommandBuffer(command));
        }
        std::fill_n(values, length, guard);
        const uint32_t masks[]{0, round ? 1u : 0u};
        VkDeviceGroupSubmitInfo group{VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO};
        group.commandBufferCount = 2;
        group.pCommandBufferDeviceMasks = masks;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &group};
        submit.commandBufferCount = 2;
        submit.pCommandBuffers = cmd;
        OK(vkQueueSubmit(queue, 1, &submit, fence));
        OK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
        OK(vkResetFences(device, 1, &fence));
        for (unsigned i = 0; i < length; ++i) {
            const unsigned x = i % 32, y = (i / 32) % 8, z = i / 256;
            uint32_t expected = guard;
            if (round && x < 6 && y < 2 && z == 0) expected = 0x10321000u + i;
            const auto first = 2 * (2 + round);
            if (round && x >= first && x < first + 8 && y >= 3 && y < 5 && z >= 4 && z < 7)
                expected = 0x10423000u + i;
            if (values[i] != expected) {
                if (!bad++) std::printf("First mismatch round=%u index=%u got=%08x expected=%08x\n", round, i, values[i], expected);
            }
        }
    }
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, commands, nullptr);
    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyDescriptorPool(device, pool, nullptr);
    vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
    vkUnmapMemory(device, memory);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("Device group dispatch %u results, %u mismatches, base, shader DeviceIndex, zero masks and guards\n", length * 3, bad);
    return bad != 0;
}
