// Only guest code sees native pointers and size_t. The template owns its
// entries, while each invocation snapshots the selected descriptor values.
constexpr uint32_t kTemplateExtension = 1u << 31;
struct VkDescriptorUpdateTemplateEntryAbi {
    uint32_t dstBinding, dstArrayElement, descriptorCount, descriptorType;
    size_t offset, stride;
};
struct VkDescriptorUpdateTemplateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t entryCount;
    const VkDescriptorUpdateTemplateEntryAbi* entries;
    uint32_t templateType;
    uint64_t descriptorSetLayout;
    uint32_t pipelineBindPoint;
    uint64_t pipelineLayout;
    uint32_t set;
};
static_assert(sizeof(VkDescriptorUpdateTemplateEntryAbi) == (sizeof(void*) == 4 ? 24 : 32));
static_assert(sizeof(VkDescriptorUpdateTemplateCreateInfoAbi) == (sizeof(void*) == 4 ? 56 : 72));

struct DescriptorTemplate {
    struct Entry {
        VkDescriptorUpdateTemplateEntryAbi spec;
        bool immutable;
    };
    std::vector<Entry> entries;
    uint32_t bind_point = 0;
    uint32_t push_set = pntvk::kMaxBoundSets;

    bool expand(DescriptorUpdates& writes, uint64_t set, const void* data) const {
        for (const auto& entry : entries) {
            const auto& e = entry.spec;
            if (writes.cmd && entry.immutable && e.descriptorType == 0) continue;
            const auto* first = static_cast<const uint8_t*>(data) + e.offset;
            if (!writes.write({set, e.dstBinding, e.dstArrayElement, e.descriptorType, e.descriptorCount},
                              first, e.stride, entry.immutable)) return false;
        }
        return writes.flush();
    }
};

VkResult VKAPI_CALL pnt_vkCreateDescriptorUpdateTemplateKHR(VkInstance device,
        const VkDescriptorUpdateTemplateCreateInfoAbi* ci, const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    auto* dev = static_cast<DeviceObject*>(device);
    if (!(dev->extensions & kTemplateExtension)) return VK_ERROR_EXTENSION_NOT_PRESENT;
    const bool push = ci->templateType == 1;
    if (ci->flags || (ci->templateType && !push)) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!ci->entryCount || !ci->entries) return VK_ERROR_INITIALIZATION_FAILED;
    auto update = std::make_shared<DescriptorTemplate>();
    // For a push template descriptorSetLayout is ignored. Do not retain
    // either handle: callers can provide an equivalent layout at recording.
    std::vector<uint32_t> immutable;
    auto& cache = dev->descriptors;
    if (push) {
        if (!(dev->extensions & pntvk::kPushDescriptor)) return VK_ERROR_EXTENSION_NOT_PRESENT;
        auto meta = cache.push_layout(ci->pipelineLayout, ci->set);
        if (!meta || ci->pipelineBindPoint > 1) return VK_ERROR_INITIALIZATION_FAILED;
        update->bind_point = ci->pipelineBindPoint;
        update->push_set = ci->set;
        immutable = meta->immutable;
    } else {
        std::lock_guard guard(cache.mutex);
        auto it = cache.layouts.find(ci->descriptorSetLayout);
        if (it == cache.layouts.end() || it->second.push) return VK_ERROR_INITIALIZATION_FAILED;
        immutable = it->second.immutable;
    }
    update->entries.reserve(ci->entryCount);
    for (uint32_t i = 0; i < ci->entryCount; ++i) {
        const auto& item = ci->entries[i];
        if (!pntvk::supported_descriptor(item.descriptorType)) return VK_ERROR_FEATURE_NOT_PRESENT;
        if (!item.descriptorCount) continue;
        if (item.descriptorCount > pntvk::kMaxSlotsPerSet ||
            (item.stride && item.descriptorCount - 1 > (SIZE_MAX - item.offset) / item.stride))
            return VK_ERROR_INITIALIZATION_FAILED;
        const bool fixed = std::find(immutable.begin(), immutable.end(), item.dstBinding) != immutable.end();
        update->entries.push_back({item, fixed});
    }
    *out = dev->templates.insert(std::move(update));
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyDescriptorUpdateTemplateKHR(VkInstance device, uint64_t handle, const void*) {
    if (device && handle) static_cast<DeviceObject*>(device)->templates.erase(handle);
}

void VKAPI_CALL pnt_vkUpdateDescriptorSetWithTemplateKHR(VkInstance device, uint64_t set,
                                                         uint64_t handle, const void* data) {
    if (!device) return;
    auto* dev = static_cast<DeviceObject*>(device);
    const auto update = dev->templates.get(handle);
    if (update && data && set && update->push_set == pntvk::kMaxBoundSets) {
        DescriptorUpdates writes(device);
        if (update->expand(writes, set, data)) return;
    }
    dev->update_failed->store(true);
}

void VKAPI_CALL pnt_vkCmdPushDescriptorSetKHR(VkInstance cmd, uint32_t bind, uint64_t layout, uint32_t set,
                                               uint32_t count, const VkWriteDescriptorSetAbi* info) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    auto meta = obj->device->descriptors.push_layout(layout, set);
    if (!meta || bind > 1 || (count && !info)) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    DescriptorUpdates writes(obj, bind, layout, set);
    for (uint32_t i = 0; i < count; ++i)
        if (!writes.write(info[i], meta.get())) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    if (!writes.flush()) obj->fail(VK_ERROR_INITIALIZATION_FAILED);
}

void VKAPI_CALL pnt_vkCmdPushDescriptorSetWithTemplateKHR(VkInstance cmd, uint64_t handle, uint64_t layout,
                                                           uint32_t set, const void* data) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    auto update = obj->device->templates.get(handle);
    if (!update || !data || set >= pntvk::kMaxBoundSets || update->push_set != set)
        return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    DescriptorUpdates writes(obj, update->bind_point, layout, set);
    if (!update->expand(writes, 0, data)) obj->fail(VK_ERROR_INITIALIZATION_FAILED);
}

PFN_vkVoidFunction push_proc(const char* name, bool templates) {
    if (!std::strcmp(name, "vkCmdPushDescriptorSetKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdPushDescriptorSetKHR);
    if (templates && !std::strcmp(name, "vkCmdPushDescriptorSetWithTemplateKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdPushDescriptorSetWithTemplateKHR);
    return nullptr;
}

PFN_vkVoidFunction template_proc(const char* name) {
    if (!std::strcmp(name, "vkCreateDescriptorUpdateTemplateKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDescriptorUpdateTemplateKHR);
    if (!std::strcmp(name, "vkDestroyDescriptorUpdateTemplateKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDescriptorUpdateTemplateKHR);
    if (!std::strcmp(name, "vkUpdateDescriptorSetWithTemplateKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkUpdateDescriptorSetWithTemplateKHR);
    return nullptr;
}
