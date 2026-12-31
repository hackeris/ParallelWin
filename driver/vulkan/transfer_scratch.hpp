inline bool maleoon_916(const VkPhysicalDeviceProperties& p) {
    return p.vendorID == 0x19e5 && p.deviceID == 0x10011000 && p.driverVersion == 0x95b44066;
}
inline bool maleoon_920(const VkPhysicalDeviceProperties& p) {
    return p.vendorID == 0x19e5 && p.deviceID == 0x20001000 && p.driverVersion == 0xb910b669;
}

// One native queue per logical device. Only copies requiring a driver
// workaround allocate this buffer, and the same storage can serve repeated
// or simultaneous submissions thanks to transfer-to-transfer dependencies.
struct TransferScratch {
    static constexpr u32 capacity = 1u << 20;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;

    void destroy(VkDevice device) {
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
        buffer = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
    }

    bool ensure(VkDevice device, const VkPhysicalDeviceMemoryProperties& memory_types) {
        if (buffer) return true;
        VkBufferCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        ci.size = capacity;
        ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(device, &ci, nullptr, &buffer) != VK_SUCCESS) {
            buffer = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        for (bool local : {true, false}) {
            for (u32 i = 0; i < memory_types.memoryTypeCount; ++i) {
                const auto flags = memory_types.memoryTypes[i].propertyFlags;
                if (!(req.memoryTypeBits & (1u << i)) || (flags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) ||
                    local != bool(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) continue;
                VkMemoryAllocateInfo alloc{};
                alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                alloc.allocationSize = req.size;
                alloc.memoryTypeIndex = i;
                VkDeviceMemory result = VK_NULL_HANDLE;
                if (vkAllocateMemory(device, &alloc, nullptr, &result) != VK_SUCCESS) continue;
                if (vkBindBufferMemory(device, buffer, result, 0) == VK_SUCCESS) {
                    memory = result;
                    return true;
                }
                vkFreeMemory(device, result, nullptr);
            }
        }
        destroy(device);
        return false;
    }

    void barrier(VkCommandBuffer cmd, VkAccessFlags next) const {
        VkBufferMemoryBarrier dep{};
        dep.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        dep.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        dep.dstAccessMask = next;
        dep.srcQueueFamilyIndex = dep.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        dep.buffer = buffer;
        dep.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &dep, 0, nullptr);
    }

    // Copy into tightly packed rows at offset zero, then scatter just the
    // addressed bytes. Row padding and other buffer contents stay intact.
    bool read_image(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkBuffer dst,
                    const VkBufferImageCopy& region, u32 unit) const {
        const auto& extent = region.imageExtent;
        const u64 row = u64(extent.width) * unit;
        const u64 pitch = region.bufferRowLength ? u64(region.bufferRowLength) * unit : row;
        const u64 rows = region.bufferImageHeight ? region.bufferImageHeight : extent.height;
        if (!row || row > capacity || pitch < row || rows < extent.height || !extent.height || !extent.depth ||
            !region.imageSubresource.layerCount) return false;
        const u32 block = std::min<u64>(capacity / row, 4096);
        std::vector<VkBufferCopy> spans;
        for (u32 layer = 0; layer < region.imageSubresource.layerCount; ++layer) {
            for (u32 z = 0; z < extent.depth; ++z) {
                const u64 slice = u64(layer) * extent.depth + z;
                for (u32 y = 0; y < extent.height;) {
                    const u32 count = std::min(block, extent.height - y);
                    VkBufferImageCopy copy{};
                    copy.imageSubresource = region.imageSubresource;
                    copy.imageSubresource.baseArrayLayer += layer;
                    copy.imageSubresource.layerCount = 1;
                    copy.imageOffset = region.imageOffset;
                    copy.imageOffset.y += y;
                    copy.imageOffset.z += z;
                    copy.imageExtent = {extent.width, count, 1};
                    barrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT);
                    vkCmdCopyImageToBuffer(cmd, image, layout, buffer, 1, &copy);
                    barrier(cmd, VK_ACCESS_TRANSFER_READ_BIT);
                    const u64 offset = region.bufferOffset + (slice * rows + y) * pitch;
                    if (row == pitch) {
                        const VkBufferCopy span{0, offset, row * count};
                        vkCmdCopyBuffer(cmd, buffer, dst, 1, &span);
                    } else {
                        spans.resize(count);
                        for (u32 i = 0; i < count; ++i) spans[i] = {row * i, offset + pitch * i, row};
                        vkCmdCopyBuffer(cmd, buffer, dst, count, spans.data());
                    }
                    y += count;
                }
            }
        }
        return true;
    }
};
