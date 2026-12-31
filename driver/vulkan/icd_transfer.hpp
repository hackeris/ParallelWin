// Guest-side Vulkan ABI. Only the pointer-free region arrays are copied
// directly. Barrier headers are decoded according to the guest pointer size.
struct VkMemoryBarrierAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags srcAccessMask, dstAccessMask;
};
struct VkBufferMemoryBarrierAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags srcAccessMask, dstAccessMask;
    uint32_t srcQueueFamilyIndex, dstQueueFamilyIndex;
    uint64_t buffer, offset, size;
};
struct VkImageMemoryBarrierAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags srcAccessMask, dstAccessMask;
    uint32_t oldLayout, newLayout;
    uint32_t srcQueueFamilyIndex, dstQueueFamilyIndex;
    uint64_t image;
    VkImageSubresourceRangeAbi subresourceRange;
};
struct VkImageCopyAbi {
    VkImageSubresourceLayersAbi srcSubresource;
    VkOffset3DAbi srcOffset;
    VkImageSubresourceLayersAbi dstSubresource;
    VkOffset3DAbi dstOffset;
    VkExtent3DAbi extent;
};
struct VkImageResolveAbi {
    VkImageSubresourceLayersAbi srcSubresource;
    VkOffset3DAbi srcOffset;
    VkImageSubresourceLayersAbi dstSubresource;
    VkOffset3DAbi dstOffset;
    VkExtent3DAbi extent;
};
struct VkImageBlitAbi {
    VkImageSubresourceLayersAbi srcSubresource;
    VkOffset3DAbi srcOffsets[2];
    VkImageSubresourceLayersAbi dstSubresource;
    VkOffset3DAbi dstOffsets[2];
};
static_assert(sizeof(VkImageResolveAbi) == pntvk::kImageResolveBytes);
static_assert(sizeof(VkBufferCopyAbi) == pntvk::kBufferCopyBytes);
static_assert(sizeof(VkBufferImageCopyAbi) == pntvk::kBufferImageCopyBytes);
static_assert(sizeof(VkImageCopyAbi) == pntvk::kImageCopyBytes && sizeof(VkImageBlitAbi) == pntvk::kImageBlitBytes);
static_assert(sizeof(VkImageSubresourceRangeAbi) == pntvk::kImageRangeBytes);
static_assert(offsetof(VkBufferMemoryBarrierAbi, buffer) == (sizeof(void*) == 4 ? 24 : 32));
static_assert(offsetof(VkImageMemoryBarrierAbi, image) == (sizeof(void*) == 4 ? 32 : 40));

void record_dependency(VkInstance cmd, uint32_t eventCount, const uint64_t* events,
                       VkFlags srcStage, VkFlags dstStage, VkFlags flags,
                       uint32_t memoryCount, const VkMemoryBarrierAbi* memory,
                       uint32_t bufferCount, const VkBufferMemoryBarrierAbi* buffers,
                       uint32_t imageCount, const VkImageMemoryBarrierAbi* images) {
    using namespace pntvk;
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if ((memoryCount && !memory) || (bufferCount && !buffers) || (imageCount && !images))
        return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    const PipelineBarrierReq req{srcStage, dstStage, flags, memoryCount, bufferCount, imageCount};
    const u64 bytes = u64(memoryCount) * sizeof(MemoryBarrierWire) + u64(bufferCount) * sizeof(BufferBarrierWire) +
                      u64(imageCount) * sizeof(ImageBarrierWire);
    const u64 eventBytes = u64(eventCount) * sizeof(u64);
    auto* out = eventCount ? obj->append(RecordOp::WaitEvents, WaitEventsReq{req, eventCount, 0}, bytes + eventBytes)
                           : obj->append(RecordOp::PipelineBarrier, req, bytes);
    if (!out) return;
    if (eventCount) {
        std::memcpy(out, events, static_cast<size_t>(eventBytes));
        out += static_cast<size_t>(eventBytes);
    }
    auto pack = [&](const auto& item) {
        std::memcpy(out, &item, sizeof(item));
        out += sizeof(item);
    };
    for (u32 i = 0; i < memoryCount; ++i) {
        const auto& b = memory[i];
        if (b.pNext) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
        pack(MemoryBarrierWire{b.srcAccessMask, b.dstAccessMask});
    }
    for (u32 i = 0; i < bufferCount; ++i) {
        const auto& b = buffers[i];
        if (b.pNext) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
        pack(BufferBarrierWire{b.buffer, b.offset, b.size, b.srcAccessMask, b.dstAccessMask, b.srcQueueFamilyIndex, b.dstQueueFamilyIndex});
    }
    for (u32 i = 0; i < imageCount; ++i) {
        const auto& b = images[i];
        if (b.pNext) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
        const auto& r = b.subresourceRange;
        pack(ImageBarrierWire{b.image, b.srcAccessMask, b.dstAccessMask, b.oldLayout, b.newLayout,
                          b.srcQueueFamilyIndex, b.dstQueueFamilyIndex, r.aspectMask, r.baseMipLevel,
                          r.levelCount, r.baseArrayLayer, r.layerCount, 0});
    }
}

void VKAPI_CALL pnt_vkCmdPipelineBarrier(VkInstance cmd, VkFlags srcStage, VkFlags dstStage, VkFlags flags,
                                         uint32_t memoryCount, const VkMemoryBarrierAbi* memory,
                                         uint32_t bufferCount, const VkBufferMemoryBarrierAbi* buffers,
                                         uint32_t imageCount, const VkImageMemoryBarrierAbi* images) {
    record_dependency(cmd, 0, nullptr, srcStage, dstStage, flags, memoryCount, memory, bufferCount, buffers, imageCount, images);
}

void VKAPI_CALL pnt_vkCmdWaitEvents(VkInstance cmd, uint32_t count, const uint64_t* events,
                                   VkFlags srcStage, VkFlags dstStage, uint32_t memoryCount, const VkMemoryBarrierAbi* memory,
                                   uint32_t bufferCount, const VkBufferMemoryBarrierAbi* buffers,
                                   uint32_t imageCount, const VkImageMemoryBarrierAbi* images) {
    if (!cmd) return;
    if (!count || !events) return static_cast<CommandObject*>(cmd)->fail(VK_ERROR_INITIALIZATION_FAILED);
    record_dependency(cmd, count, events, srcStage, dstStage, 0, memoryCount, memory, bufferCount, buffers, imageCount, images);
}

template<class T, class R>
void record_regions(VkInstance cmd, pntvk::RecordOp op, const T& req, const R* regions) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (!req.count || !regions) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    const auto bytes = uint64_t(req.count) * sizeof(R);
    if (auto* out = obj->append(op, req, bytes)) std::memcpy(out, regions, static_cast<size_t>(bytes));
}

void VKAPI_CALL pnt_vkCmdCopyBuffer(VkInstance cmd, uint64_t src, uint64_t dst, uint32_t n, const VkBufferCopyAbi* regions) {
    record_regions(cmd, pntvk::RecordOp::CopyBuffer, pntvk::TransferReq{src, dst, 0, 0, n, 0}, regions);
}

void VKAPI_CALL pnt_vkCmdCopyBufferToImage(VkInstance cmd, uint64_t src, uint64_t dst, uint32_t layout,
                                          uint32_t n, const VkBufferImageCopyAbi* regions) {
    record_regions(cmd, pntvk::RecordOp::CopyBufferToImage, pntvk::TransferReq{src, dst, 0, layout, n, 0}, regions);
}

void VKAPI_CALL pnt_vkCmdCopyImageToBuffer(VkInstance cmd, uint64_t src, uint32_t layout, uint64_t dst,
                                          uint32_t n, const VkBufferImageCopyAbi* regions) {
    record_regions(cmd, pntvk::RecordOp::CopyImageToBuffer, pntvk::TransferReq{src, dst, layout, 0, n, 0}, regions);
}

void VKAPI_CALL pnt_vkCmdCopyImage(VkInstance cmd, uint64_t src, uint32_t srcLayout, uint64_t dst, uint32_t dstLayout,
                                  uint32_t n, const VkImageCopyAbi* regions) {
    record_regions(cmd, pntvk::RecordOp::CopyImage, pntvk::TransferReq{src, dst, srcLayout, dstLayout, n, 0}, regions);
}

void VKAPI_CALL pnt_vkCmdResolveImage(VkInstance cmd, uint64_t src, uint32_t srcLayout, uint64_t dst, uint32_t dstLayout,
                                     uint32_t n, const VkImageResolveAbi* regions) {
    record_regions(cmd, pntvk::RecordOp::ResolveImage, pntvk::TransferReq{src, dst, srcLayout, dstLayout, n, 0}, regions);
}

void VKAPI_CALL pnt_vkCmdBlitImage(VkInstance cmd, uint64_t src, uint32_t srcLayout, uint64_t dst, uint32_t dstLayout,
                                  uint32_t n, const VkImageBlitAbi* regions, uint32_t filter) {
    record_regions(cmd, pntvk::RecordOp::BlitImage, pntvk::TransferReq{src, dst, srcLayout, dstLayout, n, filter}, regions);
}

void VKAPI_CALL pnt_vkCmdClearColorImage(VkInstance cmd, uint64_t image, uint32_t layout, const void* color,
                                        uint32_t n, const VkImageSubresourceRangeAbi* regions) {
    if (!cmd || !color) return;
    pntvk::ClearImageReq req{image, layout, n, {}};
    std::memcpy(req.color, color, sizeof(req.color));
    record_regions(cmd, pntvk::RecordOp::ClearColor, req, regions);
}

struct VkClearDepthStencilValueAbi { float depth; uint32_t stencil; };
static_assert(sizeof(VkClearDepthStencilValueAbi) == 8);
void VKAPI_CALL pnt_vkCmdClearDepthStencilImage(VkInstance cmd, uint64_t image, uint32_t layout,
                                               const VkClearDepthStencilValueAbi* clear, uint32_t n,
                                               const VkImageSubresourceRangeAbi* regions) {
    if (!cmd || !clear) return;
    pntvk::ClearImageReq req{image, layout, n, {}};
    std::memcpy(req.color, clear, sizeof(*clear));
    record_regions(cmd, pntvk::RecordOp::ClearDepthStencil, req, regions);
}

void VKAPI_CALL pnt_vkCmdFillBuffer(VkInstance cmd, uint64_t buffer, VkDeviceSize offset, VkDeviceSize size, uint32_t value) {
    if (!cmd) return;
    const pntvk::WriteBufferReq req{buffer, offset, size, value, 0};
    static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::FillBuffer, req);
}

void VKAPI_CALL pnt_vkCmdUpdateBuffer(VkInstance cmd, uint64_t buffer, VkDeviceSize offset, VkDeviceSize size, const void* data) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (!data || !size || size > 65536 || (size & 3) || (offset & 3)) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    const pntvk::WriteBufferReq req{buffer, offset, size, 0, 0};
    if (auto* out = obj->append(pntvk::RecordOp::UpdateBuffer, req, size))
        std::memcpy(out, data, static_cast<size_t>(size));
}
