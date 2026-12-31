struct VkQueryPoolCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t queryType, queryCount;
    VkFlags pipelineStatistics;
};

VkResult VKAPI_CALL pnt_vkCreateQueryPool(VkInstance device, const VkQueryPoolCreateInfoAbi* ci,
                                         const void*, uint64_t* pool) {
    using namespace pntvk;
    if (!device || !pool || !ci) return VK_ERROR_INITIALIZATION_FAILED;
    *pool = 0;
    if (ci->flags || (ci->queryType != 0 && ci->queryType != 2)) return VK_ERROR_FEATURE_NOT_PRESENT;
    ObjectQuery query;
    query.append(QueryPoolReq{handle_of(device), 0, QueryAction::Create, ci->queryType, 0, ci->queryCount, 0, 0});
    QueryPoolReply reply{};
    const auto rc = query.send(Op::QueryPool, &reply, sizeof(reply));
    if (rc != VK_SUCCESS) return rc;
    *pool = reply.pool;
    return reply.result;
}

void VKAPI_CALL pnt_vkDestroyQueryPool(VkInstance device, uint64_t pool, const void*) {
    if (!device || !pool) return;
    ObjectQuery query;
    query.append(pntvk::QueryPoolReq{handle_of(device), pool, pntvk::QueryAction::Destroy, 0, 0, 0, 0, 0});
    query.send(pntvk::Op::QueryPool, nullptr, 0);
}

VkResult VKAPI_CALL pnt_vkGetQueryPoolResults(VkInstance device, uint64_t pool, uint32_t first, uint32_t count,
                                             size_t size, void* data, VkDeviceSize stride, VkFlags flags) {
    using namespace pntvk;
    if (!device || !pool || !data || first > UINT32_MAX - count) return VK_ERROR_INITIALIZATION_FAILED;
    if (flags & ~15u) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!count) return VK_SUCCESS;
    const size_t unit = (flags & 1) ? 8 : 4;
    const bool wait = flags & 2, availability = flags & 4, partial = flags & 8;
    const size_t bytes = unit * (availability ? 2 : 1);
    if (size < bytes || (count > 1 && (stride < bytes || stride > (size - bytes) / (count - 1))))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto* dst = static_cast<uint8_t*>(data);
    VkResult overall = VK_SUCCESS;
    std::vector<uint8_t> response(sizeof(QueryPoolReply) + std::min(count, kMaxQueryResults) * sizeof(QuerySample));
    for (u32 offset = 0; offset < count;) {
        const u32 n = std::min(count - offset, kMaxQueryResults);
        ObjectQuery query;
        query.append(QueryPoolReq{handle_of(device), pool, QueryAction::Read, 0, first + offset, n, flags, 0});
        for (;;) {
            const auto rc = query.send(Op::QueryPool, response.data(), u32(sizeof(QueryPoolReply) + n * sizeof(QuerySample)));
            if (rc != VK_SUCCESS) return rc;
            QueryPoolReply reply{};
            std::memcpy(&reply, response.data(), sizeof(reply));
            if (reply.result != VK_SUCCESS && reply.result != VK_NOT_READY) return reply.result;
            // A different thread may still need the same channel to submit
            // or signal work. Never block the daemon on VK_QUERY_RESULT_WAIT_BIT.
            if (wait && reply.result == VK_NOT_READY) {
                Sleep(1);
                continue;
            }
            if (reply.result != VK_SUCCESS) overall = reply.result;
            for (u32 i = 0; i < n; ++i) {
                QuerySample sample{};
                std::memcpy(&sample, response.data() + sizeof(reply) + i * sizeof(sample), sizeof(sample));
                auto* out = dst + static_cast<size_t>((offset + i) * stride);
                if (sample.available || partial) std::memcpy(out, &sample.value, unit);
                if (availability) std::memcpy(out + unit, &sample.available, unit);
            }
            break;
        }
        offset += n;
    }
    return overall;
}

void VKAPI_CALL pnt_vkCmdBeginQuery(VkInstance cmd, uint64_t pool, uint32_t query, VkFlags flags) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (flags && (flags != 1 || !obj->precise)) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    obj->append(pntvk::RecordOp::BeginQuery, pntvk::QueryRecord{pool, query, flags});
}

void VKAPI_CALL pnt_vkCmdEndQuery(VkInstance cmd, uint64_t pool, uint32_t query) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::EndQuery, pntvk::QueryRecord{pool, query, 0});
}

void VKAPI_CALL pnt_vkCmdResetQueryPool(VkInstance cmd, uint64_t pool, uint32_t first, uint32_t count) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::ResetQueryPool, pntvk::QueryRecord{pool, first, count});
}

void VKAPI_CALL pnt_vkCmdWriteTimestamp(VkInstance cmd, uint32_t stage, uint64_t pool, uint32_t query) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::WriteTimestamp, pntvk::QueryRecord{pool, query, stage});
}

void VKAPI_CALL pnt_vkCmdCopyQueryPoolResults(VkInstance cmd, uint64_t pool, uint32_t first, uint32_t count,
                                            uint64_t dst, VkDeviceSize offset, VkDeviceSize stride, VkFlags flags) {
    if (!cmd) return;
    static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::CopyQueryPoolResults,
                                            pntvk::QueryCopy{pool, dst, offset, stride, first, count, flags, 0});
}
