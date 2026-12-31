// Replay a single command buffer's ordered, pointer-free records. The daemon
// is single-threaded but control queries from several command buffers can
// interleave. Partial packets therefore belong to the command buffer itself.
static_assert(sizeof(VkBufferCopy) == kBufferCopyBytes && sizeof(VkBufferImageCopy) == kBufferImageCopyBytes);
static_assert(sizeof(VkImageResolve) == kImageResolveBytes);
static_assert(sizeof(VkImageCopy) == kImageCopyBytes && sizeof(VkImageBlit) == kImageBlitBytes);
static_assert(sizeof(VkImageSubresourceRange) == kImageRangeBytes && sizeof(VkClearColorValue) == 16);

static_assert(sizeof(VkSubpassDependency) == kDependencyBytes && sizeof(VkPushConstantRange) == kPushRangeBytes);
static_assert(sizeof(VkVertexInputBindingDescription) == kVertexBindingBytes);
static_assert(sizeof(VkVertexInputAttributeDescription) == kVertexAttributeBytes);
static_assert(sizeof(VkClearRect) == kClearRectBytes && sizeof(VkClearAttachment) == kClearAttachmentBytes);
static_assert(sizeof(VkClearDepthStencilValue) == 8);

inline VkImageLayout bridge_layout(u32 layout) {
    // The host presentation engine consumes a normal transfer source.
    return layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VkImageLayout(layout);
}

// On Maleoon 916, array copies in both directions honor bufferRowLength
// but advance by imageExtent.height instead of bufferImageHeight. Encode
// padded color slices with their real byte offsets, without staging pixels.
inline bool copy_image_regions(VkCommandBuffer cmd, const ImageState& image, VkImageLayout layout,
                               const BufferState& buffer, bool upload, u32 count, const VkBufferImageCopy* regions) {
    auto submit = [&](u32 n, const VkBufferImageCopy* items) {
        if (upload) vkCmdCopyBufferToImage(cmd, buffer.buffer, image.image, layout, n, items);
        else vkCmdCopyImageToBuffer(cmd, image.image, layout, buffer.buffer, n, items);
    };
    auto padded = [](const VkBufferImageCopy& r) {
        return r.bufferImageHeight > r.imageExtent.height &&
               (r.imageSubresource.layerCount > 1 || r.imageExtent.depth > 1);
    };
    if (image.pitch_slice_limit <= 1 || std::none_of(regions, regions + count, padded)) {
        submit(count, regions);
        return true;
    }

    // Limit temporary storage even when each region describes many layers.
    VkBufferImageCopy batch[64];
    u32 n = 0;
    auto append = [&](const VkBufferImageCopy& r) {
        batch[n++] = r;
        if (n == std::size(batch)) {
            submit(n, batch);
            n = 0;
        }
    };
    for (u32 i = 0; i < count; ++i) {
        const auto& r = regions[i];
        if (!padded(r)) {
            append(r);
            continue;
        }
        ImageFootprint p{};
        if (!p.decode(r, image.format, buffer.size) || p.slice_count > image.pitch_slice_limit) return false;
        if (p.slice_stride == p.row_stride * p.row_count) {
            append(r);
            continue;
        }
        auto copy = r;
        copy.bufferImageHeight = 0;
        copy.imageSubresource.layerCount = copy.imageExtent.depth = 1;
        const bool volume = r.imageExtent.depth > 1;
        if (volume && (r.imageSubresource.layerCount != 1 || r.imageOffset.z < 0)) return false;
        const u32 start = volume ? u32(r.imageOffset.z) : r.imageSubresource.baseArrayLayer;
        if (start > image.pitch_slice_limit - p.slice_count) return false;
        for (u32 z = 0; z < p.slice_count; ++z) {
            copy.bufferOffset = r.bufferOffset + z * p.slice_stride;
            if (volume) copy.imageOffset.z = i32(start + z);
            else copy.imageSubresource.baseArrayLayer = start + z;
            append(copy);
        }
    }
    if (n) submit(n, batch);
    return true;
}

// A 2D<->3D copy maps array layers to Z slices. Do not reinterpret
// width or height here: compressed and plain texels have different units.
// Those coordinates (and format compatibility) remain native Vulkan rules.
inline bool valid_slices(const ImageState& image, const VkImageSubresourceLayers& sub,
                         const VkOffset3D& offset, u32 depth) {
    if (!depth || sub.mipLevel >= image.mips) return false;
    if (image.type == VK_IMAGE_TYPE_2D)
        return offset.z == 0 && sub.layerCount == depth && depth <= image.layers &&
               sub.baseArrayLayer <= image.layers - depth;
    const auto available = image.mip_depth(sub.mipLevel);
    return image.type == VK_IMAGE_TYPE_3D && !sub.baseArrayLayer && sub.layerCount == 1 &&
           offset.z >= 0 && depth <= available && u32(offset.z) <= available - depth;
}

template<class Host>
struct Replay {
    Host& host;
    const RecordBatchReq& batch;
    VkCommandBuffer cmd;
    u32 graphics_family;
    CommandUsage& usage;
    const VkPhysicalDeviceLimits* compute;
    const VkPhysicalDeviceFeatures& enabled;
    u32 max_draw_count;
    draw_parameters::Binding& parameters;
    bool manage_parameters;
    CommandBufferState& active;
    const IndirectCountApi& count_api;
    const DeviceGroupApi& group_api;

    template<class T>
    bool existing(Op op, RecordReader r) {
        // Reuse the existing single-command handlers, but never permit an
        // arbitrary control request or a different owner inside the batch.
        u64 handles[2];
        static_assert(sizeof(T) >= sizeof(handles));
        if (r.left < sizeof(T) || (r.left != sizeof(T) && op != Op::CmdBeginRenderPass)) return false;
        std::memcpy(handles, r.data, sizeof(handles));
        if (handles[0] != batch.device || handles[1] != batch.cmd) return false;
        std::vector<u8> ignored;
        return host.on_query(op, r.data, r.left, ignored) == 0;
    }

    VkImage image(u64 h) {
        auto state = host.images.get(h);
        return state && state->owner_device == batch.device ? state->image : VK_NULL_HANDLE;
    }

    VkBuffer buffer(u64 h) {
        auto state = host.buffers.get(h);
        return state && state->owner_device == batch.device ? state->buffer : VK_NULL_HANDLE;
    }

    MemorySlice buffer_range(u64 h) {
        auto state = host.buffers.get(h);
        return state && state->owner_device == batch.device ? state->range : MemorySlice{};
    }

    MemorySlice image_range(u64 h) {
        auto state = host.images.get(h);
        return state && state->owner_device == batch.device ? state->range : MemorySlice{};
    }

    bool family(u32 index, u32& mapped) const {
        if (index == VK_QUEUE_FAMILY_IGNORED) mapped = index;
        else if (!index) mapped = graphics_family;
        else return false;
        return true;
    }

    bool barrier(RecordReader r, bool wait) {
        PipelineBarrierReq q{};
        std::vector<VkEvent> events;
        if (wait) {
            WaitEventsReq req{};
            if (!r.take(req) || !req.count || req.count > r.left / sizeof(u64)) return false;
            q = req.dependency;
            events.resize(req.count);
            for (auto& e : events) {
                u64 id;
                if (!r.take(id) || !(e = host.events.get(batch.device, id))) return false;
                usage.events.push_back({id, q.src_stage, true});
            }
        } else if (!r.take(q)) return false;
        if (!q.src_stage || !q.dst_stage) return false;
        const u64 bytes = u64(q.memory_count) * sizeof(MemoryBarrierWire) + u64(q.buffer_count) * sizeof(BufferBarrierWire) +
                          u64(q.image_count) * sizeof(ImageBarrierWire);
        if (bytes != r.left) return false;
        std::vector<VkMemoryBarrier> memory(q.memory_count);
        std::vector<VkBufferMemoryBarrier> buffers(q.buffer_count);
        std::vector<VkImageMemoryBarrier> images(q.image_count);
        for (auto& b : memory) {
            MemoryBarrierWire in{};
            if (!r.take(in)) return false;
            b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            b.srcAccessMask = in.src_access;
            b.dstAccessMask = in.dst_access;
        }
        for (auto& b : buffers) {
            BufferBarrierWire in{};
            if (!r.take(in) || !family(in.src_family, b.srcQueueFamilyIndex) || !family(in.dst_family, b.dstQueueFamilyIndex))
                return false;
            b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            b.srcAccessMask = in.src_access;
            b.dstAccessMask = in.dst_access;
            b.buffer = buffer(in.buffer);
            b.offset = in.offset;
            b.size = in.size;
            if (!b.buffer || !b.size) return false;
        }
        for (auto& b : images) {
            ImageBarrierWire in{};
            if (!r.take(in) || !family(in.src_family, b.srcQueueFamilyIndex) || !family(in.dst_family, b.dstQueueFamilyIndex))
                return false;
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcAccessMask = in.src_access;
            b.dstAccessMask = in.dst_access;
            b.oldLayout = bridge_layout(in.old_layout);
            b.newLayout = bridge_layout(in.new_layout);
            b.image = image(in.image);
            b.subresourceRange = {in.aspect, in.mip, in.levels, in.layer, in.layers};
            if (!b.image || !in.aspect || !in.levels || !in.layers) return false;
        }
        if (manage_parameters) {
            q.src_stage = draw_parameters::stages(q.src_stage);
            q.dst_stage = draw_parameters::stages(q.dst_stage);
            for (auto& b : memory) {
                b.srcAccessMask = draw_parameters::access(b.srcAccessMask);
                b.dstAccessMask = draw_parameters::access(b.dstAccessMask);
            }
            for (auto& b : buffers) {
                b.srcAccessMask = draw_parameters::access(b.srcAccessMask);
                b.dstAccessMask = draw_parameters::access(b.dstAccessMask);
            }
        }
        if (wait)
            vkCmdWaitEvents(cmd, u32(events.size()), events.data(), q.src_stage, q.dst_stage, q.memory_count,
                            memory.data(), q.buffer_count, buffers.data(), q.image_count, images.data());
        else
            vkCmdPipelineBarrier(cmd, q.src_stage, q.dst_stage, q.flags, q.memory_count, memory.data(),
                                 q.buffer_count, buffers.data(), q.image_count, images.data());
        return true;
    }

    bool copy_image(const ImageState& image, VkImageLayout layout, const BufferState& buffer, bool upload,
                    const std::vector<VkBufferImageCopy>& regions) {
        if (!upload && (image.format == VK_FORMAT_D32_SFLOAT || image.format == VK_FORMAT_D32_SFLOAT_S8_UINT)) {
            const auto dst = buffer.buffer;
            auto dev = host.devices.get(batch.device);
            if (!dev) return false;
            const auto& p = dev->physical->props;
            // On this Maleoon 916 revision, float-depth copies also overwrite
            // bytes before bufferOffset (back to a 4 KiB boundary) and row
            // padding. Even a page-aligned region may have non-tight rows.
            if (maleoon_916(p)) {
                for (const auto& region : regions) {
                    if (region.imageSubresource.aspectMask != VK_IMAGE_ASPECT_DEPTH_BIT) {
                        vkCmdCopyImageToBuffer(cmd, image.image, layout, dst, 1, &region);
                    } else if (!dev->scratch.ensure(dev->device, dev->physical->memory) ||
                               !dev->scratch.read_image(cmd, image.image, layout, dst, region, sizeof(float))) {
                        return false;
                    }
                }
                return true;
            }
        }
        return copy_image_regions(cmd, image, layout, buffer, upload, u32(regions.size()), regions.data());
    }

    bool transfer(RecordOp op, RecordReader r) {
        TransferReq q{};
        if (!r.take(q)) return false;
        const auto src_layout = bridge_layout(q.src_layout), dst_layout = bridge_layout(q.dst_layout);
        if (op == RecordOp::CopyBuffer) {
            std::vector<VkBufferCopy> regions;
            auto src = buffer(q.src), dst = buffer(q.dst);
            if (!src || !dst || !r.regions(q.count, regions)) return false;
            const auto from = buffer_range(q.src), to = buffer_range(q.dst);
            for (const auto& region : regions) {
                usage.reads.add(from.sub(region.srcOffset, region.size));
                usage.writes.add(to.sub(region.dstOffset, region.size));
            }
            vkCmdCopyBuffer(cmd, src, dst, q.count, regions.data());
        } else if (op == RecordOp::CopyBufferToImage || op == RecordOp::CopyImageToBuffer) {
            std::vector<VkBufferImageCopy> regions;
            const bool upload = op == RecordOp::CopyBufferToImage;
            auto b = host.buffers.get(upload ? q.src : q.dst);
            auto image_state = host.images.get(upload ? q.dst : q.src);
            if (!b || b->owner_device != batch.device || !image_state || image_state->owner_device != batch.device ||
                image_state->samples != VK_SAMPLE_COUNT_1_BIT || !r.regions(q.count, regions)) return false;
            const auto memory = b->range;
            auto& ranges = upload ? usage.reads : usage.writes;
            for (const auto& region : regions)
                if (!ranges.image_copy(memory, region, image_state->format)) return false;
            (upload ? usage.writes : usage.reads).add(image_state->range);
            if (!copy_image(*image_state, upload ? dst_layout : src_layout, *b, upload, regions)) return false;
        } else {
            auto a = host.images.get(q.src), b = host.images.get(q.dst);
            if (!a || !b || a->owner_device != batch.device || b->owner_device != batch.device) return false;
            auto src = a->image, dst = b->image;
            usage.reads.add(a->range);
            usage.writes.add(b->range);
            if (op == RecordOp::CopyImage) {
                std::vector<VkImageCopy> regions;
                if (!r.regions(q.count, regions)) return false;
                if (a->type != b->type) {
                    auto dev = host.devices.get(batch.device);
                    if (!dev || !dev->trim_pool) return false;
                    for (const auto& region : regions)
                        if (!valid_slices(*a, region.srcSubresource, region.srcOffset, region.extent.depth) ||
                            !valid_slices(*b, region.dstSubresource, region.dstOffset, region.extent.depth))
                            return false;
                }
                vkCmdCopyImage(cmd, src, src_layout, dst, dst_layout, q.count, regions.data());
            } else if (op == RecordOp::ResolveImage) {
                std::vector<VkImageResolve> regions;
                if (a->format != b->format || a->samples == VK_SAMPLE_COUNT_1_BIT ||
                    b->samples != VK_SAMPLE_COUNT_1_BIT || !r.regions(q.count, regions)) return false;
                for (const auto& region : regions)
                    if (region.srcSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
                        region.dstSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT) return false;
                vkCmdResolveImage(cmd, src, src_layout, dst, dst_layout, q.count, regions.data());
            } else {
                std::vector<VkImageBlit> regions;
                if (q.filter > VK_FILTER_LINEAR || !r.regions(q.count, regions)) return false;
                vkCmdBlitImage(cmd, src, src_layout, dst, dst_layout, q.count, regions.data(), VkFilter(q.filter));
            }
        }
        return true;
    }

    bool write_buffer(RecordOp op, RecordReader r) {
        WriteBufferReq q{};
        if (!r.take(q) || (q.offset & 3) || !q.size) return false;
        auto b = host.buffers.get(q.buffer);
        if (!b || b->owner_device != batch.device || q.offset >= b->size) return false;
        if (q.size != VK_WHOLE_SIZE && ((q.size & 3) || q.size > b->size - q.offset)) return false;
        usage.writes.add(b->range.sub(q.offset, q.size));
        if (op == RecordOp::UpdateBuffer) {
            if (q.size > 65536 || q.size != r.left) return false;
            vkCmdUpdateBuffer(cmd, b->buffer, q.offset, q.size, r.data);
        } else {
            if (r.left) return false;
            vkCmdFillBuffer(cmd, b->buffer, q.offset, q.size, q.value);
        }
        return true;
    }

    bool indirect(const IndirectReq& q, bool indexed, const CountedIndirectReq* counted = nullptr) {
        const u32 unit = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
        if ((q.offset & 3) || ((counted || q.count > 1) && (q.stride < unit || (q.stride & 3)))) return false;
        auto b = host.buffers.get(q.buffer);
        if (!b || b->owner_device != batch.device) return false;

        // For counted commands q.count is maxDrawCount, not the value in
        // the GPU buffer. Only ordinary indirect draws require multiDrawIndirect.
        VkBuffer counts = VK_NULL_HANDLE;
        if (counted) {
            const auto offset = counted->count_offset;
            if (!count_api.draw || !count_api.indexed || (offset & 3)) return false;
            auto c = host.buffers.get(counted->count_buffer);
            if (!c || c->owner_device != batch.device || offset > c->size || sizeof(u32) > c->size - offset)
                return false;
            usage.reads.add(c->range.sub(offset, sizeof(u32)));
            counts = c->buffer;
        } else if (q.count > max_draw_count) {
            return false;
        }
        if (q.count) {
            const u64 bytes = u64(q.count - 1) * q.stride + unit;
            if (q.offset > b->size || bytes > b->size - q.offset) return false;
            auto args = b->range.sub(q.offset, bytes);
            if (q.count == 1 || q.stride == unit) usage.reads.add(args);
            else if (args.memory) usage.indirect_args.push_back({args, unit, q.stride});
            usage.draw(indexed, true);
            if (!parameters.indirect_draw(cmd, b->argument_address, q.offset, q.count == 1 ? unit : q.stride, indexed))
                return false;
        }
        if (counted) {
            auto draw = indexed ? count_api.indexed : count_api.draw;
            draw(cmd, b->buffer, q.offset, counts, counted->count_offset, q.count, q.stride);
        } else if (indexed) {
            vkCmdDrawIndexedIndirect(cmd, b->buffer, q.offset, q.count, q.stride);
        } else {
            vkCmdDrawIndirect(cmd, b->buffer, q.offset, q.count, q.stride);
        }
        return true;
    }

    bool execute_commands(RecordReader r) {
        ExecuteReq q{};
        if (!r.take(q) || !q.count || u64(q.count) * sizeof(u64) != r.left) return false;
        if (active.secondary ||
            (active.active_framebuffer && active.contents != VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS)) return false;
        std::vector<VkCommandBuffer> commands(q.count);
        for (auto& handle : commands) {
            u64 id;
            if (!r.take(id)) return false;
            auto child = host.command_buffers.get(id);
            if (!child || child->owner_device != batch.device || !child->secondary ||
                child->recording || !child->executable) return false;
            const bool continuation = child->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
            if (continuation != bool(active.active_framebuffer)) return false;
            // Compatible render passes may be distinct handles. A specified
            // framebuffer, on the other hand, must be the one in use.
            if (continuation && (child->inheritance.subpass != active.subpass ||
                (child->inheritance.framebuffer && child->inheritance.framebuffer != active.active_framebuffer)))
                return false;
            if (!(child->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT)) ++child->revision;
            active.children.push_back({child, child->revision});
            usage.include(child->usage);
            handle = child->cmd;
        }
        vkCmdExecuteCommands(cmd, q.count, commands.data());
        // Primary bindings are undefined after executing secondary commands.
        active.discard_bindings();
        return true;
    }

    bool record(RecordOp op, RecordReader r) {
        auto& pushes = active.pushes;
        switch (op) {
        case RecordOp::ExecuteCommands: return execute_commands(r);
        case RecordOp::BeginPass: return existing<CmdBeginRenderPassReq>(Op::CmdBeginRenderPass, r);
        case RecordOp::NextSubpass: {
            NextSubpassReq q{};
            if (!r.take(q) || r.left || q.contents > VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS) return false;
            if (!active.active_framebuffer || active.subpass + 1 >= active.subpass_count) return false;
            vkCmdNextSubpass(cmd, VkSubpassContents(q.contents));
            ++active.subpass;
            if (active.views) active.discard_bindings();
            active.contents = q.contents;
            return true;
        }
        case RecordOp::EndPass: return existing<DestroyResourceReq>(Op::CmdEndRenderPass, r);
        case RecordOp::BindPipeline: return existing<CmdBindPipelineReq>(Op::CmdBindPipeline, r);
        case RecordOp::Draw: return existing<CmdDrawReq>(Op::CmdDraw, r);
        case RecordOp::DrawIndexed: return existing<CmdDrawIndexedReq>(Op::CmdDrawIndexed, r);
        case RecordOp::BindVertex: return existing<CmdBindVertexBufferReq>(Op::CmdBindVertexBuffers, r);
        case RecordOp::BindIndex: return existing<CmdBindIndexBufferReq>(Op::CmdBindIndexBuffer, r);
        case RecordOp::SetViewport: return existing<CmdSetViewportReq>(Op::CmdSetViewport, r);
        case RecordOp::SetScissor: return existing<CmdSetScissorReq>(Op::CmdSetScissor, r);
        case RecordOp::SetDeviceMask: {
            u32 mask = 0;
            if (!group_api.mask || !r.take(mask) || r.left || mask != 1) return false;
            group_api.mask(cmd, mask);
            return true;
        }
        case RecordOp::DispatchBase: {
            DispatchBaseReq q{};
            if (!compute || !group_api.dispatch || !r.take(q) || r.left) return false;
            for (u32 i = 0; i < 3; ++i) {
                const u32 limit = compute->maxComputeWorkGroupCount[i];
                if (q.base[i] >= limit || q.count[i] > limit - q.base[i] ||
                    (q.base[i] && !active.dispatch_base)) return false;
            }
            if (q.count[0] && q.count[1] && q.count[2]) usage.use_descriptors(VK_PIPELINE_BIND_POINT_COMPUTE);
            group_api.dispatch(cmd, q.base[0], q.base[1], q.base[2], q.count[0], q.count[1], q.count[2]);
            return true;
        }
        case RecordOp::Dispatch: {
            DispatchReq q{};
            if (!compute || !r.take(q) || r.left || q.x > compute->maxComputeWorkGroupCount[0] ||
                q.y > compute->maxComputeWorkGroupCount[1] || q.z > compute->maxComputeWorkGroupCount[2]) return false;
            if (q.x && q.y && q.z) usage.use_descriptors(VK_PIPELINE_BIND_POINT_COMPUTE);
            vkCmdDispatch(cmd, q.x, q.y, q.z);
            return true;
        }
        case RecordOp::DispatchIndirect: {
            DispatchIndirectReq q{};
            if (!compute || !r.take(q) || r.left || (q.offset & 3)) return false;
            auto b = host.buffers.get(q.buffer);
            if (!b || b->owner_device != batch.device || q.offset > b->size ||
                sizeof(VkDispatchIndirectCommand) > b->size - q.offset) return false;
            usage.reads.add(b->range.sub(q.offset, sizeof(VkDispatchIndirectCommand)));
            usage.use_descriptors(VK_PIPELINE_BIND_POINT_COMPUTE);
            vkCmdDispatchIndirect(cmd, b->buffer, q.offset);
            return true;
        }
        case RecordOp::BindDescriptors: {
            DescriptorBind q{};
            if (!r.take(q) || (q.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE && !compute)) return false;
            auto layout = host.pipeline_layouts.get(q.layout);
            if (!layout || layout->owner_device != batch.device || q.first > layout->set_count ||
                q.count > layout->set_count - q.first) return false;
            if (layout->push_plan) {
                if (!pushes) pushes = std::make_unique<DescriptorResources::PushState>();
                if (!pushes->bind(*layout->push_plan, q, usage)) return false;
            }
            return host.descriptors.bind(cmd, layout->layout, batch.device, q, r, usage);
        }
        case RecordOp::PushDescriptors: {
            DescriptorPush q{};
            if (!r.take(q) || q.reserved || q.bind_point > VK_PIPELINE_BIND_POINT_COMPUTE ||
                (q.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE && !compute)) return false;
            auto layout = host.pipeline_layouts.get(q.layout);
            if (!layout || layout->owner_device != batch.device || !layout->push_plan) return false;
            if (!pushes) pushes = std::make_unique<DescriptorResources::PushState>();
            return pushes->push(host, host.descriptors, cmd, layout->layout, layout->push_plan, q, r, usage);
        }
        case RecordOp::PushConstants: {
            PushConstantsReq q{};
            if (!r.take(q) || !q.size || !q.stages || ((q.offset | q.size) & 3) || r.left != q.size) return false;
            auto layout = host.pipeline_layouts.get(q.layout);
            if (!layout || layout->owner_device != batch.device) return false;
            if (!layout->parameters.guest_write(q.offset, q.size, q.stages)) return false;
            vkCmdPushConstants(cmd, layout->layout, q.stages, q.offset, q.size, r.data);
            return true;
        }
        case RecordOp::SetLineWidth:
        case RecordOp::SetDepthBounds:
        case RecordOp::SetDepthBias:
        case RecordOp::SetBlendConstants: {
            DynamicValues q{};
            if (!r.take(q) || r.left) return false;
            if (op == RecordOp::SetLineWidth) {
                if (q.values[0] != 1.0f) return false;
                vkCmdSetLineWidth(cmd, q.values[0]);
            } else if (op == RecordOp::SetDepthBounds) {
                // The dynamic value can be set even if the test is disabled.
                if (!(q.values[0] >= 0 && q.values[0] <= 1 && q.values[1] >= 0 && q.values[1] <= 1)) return false;
                vkCmdSetDepthBounds(cmd, q.values[0], q.values[1]);
            } else if (op == RecordOp::SetDepthBias) {
                if (q.values[1] != 0 && !enabled.depthBiasClamp) return false;
                vkCmdSetDepthBias(cmd, q.values[0], q.values[1], q.values[2]);
            } else {
                vkCmdSetBlendConstants(cmd, q.values);
            }
            return true;
        }
        case RecordOp::BeginQuery:
        case RecordOp::EndQuery:
        case RecordOp::ResetQueryPool:
        case RecordOp::WriteTimestamp:
        case RecordOp::CopyQueryPoolResults:
            return host.queries.record(host, batch.device, cmd, usage, op, r,
                                       enabled.occlusionQueryPrecise, active.query_slots());
        case RecordOp::SetStencilCompareMask:
        case RecordOp::SetStencilWriteMask:
        case RecordOp::SetStencilReference: {
            StencilValueReq q{};
            if (!r.take(q) || r.left || !q.faces || (q.faces & ~VK_STENCIL_FACE_FRONT_AND_BACK)) return false;
            if (op == RecordOp::SetStencilCompareMask) vkCmdSetStencilCompareMask(cmd, q.faces, q.value);
            else if (op == RecordOp::SetStencilWriteMask) vkCmdSetStencilWriteMask(cmd, q.faces, q.value);
            else vkCmdSetStencilReference(cmd, q.faces, q.value);
            return true;
        }
        case RecordOp::ClearAttachment: {
            ClearAttachmentReq q{};
            std::vector<VkClearAttachment> attachments;
            std::vector<VkClearRect> rects;
            if (!r.take(q) || !q.count || !r.array(q.count, attachments) || !r.regions(q.rect_count, rects)) return false;
            for (const auto& a : attachments) {
                if (a.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
                    if (a.colorAttachment >= kMaxColorAttachments) return false;
                } else if (!a.aspectMask || (a.aspectMask & ~(VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)))
                    return false;
            }
            vkCmdClearAttachments(cmd, q.count, attachments.data(), q.rect_count, rects.data());
            return true;
        }
        case RecordOp::DrawIndirect:
        case RecordOp::DrawIndexedIndirect: {
            IndirectReq q{};
            return r.take(q) && !r.left && indirect(q, op == RecordOp::DrawIndexedIndirect);
        }
        case RecordOp::DrawIndirectCount:
        case RecordOp::DrawIndexedIndirectCount: {
            CountedIndirectReq q{};
            return r.take(q) && !r.left && indirect(q.draws, op == RecordOp::DrawIndexedIndirectCount, &q);
        }
        case RecordOp::SetEvent:
        case RecordOp::ResetEvent: {
            EventRecord q{};
            if (!r.take(q) || r.left || !q.stages || (q.stages & VK_PIPELINE_STAGE_HOST_BIT)) return false;
            auto event = host.events.get(batch.device, q.event);
            if (!event) return false;
            usage.events.push_back({q.event, op == RecordOp::SetEvent ? q.stages : 0, false});
            if (manage_parameters) q.stages = draw_parameters::stages(q.stages);
            if (op == RecordOp::SetEvent) vkCmdSetEvent(cmd, event, q.stages);
            else vkCmdResetEvent(cmd, event, q.stages);
            return true;
        }
        case RecordOp::WaitEvents: return barrier(r, true);
        case RecordOp::PipelineBarrier: return barrier(r, false);
        case RecordOp::CopyBuffer:
        case RecordOp::CopyBufferToImage:
        case RecordOp::CopyImageToBuffer:
        case RecordOp::CopyImage:
        case RecordOp::ResolveImage:
        case RecordOp::BlitImage: return transfer(op, r);
        case RecordOp::ClearDepthStencil:
        case RecordOp::ClearColor: {
            ClearImageReq q{};
            std::vector<VkImageSubresourceRange> ranges;
            if (!r.take(q) || !r.regions(q.count, ranges)) return false;
            auto im = image(q.image);
            if (!im) return false;
            usage.writes.add(image_range(q.image));
            if (op == RecordOp::ClearDepthStencil) {
                VkClearDepthStencilValue clear{};
                std::memcpy(&clear, q.color, sizeof(clear));
                vkCmdClearDepthStencilImage(cmd, im, bridge_layout(q.layout), &clear, q.count, ranges.data());
            } else {
                VkClearColorValue clear{};
                std::memcpy(&clear, q.color, sizeof(clear));
                vkCmdClearColorImage(cmd, im, bridge_layout(q.layout), &clear, q.count, ranges.data());
            }
            return true;
        }
        case RecordOp::FillBuffer:
        case RecordOp::UpdateBuffer: return write_buffer(op, r);
        }
        return false;
    }

    bool run(const u8* bytes) {
        for (u32 at = 0; at < batch.total;) {
            Record h{};
            if (batch.total - at < sizeof(h)) return false;
            std::memcpy(&h, bytes + at, sizeof(h));
            const u32 size = record_size(h.size);
            if (!size || size > batch.total - at || !record(h.op, {bytes + at + sizeof(h), h.size})) return false;
            at += size;
        }
        return true;
    }
};

template<class Host>
bool replay_batch(Host& host, const u8* in, u32 in_size) {
    RecordReader r{in, in_size};
    RecordBatchReq batch{};
    if (!r.take(batch) || !batch.total || batch.total > kMaxCommandBytes || (batch.total & 7) ||
        batch.offset >= batch.total || r.left != std::min(batch.total - batch.offset, kRecordChunk)) return false;
    auto cs = host.command_buffers.get(batch.cmd);
    auto dev = host.devices.get(batch.device);
    if (!cs || !dev || cs->owner_device != batch.device || !cs->recording) return false;
    Replay<Host> replay{host, batch, cs->cmd, dev->queue_family, cs->usage,
                        dev->physical->compute() ? &dev->physical->props.limits : nullptr, dev->enabled,
                        dev->enabled.multiDrawIndirect ? dev->physical->props.limits.maxDrawIndirectCount : 1,
                        cs->parameters, dev->draw_offset != 0, *cs, dev->count_api, dev->group_api};
    if (!batch.offset && batch.total == r.left && !cs->received) return replay.run(r.data);
    if (batch.offset != cs->received || (batch.offset && cs->fragments.size() != batch.total)) return false;
    if (!batch.offset) cs->fragments.resize(batch.total);
    std::memcpy(cs->fragments.data() + batch.offset, r.data, r.left);
    cs->received += r.left;
    if (cs->received != batch.total) return true;
    const bool ok = replay.run(cs->fragments.data());
    cs->clear_fragments();
    return ok;
}
