// Included by the guest ICD. An OHOS native buffer or fence used internally
// for presentation does not give Windows a Vulkan handle import/export path.
struct VkPhysicalDeviceIDPropertiesAbi {
    uint32_t sType;
    void* pNext;
    uint8_t deviceUUID[16], driverUUID[16], deviceLUID[8];
    uint32_t deviceNodeMask;
    VkBool32 deviceLUIDValid;
};
struct VkPhysicalDeviceExternalImageFormatInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags handleType;
};
struct VkPhysicalDeviceExternalBufferInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags, usage, handleType;
};
struct VkExternalMemoryPropertiesAbi {
    VkFlags externalMemoryFeatures, exportFromImportedHandleTypes, compatibleHandleTypes;
};
struct VkExternalBufferPropertiesAbi {
    uint32_t sType;
    void* pNext;
    VkExternalMemoryPropertiesAbi externalMemoryProperties;
};
struct VkPhysicalDeviceExternalSemaphoreInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags handleType;
};
struct VkExternalSemaphorePropertiesAbi {
    uint32_t sType;
    void* pNext;
    VkFlags exportFromImportedHandleTypes, compatibleHandleTypes, externalSemaphoreFeatures;
};
struct VkPhysicalDeviceExternalFenceInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags handleType;
};
struct VkExternalFencePropertiesAbi {
    uint32_t sType;
    void* pNext;
    VkFlags exportFromImportedHandleTypes, compatibleHandleTypes, externalFenceFeatures;
};

constexpr uint32_t kIdProperties = 1000071004, kExternalImageInfo = 1000071000;

void VKAPI_CALL pnt_vkGetPhysicalDeviceExternalBufferPropertiesKHR(VkPhysicalDevice,
        const VkPhysicalDeviceExternalBufferInfoAbi* info, VkExternalBufferPropertiesAbi* out) {
    // VkExternalMemoryProperties requires the queried type in its compatibility
    // mask. Import and export are determined by externalMemoryFeatures alone.
    if (info && out) out->externalMemoryProperties = {0, 0, info->handleType};
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR(VkPhysicalDevice,
        const VkPhysicalDeviceExternalSemaphoreInfoAbi*, VkExternalSemaphorePropertiesAbi* out) {
    if (!out) return;
    out->exportFromImportedHandleTypes = out->compatibleHandleTypes = out->externalSemaphoreFeatures = 0;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceExternalFencePropertiesKHR(VkPhysicalDevice,
        const VkPhysicalDeviceExternalFenceInfoAbi*, VkExternalFencePropertiesAbi* out) {
    if (!out) return;
    out->exportFromImportedHandleTypes = out->compatibleHandleTypes = out->externalFenceFeatures = 0;
}
