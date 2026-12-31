// Keep ordinary cube arrays and size queries native. Affected drivers
// cannot carry both a cube index and Dref in coordinate W. A private
// descriptor binding supplies one ordinary cube view per shadow layer.
// Only devices with native non-uniform indexing and variable counts can
// do this without rewriting draws or reading indices back to the CPU.
#pragma once

#include <algorithm>
#include <map>
#include <memory>
#include <vector>
#include "../common/vk_protocol.hpp"

namespace pntvk::cube_array {

struct Support {
    u32 stride = 0, sampled = 0;
    PFN_vkGetDescriptorSetLayoutSupport query = nullptr;
    explicit operator bool() const { return stride != 0; }

    void probe(VkInstance instance, VkPhysicalDevice gpu, const VkPhysicalDeviceLimits& limits,
               PFN_vkGetPhysicalDeviceFeatures2 features2) {
        auto fn = reinterpret_cast<PFN_vkGetDescriptorSetLayoutSupport>(
            vkGetInstanceProcAddr(instance, "vkGetDescriptorSetLayoutSupport"));
        if (!fn) return;
        VkPhysicalDeviceDescriptorIndexingFeatures index{};
        index.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
        VkPhysicalDeviceFeatures2 features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = &index;
        features2(gpu, &features);
        if (!features.features.imageCubeArray || !features.features.shaderSampledImageArrayDynamicIndexing ||
            !index.shaderSampledImageArrayNonUniformIndexing || !index.descriptorBindingVariableDescriptorCount ||
            !index.descriptorBindingPartiallyBound || !index.runtimeDescriptorArray) return;

        // Each visible sampled slot may address the largest legal cube
        // array. Reserve its entire range in layout limits, not in pools.
        // Count all alias stages against the aggregate per-set limit too.
        const u32 cubes = limits.maxImageArrayLayers / 6;
        const u32 budget = std::min({limits.maxPerStageDescriptorSampledImages, limits.maxDescriptorSetSampledImages,
                                     limits.maxPerStageDescriptorSamplers, limits.maxDescriptorSetSamplers,
                                     limits.maxPerStageResources});
        if (!cubes || budget <= kMaxSlotsPerSet || limits.maxSamplerAllocationCount <= 4000) return;
        const auto n = std::min(kMaxSlotsPerSet, (budget - kMaxSlotsPerSet) / cubes);
        if (n < 96) return;  // core minimum for maxDescriptorSetSampledImages
        query = fn;
        stride = cubes;
        sampled = n;
    }

    void expose(PhysicalDevicePropsPayload& p) const {
        auto& d = p.descriptors;
        d.max_per_stage_descriptor_sampled_images = std::min(d.max_per_stage_descriptor_sampled_images, sampled);
        d.max_descriptor_set_sampled_images = std::min(d.max_descriptor_set_sampled_images, sampled);
        d.max_per_stage_resources -= sampled * stride;
        --d.max_sampler_allocation_count;  // one carrier for separate image/sampler operands
    }

    static void enable(VkDeviceCreateInfo& dev, VkPhysicalDeviceDescriptorIndexingFeatures& index) {
        index.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
        index.pNext = const_cast<void*>(dev.pNext);
        index.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        index.descriptorBindingVariableDescriptorCount = VK_TRUE;
        index.descriptorBindingPartiallyBound = VK_TRUE;
        index.runtimeDescriptorArray = VK_TRUE;
        dev.pNext = &index;
    }
};

struct View {
    VkDevice device;
    VkImageViewCreateInfo info;
    VkImageUsageFlags usage;
    std::vector<VkImageView> aliases;

    View(VkDevice device, VkImageViewCreateInfo info, u32 layers, VkImageUsageFlags usage)
        : device(device), info(info), usage(usage) {
        // The original pNext belongs to CreateImageView's stack. Keep the
        // effective restriction by value until the first lazy alias is used.
        this->info.pNext = nullptr;
        this->info.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
        this->info.subresourceRange.layerCount = 6;
        aliases.resize(layers / 6);
    }
    ~View() {
        for (auto view : aliases) if (view) vkDestroyImageView(device, view, nullptr);
    }

    bool create() {
        VkImageViewUsageCreateInfo restriction{};
        restriction.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
        restriction.usage = usage;
        for (u32 i = 0; i < aliases.size(); ++i) {
            if (aliases[i]) continue;
            auto face = info;
            if (usage) face.pNext = &restriction;
            face.subresourceRange.baseArrayLayer += 6 * i;
            VkImageView view{};
            if (vkCreateImageView(device, &face, nullptr, &view) != VK_SUCCESS) return false;
            aliases[i] = view;
        }
        return true;
    }
};

// Shared with pipelines even if the app immediately destroys its layout.
// No native handles owned here. The original descriptor set keeps its
// layout alive for lazy allocation of a replacement.
struct Layout {
    u32 binding = 0, stride = 0, capacity = 0;
    struct Field { u32 binding, first, count; };
    struct Slot { u32 base; VkSampler immutable; };
    std::vector<Field> fields;
    std::vector<Slot> slots;
    std::vector<VkCopyDescriptorSet> copies;
    std::vector<VkDescriptorPoolSize> sizes;

    bool configure(std::vector<VkDescriptorSetLayoutBinding>& bindings, const Support& support) {
        std::sort(bindings.begin(), bindings.end(), [](auto& a, auto& b) { return a.binding < b.binding; });
        stride = support.stride;
        VkShaderStageFlags stages = 0;
        u32 sampled = 0;
        u32 counts[VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT + 1]{};
        for (const auto& b : bindings) {
            if (!b.descriptorCount) continue;
            counts[b.descriptorType] += b.descriptorCount;
            if (b.descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER || !b.pImmutableSamplers) {
                VkCopyDescriptorSet copy{};
                copy.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
                copy.dstBinding = copy.srcBinding = b.binding;
                copy.descriptorCount = b.descriptorCount;
                copies.push_back(copy);
            }
            if (b.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                b.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                stages |= b.stageFlags;
                fields.push_back({b.binding, sampled, b.descriptorCount});
                for (u32 i = 0; i < b.descriptorCount; ++i) {
                    const auto sampler = b.pImmutableSamplers ? b.pImmutableSamplers[i] : VK_NULL_HANDLE;
                    slots.push_back({sampled++ * stride, sampler});
                }
            } else {
                slots.resize(slots.size() + b.descriptorCount, Slot{UINT32_MAX, VK_NULL_HANDLE});
            }
        }
        if (!sampled || sampled > support.sampled || bindings.back().binding == UINT32_MAX) return false;
        binding = bindings.back().binding + 1;
        capacity = sampled * stride;
        for (u32 i = 0; i < std::size(counts); ++i)
            if (counts[i]) sizes.push_back({VkDescriptorType(i), counts[i]});
        bindings.push_back({binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity, stages, nullptr});
        return true;
    }

    const Field* field(u32 index) const {
        const auto it = std::lower_bound(fields.begin(), fields.end(), index,
                                         [](auto& f, u32 b) { return f.binding < b; });
        return it != fields.end() && it->binding == index ? &*it : nullptr;
    }

    // Query exactly the expanded native layout used at creation, including
    // the variable descriptor count. Queries never allocate a native handle.
    VkResult check_or_create(VkDevice device, const Support& support, VkDescriptorSetLayoutCreateInfo ci,
                             VkDescriptorSetLayout* result) const {
        std::vector<VkDescriptorBindingFlags> flags(ci.bindingCount);
        flags.back() = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo extra{};
        extra.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        extra.bindingCount = ci.bindingCount;
        extra.pBindingFlags = flags.data();
        ci.pNext = &extra;
        VkDescriptorSetVariableDescriptorCountLayoutSupport variable{};
        variable.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT;
        VkDescriptorSetLayoutSupport check{};
        check.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT;
        check.pNext = &variable;
        support.query(device, &ci, &check);
        if (!check.supported || variable.maxVariableDescriptorCount < capacity) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        return result ? vkCreateDescriptorSetLayout(device, &ci, nullptr, result) : VK_SUCCESS;
    }
};

using Layouts = std::vector<std::shared_ptr<const Layout>>;

// Vulkan 1.0 has no update-after-bind. A write invalidates previously
// recorded bindings. A set in use by a pending command cannot be modified.
// Rebuild only after updates, never during queue submission or replay.
struct Snapshot {
    struct Shadow {
        std::weak_ptr<View> view;
        VkSampler sampler;
        VkImageLayout layout;
        std::weak_ptr<void> mutable_sampler;
        bool check_sampler;
    };
    std::map<u32, Shadow> active;
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    ~Snapshot() { invalidate(); }

    void invalidate() {
        if (pool) vkDestroyDescriptorPool(device, pool, nullptr);
        pool = VK_NULL_HANDLE;
        set = VK_NULL_HANDLE;
    }

    // Source and destination ranges of one descriptor copy may not overlap.
    void copy(const Layout& layout, u32 to, const Snapshot* source, u32 from, u32 count) {
        invalidate();
        active.erase(active.lower_bound(to), active.lower_bound(to + count));
        if (!source) return;
        const auto& slots = source->active;
        for (auto it = slots.lower_bound(from); it != slots.end() && it->first < from + count; ++it) {
            const auto slot = to + it->first - from;
            auto& dest = active[slot];
            dest = it->second;
            if (auto sampler = layout.slots[slot].immutable) {
                dest.sampler = sampler;
                dest.check_sampler = false;
            }
        }
    }

    bool allocate(VkDescriptorSetLayout layout, std::vector<VkDescriptorPoolSize> sizes, u32 capacity) {
        auto it = std::find_if(sizes.begin(), sizes.end(), [](auto& s) {
            return s.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        });
        if (it == sizes.end()) sizes.push_back({VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity});
        else it->descriptorCount += capacity;

        VkDescriptorPoolCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        ci.maxSets = 1;
        ci.poolSizeCount = u32(sizes.size());
        ci.pPoolSizes = sizes.data();
        VkDescriptorPool created{};
        if (vkCreateDescriptorPool(device, &ci, nullptr, &created) != VK_SUCCESS) return false;
        pool = created;
        VkDescriptorSetVariableDescriptorCountAllocateInfo variable{};
        variable.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
        variable.descriptorSetCount = 1;
        variable.pDescriptorCounts = &capacity;
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.pNext = &variable;
        ai.descriptorPool = pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        if (vkAllocateDescriptorSets(device, &ai, &set) == VK_SUCCESS) return true;
        invalidate();
        return false;
    }

    bool bind(VkDevice dev, const Layout& layout, VkDescriptorSetLayout native, VkDescriptorSet& target) {
        if (set) {
            target = set;
            return true;
        }
        if (active.empty()) return true;
        device = dev;
        std::vector<VkDescriptorImageInfo> images;
        std::vector<VkWriteDescriptorSet> writes;
        u32 length = 0;
        for (const auto& [slot, item] : active) {
            auto cube = item.view.lock();
            if (!cube || (item.check_sampler && item.mutable_sampler.expired())) continue;  // unused descriptor of an already destroyed view
            if (!item.sampler || !cube->create() || cube->aliases.empty() || cube->aliases.size() > layout.stride)
                return false;
            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstBinding = layout.binding;
            write.dstArrayElement = layout.slots[slot].base;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.descriptorCount = u32(cube->aliases.size());
            if (write.dstArrayElement > layout.capacity - write.descriptorCount) return false;
            length = std::max(length, write.dstArrayElement + write.descriptorCount);
            for (auto alias : cube->aliases) images.push_back({item.sampler, alias, item.layout});
            writes.push_back(write);
        }
        if (!length) return true;
        // Only the highest accessed variable element counts against the
        // pool. Full device capacity is never allocated for every sampler.
        if (!allocate(native, layout.sizes, length)) return false;
        size_t offset = 0;
        for (auto& write : writes) {
            write.dstSet = set;
            write.pImageInfo = images.data() + offset;
            offset += write.descriptorCount;
        }
        auto copies = layout.copies;
        for (auto& copy : copies) {
            copy.srcSet = target;
            copy.dstSet = set;
        }
        vkUpdateDescriptorSets(device, u32(writes.size()), writes.data(), u32(copies.size()), copies.data());
        target = set;
        return true;
    }
};
}  // namespace pntvk::cube_array
