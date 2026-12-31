struct VkSpecializationMapEntryAbi {
    uint32_t constantID, offset;
    size_t size;
};
struct VkSpecializationInfoAbi {
    uint32_t mapEntryCount;
    const VkSpecializationMapEntryAbi* pMapEntries;
    size_t dataSize;
    const void* pData;
};
struct VkComputePipelineCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkPipelineShaderStageCreateInfoAbi stage;
    uint64_t layout;
    uint64_t basePipelineHandle;
    int32_t basePipelineIndex;
};

VkResult encode_stage(ObjectQuery& query, const VkPipelineShaderStageCreateInfoAbi& stage) {
    using namespace pntvk;
    if (stage.flags || !stage.pName || !*stage.pName) return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto* spec = static_cast<const VkSpecializationInfoAbi*>(stage.pSpecializationInfo);
    const auto entries = spec ? spec->mapEntryCount : 0;
    const auto size = entries ? spec->dataSize : 0;
    const auto name = std::strlen(stage.pName) + 1;
    if (name > kMaxQueryBytes || size > kMaxQueryBytes || entries > kMaxQueryBytes / sizeof(SpecializationEntry))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (entries && (!spec->pMapEntries || !spec->pData)) return VK_ERROR_INITIALIZATION_FAILED;
    query.append(StageParameters{u32(name), entries, u32(size), 0});
    for (u32 i = 0; i < entries; ++i) {
        const auto& e = spec->pMapEntries[i];
        if (!e.size || e.offset >= size || e.size > size - e.offset) return VK_ERROR_INITIALIZATION_FAILED;
        query.append(SpecializationEntry{e.constantID, e.offset, e.size});
    }
    query.append_bytes(stage.pName, name);
    if (size) query.append_bytes(spec->pData, size);
    return query.status;
}

VkResult create_compute_pipeline(VkInstance device, uint64_t cache, const VkComputePipelineCreateInfoAbi& ci,
                                 uint32_t index, uint64_t* out) {
    using namespace pntvk;
    const auto allowed = 7u | (single_device::enabled(device) ? pntvk::kDispatchBase : 0u);
    if ((ci.flags & ~allowed) || ci.stage.stage != 0x20 || !ci.stage.module || !ci.layout)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    u64 base = 0;
    if (ci.flags & 4u) {  // VK_PIPELINE_CREATE_DERIVATIVE_BIT
        if (ci.basePipelineIndex >= 0) {
            if (u32(ci.basePipelineIndex) >= index) return VK_ERROR_INITIALIZATION_FAILED;
            base = out[ci.basePipelineIndex];
        } else {
            base = ci.basePipelineHandle;
        }
        if (!base) return VK_ERROR_INITIALIZATION_FAILED;
    }
    ObjectQuery query;
    query.append(ComputePipelineReq{handle_of(device), cache, ci.stage.module, ci.layout, base, ci.flags, 0});
    const auto rc = encode_stage(query, ci.stage);
    if (rc != VK_SUCCESS) return rc;
    ComputeReply reply{};
    const auto status = query.send(Op::CreateComputePipeline, &reply, sizeof(reply));
    if (status != VK_SUCCESS) return status;
    if (reply.result == VK_SUCCESS) out[index] = reply.pipeline;
    return reply.result;
}

VkResult VKAPI_CALL pnt_vkCreateComputePipelines(VkInstance device, uint64_t cache, uint32_t count,
                                                 const VkComputePipelineCreateInfoAbi* infos, const void*, uint64_t* out) {
    if (!device || !count || !infos || !out) return VK_ERROR_INITIALIZATION_FAILED;
    std::fill_n(out, count, uint64_t(0));
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        const auto rc = create_compute_pipeline(device, cache, infos[i], i, out);
        if (result == VK_SUCCESS && rc != VK_SUCCESS) result = rc;
    }
    return result;
}

void VKAPI_CALL pnt_vkCmdDispatch(VkInstance cmd, uint32_t x, uint32_t y, uint32_t z) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::Dispatch, pntvk::DispatchReq{x, y, z, 0});
}

void VKAPI_CALL pnt_vkCmdDispatchIndirect(VkInstance cmd, uint64_t buffer, VkDeviceSize offset) {
    if (!cmd) return;
    auto* c = static_cast<CommandObject*>(cmd);
    if (!buffer || (offset & 3)) return c->fail(VK_ERROR_INITIALIZATION_FAILED);
    c->append(pntvk::RecordOp::DispatchIndirect, pntvk::DispatchIndirectReq{buffer, offset});
}
