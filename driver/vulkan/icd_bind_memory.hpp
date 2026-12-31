// Keep Win32 struct layout separate from the pointer-free control packets.
struct VkBindBufferMemoryInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t buffer, memory;
    VkDeviceSize memoryOffset;
};
struct VkBindImageMemoryInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t image, memory;
    VkDeviceSize memoryOffset;
};

VkResult bind_resource(VkInstance device, pntvk::Op op, uint64_t resource, uint64_t memory, VkDeviceSize offset) {
    if (!device || !resource || !memory) return VK_ERROR_INITIALIZATION_FAILED;
    auto* c = get_client();
    const pntvk::BindMemoryReq req{static_cast<DeviceObject*>(device)->remote_handle, resource, memory, offset};
    VkResult result{};
    return c && c->bind_memory(op, &req, 1, result) ? result : VK_ERROR_DEVICE_LOST;
}

VkResult VKAPI_CALL pnt_vkBindBufferMemory(VkInstance device, uint64_t buffer, uint64_t memory, VkDeviceSize offset) {
    return bind_resource(device, pntvk::Op::BindBufferMemory, buffer, memory, offset);
}
VkResult VKAPI_CALL pnt_vkBindImageMemory(VkInstance device, uint64_t image, uint64_t memory, VkDeviceSize offset) {
    return bind_resource(device, pntvk::Op::BindImageMemory, image, memory, offset);
}

template<typename Info>
VkResult bind_resources(VkInstance device, pntvk::Op op, uint32_t count, const Info* infos, uint64_t Info::*resource) {
    using namespace pntvk;
    auto* dev = static_cast<DeviceObject*>(device);
    if (!dev || !count || !infos) return VK_ERROR_INITIALIZATION_FAILED;
    if (!(dev->extensions & kBindMemory2)) return VK_ERROR_EXTENSION_NOT_PRESENT;
    auto* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;

    BindMemoryReq small[8];
    std::unique_ptr<BindMemoryReq[]> large;
    if (count > 8) {
        large.reset(new (std::nothrow) BindMemoryReq[std::min(count, kMaxBindings)]);
        if (!large) return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    auto* packet = large ? large.get() : small;
    // Before maintenance6 a failed batch can stop early. Every record is
    // independent, so a long call needs neither host reassembly nor a lock
    // between packets. Device and swapchain pNext data is resolved locally.
    for (u32 at = 0; at < count;) {
        const u32 size = std::min(count - at, kMaxBindings);
        for (u32 i = 0; i < size; ++i) {
            const auto& info = infos[at + i];
            packet[i] = {dev->remote_handle, info.*resource, info.memory, info.memoryOffset};
            constexpr bool image = std::is_same_v<Info, VkBindImageMemoryInfoAbi>;
            using Group = std::conditional_t<image, VkBindImageMemoryDeviceGroupInfoAbi, VkBindBufferMemoryDeviceGroupInfoAbi>;
            const auto type = image ? single_device::kImageBind : single_device::kBufferBind;
            if (const auto* group = find_input<Group>(info.pNext, type)) {
                if (!single_device::enabled(dev) || group->deviceIndexCount > 1 ||
                    !single_device::indices(group->deviceIndexCount, group->pDeviceIndices))
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                if constexpr (image)
                    if (group->splitInstanceBindRegionCount) return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if constexpr (image) {
                const auto* bind = find_input<VkBindImageMemorySwapchainInfoKHRAbi>(info.pNext, single_device::kSwapBind);
                if ((bind || dev->aliases) && !wsi::bind_alias(*dev, bind, packet[i])) return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
        VkResult result{};
        if (!c->bind_memory(op, packet, size, result)) return VK_ERROR_DEVICE_LOST;
        if (result != VK_SUCCESS) return result;
        at += size;
    }
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkBindBufferMemory2KHR(VkInstance device, uint32_t count, const VkBindBufferMemoryInfoAbi* infos) {
    return bind_resources(device, pntvk::Op::BindBufferMemory, count, infos, &VkBindBufferMemoryInfoAbi::buffer);
}
VkResult VKAPI_CALL pnt_vkBindImageMemory2KHR(VkInstance device, uint32_t count, const VkBindImageMemoryInfoAbi* infos) {
    return bind_resources(device, pntvk::Op::BindImageMemory, count, infos, &VkBindImageMemoryInfoAbi::image);
}

PFN_vkVoidFunction memory_binding_proc(const char* name) {
    if (!std::strcmp(name, "vkBindBufferMemory2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindBufferMemory2KHR);
    if (!std::strcmp(name, "vkBindImageMemory2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindImageMemory2KHR);
    return nullptr;
}
