// The daemon services one query at a time. Reuse native arrays between
// calls, but keep unfinished packets on their own externally synchronized
// queue since other devices can submit between chunks.
class SubmissionDecoder {
    std::vector<VkSubmitInfo> submits;
    std::vector<VkCommandBuffer> commands;
    std::vector<VkSemaphore> waits, signals;
    std::vector<VkPipelineStageFlags> stages;
    std::vector<VkFence> fences;
    std::vector<std::shared_ptr<FenceState>> fence_states;
    CommandUsage combined;

    template<class Host>
    VkResult execute(Host& host, LogicalDeviceState& dev, u64 handle, RecordReader r) {
        SubmitHeader q{};
        const u64 total = r.left;
        if (!r.take(q) || q.device != handle || submission_size(q.count, q.waits, q.commands, q.signals) != total)
            return VK_ERROR_INITIALIZATION_FAILED;
        auto fence = host.fences.get(q.fence);
        if (q.fence && (!fence || fence->owner_device != handle)) return VK_ERROR_INITIALIZATION_FAILED;
        submits.resize(q.count);
        waits.resize(q.waits);
        signals.resize(q.signals);
        stages.resize(q.waits);
        commands.resize(q.commands);
        combined.reset();
        std::shared_ptr<CommandBufferState> single;
        u32 w = 0, c = 0, s = 0;
        for (auto& info : submits) {
            SubmitRecord entry{};
            if (!r.take(entry) || entry.waits > q.waits - w || entry.commands > q.commands - c ||
                entry.signals > q.signals - s) return VK_ERROR_INITIALIZATION_FAILED;
            info = {};
            info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            info.waitSemaphoreCount = entry.waits;
            info.pWaitSemaphores = entry.waits ? &waits[w] : nullptr;
            info.pWaitDstStageMask = entry.waits ? &stages[w] : nullptr;
            info.commandBufferCount = entry.commands;
            info.pCommandBuffers = entry.commands ? &commands[c] : nullptr;
            info.signalSemaphoreCount = entry.signals;
            info.pSignalSemaphores = entry.signals ? &signals[s] : nullptr;
            for (u32 i = 0; i < entry.waits; ++i) {
                SubmitWait wait{};
                if (!r.take(wait)) return VK_ERROR_INITIALIZATION_FAILED;
                auto sem = host.semaphores.get(wait.semaphore);
                if (!sem || sem->owner_device != handle || !wait.stages) return VK_ERROR_INITIALIZATION_FAILED;
                waits[w] = sem->semaphore;
                stages[w++] = dev.draw_offset ? draw_parameters::stages(wait.stages) : wait.stages;
            }
            for (u32 i = 0; i < entry.commands; ++i) {
                u64 id = 0;
                if (!r.take(id)) return VK_ERROR_INITIALIZATION_FAILED;
                auto cmd = host.command_buffers.get(id);
                if (!cmd || cmd->owner_device != handle || !cmd->can_submit()) return VK_ERROR_INITIALIZATION_FAILED;
                commands[c++] = cmd->cmd;
                if (q.commands == 1) {
                    single = std::move(cmd);
                } else {
                    combined.include(cmd->usage);
                }
            }
            for (u32 i = 0; i < entry.signals; ++i) {
                u64 id = 0;
                if (!r.take(id)) return VK_ERROR_INITIALIZATION_FAILED;
                auto sem = host.semaphores.get(id);
                if (!sem || sem->owner_device != handle) return VK_ERROR_INITIALIZATION_FAILED;
                signals[s++] = sem->semaphore;
            }
        }
        if (r.left || w != q.waits || c != q.commands || s != q.signals) return VK_ERROR_INITIALIZATION_FAILED;
        if (!single) combined.finish();
        const auto& usage = single ? single->usage : combined;
        EventPlan events;
        if (!events.prepare(host.events.objects, handle, usage.events)) return VK_ERROR_INITIALIZATION_FAILED;
        usage.upload(host.memories);
        const auto rc = vkQueueSubmit(dev.queue, q.count, q.count ? submits.data() : nullptr,
                                      fence ? fence->fence : VK_NULL_HANDLE);
        if (rc != VK_SUCCESS) return rc;
        events.submitted();
        ++dev.submissions.serial;
        usage.submitted(host.memories, dev.submissions);
        if (fence) fence->serial = dev.submissions.serial;
        return VK_SUCCESS;
    }

public:
    template<class Host>
    VkResult submit(Host& host, RecordReader r) {
        SubmitChunk part{};
        if (!r.take(part) || part.total < sizeof(SubmitHeader) || part.total > kMaxCommandBytes ||
            part.offset >= part.total || r.left != std::min(part.total - part.offset, kSubmitChunk))
            return VK_ERROR_INITIALIZATION_FAILED;
        auto dev = host.devices.get(part.device);
        if (!dev) return VK_ERROR_INITIALIZATION_FAILED;
        auto& pending = dev->submit_packet;
        if (!part.offset) {
            pending.clear();
            dev->submit_size = part.total;
            if (part.total == r.left) return execute(host, *dev, part.device, r);
            pending.reserve(part.total);
        }
        if (pending.size() != part.offset || part.total != dev->submit_size) return VK_ERROR_INITIALIZATION_FAILED;
        pending.insert(pending.end(), r.data, r.data + r.left);
        if (pending.size() < part.total) return VK_SUCCESS;
        const auto rc = execute(host, *dev, part.device, {pending.data(), part.total});
        std::vector<u8>().swap(pending);
        return rc;
    }

    template<class Host>
    VkResult sync(Host& host, RecordReader r) {
        FenceArrayReq q{};
        if (!r.take(q) || !q.count || q.mode > kResetFences || r.left != u64(q.count) * sizeof(u64))
            return VK_ERROR_INITIALIZATION_FAILED;
        auto dev = host.devices.get(q.device);
        if (!dev) return VK_ERROR_INITIALIZATION_FAILED;
        fences.resize(q.count);
        fence_states.resize(q.count);
        const bool any = q.mode == kWaitAny;
        u32 first = 0;
        for (u32 i = 0; i < q.count; ++i) {
            u64 id = 0;
            if (!r.take(id)) return VK_ERROR_INITIALIZATION_FAILED;
            auto f = host.fences.get(id);
            if (!f || f->owner_device != q.device) return VK_ERROR_INITIALIZATION_FAILED;
            fences[i] = f->fence;
            if (any && i && f->wait_order() < fence_states[first]->wait_order()) first = i;
            fence_states[i] = std::move(f);
        }
        const bool reset = q.mode == kResetFences;
        // All fence signals, including swapchain acquisition, are actual
        // submits on one queue. Vulkan's signal operation order makes the
        // earliest submitted fence a prerequisite of every later fence.
        // Wait on that specific fence (or an initially signaled one).
        // A native wait-any can return success before a following status
        // query sees the signal, leaving guest mappings stale on Maleoon.
        // No imported fences exist. If none has been submitted yet, the
        // guest's bounded wait slice lets a submitting thread run next.
        const VkResult rc = reset ? vkResetFences(dev->device, q.count, fences.data()) :
            vkWaitForFences(dev->device, any ? 1u : q.count, fences.data() + first, VK_TRUE, q.timeout);
        if (rc == VK_SUCCESS) {
            u64 completed = any ? fence_states[first]->serial : 0;
            for (auto& f : fence_states) {
                // Publish later work only on independent confirmation.
                if (f->serial > completed && (!any || vkGetFenceStatus(dev->device, f->fence) == VK_SUCCESS))
                    completed = f->serial;
                if (reset) f->reset();
            }
            dev->submissions.finish(host.memories, completed);
        }
        fence_states.clear();
        return rc;
    }
};
