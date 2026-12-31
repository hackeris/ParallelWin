// Vulkan 1.0 attachments, references and clear values have pointer-free
// layouts. Preserve the attachment order, including depth-first passes.
static_assert(sizeof(VkAttachmentDescriptionAbi) == pntvk::kAttachmentBytes);
static_assert(sizeof(VkAttachmentReferenceAbi) == pntvk::kAttachmentRefBytes);
static_assert(sizeof(VkClearValueAbi) == pntvk::kClearValueBytes);

struct VkRenderPassMultiviewCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t subpassCount;
    const uint32_t* pViewMasks;
    uint32_t dependencyCount;
    const int32_t* pViewOffsets;
    uint32_t correlationMaskCount;
    const uint32_t* pCorrelationMasks;
};

struct VkInputAttachmentAspectReferenceAbi {
    uint32_t subpass, inputAttachmentIndex, aspectMask;
};
struct VkRenderPassInputAttachmentAspectCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t aspectReferenceCount;
    const VkInputAttachmentAspectReferenceAbi* pAspectReferences;
};
static_assert(sizeof(VkInputAttachmentAspectReferenceAbi) == pntvk::kInputAspectBytes);

VkResult VKAPI_CALL pnt_vkCreateRenderPass(VkInstance device, const VkRenderPassCreateInfoAbi* ci, const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (ci->flags || ci->attachmentCount > pntvk::kMaxPassAttachments) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!ci->subpassCount || !ci->pSubpasses || (ci->attachmentCount && !ci->pAttachments))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->subpassCount > pntvk::kMaxQueryBytes / sizeof(pntvk::SubpassReq)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < ci->attachmentCount; ++i)
        if ((ci->pAttachments[i].flags & ~1u) || !pntvk::sample_bit(ci->pAttachments[i].samples)) return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto valid = [&](uint32_t index, bool depth) {
        if (index >= ci->attachmentCount) return false;
        const auto format = ci->pAttachments[index].format;
        // D16_UNORM through D32_SFLOAT_S8_UINT, following the color formats.
        return depth ? format >= 124 && format <= 130 : format && format < 124;
    };
    auto* dev = static_cast<DeviceObject*>(device);
    const auto* aspects = (dev->extensions & pntvk::kMaintenance2) ?
        find_input<VkRenderPassInputAttachmentAspectCreateInfoAbi>(ci->pNext, kInputAspects) : nullptr;
    const auto* views = (dev->extensions & pntvk::kMultiview) ?
        find_input<VkRenderPassMultiviewCreateInfoAbi>(ci->pNext, 1000053000) : nullptr;
    if (views && ((views->subpassCount && (views->subpassCount != ci->subpassCount || !views->pViewMasks)) ||
                  (views->dependencyCount && (views->dependencyCount != ci->dependencyCount || !views->pViewOffsets)) ||
                  (views->correlationMaskCount && !views->pCorrelationMasks))) return VK_ERROR_INITIALIZATION_FAILED;
    const auto* masks = views && views->subpassCount ? views->pViewMasks : nullptr;
    ObjectQuery query;
    query.append(pntvk::CreateRenderPassReq{handle_of(device), ci->attachmentCount, ci->dependencyCount,
                                             ci->subpassCount, aspects ? aspects->aspectReferenceCount : 0,
                                             views ? views->dependencyCount : 0, views ? views->correlationMaskCount : 0});
    query.append_bytes(ci->pAttachments, uint64_t(ci->attachmentCount) * pntvk::kAttachmentBytes);
    std::vector<DeviceObject::PassUse> uses(ci->subpassCount);
    for (uint32_t i = 0; i < ci->subpassCount; ++i) {
        const auto& sub = ci->pSubpasses[i];
        if (sub.flags || sub.pipelineBindPoint || sub.colorAttachmentCount > pntvk::kMaxColorAttachments ||
            sub.inputAttachmentCount > pntvk::kMaxSlotsPerSet) return VK_ERROR_FEATURE_NOT_PRESENT;
        if (sub.colorAttachmentCount && !sub.pColorAttachments) return VK_ERROR_INITIALIZATION_FAILED;
        auto& use = uses[i];
        const bool resolve = sub.colorAttachmentCount && sub.pResolveAttachments;
        for (uint32_t c = 0; c < sub.colorAttachmentCount; ++c) {
            const auto source = sub.pColorAttachments[c].attachment;
            if (resolve && sub.pResolveAttachments[c].attachment != ~0u) {
                const auto target = sub.pResolveAttachments[c].attachment;
                if (!valid(source, false) || !valid(target, false) || ci->pAttachments[source].samples == 1 ||
                    ci->pAttachments[target].samples != 1 || ci->pAttachments[source].format != ci->pAttachments[target].format)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
            }
            if (source == ~0u) continue;
            if (!valid(source, false)) return VK_ERROR_FEATURE_NOT_PRESENT;
            use.colors = sub.colorAttachmentCount;
        }
        use.depth = sub.pDepthStencilAttachment && sub.pDepthStencilAttachment->attachment != ~0u;
        if (use.depth && !valid(sub.pDepthStencilAttachment->attachment, true)) return VK_ERROR_FEATURE_NOT_PRESENT;
        const uint32_t mask = masks ? masks[i] : 0;
        if (dev->max_views < 32 && (mask >> dev->max_views)) return VK_ERROR_FEATURE_NOT_PRESENT;
        query.append(pntvk::SubpassReq{sub.inputAttachmentCount, sub.colorAttachmentCount, resolve,
                                        use.depth, sub.preserveAttachmentCount, mask});
        query.append_bytes(sub.pInputAttachments, uint64_t(sub.inputAttachmentCount) * pntvk::kAttachmentRefBytes);
        query.append_bytes(sub.pColorAttachments, uint64_t(sub.colorAttachmentCount) * pntvk::kAttachmentRefBytes);
        if (resolve) query.append_bytes(sub.pResolveAttachments, uint64_t(sub.colorAttachmentCount) * pntvk::kAttachmentRefBytes);
        if (use.depth) query.append(*sub.pDepthStencilAttachment);
        query.append_bytes(sub.pPreserveAttachments, uint64_t(sub.preserveAttachmentCount) * sizeof(uint32_t));
        if (query.status != VK_SUCCESS) return query.status;
    }
    query.append_bytes(ci->pDependencies, uint64_t(ci->dependencyCount) * pntvk::kDependencyBytes);
    if (aspects)
        query.append_bytes(aspects->pAspectReferences, uint64_t(aspects->aspectReferenceCount) * pntvk::kInputAspectBytes);
    if (views) {
        query.append_bytes(views->pViewOffsets, uint64_t(views->dependencyCount) * sizeof(int32_t));
        query.append_bytes(views->pCorrelationMasks, uint64_t(views->correlationMaskCount) * sizeof(uint32_t));
    }
    auto result = query.create(pntvk::Op::CreateRenderPass, out);
    if (result == VK_SUCCESS) {
        std::lock_guard lk(dev->passes_mu);
        dev->passes.emplace(*out, std::move(uses));
    }
    return result;
}

void VKAPI_CALL pnt_vkDestroyRenderPass(VkInstance device, uint64_t pass, const void*) {
    if (!device || !pass) return;
    auto* dev = static_cast<DeviceObject*>(device);
    {
        std::lock_guard lk(dev->passes_mu);
        dev->passes.erase(pass);
    }
    if (auto* c = get_client()) (void)c->destroy_render_pass(dev->remote_handle, pass);
}

VkResult VKAPI_CALL pnt_vkCreateFramebuffer(VkInstance device, const VkFramebufferCreateInfoAbi* ci, const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (ci->flags || ci->attachmentCount > pntvk::kMaxPassAttachments) return VK_ERROR_FEATURE_NOT_PRESENT;
    ObjectQuery query;
    query.append(pntvk::CreateFramebufferReq{handle_of(device), ci->renderPass, ci->width, ci->height,
                                              ci->layers, ci->attachmentCount});
    query.append_bytes(ci->pAttachments, uint64_t(ci->attachmentCount) * sizeof(uint64_t));
    return query.create(pntvk::Op::CreateFramebuffer, out);
}

void VKAPI_CALL pnt_vkCmdBeginRenderPass(VkInstance cmd, const VkRenderPassBeginInfoAbi* bi, uint32_t contents) {
    if (!cmd || !bi) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (obj->secondary || contents > 1) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    if (bi->clearValueCount && !bi->pClearValues) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    // Clear values beyond the highest possible attachment are ignored.
    const auto count = std::min(bi->clearValueCount, pntvk::kMaxPassAttachments);
    auto area = bi->renderArea;
    if (const auto* group = find_input<VkDeviceGroupRenderPassBeginInfoAbi>(bi->pNext, single_device::kPass)) {
        if (!single_device::enabled(obj->device) || group->deviceMask != 1 || group->deviceRenderAreaCount > 1 ||
            (group->deviceRenderAreaCount && !group->pDeviceRenderAreas)) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
        if (group->deviceRenderAreaCount) area = group->pDeviceRenderAreas[0];
    }
    const pntvk::CmdBeginRenderPassReq req{obj->owner_device, obj->remote_handle, bi->renderPass, bi->framebuffer,
                                          area.offset.x, area.offset.y, area.extent.width, area.extent.height, count, contents};
    const auto bytes = count * sizeof(VkClearValueAbi);
    if (auto* out = obj->append(pntvk::RecordOp::BeginPass, req, bytes))
        if (bytes) std::memcpy(out, bi->pClearValues, bytes);
}

void VKAPI_CALL pnt_vkCmdNextSubpass(VkInstance cmd, uint32_t contents) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (obj->secondary || contents > 1) return obj->fail(VK_ERROR_FEATURE_NOT_PRESENT);
    obj->append(pntvk::RecordOp::NextSubpass, pntvk::NextSubpassReq{contents, 0});
}

struct VkStencilOpStateAbi {
    uint32_t failOp, passOp, depthFailOp, compareOp, compareMask, writeMask, reference;
};
struct VkPipelineDepthStencilStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkBool32 depthTestEnable, depthWriteEnable;
    uint32_t depthCompareOp;
    VkBool32 depthBoundsTestEnable, stencilTestEnable;
    VkStencilOpStateAbi front, back;
    float minDepthBounds, maxDepthBounds;
};

bool encode_depth_stencil(pntvk::GraphicsState& state, const void* src) {
    const auto* ds = static_cast<const VkPipelineDepthStencilStateCreateInfoAbi*>(src);
    if (!ds || ds->flags) return false;
    auto& out = state.depth_stencil;
    out.depth_test = ds->depthTestEnable;
    if (out.depth_test) {
        out.depth_write = ds->depthWriteEnable;
        out.depth_op = ds->depthCompareOp;
    }
    out.bounds_test = ds->depthBoundsTestEnable;
    if (out.bounds_test && !(state.dynamic_mask & (1u << 5))) {
        out.min_bounds = ds->minDepthBounds;
        out.max_bounds = ds->maxDepthBounds;
    }
    out.stencil_test = ds->stencilTestEnable;
    if (out.stencil_test) {
        auto face = [&](const VkStencilOpStateAbi& s) {
            return pntvk::StencilState{s.failOp, s.passOp, s.depthFailOp, s.compareOp,
                                       state.dynamic_mask & (1u << 6) ? 0 : s.compareMask,
                                       state.dynamic_mask & (1u << 7) ? 0 : s.writeMask,
                                       state.dynamic_mask & (1u << 8) ? 0 : s.reference};
        };
        out.front = face(ds->front);
        out.back = face(ds->back);
    }
    return true;
}

void VKAPI_CALL pnt_vkCmdSetStencilCompareMask(VkInstance cmd, VkFlags faces, uint32_t value) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::SetStencilCompareMask,
                                                      pntvk::StencilValueReq{faces, value});
}

void VKAPI_CALL pnt_vkCmdSetStencilWriteMask(VkInstance cmd, VkFlags faces, uint32_t value) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::SetStencilWriteMask,
                                                      pntvk::StencilValueReq{faces, value});
}

void VKAPI_CALL pnt_vkCmdSetStencilReference(VkInstance cmd, VkFlags faces, uint32_t value) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::SetStencilReference,
                                                      pntvk::StencilValueReq{faces, value});
}
