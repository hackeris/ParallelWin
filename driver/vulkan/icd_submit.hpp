// Protected memory is unsupported. A false VkProtectedSubmitInfo is
// valid before or after the singleton group and carries no host payload.
struct VkProtectedSubmitInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkBool32 protectedSubmit;
};
constexpr uint32_t kProtectedSubmit = 1000145000;

// No caller pointer survives a submission. The common case fits on the
// stack, and large submissions share one native fence and one queue call.
VkResult VKAPI_CALL pnt_vkQueueSubmit(VkInstance queue, uint32_t count, const VkSubmitInfoAbi* submits, uint64_t fence) {
    using namespace pntvk;
    if (!queue || (count && !submits)) return VK_ERROR_INITIALIZATION_FAILED;
    auto* q = static_cast<DispatchableObject*>(queue);
    auto* c = get_client();
    if (c) c->flush_writes();
    if (!c || !q->queue_owner || q->queue_owner->update_failed->load()) return VK_ERROR_DEVICE_LOST;
    if (submission_size(count, 0, 0, 0) > kMaxCommandBytes) return VK_ERROR_OUT_OF_HOST_MEMORY;
    u64 waits = 0, commands = 0, signals = 0;
    for (u32 i = 0; i < count; ++i) {
        const auto& s = submits[i];
        const VkDeviceGroupSubmitInfoAbi* group = nullptr;
        if (s.pNext) {
            using feature_chain::Header;
            bool protection = false;
            for (auto* h = static_cast<const Header*>(s.pNext); h; h = static_cast<const Header*>(h->pNext)) {
                if (h->sType == kProtectedSubmit && !protection && q->queue_owner->core11) {
                    if (reinterpret_cast<const VkProtectedSubmitInfoAbi*>(h)->protectedSubmit)
                        return VK_ERROR_FEATURE_NOT_PRESENT;
                    protection = true;
                } else if (h->sType == single_device::kSubmit && !group) {
                    group = reinterpret_cast<const VkDeviceGroupSubmitInfoAbi*>(h);
                } else return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
        if (group) {
            if (!single_device::enabled(q->queue_owner) ||
                group->waitSemaphoreCount != s.waitSemaphoreCount || group->signalSemaphoreCount != s.signalSemaphoreCount ||
                group->commandBufferCount != s.commandBufferCount ||
                !single_device::indices(group->waitSemaphoreCount, group->pWaitSemaphoreDeviceIndices) ||
                !single_device::indices(group->signalSemaphoreCount, group->pSignalSemaphoreDeviceIndices) ||
                (s.commandBufferCount && !group->pCommandBufferDeviceMasks)) return VK_ERROR_FEATURE_NOT_PRESENT;
            // A zero submission mask excludes this command buffer. Preserve
            // semaphore operations and the fence even for an empty batch.
            for (u32 j = 0; j < s.commandBufferCount; ++j) {
                const u32 mask = group->pCommandBufferDeviceMasks[j];
                if (mask > 1) return VK_ERROR_FEATURE_NOT_PRESENT;
                commands += mask;
            }
        } else commands += s.commandBufferCount;
        if ((s.waitSemaphoreCount && (!s.pWaitSemaphores || !s.pWaitDstStageMask)) ||
            (s.commandBufferCount && !s.pCommandBuffers) || (s.signalSemaphoreCount && !s.pSignalSemaphores))
            return VK_ERROR_INITIALIZATION_FAILED;
        waits += s.waitSemaphoreCount;
        signals += s.signalSemaphoreCount;
    }
    const u64 total = submission_size(count, waits, commands, signals);
    if (total > kMaxCommandBytes) return VK_ERROR_OUT_OF_HOST_MEMORY;
    u8 small[256];
    std::vector<u8> large;
    if (sizeof(SubmitChunk) + total > sizeof(small)) large.resize(sizeof(SubmitChunk) + total);
    u8* bytes = large.empty() ? small : large.data();
    u8* dst = bytes + sizeof(SubmitChunk);
    auto append = [&](const auto& value) {
        std::memcpy(dst, &value, sizeof(value));
        dst += sizeof(value);
    };
    append(SubmitHeader{q->remote_handle, fence, count, u32(waits), u32(commands), u32(signals)});
    for (u32 i = 0; i < count; ++i) {
        const auto& s = submits[i];
        const auto* group = find_input<VkDeviceGroupSubmitInfoAbi>(s.pNext, single_device::kSubmit);
        const auto* masks = group ? group->pCommandBufferDeviceMasks : nullptr;
        const u32 submitted = masks && s.commandBufferCount ?
            u32(std::count(masks, masks + s.commandBufferCount, 1u)) : s.commandBufferCount;
        append(SubmitRecord{s.waitSemaphoreCount, submitted, s.signalSemaphoreCount, 0});
        for (u32 j = 0; j < s.waitSemaphoreCount; ++j)
            append(SubmitWait{s.pWaitSemaphores[j], s.pWaitDstStageMask[j], 0});
        if (s.commandBufferCount && !g_commands.encode(q->remote_handle, s.pCommandBuffers, s.commandBufferCount,
                                                       dst, false, masks))
            return VK_ERROR_INITIALIZATION_FAILED;
        if (s.signalSemaphoreCount) {
            const size_t size = s.signalSemaphoreCount * sizeof(u64);
            std::memcpy(dst, s.pSignalSemaphores, size);
            dst += size;
        }
    }
    for (u32 at = 0; at < total;) {
        const u32 size = std::min(kSubmitChunk, u32(total) - at);
        const SubmitChunk part{q->remote_handle, at, u32(total)};
        std::memcpy(bytes + at, &part, sizeof(part));
        VkResult result = VK_ERROR_DEVICE_LOST;
        u32 written = 0;
        if (!c->query(Op::SubmitBatch, bytes + at, sizeof(part) + size, &result, sizeof(result), &written) ||
            written != sizeof(result)) return VK_ERROR_DEVICE_LOST;
        if (result != VK_SUCCESS) return result;
        at += size;
    }
    return VK_SUCCESS;
}
