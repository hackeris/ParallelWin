// Vulkan 1.1 core names and the optional features with no KHR backend.
// KHR names remain independently gated at device/instance creation.
struct VkDeviceQueueInfo2Abi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t queueFamilyIndex, queueIndex;
};

void VKAPI_CALL pnt_vkGetDeviceQueue2(VkInstance device, const VkDeviceQueueInfo2Abi* info, VkInstance* queue) {
    if (!info || info->flags) {
        if (queue) *queue = nullptr;
        return;
    }
    pnt_vkGetDeviceQueue(device, info->queueFamilyIndex, info->queueIndex, queue);
}

// Core dispatch must resolve both names independently of feature support.
// VUID-vkCreateSamplerYcbcrConversion-None-01648 requires the feature, which
// is always false. No non-null conversion can exist on a bridge device.
VkResult VKAPI_CALL pnt_vkCreateSamplerYcbcrConversion(VkInstance, const void*, const void*, uint64_t* out) {
    if (out) *out = 0;
    return VK_ERROR_FEATURE_NOT_PRESENT;
}
void VKAPI_CALL pnt_vkDestroySamplerYcbcrConversion(VkInstance, uint64_t, const void*) {
    // Destroying VK_NULL_HANDLE is always valid.
}

namespace core11 {
struct Command {
    const char* name;
    PFN_vkVoidFunction proc;
};
template<size_t N>
PFN_vkVoidFunction find(const Command (&commands)[N], const char* name) {
    for (const auto& command : commands)
        if (!std::strcmp(name, command.name)) return command.proc;
    return nullptr;
}

PFN_vkVoidFunction physical_proc(const char* name) {
    static const Command entries[]{
        {"vkGetPhysicalDeviceExternalBufferProperties", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceExternalBufferPropertiesKHR)},
        {"vkGetPhysicalDeviceExternalFenceProperties", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceExternalFencePropertiesKHR)},
        {"vkGetPhysicalDeviceExternalSemaphoreProperties", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR)},
        {"vkGetPhysicalDeviceFeatures2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFeatures2KHR)},
        {"vkGetPhysicalDeviceFormatProperties2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFormatProperties2KHR)},
        {"vkGetPhysicalDeviceImageFormatProperties2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceImageFormatProperties2KHR)},
        {"vkGetPhysicalDeviceMemoryProperties2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceMemoryProperties2KHR)},
        {"vkGetPhysicalDeviceProperties2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceProperties2KHR)},
        {"vkGetPhysicalDeviceQueueFamilyProperties2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceQueueFamilyProperties2KHR)},
        {"vkGetPhysicalDeviceSparseImageFormatProperties2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSparseImageFormatProperties2KHR)},
    };
    return find(entries, name);
}

PFN_vkVoidFunction device_proc(const char* name) {
    static const Command entries[]{
        {"vkBindBufferMemory2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindBufferMemory2KHR)},
        {"vkBindImageMemory2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindImageMemory2KHR)},
        {"vkCmdDispatchBase", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDispatchBaseKHR)},
        {"vkCmdSetDeviceMask", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetDeviceMaskKHR)},
        {"vkCreateDescriptorUpdateTemplate", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDescriptorUpdateTemplateKHR)},
        {"vkCreateSamplerYcbcrConversion", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateSamplerYcbcrConversion)},
        {"vkDestroyDescriptorUpdateTemplate", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDescriptorUpdateTemplateKHR)},
        {"vkDestroySamplerYcbcrConversion", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroySamplerYcbcrConversion)},
        {"vkGetBufferMemoryRequirements2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetBufferMemoryRequirements2KHR)},
        {"vkGetDescriptorSetLayoutSupport", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDescriptorSetLayoutSupportKHR)},
        {"vkGetDeviceGroupPeerMemoryFeatures", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceGroupPeerMemoryFeaturesKHR)},
        {"vkGetDeviceQueue2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceQueue2)},
        {"vkGetImageMemoryRequirements2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageMemoryRequirements2KHR)},
        {"vkGetImageSparseMemoryRequirements2", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageSparseMemoryRequirements2KHR)},
        {"vkTrimCommandPool", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkTrimCommandPoolKHR)},
        {"vkUpdateDescriptorSetWithTemplate", reinterpret_cast<PFN_vkVoidFunction>(pnt_vkUpdateDescriptorSetWithTemplateKHR)},
    };
    return find(entries, name);
}
}  // namespace core11
