struct VkMappedMemoryRangeAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t memory;
    VkDeviceSize offset, size;
};
struct VkImageSubresourceAbi { uint32_t aspectMask, mipLevel, arrayLayer; };
struct VkSubresourceLayoutAbi { VkDeviceSize offset, size, rowPitch, arrayPitch, depthPitch; };

void VKAPI_CALL pnt_vkGetImageSubresourceLayout(VkInstance device, uint64_t image,
                                               const VkImageSubresourceAbi* sub, VkSubresourceLayoutAbi* layout) {
    if (!layout) return;
    *layout = {};
    if (!device || !image || !sub) return;
    ObjectQuery query;
    query.append(pntvk::SubresourceReq{handle_of(device), image, sub->aspectMask, sub->mipLevel, sub->arrayLayer, 0});
    static_assert(sizeof(VkSubresourceLayoutAbi) == sizeof(pntvk::SubresourceLayout));
    query.send(pntvk::Op::SubresourceLayout, layout, sizeof(*layout));
}

VkResult VKAPI_CALL pnt_vkMapMemory(VkInstance device, uint64_t memory, VkDeviceSize offset, VkDeviceSize size,
                                    VkFlags flags, void** data) {
    using namespace pntvk;
    if (!data) return VK_ERROR_MEMORY_MAP_FAILED;
    *data = nullptr;
    if (!device || !memory || !size || flags || (size != UINT64_MAX && size > SIZE_MAX))
        return VK_ERROR_MEMORY_MAP_FAILED;
    auto* dev = static_cast<DeviceObject*>(device);
    auto* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    ObjectQuery query;
    query.append(MapAllocationReq{dev->remote_handle, memory, offset, size});
    MapAllocationReply reply{};
    const VkResult rc = query.send(Op::MapAllocation, &reply, sizeof(reply));
    if (rc != VK_SUCCESS || reply.result != VK_SUCCESS) return rc != VK_SUCCESS ? rc : reply.result;
    u64 address = 0;
    u32 id = 0;
    const u32 token = reply.token | (sizeof(uintptr_t) == 4 ? kMappedLowAddress : 0);
    if (!reply.view_size || reply.view_size > SIZE_MAX || !c->map_memory(token, reply.view_size, id, address) ||
        id != reply.token || address > UINTPTR_MAX || reply.view_size - 1 > UINTPTR_MAX - address) {
        ObjectQuery cancel;
        cancel.append(DestroyResourceReq{dev->remote_handle, memory});
        cancel.send(Op::UnmapAllocation, nullptr, 0);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    // The mapping base is allocation-granularity aligned. Vulkan requires
    // (returned address - offset), not necessarily the address, to be aligned.
    auto* base = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(address));
    {
        std::lock_guard lk(dev->views_mu);
        dev->views.emplace(memory, base);
    }
    *data = base + offset % kMapAlignment;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkUnmapMemory(VkInstance device, uint64_t memory) {
    if (!device || !memory) return;
    auto* dev = static_cast<DeviceObject*>(device);
    if (!dev->close_view(memory)) return;
    ObjectQuery query;
    query.append(pntvk::DestroyResourceReq{dev->remote_handle, memory});
    if (query.send(pntvk::Op::UnmapAllocation, nullptr, 0) != VK_SUCCESS) dev->update_failed->store(true);
}

VkResult sync_mapped(VkInstance device, uint32_t count, const VkMappedMemoryRangeAbi* ranges, bool flush) {
    using namespace pntvk;
    if (!device || !count || !ranges) return VK_ERROR_INITIALIZATION_FAILED;
    constexpr u32 limit = (kMaxQueryBytes - sizeof(SyncMappedReq)) / sizeof(MappedRange);
    while (count) {
        const u32 n = std::min(count, limit);
        ObjectQuery query;
        query.append(SyncMappedReq{handle_of(device), n, flush});
        for (u32 i = 0; i < n; ++i) {
            const auto& r = ranges[i];
            query.append(MappedRange{r.memory, r.offset, r.size});
        }
        VkResult result = VK_ERROR_MEMORY_MAP_FAILED;
        const auto rc = query.send(Op::SyncMapped, &result, sizeof(result));
        if (rc != VK_SUCCESS || result != VK_SUCCESS) return rc != VK_SUCCESS ? rc : result;
        count -= n;
        ranges += n;
    }
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkFlushMappedMemoryRanges(VkInstance device, uint32_t count, const VkMappedMemoryRangeAbi* ranges) {
    return sync_mapped(device, count, ranges, true);
}
VkResult VKAPI_CALL pnt_vkInvalidateMappedMemoryRanges(VkInstance device, uint32_t count, const VkMappedMemoryRangeAbi* ranges) {
    return sync_mapped(device, count, ranges, false);
}
