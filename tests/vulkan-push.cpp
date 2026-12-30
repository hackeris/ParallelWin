// Push descriptors through the standard Vulkan loader. Exercise each set
// as both ordinary and pushed, with incremental changes and a mapped output.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::printf("FAIL %d %s\n", __LINE__, #x); std::exit(1); } } while (0)
#define OK(x) do { const auto rc=(x); if (rc!=VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #x,int(rc)); std::exit(1); } } while (0)

// glslangValidator -V --target-env vulkan1.0 -Os, then spirv-opt --strip-debug --compact-ids
/*
#version 450
layout(local_size_x=1) in;
layout(set=0,binding=1,std430) readonly buffer Input { uint x; } src[2];
layout(set=1,binding=2,std140) uniform Params { uint x; } param;
layout(set=1,binding=4,std430) writeonly buffer Output { uint x; } dst;
void main() { dst.x = src[0].x ^ (src[1].x * 1664525u) ^ param.x; }
*/
constexpr uint32_t code[] = {
    0x7230203,0x10000,0x8000b,36,0,0x20011,1,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,0x3000e,
    0,1,0x5000f,5,2,0x6e69616d,0,0x60010,2,17,1,1,1,0x30047,
    3,3,0x40048,3,0,25,0x50048,3,0,35,0,0x30047,4,25,
    0x40047,4,33,4,0x40047,4,34,1,0x30047,5,3,0x40048,5,0,
    24,0x50048,5,0,35,0,0x30047,6,24,0x40047,6,33,1,0x40047,
    6,34,0,0x30047,7,2,0x50048,7,0,35,0,0x40047,8,33,
    2,0x40047,8,34,1,0x40047,9,11,25,0x20013,10,0x30021,11,10,
    0x40015,12,32,0,0x3001e,3,12,0x40020,13,2,3,0x4003b,13,4,
    2,0x40015,14,32,1,0x4002b,14,15,0,0x3001e,5,12,0x4002b,12,
    16,2,0x4001c,17,5,16,0x40020,18,2,17,0x4003b,18,6,2,
    0x40020,19,2,12,0x4002b,14,20,1,0x4002b,12,21,0x19660d,0x3001e,7,
    12,0x40020,22,2,7,0x4003b,22,8,2,0x40017,23,12,3,0x4002b,
    12,24,1,0x6002c,23,9,24,24,24,0x50036,10,2,0,11,
    0x200f8,25,0x60041,19,26,6,15,15,0x4003d,12,27,26,0x60041,19,
    28,6,20,15,0x4003d,12,29,28,0x50084,12,30,29,21,0x500c6,
    12,31,27,30,0x50041,19,32,8,15,0x4003d,12,33,32,0x500c6,
    12,34,31,33,0x50041,19,35,4,15,0x3003e,35,34,0x100fd,0x10038,
};

int main() {
    std::setbuf(stdout, nullptr);
#ifdef _WIN32
    auto dll = LoadLibraryW(L"vulkan-1.dll");
    CHECK(dll);
    auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
#else
    if (const auto* manifest = std::getenv("PNT_TEST_MANIFEST"))
        CHECK(!setenv("VK_DRIVER_FILES", manifest, 1));
    auto dll = dlopen("libvulkan.so.1", RTLD_NOW);
    CHECK(dll);
    auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(dll, "vkGetInstanceProcAddr"));
#endif
    CHECK(get);
    VkInstance instance{};
#define LOAD(name)                                                                                                     \
    auto name = reinterpret_cast<PFN_##name>(get(instance, #name));                                                    \
    CHECK(name)
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    const char* propsExt = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = &propsExt;
    OK(vkCreateInstance(&ci, nullptr, &instance));
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkGetDeviceProcAddr);
    LOAD(vkCreateDevice);
    LOAD(vkDestroyInstance);
    VkPhysicalDevice pd{};
    uint32_t count = 1;
    auto r = vkEnumeratePhysicalDevices(instance, &count, &pd);
    CHECK((r == VK_SUCCESS || r == VK_INCOMPLETE) && count == 1 && pd);
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memory{};
    LOAD(vkGetPhysicalDeviceProperties2KHR);
    struct Limits {
        VkPhysicalDevicePushDescriptorPropertiesKHR props;
        uint64_t guard;
    } limit{{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR}, UINT64_MAX};
    VkPhysicalDeviceProperties2 combined{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limit.props};
    vkGetPhysicalDeviceProperties2KHR(pd, &combined);
    CHECK(limit.props.maxPushDescriptors >= 32 && limit.guard == UINT64_MAX && !limit.props.pNext);
    props = combined.properties;
    vkGetPhysicalDeviceMemoryProperties(pd, &memory);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, nullptr);
    std::vector<VkQueueFamilyProperties> queues(count);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, queues.data());
    uint32_t family = 0;
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++family;
    CHECK(family < count);
    std::printf("Push descriptors %s family %u limit %u\n", props.deviceName, family, limit.props.maxPushDescriptors);
    float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    const char* extensions[]{VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME};
    di.enabledExtensionCount = 2;
    di.ppEnabledExtensionNames = extensions;
    VkDevice device{};
    OK(vkCreateDevice(pd, &di, nullptr, &device));
#define FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
    X(AllocateMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) X(FreeMemory) \
    X(CreateDescriptorPool) X(ResetDescriptorPool) X(DestroyDescriptorPool) X(CreateDescriptorSetLayout) \
    X(DestroyDescriptorSetLayout) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreateShaderModule) X(DestroyShaderModule) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateComputePipelines) X(DestroyPipeline) X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) \
    X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdBindPipeline) X(CmdBindDescriptorSets) \
    X(ResetCommandBuffer) X(CmdExecuteCommands) X(CmdDispatch) X(CmdPipelineBarrier) X(QueueSubmit) X(QueueWaitIdle) \
    X(CreateDescriptorUpdateTemplateKHR) X(DestroyDescriptorUpdateTemplateKHR) \
    X(CmdPushDescriptorSetKHR) X(CmdPushDescriptorSetWithTemplateKHR)

#undef LOAD
#define LOAD(name) auto vk##name = reinterpret_cast<PFN_vk##name>(vkGetDeviceProcAddr(device, "vk" #name)); CHECK(vk##name);
    FUNCTIONS(LOAD)
#undef LOAD
    VkQueue queue{};
    vkGetDeviceQueue(device, family, 0, &queue);
    constexpr unsigned n = 257;
    const auto& limits = props.limits;
    const VkDeviceSize stride = std::max<VkDeviceSize>(
        {16, limits.minUniformBufferOffsetAlignment, limits.minStorageBufferOffsetAlignment});
    VkBuffer buffer{};
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size = 4 * n * stride;
    bc.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    OK(vkCreateBuffer(device, &bc, nullptr, &buffer));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    constexpr auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (ai.memoryTypeIndex < memory.memoryTypeCount &&
           (!(req.memoryTypeBits & (1u << ai.memoryTypeIndex)) ||
            (memory.memoryTypes[ai.memoryTypeIndex].propertyFlags & flags) != flags))
        ++ai.memoryTypeIndex;
    CHECK(ai.memoryTypeIndex < memory.memoryTypeCount);
    VkDeviceMemory allocation{};
    void* mapped{};
    OK(vkAllocateMemory(device, &ai, nullptr, &allocation));
    OK(vkBindBufferMemory(device, buffer, allocation, 0));
    OK(vkMapMemory(device, allocation, 0, VK_WHOLE_SIZE, 0, &mapped));
    auto word = [&](unsigned i) -> uint32_t& {
        return *reinterpret_cast<uint32_t*>(static_cast<unsigned char*>(mapped) + i * stride);
    };
    auto at = [&](unsigned i) { return VkDescriptorBufferInfo{buffer, i * stride, 16}; };

    VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * n}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = n;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = sizes;
    VkDescriptorPool pool{};
    OK(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool));
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cp.queueFamilyIndex = family;
    VkCommandPool commands{};
    OK(vkCreateCommandPool(device, &cp, nullptr, &commands));
    VkCommandBufferAllocateInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cb.commandPool = commands;
    cb.commandBufferCount = 1;
    cb.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VkCommandBuffer main{}, child{};
    OK(vkAllocateCommandBuffers(device, &cb, &main));
    cb.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    OK(vkAllocateCommandBuffers(device, &cb, &child));

    constexpr auto bind = VK_PIPELINE_BIND_POINT_COMPUTE;
    constexpr auto storage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    constexpr auto uniform = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    auto write = [](uint32_t binding, VkDescriptorType type, uint32_t count, const VkDescriptorBufferInfo* data) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstBinding = binding;
        w.descriptorType = type;
        w.descriptorCount = count;
        w.pBufferInfo = data;
        return w;
    };
    for (unsigned pushed : {0u, 1u}) {
        const auto ordinary = 1 - pushed;
        VkDescriptorSetLayout sets[2][2]{};
        VkPipelineLayout layouts[2]{};
        for (unsigned j = 0; j < 2; ++j) {
            VkDescriptorSetLayoutBinding bindings[] = {
                {1, storage, 2, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                {4, storage, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                {2, uniform, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
            if (j) std::swap(bindings[1], bindings[2]);
            for (unsigned i = 0; i < 2; ++i) {
                VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
                if (i == pushed) info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
                info.bindingCount = 1 + i;
                info.pBindings = bindings + i;
                OK(vkCreateDescriptorSetLayout(device, &info, nullptr, &sets[j][i]));
            }
            VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            info.setLayoutCount = 2;
            info.pSetLayouts = sets[j];
            OK(vkCreatePipelineLayout(device, &info, nullptr, &layouts[j]));
        }
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm.codeSize = sizeof(code);
        sm.pCode = code;
        VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pi.layout = layouts[0];
        pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pi.stage.pName = "main";
        pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        OK(vkCreateShaderModule(device, &sm, nullptr, &pi.stage.module));
        VkPipeline pipeline{};
        OK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &pipeline));
        vkDestroyShaderModule(device, pi.stage.module, nullptr);

        std::vector<VkDescriptorSetLayout> sources(n, sets[0][ordinary]);
        std::vector<VkDescriptorSet> normal(n);
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        info.descriptorPool = pool;
        info.descriptorSetCount = n;
        info.pSetLayouts = sources.data();
        OK(vkAllocateDescriptorSets(device, &info, normal.data()));
        for (unsigned i = 0; i < n; ++i) {
            VkDescriptorBufferInfo values[]{at(i), at(i + n), at(i + 2 * n), at(i + 3 * n)};
            VkWriteDescriptorSet updates[]{write(1, storage, 2, values), write(2, uniform, 1, values + 2),
                                           write(4, storage, 1, values + 3)};
            for (auto& item : updates) item.dstSet = normal[i];
            vkUpdateDescriptorSets(device, 1 + ordinary, updates + ordinary, 0, nullptr);
        }
        for (unsigned round = 0; round < 3; ++round) {
            auto value = [=](unsigned i) { return (i + 1) * 0x9e3779b9u ^ (pushed * 31 + round) * 0x712aaf7du; };
            for (unsigned i = 0; i < 4 * n; ++i) word(i) = i < 3 * n ? value(i) : 0;
            struct Slot { uint64_t padding; VkDescriptorBufferInfo info; };
            VkDescriptorUpdateTemplateEntryKHR item{pushed ? 4u : 1u, 0, 1, storage, offsetof(Slot, info), sizeof(Slot)};
            VkDescriptorUpdateTemplateCreateInfoKHR tc{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO_KHR};
            tc.descriptorUpdateEntryCount = 1;
            tc.pDescriptorUpdateEntries = &item;
            tc.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR;
            tc.pipelineBindPoint = bind;
            tc.pipelineLayout = layouts[0];
            tc.set = pushed;
            VkDescriptorUpdateTemplateKHR op{};
            OK(vkCreateDescriptorUpdateTemplateKHR(device, &tc, nullptr, &op));
            item = {};
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            OK(vkBeginCommandBuffer(main, &begin));
            VkCommandBuffer cmd = main;
            if (round == 1) {
                VkCommandBufferInheritanceInfo inherit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
                begin.pInheritanceInfo = &inherit;
                OK(vkBeginCommandBuffer(child, &begin));
                cmd = child;
            }
            vkCmdBindPipeline(cmd, bind, pipeline);
            // Change one array element (or binding) and retain the other
            // across compatible layouts, command packet boundaries and binds.
            VkDescriptorBufferInfo fixed = at(pushed ? 2 * n : n);
            auto seed = write(pushed ? 2u : 1u, pushed ? uniform : storage, 1, &fixed);
            if (!pushed) seed.dstArrayElement = 1;
            vkCmdPushDescriptorSetKHR(cmd, bind, layouts[0], pushed, 1, &seed);
            fixed = {};
            if (queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                VkDescriptorBufferInfo decoy = at(0);
                seed.pBufferInfo = &decoy;
                vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layouts[0], pushed, 1, &seed);
            }
            for (unsigned i = 0; i < n; ++i) {
                auto layout = layouts[i & 1];
                vkCmdBindDescriptorSets(cmd, bind, layout, ordinary, 1, &normal[i], 0, nullptr);
                Slot slot{0, at(pushed ? 3 * n + i : i)};
                if (i & 1) {
                    vkCmdPushDescriptorSetWithTemplateKHR(cmd, op, layout, pushed, &slot);
                } else {
                    auto update = write(pushed ? 4u : 1u, storage, 1, &slot.info);
                    if (!i && round == 2) {
                        // Multiple ordered writes to the same slot span 64 KiB.
                        std::vector<VkWriteDescriptorSet> many(1700, update);
                        vkCmdPushDescriptorSetKHR(cmd, bind, layout, pushed, uint32_t(many.size()), many.data());
                    } else {
                        vkCmdPushDescriptorSetKHR(cmd, bind, layout, pushed, 1, &update);
                    }
                }
                slot = {};
                vkCmdDispatch(cmd, 1, 1, 1);
            }
            if (round == 1) {
                OK(vkEndCommandBuffer(child));
                vkCmdExecuteCommands(main, 1, &child);
            }
            VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            host.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(main, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                                 1, &host, 0, nullptr, 0, nullptr);
            OK(vkEndCommandBuffer(main));
            vkDestroyDescriptorUpdateTemplateKHR(device, op, nullptr);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &main;
            OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
            OK(vkQueueWaitIdle(queue));
            for (unsigned i = 0; i < n; ++i) {
                const auto x = value(i), y = value(pushed ? n + i : n), z = value(pushed ? 2 * n : 2 * n + i);
                const auto want = x ^ (y * 1664525u) ^ z;
                const auto got = word(i + 3 * n);
                if (got != want)
                    std::printf("set %u round %u index %u got %08x expected %08x\n", pushed, round, i, got, want);
                CHECK(got == want);
            }
            if (!round) OK(vkResetCommandBuffer(main, 0));
            else OK(vkResetCommandPool(device, commands, VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT));
        }
        OK(vkResetDescriptorPool(device, pool, 0));
        vkDestroyPipeline(device, pipeline, nullptr);
        for (auto layout : layouts) vkDestroyPipelineLayout(device, layout, nullptr);
        for (auto& pair : sets)
            for (auto l : pair) vkDestroyDescriptorSetLayout(device, l, nullptr);
    }
    vkDestroyDescriptorPool(device, pool, nullptr);
    vkDestroyCommandPool(device, commands, nullptr);
    vkUnmapMemory(device, allocation);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, allocation, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("Push descriptor templates %u results, 0 mismatches\n", 6 * n);
    return 0;
}
