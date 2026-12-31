// The packet owns every array referenced by its native creation info.
static_assert(sizeof(VkAttachmentDescription) == kAttachmentBytes);
static_assert(sizeof(VkAttachmentReference) == kAttachmentRefBytes);
static_assert(sizeof(VkClearValue) == kClearValueBytes);

struct PassPacket {
    struct References {
        std::vector<VkAttachmentReference> inputs, colors, resolves;
        VkAttachmentReference depth{};
        std::vector<u32> preserved;
    };
    VkRenderPassCreateInfo info{};
    std::vector<VkAttachmentDescription> attachments;
    std::vector<VkSubpassDescription> subpasses;
    std::vector<References> refs;
    std::vector<SubpassState> states;
    std::vector<VkSubpassDependency> dependencies;

    std::shared_ptr<PassViews> views;
    VkRenderPassMultiviewCreateInfo multiview{};
    std::vector<i32> offsets;
    std::vector<u32> correlations;

    bool maintenance2 = false;
    VkRenderPassInputAttachmentAspectCreateInfo input_aspects{};
    std::vector<VkInputAttachmentAspectReference> aspects;

    bool split_layout(u32 layout) const {
        return maintenance2 && (layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL ||
                                layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL);
    }

    // The wire uses integers even for enums. Validate supported ranges
    // before constructing native enums, also for truncated or corrupt packets.
    bool description(RecordReader& arrays, VkAttachmentDescription& out) {
        AttachmentWire a{};
        if (!arrays.take(a) || !a.format || a.format > VK_FORMAT_D32_SFLOAT_S8_UINT ||
            !sample_bit(a.samples) || (a.flags & ~VK_ATTACHMENT_DESCRIPTION_MAY_ALIAS_BIT) ||
            a.load > VK_ATTACHMENT_LOAD_OP_DONT_CARE || a.store > VK_ATTACHMENT_STORE_OP_DONT_CARE ||
            a.stencil_load > VK_ATTACHMENT_LOAD_OP_DONT_CARE || a.stencil_store > VK_ATTACHMENT_STORE_OP_DONT_CARE ||
            (a.initial > VK_IMAGE_LAYOUT_PREINITIALIZED && a.initial != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR &&
             !split_layout(a.initial)) ||
            !a.final || (a.final >= VK_IMAGE_LAYOUT_PREINITIALIZED && a.final != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR &&
                         !split_layout(a.final)))
            return false;
        out = {a.flags, VkFormat(a.format), VkSampleCountFlagBits(a.samples),
               VkAttachmentLoadOp(a.load), VkAttachmentStoreOp(a.store),
               VkAttachmentLoadOp(a.stencil_load), VkAttachmentStoreOp(a.stencil_store),
               bridge_layout(a.initial), bridge_layout(a.final)};
        return true;
    }

    bool reference(RecordReader& arrays, VkAttachmentReference& out) {
        u32 index, layout;
        if (!arrays.take(index) || !arrays.take(layout)) return false;
        if (index == VK_ATTACHMENT_UNUSED) layout = VK_IMAGE_LAYOUT_UNDEFINED;
        else if (index >= attachments.size() || !layout ||
                 (layout > VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && !split_layout(layout))) return false;
        out = {index, VkImageLayout(layout)};
        return true;
    }

    bool references(RecordReader& arrays, u32 count, std::vector<VkAttachmentReference>& out) {
        if (count > arrays.left / kAttachmentRefBytes) return false;
        out.resize(count);
        for (auto& ref : out)
            if (!reference(arrays, ref)) return false;
        return true;
    }

    bool add_views(u32 index, u32 mask, u32 max_views) {
        if (!mask || (max_views < 32 && (mask >> max_views))) return false;
        if (!index) {
            views = std::make_shared<PassViews>();
            views->masks.resize(subpasses.size());
            views->attachment_masks.resize(attachments.size());
        }
        if (!views) return false;  // Either all subpasses use multiview, or none.
        views->masks[index] = mask;
        auto mark = [&](VkAttachmentReference ref) {
            if (ref.attachment != VK_ATTACHMENT_UNUSED) views->attachment_masks[ref.attachment] |= mask;
        };
        const auto& r = refs[index];
        for (auto ref : r.inputs) mark(ref);
        for (auto ref : r.colors) mark(ref);
        for (auto ref : r.resolves) mark(ref);
        if (states[index].has_depth) mark(r.depth);
        return true;
    }

    bool decode_subpass(RecordReader& arrays, u32 index, u32 max_views) {
        SubpassReq req{};
        auto& r = refs[index];
        if (!arrays.take(req) || req.color_count > kMaxColorAttachments || req.input_count > kMaxSlotsPerSet ||
            req.has_depth > 1 || req.has_resolve > 1 || !references(arrays, req.input_count, r.inputs) ||
            !references(arrays, req.color_count, r.colors) || (req.has_resolve && !references(arrays, req.color_count, r.resolves)) ||
            (req.has_depth && !reference(arrays, r.depth)) || !arrays.array(req.preserve_count, r.preserved)) return false;
        for (auto p : r.preserved)
            if (p >= attachments.size()) return false;
        auto& state = states[index];
        auto& sub = subpasses[index];
        for (u32 i = 0; i < req.color_count; ++i) {
            const auto source = r.colors[i].attachment;
            if (req.has_resolve && r.resolves[i].attachment != VK_ATTACHMENT_UNUSED) {
                const auto target = r.resolves[i].attachment;
                if (source == VK_ATTACHMENT_UNUSED ||
                    attachments[source].samples == VK_SAMPLE_COUNT_1_BIT ||
                    attachments[target].samples != VK_SAMPLE_COUNT_1_BIT ||
                    attachments[source].format != attachments[target].format) return false;
            }
            if (source == VK_ATTACHMENT_UNUSED) continue;
            if (attachments[source].format >= VK_FORMAT_D16_UNORM ||
                (state.samples && state.samples != attachments[source].samples)) return false;
            state.samples = attachments[source].samples;
            state.color_count = req.color_count;
        }
        if (req.has_depth) {
            const auto depth = r.depth.attachment;
            if (depth == VK_ATTACHMENT_UNUSED || attachments[depth].format < VK_FORMAT_D16_UNORM ||
                (state.samples && state.samples != attachments[depth].samples)) return false;
            state.samples = attachments[depth].samples;
            state.has_depth = true;
            sub.pDepthStencilAttachment = &r.depth;
        }
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.inputAttachmentCount = req.input_count;
        sub.pInputAttachments = r.inputs.data();
        sub.colorAttachmentCount = req.color_count;
        sub.pColorAttachments = r.colors.data();
        sub.pResolveAttachments = req.has_resolve ? r.resolves.data() : nullptr;
        sub.preserveAttachmentCount = req.preserve_count;
        sub.pPreserveAttachments = r.preserved.data();
        return (!req.view_mask && !views) || add_views(index, req.view_mask, max_views);
    }

    bool decode(RecordReader arrays, const CreateRenderPassReq& req, bool allow_split, u32 max_views) {
        maintenance2 = allow_split;
        if (req.aspect_count && !maintenance2) return false;
        if (req.attachment_count > kMaxPassAttachments || req.attachment_count > arrays.left / kAttachmentBytes) return false;
        attachments.resize(req.attachment_count);
        for (auto& a : attachments)
            if (!description(arrays, a)) return false;
        if (!req.subpass_count || req.subpass_count > arrays.left / sizeof(SubpassReq)) return false;
        subpasses.resize(req.subpass_count);
        refs.resize(req.subpass_count);
        states.resize(req.subpass_count);
        for (u32 i = 0; i < req.subpass_count; ++i)
            if (!decode_subpass(arrays, i, max_views)) return false;
        static_assert(sizeof(VkInputAttachmentAspectReference) == kInputAspectBytes);
        if (!arrays.array(req.dependency_count, dependencies) || !arrays.array(req.aspect_count, aspects)) return false;
        if (req.offset_count && (req.offset_count != req.dependency_count || !arrays.array(req.offset_count, offsets)))
            return false;
        if (req.correlation_count && (!views || !arrays.array(req.correlation_count, correlations))) return false;
        if (arrays.left) return false;
        if (!aspects.empty()) {
            constexpr u32 allowed = VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            for (const auto& a : aspects)
                if (a.subpass >= refs.size() || a.inputAttachmentIndex >= refs[a.subpass].inputs.size() ||
                    (a.aspectMask & ~allowed)) return false;
            input_aspects.sType = VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO;
            input_aspects.aspectReferenceCount = req.aspect_count;
            input_aspects.pAspectReferences = aspects.data();
            info.pNext = &input_aspects;
        }
        for (u32 i = 0; i < req.dependency_count; ++i) {
            const auto& d = dependencies[i];
            const bool external = d.srcSubpass == VK_SUBPASS_EXTERNAL || d.dstSubpass == VK_SUBPASS_EXTERNAL;
            const bool local = d.dependencyFlags & VK_DEPENDENCY_VIEW_LOCAL_BIT;
            const bool self = d.srcSubpass == d.dstSubpass;
            if ((d.srcSubpass != VK_SUBPASS_EXTERNAL && d.srcSubpass >= req.subpass_count) ||
                (d.dstSubpass != VK_SUBPASS_EXTERNAL && d.dstSubpass >= req.subpass_count) ||
                (local && (!views || external)) || (self && external) ||
                (self && views && !local && std::popcount(views->masks[d.srcSubpass]) > 1) ||
                (!offsets.empty() && offsets[i] && (!local || self))) return false;
        }
        if (views) {
            u32 seen = 0;
            for (auto mask : correlations) {
                if (mask & seen) return false;
                seen |= mask;
            }
            multiview.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO;
            multiview.pNext = info.pNext;
            multiview.subpassCount = req.subpass_count;
            multiview.pViewMasks = views->masks.data();
            multiview.dependencyCount = req.offset_count;
            multiview.pViewOffsets = offsets.data();
            multiview.correlationMaskCount = req.correlation_count;
            multiview.pCorrelationMasks = correlations.data();
            info.pNext = &multiview;
        }
        info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        info.dependencyCount = req.dependency_count;
        info.pDependencies = dependencies.data();
        info.attachmentCount = req.attachment_count;
        info.pAttachments = attachments.data();
        info.subpassCount = req.subpass_count;
        info.pSubpasses = subpasses.data();
        return true;
    }
};

inline VkPipelineDepthStencilStateCreateInfo decode_depth_stencil(const DepthStencilState& state) {
    auto face = [](const StencilState& s) {
        return VkStencilOpState{VkStencilOp(s.fail_op), VkStencilOp(s.pass_op), VkStencilOp(s.depth_fail_op),
                                VkCompareOp(s.compare_op), s.compare_mask, s.write_mask, s.reference};
    };
    VkPipelineDepthStencilStateCreateInfo out{};
    out.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    out.depthTestEnable = state.depth_test;
    out.depthWriteEnable = state.depth_write;
    out.depthCompareOp = VkCompareOp(state.depth_op);
    out.depthBoundsTestEnable = state.bounds_test;
    out.minDepthBounds = state.min_bounds;
    out.maxDepthBounds = state.max_bounds;
    out.stencilTestEnable = state.stencil_test;
    out.front = face(state.front);
    out.back = face(state.back);
    return out;
}
