// Each guest group is backed by exactly one physical device. All non-empty
// masks select device 0, so native command buffer, allocation and binding
// defaults already match. A *submission* mask may instead exclude a command.
struct VkOffset2DAbi { int32_t x, y; };
struct VkExtent2DAbi { uint32_t width, height; };
struct VkRect2DAbi { VkOffset2DAbi offset; VkExtent2DAbi extent; };
struct VkMemoryAllocateFlagsInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t deviceMask;
};
struct VkDeviceGroupCommandBufferBeginInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t deviceMask;
};
struct VkDeviceGroupRenderPassBeginInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t deviceMask, deviceRenderAreaCount;
    const VkRect2DAbi* pDeviceRenderAreas;
};
struct VkDeviceGroupSubmitInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t waitSemaphoreCount;
    const uint32_t* pWaitSemaphoreDeviceIndices;
    uint32_t commandBufferCount;
    const uint32_t* pCommandBufferDeviceMasks;
    uint32_t signalSemaphoreCount;
    const uint32_t* pSignalSemaphoreDeviceIndices;
};
struct VkBindBufferMemoryDeviceGroupInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t deviceIndexCount;
    const uint32_t* pDeviceIndices;
};
struct VkBindImageMemoryDeviceGroupInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t deviceIndexCount;
    const uint32_t* pDeviceIndices;
    uint32_t splitInstanceBindRegionCount;
    const VkRect2DAbi* pSplitInstanceBindRegions;
};
struct VkImageSwapchainCreateInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t swapchain;
};
struct VkBindImageMemorySwapchainInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t swapchain;
    uint32_t imageIndex;
};
struct VkAcquireNextImageInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t swapchain, timeout, semaphore, fence;
    uint32_t deviceMask;
};
struct VkDeviceGroupPresentCapabilitiesKHRAbi {
    uint32_t sType;
    void* pNext;
    uint32_t presentMask[32];
    VkFlags modes;
};
struct VkDeviceGroupPresentInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t swapchainCount;
    const uint32_t* pDeviceMasks;
    uint32_t mode;
};
struct VkDeviceGroupSwapchainCreateInfoKHRAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags modes;
};

namespace single_device {
constexpr uint32_t kAllocation = 1000060000, kPass = 1000060003, kCommand = 1000060004, kSubmit = 1000060005;
constexpr uint32_t kSwapImage = 1000060008, kSwapBind = 1000060009, kPresent = 1000060011, kSwapchain = 1000060012;
constexpr uint32_t kBufferBind = 1000060013, kImageBind = 1000060014;

bool enabled(VkInstance device) {
    return device && (static_cast<const DeviceObject*>(device)->extensions & pntvk::kDeviceGroup);
}

bool indices(uint32_t count, const uint32_t* p) {
    return !count || (p && std::all_of(p, p + count, [](uint32_t i) { return i == 0; }));
}
}  // namespace single_device

void VKAPI_CALL pnt_vkGetDeviceGroupPeerMemoryFeaturesKHR(VkInstance, uint32_t, uint32_t, uint32_t, VkFlags* out) {
    // The two device indices must be distinct (VUID 00694). There are no
    // peers in this group. Never claim peer access for an invalid pair.
    if (out) *out = 0;
}

void VKAPI_CALL pnt_vkCmdSetDeviceMaskKHR(VkInstance cmd, uint32_t mask) {
    auto* obj = static_cast<CommandObject*>(cmd);
    if (!obj) return;
    if (!single_device::enabled(obj->device) || mask != 1) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    obj->append(pntvk::RecordOp::SetDeviceMask, mask);
}

void VKAPI_CALL pnt_vkCmdDispatchBaseKHR(VkInstance cmd, uint32_t x, uint32_t y, uint32_t z,
                                         uint32_t width, uint32_t height, uint32_t depth) {
    auto* obj = static_cast<CommandObject*>(cmd);
    if (!obj) return;
    if (!single_device::enabled(obj->device)) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    obj->append(pntvk::RecordOp::DispatchBase, pntvk::DispatchBaseReq{{x, y, z}, {width, height, depth}});
}

namespace single_device {
PFN_vkVoidFunction device_proc(const char* name) {
    if (!std::strcmp(name, "vkGetDeviceGroupPeerMemoryFeaturesKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceGroupPeerMemoryFeaturesKHR);
    if (!std::strcmp(name, "vkCmdSetDeviceMaskKHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetDeviceMaskKHR);
    if (!std::strcmp(name, "vkCmdDispatchBaseKHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDispatchBaseKHR);
    return nullptr;
}
}  // namespace single_device
