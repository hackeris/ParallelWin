// Keep the guest's ABI, including its pNext links, entirely on this side.
// Buffer and image handles are non-dispatchable 64-bit values on Win32 too.
struct VkBufferMemoryRequirementsInfo2Abi {
    uint32_t sType;
    const void* pNext;
    uint64_t buffer;
};
struct VkImageMemoryRequirementsInfo2Abi {
    uint32_t sType;
    const void* pNext;
    uint64_t image;
};
struct VkImageSparseMemoryRequirementsInfo2Abi {
    uint32_t sType;
    const void* pNext;
    uint64_t image;
};
struct VkMemoryRequirements2Abi {
    uint32_t sType;
    void* pNext;
    VkMemoryRequirementsAbi memoryRequirements;
};
struct VkMemoryDedicatedRequirementsAbi {
    uint32_t sType;
    void* pNext;
    VkBool32 prefersDedicatedAllocation;
    VkBool32 requiresDedicatedAllocation;
};
struct VkMemoryDedicatedAllocateInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t image;
    uint64_t buffer;
};
constexpr uint32_t kDedicatedRequirementsType = 1000127000;
constexpr uint32_t kDedicatedAllocateType = 1000127001;

void memory_requirements(VkInstance device, uint64_t resource, bool image, VkMemoryRequirementsAbi* out,
                         void* next = nullptr) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    auto* dev = static_cast<DeviceObject*>(device);
    if (!dev || !resource) return;
    pntvk::MemoryRequirementsPayload req{};
    if (auto* c = get_client()) {
        const bool ok = image ? c->get_image_memory_requirements(dev->remote_handle, resource, req)
                              : c->get_buffer_memory_requirements(dev->remote_handle, resource, req);
        if (ok) {
            out->size = req.size;
            out->alignment = req.alignment;
            out->memoryTypeBits = req.memory_type_bits;
        } else req = {};
    }
    if (!(dev->extensions & pntvk::kDedicatedAllocation)) return;
    for (auto* node = static_cast<feature_chain::Header*>(next); node;
         node = static_cast<feature_chain::Header*>(node->pNext)) {
        if (node->sType != kDedicatedRequirementsType) continue;
        auto* result = reinterpret_cast<VkMemoryDedicatedRequirementsAbi*>(node);
        result->prefersDedicatedAllocation = (req.dedicated & pntvk::kPrefersDedicated) != 0;
        result->requiresDedicatedAllocation = (req.dedicated & pntvk::kRequiresDedicated) != 0;
    }
}

void VKAPI_CALL pnt_vkGetBufferMemoryRequirements(VkInstance device, uint64_t buffer, VkMemoryRequirementsAbi* out) {
    memory_requirements(device, buffer, false, out);
}
void VKAPI_CALL pnt_vkGetImageMemoryRequirements(VkInstance device, uint64_t image, VkMemoryRequirementsAbi* out) {
    memory_requirements(device, image, true, out);
}

void VKAPI_CALL pnt_vkGetBufferMemoryRequirements2KHR(VkInstance device, const VkBufferMemoryRequirementsInfo2Abi* in,
                                                      VkMemoryRequirements2Abi* out) {
    if (in && out) memory_requirements(device, in->buffer, false, &out->memoryRequirements, out->pNext);
}
void VKAPI_CALL pnt_vkGetImageMemoryRequirements2KHR(VkInstance device, const VkImageMemoryRequirementsInfo2Abi* in,
                                                     VkMemoryRequirements2Abi* out) {
    if (in && out) memory_requirements(device, in->image, true, &out->memoryRequirements, out->pNext);
}
void VKAPI_CALL pnt_vkGetImageSparseMemoryRequirements2KHR(VkInstance, const VkImageSparseMemoryRequirementsInfo2Abi*,
                                                           uint32_t* count, void*) {
    // No image can have SPARSE_RESIDENCY. Do not overwrite the array.
    if (count) *count = 0;
}

PFN_vkVoidFunction memory_requirements_proc(const char* name) {
    if (!std::strcmp(name, "vkGetBufferMemoryRequirements2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetBufferMemoryRequirements2KHR);
    if (!std::strcmp(name, "vkGetImageMemoryRequirements2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageMemoryRequirements2KHR);
    if (!std::strcmp(name, "vkGetImageSparseMemoryRequirements2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageSparseMemoryRequirements2KHR);
    return nullptr;
}

VkResult VKAPI_CALL pnt_vkAllocateMemory(VkInstance device, const VkMemoryAllocateInfoAbi* info,
                                         const void*, uint64_t* memory) {
    if (!device || !info || !memory) return VK_ERROR_INITIALIZATION_FAILED;
    *memory = 0;
    const auto* dev = static_cast<DeviceObject*>(device);
    pntvk::AllocateMemoryReq req{dev->remote_handle, info->allocationSize, info->memoryTypeIndex, 0, 0, 0};
    for (auto* node = static_cast<const feature_chain::Header*>(info->pNext); node;
         node = static_cast<const feature_chain::Header*>(node->pNext)) {
        if (node->sType == single_device::kAllocation) {
            const auto& flags = *reinterpret_cast<const VkMemoryAllocateFlagsInfoAbi*>(node);
            if (!single_device::enabled(device) || (flags.flags & ~1u) || (flags.flags && flags.deviceMask != 1))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            // The sole device is already the default allocation target.
            continue;
        }
        if (node->sType != kDedicatedAllocateType) continue;
        if (!(dev->extensions & pntvk::kDedicatedAllocation)) return VK_ERROR_EXTENSION_NOT_PRESENT;
        const auto* dedicated = reinterpret_cast<const VkMemoryDedicatedAllocateInfoAbi*>(node);
        if (dedicated->image && dedicated->buffer) return VK_ERROR_INITIALIZATION_FAILED;
        req.dedicated_buffer = dedicated->buffer;
        req.dedicated_image = dedicated->image;
    }
    auto* c = get_client();
    pntvk::AllocateMemoryReply reply{};
    if (!c || !c->allocate_memory(req, reply)) return VK_ERROR_DEVICE_LOST;
    if (reply.result == VK_SUCCESS) *memory = reply.memory;
    return reply.result;
}
