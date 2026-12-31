// VK_KHR_create_renderpass2 folds input aspects and multiview into the
// attachment references, subpasses, dependencies and render pass. Keep
// the native validation, pipeline metadata and command recording shared
// with vkCreateRenderPass. No guest pNext pointers cross the transport.
struct VkAttachmentDescription2Abi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t format, samples, loadOp, storeOp, stencilLoadOp, stencilStoreOp, initialLayout, finalLayout;
};
struct VkAttachmentReference2Abi {
    uint32_t sType;
    const void* pNext;
    uint32_t attachment, layout, aspectMask;
};
struct VkSubpassDescription2Abi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t pipelineBindPoint, viewMask, inputAttachmentCount;
    const VkAttachmentReference2Abi* pInputAttachments;
    uint32_t colorAttachmentCount;
    const VkAttachmentReference2Abi* pColorAttachments;
    const VkAttachmentReference2Abi* pResolveAttachments;
    const VkAttachmentReference2Abi* pDepthStencilAttachment;
    uint32_t preserveAttachmentCount;
    const uint32_t* pPreserveAttachments;
};
struct VkSubpassDependency2Abi {
    uint32_t sType;
    const void* pNext;
    uint32_t srcSubpass, dstSubpass;
    VkFlags srcStageMask, dstStageMask, srcAccessMask, dstAccessMask, dependencyFlags;
    int32_t viewOffset;
};
struct VkRenderPassCreateInfo2Abi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t attachmentCount;
    const VkAttachmentDescription2Abi* pAttachments;
    uint32_t subpassCount;
    const VkSubpassDescription2Abi* pSubpasses;
    uint32_t dependencyCount;
    const VkSubpassDependency2Abi* pDependencies;
    uint32_t correlatedViewMaskCount;
    const uint32_t* pCorrelatedViewMasks;
};
struct VkSubpassBeginInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t contents;
};
struct VkSubpassEndInfoAbi {
    uint32_t sType;
    const void* pNext;
};

VkResult VKAPI_CALL pnt_vkCreateRenderPass2KHR(VkInstance device, const VkRenderPassCreateInfo2Abi* ci,
                                               const void* allocator, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (!(static_cast<DeviceObject*>(device)->extensions & kRenderPass2Extension))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (!ci->subpassCount || !ci->pSubpasses || (ci->attachmentCount && !ci->pAttachments) ||
        (ci->dependencyCount && !ci->pDependencies) || (ci->correlatedViewMaskCount && !ci->pCorrelatedViewMasks))
        return VK_ERROR_INITIALIZATION_FAILED;

    // Bound the total before accessing nested arrays. One contiguous array
    // keeps all reference pointers stable throughout the translation.
    uint64_t bytes = sizeof(pntvk::CreateRenderPassReq) + uint64_t(ci->attachmentCount) * pntvk::kAttachmentBytes +
                     uint64_t(ci->dependencyCount) * pntvk::kDependencyBytes +
                     uint64_t(ci->subpassCount) * sizeof(pntvk::SubpassReq) +
                     uint64_t(ci->correlatedViewMaskCount) * sizeof(uint32_t);
    if (bytes > pntvk::kMaxQueryBytes) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const bool multi = ci->pSubpasses[0].viewMask != 0;
    uint32_t ref_count = 0;
    for (uint32_t i = 0; i < ci->subpassCount; ++i) {
        const auto& s = ci->pSubpasses[i];
        if (bool(s.viewMask) != multi || (s.inputAttachmentCount && !s.pInputAttachments) ||
            (s.colorAttachmentCount && !s.pColorAttachments) || (s.preserveAttachmentCount && !s.pPreserveAttachments))
            return VK_ERROR_INITIALIZATION_FAILED;
        const uint64_t count = s.inputAttachmentCount + uint64_t(s.colorAttachmentCount) * (s.pResolveAttachments ? 2 : 1) +
                               (s.pDepthStencilAttachment != nullptr);
        bytes += count * pntvk::kAttachmentRefBytes + uint64_t(s.preserveAttachmentCount) * sizeof(uint32_t);
        if (bytes > pntvk::kMaxQueryBytes) return VK_ERROR_OUT_OF_HOST_MEMORY;
        ref_count += uint32_t(count);
    }
    std::vector<VkAttachmentDescriptionAbi> attachments(ci->attachmentCount);
    for (uint32_t i = 0; i < ci->attachmentCount; ++i) {
        const auto& a = ci->pAttachments[i];
        attachments[i] = {a.flags, a.format, a.samples, a.loadOp, a.storeOp, a.stencilLoadOp, a.stencilStoreOp,
                          a.initialLayout, a.finalLayout};
    }
    std::vector<VkAttachmentReferenceAbi> refs(ref_count);
    uint32_t next = 0;
    auto copy = [&](const VkAttachmentReference2Abi* src, uint32_t count) -> const VkAttachmentReferenceAbi* {
        if (!count || !src) return nullptr;
        auto* dst = refs.data() + next;
        for (uint32_t i = 0; i < count; ++i) dst[i] = {src[i].attachment, src[i].layout};
        next += count;
        return dst;
    };
    std::vector<VkSubpassDescriptionAbi> subpasses(ci->subpassCount);
    std::vector<VkInputAttachmentAspectReferenceAbi> aspects;
    std::vector<uint32_t> masks(multi ? ci->subpassCount : 0);
    for (uint32_t i = 0; i < ci->subpassCount; ++i) {
        const auto& s = ci->pSubpasses[i];
        if (multi) masks[i] = s.viewMask;
        subpasses[i] = {s.flags, s.pipelineBindPoint, s.inputAttachmentCount, copy(s.pInputAttachments, s.inputAttachmentCount),
                        s.colorAttachmentCount, copy(s.pColorAttachments, s.colorAttachmentCount),
                        copy(s.pResolveAttachments, s.colorAttachmentCount), copy(s.pDepthStencilAttachment, 1),
                        s.preserveAttachmentCount, s.pPreserveAttachments};
        // aspectMask is ignored for non-input references and unused slots.
        for (uint32_t j = 0; j < s.inputAttachmentCount; ++j) {
            const auto& ref = s.pInputAttachments[j];
            if (ref.attachment == ~0u) continue;
            if ((bytes += pntvk::kInputAspectBytes) > pntvk::kMaxQueryBytes) return VK_ERROR_OUT_OF_HOST_MEMORY;
            aspects.push_back({i, j, ref.aspectMask});
        }
    }
    std::vector<VkSubpassDependencyAbi> dependencies(ci->dependencyCount);
    std::vector<int32_t> offsets;
    for (uint32_t i = 0; i < ci->dependencyCount; ++i) {
        const auto& d = ci->pDependencies[i];
        dependencies[i] = {d.srcSubpass, d.dstSubpass, d.srcStageMask, d.dstStageMask,
                           d.srcAccessMask, d.dstAccessMask, d.dependencyFlags};
        if (d.viewOffset) {
            if (!multi) return VK_ERROR_INITIALIZATION_FAILED;
            if (offsets.empty()) offsets.resize(ci->dependencyCount);
            offsets[i] = d.viewOffset;
        }
    }
    VkRenderPassInputAttachmentAspectCreateInfoAbi inputs{kInputAspects, nullptr, uint32_t(aspects.size()), aspects.data()};
    const void* chain = aspects.empty() ? nullptr : &inputs;
    VkRenderPassMultiviewCreateInfoAbi views{1000053000, chain, uint32_t(masks.size()), masks.data(),
                                             uint32_t(offsets.size()), offsets.data(),
                                             ci->correlatedViewMaskCount, ci->pCorrelatedViewMasks};
    if (multi || ci->correlatedViewMaskCount) chain = &views;
    VkRenderPassCreateInfoAbi info{38, chain, ci->flags, ci->attachmentCount, attachments.data(),
                                    ci->subpassCount, subpasses.data(), ci->dependencyCount, dependencies.data()};
    return pnt_vkCreateRenderPass(device, &info, allocator, out);
}

void VKAPI_CALL pnt_vkCmdBeginRenderPass2KHR(VkInstance cmd, const VkRenderPassBeginInfoAbi* info,
                                             const VkSubpassBeginInfoAbi* begin) {
    if (cmd && (!info || !begin)) return static_cast<CommandObject*>(cmd)->fail(VK_ERROR_INITIALIZATION_FAILED);
    if (cmd) pnt_vkCmdBeginRenderPass(cmd, info, begin->contents);
}

void VKAPI_CALL pnt_vkCmdNextSubpass2KHR(VkInstance cmd, const VkSubpassBeginInfoAbi* begin,
                                         const VkSubpassEndInfoAbi* end) {
    if (cmd && (!begin || !end)) return static_cast<CommandObject*>(cmd)->fail(VK_ERROR_INITIALIZATION_FAILED);
    if (cmd) pnt_vkCmdNextSubpass(cmd, begin->contents);
}

void VKAPI_CALL pnt_vkCmdEndRenderPass2KHR(VkInstance cmd, const VkSubpassEndInfoAbi* end) {
    if (cmd && !end) return static_cast<CommandObject*>(cmd)->fail(VK_ERROR_INITIALIZATION_FAILED);
    pnt_vkCmdEndRenderPass(cmd);
}

PFN_vkVoidFunction render_pass2_proc(const char* name) {
    if (!std::strcmp(name, "vkCreateRenderPass2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateRenderPass2KHR);
    if (!std::strcmp(name, "vkCmdBeginRenderPass2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBeginRenderPass2KHR);
    if (!std::strcmp(name, "vkCmdNextSubpass2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdNextSubpass2KHR);
    if (!std::strcmp(name, "vkCmdEndRenderPass2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdEndRenderPass2KHR);
    return nullptr;
}
