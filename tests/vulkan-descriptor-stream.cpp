// C++20. Vulkan 1.0, no extensions. Use the public loader, including the device dispatch table.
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
#include <thread>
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

#define FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
    X(AllocateMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) X(FreeMemory) \
    X(CreateDescriptorPool) X(ResetDescriptorPool) X(DestroyDescriptorPool) X(CreateDescriptorSetLayout) \
    X(DestroyDescriptorSetLayout) X(AllocateDescriptorSets) X(FreeDescriptorSets) X(UpdateDescriptorSets) \
    X(CreateShaderModule) X(DestroyShaderModule) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateComputePipelines) X(DestroyPipeline) X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) \
    X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdBindPipeline) X(CmdBindDescriptorSets) \
    X(CmdDispatch) X(CmdPipelineBarrier) X(QueueSubmit) X(QueueWaitIdle)

constexpr unsigned n = 513;
struct Device {
#define MEMBER(name) PFN_vk##name vk##name{};
    FUNCTIONS(MEMBER)
#undef MEMBER
    VkDevice device{};
    VkQueue queue{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkDeviceSize stride{};
    void *mapped{};
    VkDescriptorPool pool{};
    VkDescriptorSetLayout layouts[2]{};
    VkDescriptorSet inputs[n]{}, outputs[n]{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkCommandPool commands{};
    VkCommandBuffer cmd{};
    unsigned id = 0;

    // The second device expands templates. The first keeps using core 1.0.
    PFN_vkUpdateDescriptorSetWithTemplateKHR updateTemplate{};
    PFN_vkDestroyDescriptorUpdateTemplateKHR destroyTemplate{};
    VkDescriptorUpdateTemplateKHR pair{}, repeated{}, result{};
    VkDescriptorSetLayout templateLayouts[2]{};
    struct Slot {
        uint64_t padding;
        VkDescriptorBufferInfo info;
    };

    VkDescriptorPool makePool(uint32_t count, VkDescriptorPoolCreateFlags flags, uint32_t storage,
                              uint32_t uniform = 0) {
        VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, storage},
                                        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, uniform}};
        VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        ci.flags = flags;
        ci.maxSets = count;
        ci.poolSizeCount = uniform ? 2 : 1;
        ci.pPoolSizes = sizes;
        VkDescriptorPool result{};
        OK(vkCreateDescriptorPool(device, &ci, nullptr, &result));
        return result;
    }
    void start(PFN_vkGetDeviceProcAddr get, unsigned index, uint32_t family, const VkPhysicalDeviceLimits &limits,
               const VkPhysicalDeviceMemoryProperties &props) {
#define LOAD(name)                                                                                                     \
    vk##name = reinterpret_cast<PFN_vk##name>(get(device, "vk" #name));                                                \
    CHECK(vk##name);
        FUNCTIONS(LOAD)
#undef LOAD
        id = index;
        auto create = reinterpret_cast<PFN_vkCreateDescriptorUpdateTemplateKHR>(
            get(device, "vkCreateDescriptorUpdateTemplateKHR"));
        updateTemplate = reinterpret_cast<PFN_vkUpdateDescriptorSetWithTemplateKHR>(
            get(device, "vkUpdateDescriptorSetWithTemplateKHR"));
        destroyTemplate = reinterpret_cast<PFN_vkDestroyDescriptorUpdateTemplateKHR>(
            get(device, "vkDestroyDescriptorUpdateTemplateKHR"));
        if (id) CHECK(create && updateTemplate && destroyTemplate);
        vkGetDeviceQueue(device, family, 0, &queue);
        stride = std::max<VkDeviceSize>(
            {16, limits.minUniformBufferOffsetAlignment, limits.minStorageBufferOffsetAlignment});
        VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bc.size = 4 * n * stride;
        bc.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        OK(vkCreateBuffer(device, &bc, nullptr, &buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        constexpr auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        while (ai.memoryTypeIndex < props.memoryTypeCount &&
               (!(req.memoryTypeBits & (1u << ai.memoryTypeIndex)) ||
                (props.memoryTypes[ai.memoryTypeIndex].propertyFlags & flags) != flags))
            ++ai.memoryTypeIndex;
        CHECK(ai.memoryTypeIndex < props.memoryTypeCount);
        OK(vkAllocateMemory(device, &ai, nullptr, &memory));
        OK(vkBindBufferMemory(device, buffer, memory, 0));
        OK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));

        VkDescriptorSetLayoutBinding bindings[] = {
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        for (unsigned i = 0; i < 2; ++i) {
            VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ci.bindingCount = 1 + i;
            ci.pBindings = bindings + i;
            OK(vkCreateDescriptorSetLayout(device, &ci, nullptr, &layouts[i]));
            if (!id) continue;
            // Use another identically defined layout. Entries are stack
            // data, but the layout stays alive as long as the template.
            auto &source = templateLayouts[i];
            OK(vkCreateDescriptorSetLayout(device, &ci, nullptr, &source));
            VkDescriptorUpdateTemplateCreateInfoKHR spec{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO_KHR};
            spec.descriptorSetLayout = source;
            spec.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET_KHR;
            VkDescriptorUpdateTemplateEntryKHR entries[2]{};
            spec.pDescriptorUpdateEntries = entries;
            if (!i) {
                entries[0] = {1, 0, 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, offsetof(Slot, info), sizeof(Slot)};
                spec.descriptorUpdateEntryCount = 1;
                OK(create(device, &spec, nullptr, &pair));
                entries[0].stride = 0;
                OK(create(device, &spec, nullptr, &repeated));
            } else {
                entries[0] = {4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, sizeof(Slot) + offsetof(Slot, info), 0};
                entries[1] = {2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, offsetof(Slot, info), 0};
                spec.descriptorUpdateEntryCount = 2;
                OK(create(device, &spec, nullptr, &result));
            }
        }
        pool = makePool(n * 2, 0, n * 3, n);
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 2;
        li.pSetLayouts = layouts;
        OK(vkCreatePipelineLayout(device, &li, nullptr, &layout));
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm.codeSize = sizeof code;
        sm.pCode = code;
        VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pi.layout = layout;
        pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pi.stage.pName = "main";
        OK(vkCreateShaderModule(device, &sm, nullptr, &pi.stage.module));
        OK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &pipeline));
        vkDestroyShaderModule(device, pi.stage.module, nullptr);
        VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cp.queueFamilyIndex = family;
        OK(vkCreateCommandPool(device, &cp, nullptr, &commands));
        VkCommandBufferAllocateInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cb.commandPool = commands;
        cb.commandBufferCount = 1;
        cb.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        OK(vkAllocateCommandBuffers(device, &cb, &cmd));
    }
    uint32_t &word(unsigned i) {
        return *reinterpret_cast<uint32_t *>(static_cast<unsigned char *>(mapped) + i * stride);
    }
    uint32_t value(unsigned i, unsigned round) const {
        return (i + 1) * 0x9e3779b9u ^ ((id + 1) * 31 + round) * 0x712aaf7du;
    }
    void allocate(VkDescriptorPool p, unsigned count, const VkDescriptorSetLayout *l, VkDescriptorSet *dest) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = p;
        ai.descriptorSetCount = count;
        ai.pSetLayouts = l;
        OK(vkAllocateDescriptorSets(device, &ai, dest));
        for (unsigned i = 0; i < count; ++i) CHECK(dest[i]);
    }
    VkWriteDescriptorSet write(VkDescriptorSet set, unsigned binding, const VkDescriptorBufferInfo *info,
                               unsigned count = 1) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = binding;
        w.descriptorCount = count;
        w.pBufferInfo = info;
        w.descriptorType = binding == 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        return w;
    }
    VkDescriptorBufferInfo at(unsigned slot) const { return {buffer, stride * slot, 16}; }
    void input(unsigned i) {
        // The update must retain the descriptors even after this stack storage changes.
        if (id) {
            const Slot data[]{{0, at(i)}, {0, at(i + n)}};
            updateTemplate(device, inputs[i], i % 3 ? pair : repeated, data);
            return;
        }
        VkDescriptorBufferInfo refs[]{at(i), at(i + n)};
        VkWriteDescriptorSet writes[]{write(inputs[i], 1, refs + 1), write(inputs[i], 1, refs, 2)};
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    }
    void output(unsigned i) {
        auto dst = at(i + n * 3), param = at(i + n * 2);
        if (id) {
            const Slot data[]{{0, param}, {0, dst}};
            updateTemplate(device, outputs[i], result, data);
            return;
        }
        auto w = write(outputs[i], 4, &dst);
        vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
        w = write(outputs[i], 2, &param);
        vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
    }
    void prepare(unsigned round) {
        for (unsigned i = 0; i < 4 * n; ++i) word(i) = i < 3 * n ? value(i, round) : 0xbaadf00du;
        // Exhaust the exact pool budget in both orders. No out-of-pool call, which
        // would require maintenance1 to be valid on Vulkan 1.0.
        if (round < 2) {
            for (unsigned pass = 0; pass < 2; ++pass) {
                const unsigned kind = pass ^ round ^ id;
                for (unsigned i = 0; i < n; ++i) {
                    allocate(pool, 1, layouts + kind, (kind ? outputs : inputs) + i);
                    if (round == 0) {
                        if (kind)
                            output(i);
                        else
                            input(i);
                    }
                }
            }
        } else {
            // Alternate layouts and mix long single-layout runs with odd-sized batches.
            unsigned a = 0, b = 0;
            for (; a < 73; ++a) allocate(pool, 1, layouts, inputs + a);
            for (; b < 27; ++b) allocate(pool, 1, layouts + 1, outputs + b);
            unsigned k = 0;
            while (a + b < 2 * n) {
                const unsigned counts[] = {1, 1, 1, 3, 1, 9, 65};
                const unsigned count = std::min(2 * n - a - b, counts[k++ % 7]);
                VkDescriptorSetLayout ls[65]{};
                VkDescriptorSet sets[65]{};
                unsigned aa = a, bb = b;
                for (unsigned i = 0; i < count; ++i) {
                    const bool second = aa == n || (bb < n && ((aa + bb) & 1u));
                    ls[i] = layouts[second];
                    if (second)
                        ++bb;
                    else
                        ++aa;
                }
                allocate(pool, count, ls, sets);
                for (unsigned i = 0; i < count; ++i) {
                    if (ls[i] == layouts[0])
                        inputs[a++] = sets[i];
                    else
                        outputs[b++] = sets[i];
                }
            }
        }
    }
    void copyAndDestroy() {
        auto source = makePool(2, VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, 4);
        VkDescriptorSetLayout ls[]{layouts[0], layouts[0]};
        VkDescriptorSet tmp[2]{};
        allocate(source, 2, ls, tmp);
        for (unsigned i = 0; i < n; i += 7) {
            VkDescriptorBufferInfo refs[]{at(i + n), at(i)};
            auto w = write(tmp[0], 1, refs, 2);
            VkCopyDescriptorSet copies[2]{};
            for (auto &c : copies) {
                c.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
                c.srcBinding = c.dstBinding = 1;
                c.descriptorCount = 2;
            }
            copies[0].srcSet = tmp[0];
            copies[0].dstSet = tmp[1];
            copies[1].srcSet = tmp[1];
            copies[1].dstSet = inputs[i];
            // Check pending writes before copies and write-then-copy in the same call.
            if (i & 1) vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
            vkUpdateDescriptorSets(device, (i & 1) ? 0 : 1, &w, 2, copies);
        }
        OK(vkFreeDescriptorSets(device, source, 1, tmp));
        allocate(source, 1, ls, tmp);
        // Destroying a resource invalidates only its descriptor. Rebind before use.
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size = 4 * n * stride;
        ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VkBuffer scratch{};
        OK(vkCreateBuffer(device, &ci, nullptr, &scratch));
        OK(vkBindBufferMemory(device, scratch, memory, 0));
        VkDescriptorBufferInfo info{scratch, 0, 16};
        auto update = write(inputs[1], 1, &info);
        vkUpdateDescriptorSets(device, 1, &update, 0, nullptr);
        vkDestroyBuffer(device, scratch, nullptr);
        input(1);
        auto ref = at(n);
        update = write(tmp[0], 1, &ref);
        vkUpdateDescriptorSets(device, 1, &update, 0, nullptr);
        vkDestroyDescriptorPool(device, source, nullptr);
    }
    void check(unsigned round) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cmd, &begin));
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        for (unsigned i = 0; i < n; ++i) {
            VkDescriptorSet both[]{inputs[i], outputs[i]};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 2, both, 0, nullptr);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0,
                             nullptr, 0, nullptr);
        OK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        unsigned misses = 0;
        for (unsigned i = 0; i < n; ++i) {
            bool copied = round == 2 && i % 7 == 0;
            auto x = value(i + (copied ? n : 0), round), y = value(i + (copied ? 0 : n), round);
            if (id && !copied && !(i % 3)) y = x;
            const auto want = x ^ (y * 1664525u) ^ value(i + 2 * n, round);
            const auto got = word(i + 3 * n);
            if (got != want && misses++ < 3)
                std::printf("device %u round %u set %u got %08x expected %08x\n", id, round, i, got, want);
        }
        std::printf("device %u round %u sets %u mismatches %u\n", id, round, n * 2, misses);
        CHECK(!misses);
        OK(vkResetCommandPool(device, commands, 0));
        input(1);
        OK(vkResetDescriptorPool(device, pool, 0));
    }
    void finish() {
        if (id) {
            for (auto t : {pair, repeated, result}) destroyTemplate(device, t, nullptr);
            for (auto l : templateLayouts) vkDestroyDescriptorSetLayout(device, l, nullptr);
        }
        vkDestroyCommandPool(device, commands, nullptr);
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorPool(device, pool, nullptr);
        for (auto l : layouts) vkDestroyDescriptorSetLayout(device, l, nullptr);
        vkUnmapMemory(device, memory);
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
        vkDestroyDevice(device, nullptr);
    }
};

int main() {
    std::setbuf(stdout, nullptr);
#ifdef _WIN32
    auto dll = LoadLibraryW(L"vulkan-1.dll");
    CHECK(dll);
    auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
#else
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
    OK(vkCreateInstance(&ci, nullptr, &instance));
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetDeviceProcAddr);
    LOAD(vkCreateDevice);
    LOAD(vkDestroyInstance);
    VkPhysicalDevice pd{};
    uint32_t count = 1;
    auto r = vkEnumeratePhysicalDevices(instance, &count, &pd);
    CHECK((r == VK_SUCCESS || r == VK_INCOMPLETE) && count == 1 && pd);
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceProperties(pd, &props);
    vkGetPhysicalDeviceMemoryProperties(pd, &memory);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, nullptr);
    std::vector<VkQueueFamilyProperties> queues(count);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, queues.data());
    uint32_t family = 0;
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++family;
    CHECK(family < count);
    std::printf("Descriptor stream %s family %u\n", props.deviceName, family);
    float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    Device d[2]{};
    for (unsigned j = 0; j < 2; ++j) {
        const char *extension = VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME;
        di.enabledExtensionCount = j;
        di.ppEnabledExtensionNames = &extension;
        OK(vkCreateDevice(pd, &di, nullptr, &d[j].device));
        d[j].start(vkGetDeviceProcAddr, j, family, props.limits, memory);
    }
    for (unsigned round = 0; round < 3; ++round) {
        for (auto &dev : d) dev.prepare(round);
        // Disjoint descriptor sets. Pools are only allocated, reset and destroyed on the main thread.
        if (round == 1) {
            std::thread writer([&] {
                for (unsigned i = 0; i < n; ++i)
                    for (auto &dev : d) dev.input(i);
            });
            for (unsigned i = 0; i < n; ++i)
                for (auto &dev : d) dev.output(i);
            writer.join();
        }
        if (round == 2) {
            for (auto &dev : d) {
                for (unsigned i = 0; i < n; ++i) {
                    dev.input(i);
                    dev.output(i);
                }
                dev.copyAndDestroy();
            }
        }
        d[1].check(round);
        d[0].check(round);
    }
    for (auto &dev : d) dev.finish();
    vkDestroyInstance(instance, nullptr);
    std::printf("Descriptor stream %u sets, %u results, 0 mismatches\n", 12 * n, 6 * n);
}
