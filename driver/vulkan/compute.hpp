// Common to graphics and compute. Copy map entries to native size_t and
// retain the strings and data through the native pipeline creation call.
struct PipelineStageParameters {
    std::vector<VkSpecializationMapEntry> entries;
    std::vector<u8> values;
    VkSpecializationInfo spec{};

    bool decode(RecordReader& r, VkPipelineShaderStageCreateInfo& stage) {
        StageParameters wire{};
        if (!r.take(wire) || !wire.name_bytes ||
            u64(wire.entries) * sizeof(SpecializationEntry) + wire.name_bytes + wire.data_bytes > r.left)
            return false;
        entries.resize(wire.entries);
        for (auto& entry : entries) {
            SpecializationEntry e{};
            if (!r.take(e) || !e.size || e.offset >= wire.data_bytes || e.size > wire.data_bytes - e.offset) return false;
            entry.constantID = e.id;
            entry.offset = e.offset;
            entry.size = static_cast<size_t>(e.size);
        }
        if (r.data[wire.name_bytes - 1] || !r.data[0]) return false;
        stage.pName = reinterpret_cast<const char*>(r.data);
        r.data += wire.name_bytes;
        r.left -= wire.name_bytes;
        if (!r.array(wire.data_bytes, values)) return false;
        if (wire.entries) {
            spec.mapEntryCount = wire.entries;
            spec.pMapEntries = entries.data();
            spec.dataSize = values.size();
            spec.pData = values.data();
            stage.pSpecializationInfo = &spec;
        }
        return true;
    }
};

template<class Host>
ComputeReply create_compute(Host& host, RecordReader r) {
    const ComputeReply invalid{VK_ERROR_INITIALIZATION_FAILED, 0, 0};
    ComputePipelineReq req{};
    if (!r.take(req) || (req.flags & ~(7u | kDispatchBase))) return invalid;
    auto dev = host.devices.get(req.device);
    auto layout = host.pipeline_layouts.get(req.layout);
    auto shader = host.shaders.get(req.module);
    if (!dev || !layout || !shader || layout->owner_device != req.device || shader->owner_device != req.device) return invalid;
    if (!dev->physical->compute() || ((req.flags & kDispatchBase) && !dev->group_api.dispatch))
        return {VK_ERROR_FEATURE_NOT_PRESENT, 0, 0};
    const auto cache = host.pipeline_objects.get(req.device, req.cache);
    if (req.cache && !cache) return invalid;
    VkComputePipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.flags = req.flags;
    ci.layout = layout->layout;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cube_array::Linked linked;
    if (!linked.link(*shader, layout->shadow, ci.stage.module)) return invalid;
    PipelineStageParameters parameters;
    if (!parameters.decode(r, ci.stage) || r.left) return invalid;
    ci.basePipelineIndex = -1;
    if (req.flags & VK_PIPELINE_CREATE_DERIVATIVE_BIT) {
        auto base = host.pipelines.get(req.base);
        if (!base || !base->compute || base->owner_device != req.device) return invalid;
        ci.basePipelineHandle = base->pipeline;
    }
    auto state = std::make_shared<PipelineState>();
    state->owner_device = req.device;
    state->device = dev->device;
    state->compute = true;
    state->dispatch_base = (req.flags & kDispatchBase) != 0;
    const auto rc = vkCreateComputePipelines(dev->device, cache, 1, &ci, nullptr, &state->pipeline);
    if (rc != VK_SUCCESS) return {rc, 0, 0};
    return {rc, 0, host.pipelines.insert(state)};
}
