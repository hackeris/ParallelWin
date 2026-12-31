// Native Vulkan 1.0 occlusion and timestamp queries each return one value.
// Pipeline statistics and precise occlusion require separate device features.
struct QueryPoolState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueryPool pool = VK_NULL_HANDLE;
    VkQueryType type = VK_QUERY_TYPE_OCCLUSION;
    u32 count = 0;

    bool range(u32 first, u32 n) const { return n && first < count && n <= count - first; }
    bool flags(u32 value) const {
        return !(value & ~15u) && (type != VK_QUERY_TYPE_TIMESTAMP || !(value & VK_QUERY_RESULT_PARTIAL_BIT));
    }
};

struct QueryPools {
    HandleTable<QueryPoolState> pools;

    void destroy_device(u64 device) {
        for (auto& p : pools.take_if([=](const auto& state) { return state.owner_device == device; }))
            vkDestroyQueryPool(p->device, p->pool, nullptr);
    }

    template<class Host>
    int control(Host& host, RecordReader r, std::vector<u8>& out) {
        QueryPoolReq req{};
        if (!r.take(req) || r.left) return -1;
        auto dev = host.devices.get(req.device);
        if (!dev) return -1;
        QueryPoolReply reply{};
        if (req.action == QueryAction::Create) {
            if (!req.count || (req.type != VK_QUERY_TYPE_OCCLUSION && req.type != VK_QUERY_TYPE_TIMESTAMP)) return -1;
            if (req.type == VK_QUERY_TYPE_TIMESTAMP && !dev->physical->queue.timestampValidBits) {
                reply.result = VK_ERROR_FEATURE_NOT_PRESENT;
            } else {
                auto p = std::make_shared<QueryPoolState>();
                p->owner_device = req.device;
                p->device = dev->device;
                p->type = VkQueryType(req.type);
                p->count = req.count;
                VkQueryPoolCreateInfo info{};
                info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
                info.queryType = p->type;
                info.queryCount = p->count;
                reply.result = vkCreateQueryPool(p->device, &info, nullptr, &p->pool);
                if (reply.result == VK_SUCCESS && !(reply.pool = pools.insert(p))) {
                    vkDestroyQueryPool(p->device, p->pool, nullptr);
                    reply.result = VK_ERROR_OUT_OF_HOST_MEMORY;
                }
            }
            out.resize(sizeof(reply));
        } else {
            auto p = pools.get(req.pool);
            if (!p || p->owner_device != req.device) return -1;
            if (req.action == QueryAction::Destroy) {
                pools.erase(req.pool);
                vkDestroyQueryPool(p->device, p->pool, nullptr);
                return 0;
            }
            if (req.action != QueryAction::Read || req.count > kMaxQueryResults ||
                !p->range(req.first, req.count) || !p->flags(req.flags)) return -1;
            std::vector<QuerySample> samples(req.count);
            // An overflowing 32-bit counter may saturate instead of wrapping.
            // Ask the driver for the caller's precision on both copy paths.
            VkQueryResultFlags flags = (req.flags & VK_QUERY_RESULT_64_BIT) | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
            if (!(req.flags & VK_QUERY_RESULT_WAIT_BIT)) flags |= req.flags & VK_QUERY_RESULT_PARTIAL_BIT;
            const auto size = samples.size() * sizeof(QuerySample);
            reply.result = vkGetQueryPoolResults(p->device, p->pool, req.first, req.count, size,
                                                 samples.data(), sizeof(QuerySample), flags);
            if (!(flags & VK_QUERY_RESULT_64_BIT)) {
                for (auto& slot : samples) {
                    u32 words[2];
                    std::memcpy(words, &slot, sizeof(words));
                    slot = {words[0], words[1]};
                }
            }
            if (reply.result == VK_SUCCESS && !(flags & VK_QUERY_RESULT_PARTIAL_BIT) &&
                std::any_of(samples.begin(), samples.end(), [](const auto& slot) { return !slot.available; }))
                reply.result = VK_NOT_READY;
            out.resize(sizeof(reply) + size);
            std::memcpy(out.data() + sizeof(reply), samples.data(), size);
        }
        std::memcpy(out.data(), &reply, sizeof(reply));
        return 0;
    }

    // On the affected Maleoon revisions, a timestamp plus its availability
    // must fit in one aligned record. Otherwise the availability can be lost.
    // Large destination buffers also lose the first two timestamp slots, and
    // copying an even count of 64-bit values from an odd query can drop the
    // last one. Align both halves and scatter exactly the requested fields.
    static bool stage_timestamps(LogicalDeviceState& dev, VkCommandBuffer cmd, const QueryCopy& q,
                                 VkQueryPool pool, VkBuffer dst, u64 bytes) {
        auto& scratch = dev.scratch;
        if (!scratch.ensure(dev.device, dev.physical->memory)) return false;
        constexpr u32 chunk = 4096;
        static_assert(16u * chunk + 64 <= TransferScratch::capacity);
        std::vector<VkBufferCopy> copies;
        for (u32 offset = 0; offset < q.count;) {
            const u32 n = std::min(chunk, q.count - offset);
            const u32 first = q.first + offset;
            const bool split = (first & 1) && !(n & 1);
            const u64 at = q.offset + u64(offset) * q.stride;
            scratch.barrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT);
            if (!(q.flags & (VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | VK_QUERY_RESULT_WAIT_BIT))) {
                // A nonwaiting copy can leave records unwritten. Do not
                // expose stale values from another use of the scratch buffer.
                vkCmdFillBuffer(cmd, scratch.buffer, 16, 16 + bytes * n, 0);
                scratch.barrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT);
            }
            vkCmdCopyQueryPoolResults(cmd, pool, first, split ? 1 : n, scratch.buffer, 16, bytes, q.flags);
            if (split) vkCmdCopyQueryPoolResults(cmd, pool, first + 1, n - 1, scratch.buffer, 32, bytes, q.flags);
            scratch.barrier(cmd, VK_ACCESS_TRANSFER_READ_BIT);
            copies.clear();
            if (q.stride == bytes) {
                copies.push_back({16, at, split ? bytes : bytes * n});
                if (split) copies.push_back({32, at + bytes, bytes * (n - 1)});
            } else {
                for (u32 i = 0; i < n; ++i) {
                    const auto src = split && i ? 32 + (i - 1) * bytes : 16 + i * bytes;
                    copies.push_back({src, at + i * q.stride, bytes});
                }
            }
            vkCmdCopyBuffer(cmd, scratch.buffer, dst, u32(copies.size()), copies.data());
            offset += n;
        }
        return true;
    }

    template<class Host>
    bool copy(Host& host, u64 device, VkCommandBuffer cmd, CommandUsage& usage, RecordReader r) {
        QueryCopy q{};
        if (!r.take(q) || r.left) return false;
        auto p = pools.get(q.pool);
        auto dst = host.buffers.get(q.dst);
        if (!p || !dst || p->owner_device != device || dst->owner_device != device ||
            !p->range(q.first, q.count) || !p->flags(q.flags)) return false;
        const u64 unit = q.flags & VK_QUERY_RESULT_64_BIT ? 8 : 4;
        const u64 bytes = unit * (q.flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT ? 2 : 1);
        if (q.count == 1) q.stride = bytes;
        if (q.offset > dst->size || bytes > dst->size - q.offset || (q.offset | q.stride) % unit ||
            q.stride < bytes || q.count - 1 > (dst->size - q.offset - bytes) / q.stride) return false;
        if (dst->range.memory) {
            const bool incomplete = !(q.flags & (VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_PARTIAL_BIT |
                                                   VK_QUERY_RESULT_WITH_AVAILABILITY_BIT));
            const auto track = [&](MemorySlice span) {
                // Preserve prior host writes if the GPU skips an unavailable query.
                if (incomplete) usage.reads.add(span);
                usage.writes.add(span);
            };
            if (q.stride == bytes) track(dst->range.sub(q.offset, bytes * q.count));
            else for (u32 i = 0; i < q.count; ++i) track(dst->range.sub(q.offset + q.stride * i, bytes));
        }
        if (p->type == VK_QUERY_TYPE_TIMESTAMP) {
            const bool odd_pair = (q.first & 1) && !(q.count & 1) && bytes == 8 && q.stride == 8;
            const bool head = dst->size > 32 * 1024 && q.offset < 16;
            const bool misaligned = (q.offset | q.stride) % bytes;
            if (odd_pair || head || misaligned) {
                auto dev = host.devices.get(device);
                if (!dev) return false;
                const auto& props = dev->physical->props;
                if (maleoon_916(props) || maleoon_920(props))
                    return stage_timestamps(*dev, cmd, q, p->pool, dst->buffer, bytes);
            }
        }
        vkCmdCopyQueryPoolResults(cmd, p->pool, q.first, q.count, dst->buffer, q.offset, q.stride, q.flags);
        return true;
    }

    template<class Host>
    bool record(Host& host, u64 device, VkCommandBuffer cmd, CommandUsage& usage,
                RecordOp op, RecordReader r, bool precise, u32 slots) {
        if (op == RecordOp::CopyQueryPoolResults) return copy(host, device, cmd, usage, r);
        QueryRecord q{};
        if (!r.take(q) || r.left) return false;
        auto p = pools.get(q.pool);
        // Each multiview query or timestamp consumes one consecutive slot
        // per active view. The native driver distributes results across them.
        if (!p || p->owner_device != device || !p->range(q.first, slots)) return false;
        switch (op) {
        case RecordOp::BeginQuery:
            if (p->type != VK_QUERY_TYPE_OCCLUSION ||
                (q.argument && (!precise || q.argument != VK_QUERY_CONTROL_PRECISE_BIT))) return false;
            vkCmdBeginQuery(cmd, p->pool, q.first, q.argument);
            return true;
        case RecordOp::EndQuery:
            if (p->type != VK_QUERY_TYPE_OCCLUSION) return false;
            vkCmdEndQuery(cmd, p->pool, q.first);
            return true;
        case RecordOp::ResetQueryPool:
            if (!p->range(q.first, q.argument)) return false;
            vkCmdResetQueryPool(cmd, p->pool, q.first, q.argument);
            return true;
        case RecordOp::WriteTimestamp:
            if (p->type != VK_QUERY_TYPE_TIMESTAMP || !q.argument || (q.argument & (q.argument - 1))) return false;
            vkCmdWriteTimestamp(cmd, VkPipelineStageFlagBits(q.argument), p->pool, q.first);
            return true;
        default: return false;
        }
    }
};
