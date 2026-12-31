// Explicit render-pass dependencies and pipeline arrays are all pointer-free
// in Vulkan 1.0. Keep the public ABI separate from the serialized header.
struct VkVertexInputBindingDescriptionAbi { uint32_t binding, stride, inputRate; };
struct VkVertexInputAttributeDescriptionAbi { uint32_t location, binding, format, offset; };
struct VkPushConstantRangeAbi { VkFlags stageFlags; uint32_t offset, size; };
struct VkSubpassDependencyAbi {
    uint32_t srcSubpass, dstSubpass;
    VkFlags srcStageMask, dstStageMask, srcAccessMask, dstAccessMask, dependencyFlags;
};
struct VkPipelineDynamicStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t dynamicStateCount;
    const uint32_t* pDynamicStates;
};
struct VkClearAttachmentAbi {
    VkFlags aspectMask;
    uint32_t colorAttachment;
    VkClearValueAbi clearValue;
};
struct VkClearRectAbi { VkRect2DAbi rect; uint32_t baseArrayLayer, layerCount; };
static_assert(sizeof(VkSubpassDependencyAbi) == pntvk::kDependencyBytes);
static_assert(sizeof(VkPushConstantRangeAbi) == pntvk::kPushRangeBytes);
static_assert(sizeof(VkVertexInputBindingDescriptionAbi) == pntvk::kVertexBindingBytes);
static_assert(sizeof(VkVertexInputAttributeDescriptionAbi) == pntvk::kVertexAttributeBytes);
static_assert(sizeof(VkClearRectAbi) == pntvk::kClearRectBytes);
static_assert(sizeof(VkClearAttachmentAbi) == pntvk::kClearAttachmentBytes);

VkResult create_graphics_pipeline(VkInstance device, uint64_t cache, const VkGraphicsPipelineCreateInfoAbi& ci,
                                  uint64_t* out) {
    // Vertex/fragment pipelines ignore pTessellationState even when
    // applications supply it. Actual shader stages are checked below.
    const auto allowed = 3u | (single_device::enabled(device) ? pntvk::kViewFromDevice : 0u);
    if ((ci.flags & ~allowed) || !ci.stageCount || ci.stageCount > 2 || !ci.pStages || !ci.pInputAssemblyState || !ci.pViewportState ||
        !ci.pRasterizationState || !ci.pMultisampleState)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    auto* dev = static_cast<DeviceObject*>(device);
    DeviceObject::PassUse use{};
    {
        std::lock_guard lk(dev->passes_mu);
        auto it = dev->passes.find(ci.renderPass);
        if (it == dev->passes.end() || ci.subpass >= it->second.size()) return VK_ERROR_INITIALIZATION_FAILED;
        use = it->second[ci.subpass];
    }
    pntvk::GraphicsState state{};
    state.flags = ci.flags;
    const auto* dynamic = static_cast<const VkPipelineDynamicStateCreateInfoAbi*>(ci.pDynamicState);
    if (dynamic) {
        if (dynamic->flags || (dynamic->dynamicStateCount && !dynamic->pDynamicStates)) return VK_ERROR_FEATURE_NOT_PRESENT;
        for (uint32_t i = 0; i < dynamic->dynamicStateCount; ++i) {
            const auto mode = dynamic->pDynamicStates[i];
            if (mode >= 32 || !(pntvk::kDynamicStates & (1u << mode))) return VK_ERROR_FEATURE_NOT_PRESENT;
            state.dynamic_mask |= 1u << mode;
        }
    }
    const auto* vertices = ci.pVertexInputState;
    if (vertices) {
        state.binding_count = vertices->vertexBindingDescriptionCount;
        state.attribute_count = vertices->vertexAttributeDescriptionCount;
    }
    const auto& views = *ci.pViewportState;
    const auto& raster = *ci.pRasterizationState;
    const auto& samples = *ci.pMultisampleState;
    if (use.depth && !encode_depth_stencil(state, ci.pDepthStencilState)) return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto& enabled = dev->enabled;
    const auto* blend = use.colors ? ci.pColorBlendState : nullptr;
    if (views.viewportCount != 1 || views.scissorCount != 1 || (!(state.dynamic_mask & 1) && !views.pViewports) ||
        (!(state.dynamic_mask & 2) && !views.pScissors) || raster.rasterizerDiscardEnable ||
        (raster.depthClampEnable && !enabled.depthClamp) || (state.depth_stencil.bounds_test && !enabled.depthBounds) ||
        raster.polygonMode > 2 || (raster.polygonMode && !enabled.fillModeNonSolid) ||
        !pntvk::sample_bit(samples.rasterizationSamples) || (samples.sampleShadingEnable && !enabled.sampleRateShading) ||
        (samples.alphaToOneEnable && !enabled.alphaToOne) ||
        (use.colors && (!blend || blend->logicOpEnable || blend->attachmentCount != use.colors || !blend->pAttachments)))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    state.primitive_restart = ci.pInputAssemblyState->primitiveRestartEnable;
    state.depth_clamp = raster.depthClampEnable;
    state.polygon_mode = raster.polygonMode;
    state.depth_bias = raster.depthBiasEnable;
    if (state.depth_bias && !(state.dynamic_mask & 8)) {
        state.bias_constant = raster.depthBiasConstantFactor;
        state.bias_clamp = raster.depthBiasClamp;
        state.bias_slope = raster.depthBiasSlopeFactor;
        if (state.bias_clamp != 0 && !enabled.depthBiasClamp) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    state.samples = samples.rasterizationSamples;
    state.sample_mask[0] = samples.pSampleMask ? samples.pSampleMask[0] : ~0u;
    state.sample_mask[1] = samples.pSampleMask && state.samples > 32 ? samples.pSampleMask[1] : ~0u;
    state.alpha_to_coverage = samples.alphaToCoverageEnable;
    state.alpha_to_one = samples.alphaToOneEnable;
    state.sample_shading = samples.sampleShadingEnable;
    if (state.sample_shading) state.min_sample_shading = samples.minSampleShading;
    pntvk::BlendAttachment colors[pntvk::kMaxColorAttachments]{};
    bool blending = false;
    for (uint32_t i = 0; i < use.colors; ++i) {
        auto& dst = colors[i];
        const auto& src = blend->pAttachments[i];
        dst.write_mask = src.colorWriteMask;
        dst.blend = src.blendEnable;
        if (dst.blend) {
            blending = true;
            dst.src_color = src.factors[0];
            dst.dst_color = src.factors[1];
            dst.color_op = src.factors[2];
            dst.src_alpha = src.factors[3];
            dst.dst_alpha = src.factors[4];
            dst.alpha_op = src.factors[5];
            // No dual-source blend feature or advanced blend operations.
            if (dst.src_color > 14 || dst.dst_color > 14 || dst.src_alpha > 14 || dst.dst_alpha > 14 ||
                dst.color_op > 4 || dst.alpha_op > 4) return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        if (i && !enabled.independentBlend && std::memcmp(&dst, &colors[0], sizeof(dst))) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (blending && !(state.dynamic_mask & 16))
        std::memcpy(state.blend_constants, blend->blendConstants, sizeof(state.blend_constants));
    const VkPipelineShaderStageCreateInfoAbi* vert = nullptr;
    const VkPipelineShaderStageCreateInfoAbi* frag = nullptr;
    for (uint32_t i = 0; i < ci.stageCount; ++i) {
        const auto& stage = ci.pStages[i];
        if (stage.stage == 1) vert = &stage;
        else if (stage.stage == 16) frag = &stage;
    }
    if (!vert || !vert->module || (ci.stageCount == 2 && !frag) || (frag && !frag->module)) return VK_ERROR_FEATURE_NOT_PRESENT;
    // Pointers for dynamic states are ignored by Vulkan and may be null.
    const auto vp = state.dynamic_mask & 1 ? VkViewportAbi{} : views.pViewports[0];
    const auto sc = state.dynamic_mask & 2 ? VkRect2DAbi{} : views.pScissors[0];
    const float width = state.dynamic_mask & 4 ? 1.0f : raster.lineWidth;
    if (width != 1.0f) return VK_ERROR_FEATURE_NOT_PRESENT;
    const pntvk::CreateGraphicsPipelineReq req{handle_of(device), ci.renderPass, ci.layout, vert->module, frag ? frag->module : 0,
                                              {vp.x, vp.y, vp.width, vp.height, vp.minDepth, vp.maxDepth},
                                              sc.offset.x, sc.offset.y, sc.extent.width, sc.extent.height,
                                              ci.pInputAssemblyState->topology, raster.cullMode, raster.frontFace, width,
                                              ci.subpass, state, cache};
    ObjectQuery query;
    query.append(req);
    query.append_bytes(colors, use.colors * sizeof(colors[0]));
    if (vertices) {
        query.append_bytes(vertices->pVertexBindingDescriptions, uint64_t(state.binding_count) * pntvk::kVertexBindingBytes);
        query.append_bytes(vertices->pVertexAttributeDescriptions, uint64_t(state.attribute_count) * pntvk::kVertexAttributeBytes);
    }
    for (auto* stage : {vert, frag}) {
        if (!stage) continue;
        const auto rc = encode_stage(query, *stage);
        if (rc != VK_SUCCESS) return rc;
    }
    return query.create(pntvk::Op::CreateGraphicsPipeline, out);
}

VkResult VKAPI_CALL pnt_vkCreateGraphicsPipelines(VkInstance device, uint64_t cache, uint32_t count,
                                                  const VkGraphicsPipelineCreateInfoAbi* infos, const void*, uint64_t* out) {
    if (!device || !count || !infos || !out) return VK_ERROR_INITIALIZATION_FAILED;
    std::fill_n(out, count, uint64_t(0));
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        const auto rc = create_graphics_pipeline(device, cache, infos[i], out + i);
        if (rc != VK_SUCCESS && result == VK_SUCCESS) result = rc;
    }
    return result;
}

void VKAPI_CALL pnt_vkGetRenderAreaGranularity(VkInstance device, uint64_t pass, VkExtent2DAbi* out) {
    if (!out) return;
    *out = {};
    ObjectQuery query;
    query.append(pntvk::DestroyResourceReq{handle_of(device), pass});
    query.send(pntvk::Op::GetRenderAreaGranularity, out, sizeof(*out));
}

void VKAPI_CALL pnt_vkCmdPushConstants(VkInstance cmd, uint64_t layout, VkFlags stages, uint32_t offset,
                                      uint32_t size, const void* values) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (!layout || !stages || !values || !size || ((offset | size) & 3)) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    const pntvk::PushConstantsReq req{layout, stages, offset, size, 0};
    if (auto* out = obj->append(pntvk::RecordOp::PushConstants, req, size)) std::memcpy(out, values, size);
}

void VKAPI_CALL pnt_vkCmdSetLineWidth(VkInstance cmd, float width) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (width != 1.0f) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    obj->append(pntvk::RecordOp::SetLineWidth, pntvk::DynamicValues{{width}});
}

void VKAPI_CALL pnt_vkCmdSetDepthBias(VkInstance cmd, float constant, float clamp, float slope) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (clamp != 0 && !obj->depth_bias_clamp) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    obj->append(pntvk::RecordOp::SetDepthBias, pntvk::DynamicValues{{constant, clamp, slope}});
}

void VKAPI_CALL pnt_vkCmdSetDepthBounds(VkInstance cmd, float minimum, float maximum) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    obj->append(pntvk::RecordOp::SetDepthBounds, pntvk::DynamicValues{{minimum, maximum}});
}

void VKAPI_CALL pnt_vkCmdSetBlendConstants(VkInstance cmd, const float* values) {
    if (!cmd || !values) return;
    pntvk::DynamicValues req{};
    std::memcpy(req.values, values, sizeof(req.values));
    static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::SetBlendConstants, req);
}

void VKAPI_CALL pnt_vkCmdClearAttachments(VkInstance cmd, uint32_t count, const VkClearAttachmentAbi* attachments,
                                         uint32_t rectCount, const VkClearRectAbi* rects) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (!count || !attachments || !rectCount || !rects) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    const pntvk::ClearAttachmentReq req{count, rectCount};
    const uint64_t attBytes = uint64_t(count) * sizeof(*attachments);
    const uint64_t rectBytes = uint64_t(rectCount) * sizeof(*rects);
    if (auto* out = obj->append(pntvk::RecordOp::ClearAttachment, req, attBytes + rectBytes)) {
        std::memcpy(out, attachments, static_cast<size_t>(attBytes));
        std::memcpy(out + static_cast<size_t>(attBytes), rects, static_cast<size_t>(rectBytes));
    }
}

void record_indirect(VkInstance cmd, pntvk::RecordOp op, uint64_t buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (count > 1 && !obj->multi_draw) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    obj->append(op, pntvk::IndirectReq{buffer, offset, count, stride});
}

void VKAPI_CALL pnt_vkCmdDrawIndirect(VkInstance cmd, uint64_t buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    record_indirect(cmd, pntvk::RecordOp::DrawIndirect, buffer, offset, count, stride);
}

void VKAPI_CALL pnt_vkCmdDrawIndexedIndirect(VkInstance cmd, uint64_t buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    record_indirect(cmd, pntvk::RecordOp::DrawIndexedIndirect, buffer, offset, count, stride);
}

void VKAPI_CALL pnt_vkCmdDrawIndirectCountKHR(VkInstance cmd, uint64_t buffer, uint64_t offset,
                                             uint64_t counts, uint64_t count_offset, uint32_t limit, uint32_t stride) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::DrawIndirectCount,
        pntvk::CountedIndirectReq{{buffer, offset, limit, stride}, counts, count_offset});
}

void VKAPI_CALL pnt_vkCmdDrawIndexedIndirectCountKHR(VkInstance cmd, uint64_t buffer, uint64_t offset,
                                                    uint64_t counts, uint64_t count_offset, uint32_t limit, uint32_t stride) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::DrawIndexedIndirectCount,
        pntvk::CountedIndirectReq{{buffer, offset, limit, stride}, counts, count_offset});
}

PFN_vkVoidFunction draw_count_proc(const char* name) {
    if (!std::strcmp(name, "vkCmdDrawIndirectCountKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndirectCountKHR);
    if (!std::strcmp(name, "vkCmdDrawIndexedIndirectCountKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndexedIndirectCountKHR);
    return nullptr;
}
