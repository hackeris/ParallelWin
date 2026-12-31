// Descriptor objects have the same generation-keyed lifetime as the other
// bridge resources. VkDescriptorPool owns its sets, not their source layouts.
class DescriptorResources {
    template<class T>
    struct Object {
        u64 owner_device;
        VkDevice device;
        T object;
    };

    struct Sampler : Object<VkSampler> { SamplerWire definition; };
    struct TexelView : Object<VkBufferView> {
        MemorySlice range;
    };

    struct Layout : Object<VkDescriptorSetLayout> {
        std::shared_ptr<cube_array::Layout> shadow;
        ~Layout() { if (object) vkDestroyDescriptorSetLayout(device, object, nullptr); }
        struct Binding { u32 binding, type, count, first, stages; };
        enum : u8 { GraphicsRead = 1, ComputeRead = 2, ComputeWrite = 4, GraphicsWrite = 8 };
        std::vector<u8> access;
        std::vector<Binding> bindings;
        std::vector<u32> dynamic;
        u32 slots = 0;
        bool push = false;
        std::map<u32, std::vector<SamplerWire>> sampler_keys;

        // Compatible layouts need not share a handle or creation order.
        bool matches(const Layout& rhs) const {
            if (this == &rhs) return true;
            if (push != rhs.push || slots != rhs.slots || bindings.size() != rhs.bindings.size() ||
                sampler_keys.size() != rhs.sampler_keys.size()) return false;
            for (size_t i = 0; i < bindings.size(); ++i) {
                const auto& a = bindings[i];
                const auto& b = rhs.bindings[i];
                if (a.binding != b.binding || a.type != b.type || a.count != b.count || a.stages != b.stages) return false;
            }
            for (const auto& [binding, list] : sampler_keys) {
                auto it = rhs.sampler_keys.find(binding);
                if (it == rhs.sampler_keys.end() || it->second.size() != list.size() ||
                    std::memcmp(list.data(), it->second.data(), list.size() * sizeof(SamplerWire))) return false;
            }
            return true;
        }

        void index(const VkPhysicalDeviceFeatures& enabled) {
            // Classify each binding once. Regular sampled images and layouts
            // without writable stages never participate in CPU readback.
            VkShaderStageFlags writers = 0;
            if (enabled.vertexPipelineStoresAndAtomics) writers |= VK_SHADER_STAGE_VERTEX_BIT;
            if (enabled.fragmentStoresAndAtomics) writers |= VK_SHADER_STAGE_FRAGMENT_BIT;
            std::sort(bindings.begin(), bindings.end(), [](const auto& a, const auto& b) { return a.binding < b.binding; });
            for (auto& b : bindings) {
                b.first = slots;
                if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                    b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
                    for (u32 i = 0; i < b.count; ++i) dynamic.push_back(slots + i);
                u8 use = 0;
                if (b.stages & (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)) use |= GraphicsRead;
                if (b.stages & VK_SHADER_STAGE_COMPUTE_BIT) use |= ComputeRead;
                if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ||
                    b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || b.type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
                    if (b.stages & VK_SHADER_STAGE_COMPUTE_BIT) use |= ComputeWrite;
                    if (b.stages & writers) use |= GraphicsWrite;
                }
                access.insert(access.end(), b.count, use);
                slots += b.count;
            }
        }

        u32 start(u32 binding, u32 element, u32 count) const {
            auto it = std::lower_bound(bindings.begin(), bindings.end(), binding,
                                       [](const auto& a, u32 b) { return a.binding < b; });
            if (it == bindings.end() || it->binding != binding || element >= it->count ||
                count > slots - it->first - element) return UINT32_MAX;
            return it->first + element;
        }

        std::vector<u32> immutable;

        bool has_sampler(u32 binding) const {
            return std::find(immutable.begin(), immutable.end(), binding) != immutable.end();
        }
    };

    struct Pool : Object<VkDescriptorPool> {
        bool can_free = false;
        std::unordered_set<u64> live;
    };

    struct Set : Object<VkDescriptorSet> {
        u64 pool;
        // Vulkan permits destroying the source layout after allocation.
        // The binding metadata (and any shadow layout) must outlive the handle.
        std::shared_ptr<Layout> layout;
        std::unique_ptr<cube_array::Snapshot> shadow;
        std::vector<MemorySlice> ranges;

        // Optimal-tiled images and unmappable buffers need no CPU shadow.
        // Build the index lazily when the set changes, not at every draw.
        // Dynamic offsets still count *all* dynamic bindings in layout order.
        struct Tracked { u32 slot, dynamic; };
        std::vector<Tracked> tracked;
        bool dirty = false;

        void update(u32 index, MemorySlice value) {
            if (bool(ranges[index].memory) != bool(value.memory)) dirty = true;
            ranges[index] = value;
        }

        void copy(u32 to, const Set& src, u32 from, u32 count) {
            if (layout->shadow && (shadow || src.shadow)) {
                if (!shadow) shadow = std::make_unique<cube_array::Snapshot>();
                shadow->copy(*layout->shadow, to, src.shadow.get(), from, count);
            }
            if (src.dirty || !src.tracked.empty() || !tracked.empty()) dirty = true;
            std::memmove(ranges.data() + to, src.ranges.data() + from, count * sizeof(MemorySlice));
        }

        const std::vector<Tracked>& host_ranges() {
            if (!dirty) return tracked;
            tracked.clear();
            u32 offset = 0;
            for (u32 slot = 0; slot < ranges.size(); ++slot) {
                const bool dynamic = offset < layout->dynamic.size() && layout->dynamic[offset] == slot;
                if (ranges[slot].memory) tracked.push_back({slot, dynamic ? offset : UINT32_MAX});
                if (dynamic) ++offset;
            }
            dirty = false;
            return tracked;
        }
    };

    // For a guest sampled image (not a combined sampler), the shader
    // extracts OpImage from the alias and applies the original separate
    // sampler. Supply a valid but unused carrier sampler in the descriptor.
    std::map<u64, std::pair<VkDevice, VkSampler>> carriers;
    VkSampler carrier(u64 id, VkDevice device) {
        auto& [owner, sampler] = carriers[id];
        if (!sampler) {
            VkSamplerCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
            ci.compareEnable = VK_TRUE;
            ci.compareOp = VK_COMPARE_OP_ALWAYS;
            if (vkCreateSampler(device, &ci, nullptr, &sampler) != VK_SUCCESS) sampler = VK_NULL_HANDLE;
            owner = device;
        }
        return sampler;
    }

    HandleTable<Sampler> samplers;
    HandleTable<TexelView> views;
    HandleTable<Layout> layouts;
    HandleTable<Pool> pools;
    HandleTable<Set> sets;

    template<class T>
    static std::shared_ptr<T> owned(HandleTable<T>& table, u64 handle, u64 device) {
        auto obj = table.get(handle);
        return obj && obj->owner_device == device ? obj : nullptr;
    }

    // The daemon processes queries serially. Reuse bounded scratch space
    // between updates and keep pointers stable through vkUpdateDescriptorSets.
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkCopyDescriptorSet> copies;
    std::vector<VkDescriptorImageInfo> images;
    std::vector<VkDescriptorBufferInfo> buffers;
    std::vector<VkBufferView> texels;
    std::vector<u32> offsets;

    struct Increment {
        std::shared_ptr<Set> target;
        const Set* previous;
        u64 defined;
    };

    template<class Host>
    bool update(Host& host, VkDevice device, const DescriptorReq& req, RecordReader r, Increment* push = nullptr) {
        if (u64(req.count) * sizeof(DescriptorWrite) + u64(req.extra) * sizeof(DescriptorCopy) > r.left) return false;
        writes.clear();
        copies.clear();
        writes.resize(req.count);
        copies.resize(req.extra);
        images.clear();
        buffers.clear();
        texels.clear();
        const auto capacity = r.left / sizeof(DescriptorValue);
        u64 changed = 0;
        for (auto& w : writes) {
            DescriptorWrite wire{};
            if (!r.take(wire) || !wire.count || wire.count > r.left / sizeof(DescriptorValue) ||
                !supported_descriptor(wire.type)) return false;
            auto set = push ? push->target : owned(sets, wire.set, req.device);
            if (!set) return false;
            const u32 first = set->layout->start(wire.binding, wire.element, wire.count);
            if (first == UINT32_MAX) return false;
            if (push) {
                if (wire.set || wire.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                    wire.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC ||
                    (wire.type == VK_DESCRIPTOR_TYPE_SAMPLER && set->layout->has_sampler(wire.binding))) return false;
                static_assert(kMaxPushDescriptors < 64);
                changed |= ((u64(1) << wire.count) - 1) << first;
            }
            if (set->shadow) set->shadow->invalidate();
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = set->object;
            w.dstBinding = wire.binding;
            w.dstArrayElement = wire.element;
            w.descriptorType = VkDescriptorType(wire.type);
            w.descriptorCount = wire.count;
            if (wire.type <= VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || wire.type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) {
                images.reserve(capacity);
                const size_t start = images.size();
                images.resize(start + wire.count);
                w.pImageInfo = images.data() + start;
                const bool immutable = set->layout->has_sampler(wire.binding);
                for (u32 i = 0; i < wire.count; ++i) {
                    DescriptorValue value{};
                    if (!r.take(value)) return false;
                    auto& im = images[start + i];
                    if (!immutable && wire.type <= VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
                        auto sampler = owned(samplers, value.object, req.device);
                        if (!sampler) return false;
                        im.sampler = sampler->object;
                    }
                    if (wire.type != VK_DESCRIPTOR_TYPE_SAMPLER) {
                        auto view = owned(host.image_views, value.argument, req.device);
                        if (!view || value.range > UINT32_MAX) return false;
                        set->update(first + i, view->range);
                        im.imageView = view->view;
                        im.imageLayout = VkImageLayout(value.range);
                        if (set->layout->shadow && (wire.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                                                    wire.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)) {
                            const auto slot = first + i;
                            if (view->shadow) {
                                if (!set->shadow) set->shadow = std::make_unique<cube_array::Snapshot>();
                                auto& item = set->shadow->active[slot];
                                item.view = view->shadow;
                                item.layout = im.imageLayout;
                                item.sampler = set->layout->shadow->slots[slot].immutable;
                                item.check_sampler = !item.sampler && wire.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                                if (item.check_sampler) {
                                    item.sampler = im.sampler;
                                    item.mutable_sampler = samplers.get(value.object);
                                } else if (!item.sampler) item.sampler = carrier(req.device, device);
                                if (!item.sampler) return false;
                            } else if (set->shadow) set->shadow->active.erase(slot);
                        }
                    }
                }
            } else if (wire.type <= VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
                texels.reserve(capacity);
                const size_t start = texels.size();
                for (u32 i = 0; i < wire.count; ++i) {
                    DescriptorValue value{};
                    if (!r.take(value)) return false;
                    auto view = owned(views, value.object, req.device);
                    if (!view) return false;
                    set->update(first + i, view->range);
                    texels.push_back(view->object);
                }
                w.pTexelBufferView = texels.data() + start;
            } else {
                buffers.reserve(capacity);
                const size_t start = buffers.size();
                for (u32 i = 0; i < wire.count; ++i) {
                    DescriptorValue value{};
                    if (!r.take(value)) return false;
                    auto buffer = owned(host.buffers, value.object, req.device);
                    if (!buffer || value.argument >= buffer->size || !value.range ||
                        (value.range != VK_WHOLE_SIZE && value.range > buffer->size - value.argument)) return false;
                    set->update(first + i, buffer->range.sub(value.argument, value.range));
                    buffers.push_back({buffer->buffer, value.argument, value.range});
                }
                w.pBufferInfo = buffers.data() + start;
            }
        }
        for (auto& c : copies) {
            DescriptorCopy wire{};
            if (!r.take(wire) || !wire.count) return false;
            auto src = owned(sets, wire.source, req.device);
            auto dst = owned(sets, wire.target, req.device);
            if (!src || !dst) return false;
            const u32 from = src->layout->start(wire.src_binding, wire.src_element, wire.count);
            const u32 to = dst->layout->start(wire.dst_binding, wire.dst_element, wire.count);
            if (from == UINT32_MAX || to == UINT32_MAX) return false;
            dst->copy(to, *src, from, wire.count);
            c.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
            c.srcSet = src->object;
            c.srcBinding = wire.src_binding;
            c.srcArrayElement = wire.src_element;
            c.dstSet = dst->object;
            c.dstBinding = wire.dst_binding;
            c.dstArrayElement = wire.dst_element;
            c.descriptorCount = wire.count;
        }
        if (r.left) return false;
        if (push) inherit(*push, changed);
        if (req.count || !copies.empty())
            vkUpdateDescriptorSets(device, req.count, writes.data(), u32(copies.size()), copies.data());
        return true;
    }

    void inherit(Increment& push, u64 changed);
    static i32 reply(std::vector<u8>& out, VkResult result, u64 handle = 0, u32 count = 0) {
        const DescriptorReply response{result, 0};
        out.assign(sizeof(response) + count * sizeof(u64), 0);
        std::memcpy(out.data(), &response, sizeof(response));
        if (count == 1) std::memcpy(out.data() + sizeof(response), &handle, sizeof(handle));
        return 0;
    }

    i32 layout_request(VkDevice device, const DescriptorReq& req, RecordReader r, std::vector<u8>& out,
                       const VkPhysicalDeviceFeatures& enabled, bool allow_push, const cube_array::Support* shadow,
                       PFN_vkGetDescriptorSetLayoutSupport query) {
        const bool check = req.op == DescriptorOp::QueryLayout;
        if (req.flags && (!allow_push || req.flags != VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR)) return -1;
        if (check && !query) return reply(out, VK_ERROR_EXTENSION_NOT_PRESENT);
        if (req.count > r.left / sizeof(LayoutBindingWire)) return -1;
        auto st = std::make_shared<Layout>();
        st->push = req.flags != 0;
        st->owner_device = req.device;
        st->device = device;
        std::vector<VkDescriptorSetLayoutBinding> bindings(req.count);
        std::vector<VkSampler> immutable;
        u32 slots = 0;
        for (auto& b : bindings) {
            LayoutBindingWire wire{};
            if (!r.take(wire) || wire.count > kMaxSlotsPerSet - slots ||
                (wire.count && !supported_descriptor(wire.type))) return -1;
            slots += wire.count;
            if (st->push && (slots > kMaxPushDescriptors || wire.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                             wire.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)) return -1;
            b.binding = wire.binding;
            b.descriptorType = VkDescriptorType(wire.type);
            b.descriptorCount = wire.count;
            b.stageFlags = wire.stages;
            if (wire.count) st->bindings.push_back({wire.binding, wire.type, wire.count, 0, wire.stages});
            if (wire.immutable) {
                if (!wire.count || wire.type > VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) return -1;
                st->immutable.push_back(wire.binding);
                if (immutable.empty()) immutable.reserve(std::min<size_t>(kMaxSlotsPerSet, r.left / sizeof(u64)));
                const size_t start = immutable.size();
                for (u32 i = 0; i < wire.count; ++i) {
                    u64 handle = 0;
                    if (!r.take(handle)) return -1;
                    auto sampler = owned(samplers, handle, req.device);
                    if (!sampler) return -1;
                    immutable.push_back(sampler->object);
                    if (allow_push) st->sampler_keys[b.binding].push_back(sampler->definition);
                }
                b.pImmutableSamplers = immutable.data() + start;
            }
        }
        if (r.left) return -1;
        if (!check) st->index(enabled);
        if (shadow && std::any_of(bindings.begin(), bindings.end(), [](auto& b) {
                return b.descriptorCount && (b.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                                              b.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
            })) {
            st->shadow = std::make_shared<cube_array::Layout>();
            if (!st->shadow->configure(bindings, *shadow))
                return reply(out, VK_ERROR_OUT_OF_DEVICE_MEMORY, 0, check ? 0 : 1);
        }
        VkDescriptorSetLayoutCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ci.bindingCount = u32(bindings.size());
        ci.pBindings = bindings.data();
        if (check) {
            if (st->shadow) return reply(out, st->shadow->check_or_create(device, *shadow, ci, nullptr));
            VkDescriptorSetLayoutSupport support{};
            support.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT;
            query(device, &ci, &support);
            return reply(out, support.supported ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT);
        }
        auto rc = st->shadow ? st->shadow->check_or_create(device, *shadow, ci, &st->object) :
                               vkCreateDescriptorSetLayout(device, &ci, nullptr, &st->object);
        if (rc != VK_SUCCESS) st->object = VK_NULL_HANDLE;
        return reply(out, rc, rc == VK_SUCCESS ? layouts.insert(st) : 0, 1);
    }

    i32 allocate(VkDevice device, const DescriptorReq& req, RecordReader r, std::vector<u8>& out) {
        auto pool = owned(pools, req.object, req.device);
        if (!pool || !req.count || u64(req.count) * sizeof(u64) != r.left ||
            req.count > (kMaxQueryBytes - sizeof(DescriptorReply)) / sizeof(u64)) return -1;
        std::vector<std::shared_ptr<Layout>> sources(req.count);
        std::vector<VkDescriptorSetLayout> native(req.count);
        std::vector<VkDescriptorSet> result(req.count);
        bool has_variable_count = false;
        for (u32 i = 0; i < req.count; ++i) {
            u64 handle = 0;
            if (!r.take(handle) || !(sources[i] = owned(layouts, handle, req.device))) return -1;
            if (sources[i]->push) return -1;
            native[i] = sources[i]->object;
            has_variable_count |= bool(sources[i]->shadow);
        }
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = pool->object;
        ai.descriptorSetCount = req.count;
        ai.pSetLayouts = native.data();
        // Public pools are sized for guest descriptors only. Explicitly
        // allocate no elements of the optional private binding here.
        VkDescriptorSetVariableDescriptorCountAllocateInfo variable{};
        std::vector<u32> counts;
        if (has_variable_count) {
            counts.resize(req.count, 0);
            variable.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
            variable.descriptorSetCount = req.count;
            variable.pDescriptorCounts = counts.data();
            ai.pNext = &variable;
        }
        auto rc = vkAllocateDescriptorSets(device, &ai, result.data());
        reply(out, rc, 0, req.count);
        if (rc != VK_SUCCESS) return 0;
        for (u32 i = 0; i < req.count; ++i) {
            auto st = std::make_shared<Set>();
            st->owner_device = req.device;
            st->device = device;
            st->object = result[i];
            st->pool = req.object;
            st->layout = std::move(sources[i]);
            st->ranges.resize(st->layout->slots);
            const u64 handle = sets.insert(st);
            pool->live.insert(handle);
            std::memcpy(out.data() + sizeof(DescriptorReply) + i * sizeof(u64), &handle, sizeof(handle));
        }
        return 0;
    }

    i32 free_sets(VkDevice device, const DescriptorReq& req, RecordReader r, std::vector<u8>& out) {
        auto pool = owned(pools, req.object, req.device);
        if (!pool || !pool->can_free || u64(req.count) * sizeof(u64) != r.left) return -1;
        std::vector<u64> handles;
        std::vector<VkDescriptorSet> native;
        for (u32 i = 0; i < req.count; ++i) {
            u64 handle = 0;
            if (!r.take(handle)) return -1;
            if (!handle) continue;
            auto set = owned(sets, handle, req.device);
            if (!set || set->pool != req.object) return -1;
            handles.push_back(handle);
            native.push_back(set->object);
        }
        auto rc = native.empty() ? VK_SUCCESS : vkFreeDescriptorSets(device, pool->object, u32(native.size()), native.data());
        if (rc == VK_SUCCESS) {
            for (auto handle : handles) {
                sets.erase(handle);
                pool->live.erase(handle);
            }
        }
        return reply(out, rc);
    }

public:
    struct PushState;
    struct PushPlan;
    std::shared_ptr<Layout> layout(u64 handle, u64 device, cube_array::Layouts& shadow, u32 index) {
        auto st = owned(layouts, handle, device);
        if (st && st->shadow) {
            shadow.resize(index + 1);
            shadow[index] = st->shadow;
        }
        return st;
    }

    bool bind(VkCommandBuffer cmd, VkPipelineLayout layout, u64 device, const DescriptorBind& req, RecordReader r,
              CommandUsage& usage) {
        if (req.bind_point > VK_PIPELINE_BIND_POINT_COMPUTE || !req.count || req.first > kMaxBoundSets ||
            req.count > kMaxBoundSets - req.first) return false;
        VkDescriptorSet native[kMaxBoundSets]{};
        std::shared_ptr<Set> bound[kMaxBoundSets];
        u32 dynamic_count = 0;
        for (u32 i = 0; i < req.count; ++i) {
            u64 handle = 0;
            if (!r.take(handle)) return false;
            auto set = owned(sets, handle, device);
            if (!set) return false;
            native[i] = set->object;
            if (set->shadow && !set->shadow->bind(set->device, *set->layout->shadow, set->layout->object, native[i]))
                return false;
            dynamic_count += u32(set->layout->dynamic.size());
            bound[i] = std::move(set);
        }
        if (dynamic_count != req.offsets || !r.array(req.offsets, offsets) || r.left) return false;
        return bind_resolved(cmd, layout, req, usage, native, bound);
    }

    bool bind_resolved(VkCommandBuffer cmd, VkPipelineLayout layout, const DescriptorBind& req, CommandUsage& usage,
                       const VkDescriptorSet* native, const std::shared_ptr<Set>* bound) {
        // Vulkan 1.0 sets cannot be updated after binding without invalidating
        // the command buffer. Capture the ranges now, but charge them on draw.
        auto& descriptors = usage.descriptors[req.bind_point];
        if (descriptors.size() < req.first + req.count) descriptors.resize(req.first + req.count);
        const bool compute = req.bind_point == VK_PIPELINE_BIND_POINT_COMPUTE;
        u32 next_offset = 0;
        for (u32 i = 0; i < req.count; ++i) {
            auto& set = *bound[i];
            auto& resources = descriptors[req.first + i];
            resources.reads.spans.clear();
            resources.writes.spans.clear();
            const u32 base = next_offset;
            next_offset += u32(set.layout->dynamic.size());
            for (const auto& tracked : set.host_ranges()) {
                auto span = set.ranges[tracked.slot];
                if (tracked.dynamic != UINT32_MAX) {
                    const auto delta = offsets[base + tracked.dynamic];
                    if (span.end > UINT64_MAX - delta) return false;
                    span.begin += delta;
                    span.end += delta;
                }
                const auto use = set.layout->access[tracked.slot];
                if (use & (compute ? Layout::ComputeRead : Layout::GraphicsRead)) resources.reads.add(span);
                // A shader may read and write any byte of a storage descriptor.
                if (use & (compute ? Layout::ComputeWrite : Layout::GraphicsWrite)) resources.writes.add(span);
            }
        }
        vkCmdBindDescriptorSets(cmd, VkPipelineBindPoint(req.bind_point), layout, req.first, req.count, native,
                                req.offsets, offsets.data());
        return true;
    }

    void destroy_device(u64 device) {
        auto belongs = [device](const auto& obj) { return obj.owner_device == device; };
        (void)sets.take_if(belongs);
        for (auto& p : pools.take_if(belongs)) vkDestroyDescriptorPool(p->device, p->object, nullptr);
        (void)layouts.take_if(belongs);
        if (auto it = carriers.find(device); it != carriers.end()) {
            if (it->second.second) vkDestroySampler(it->second.first, it->second.second, nullptr);
            carriers.erase(it);
        }
        for (auto& v : views.take_if(belongs)) vkDestroyBufferView(v->device, v->object, nullptr);
        for (auto& s : samplers.take_if(belongs)) vkDestroySampler(s->device, s->object, nullptr);
    }

    template<class Host>
    i32 control(Host& host, RecordReader r, std::vector<u8>& out) {
        DescriptorReq req{};
        if (!r.take(req)) return -1;
        auto owner = host.devices.get(req.device);
        if (!owner) return -1;
        VkDevice device = owner->device;
        switch (req.op) {
        case DescriptorOp::CreateSampler: {
            SamplerWire wire{};
            if (!r.take(wire) || r.left) return -1;
            VkSamplerCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
            ci.magFilter = VkFilter(wire.mag);
            ci.minFilter = VkFilter(wire.min);
            ci.mipmapMode = VkSamplerMipmapMode(wire.mip);
            ci.addressModeU = VkSamplerAddressMode(wire.u);
            ci.addressModeV = VkSamplerAddressMode(wire.v);
            ci.addressModeW = VkSamplerAddressMode(wire.w);
            ci.mipLodBias = wire.bias;
            if (wire.anisotropy && (!owner->enabled.samplerAnisotropy ||
                !(wire.max_anisotropy >= 1.0f && wire.max_anisotropy <= owner->physical->props.limits.maxSamplerAnisotropy)))
                return -1;
            ci.anisotropyEnable = wire.anisotropy;
            ci.maxAnisotropy = wire.max_anisotropy;
            ci.compareEnable = wire.compare;
            ci.compareOp = VkCompareOp(wire.compare_op);
            ci.minLod = wire.min_lod;
            ci.maxLod = wire.max_lod;
            ci.borderColor = VkBorderColor(wire.border);
            ci.unnormalizedCoordinates = wire.unnormalized;
            auto st = std::make_shared<Sampler>();
            st->definition = wire;
            st->owner_device = req.device;
            st->device = device;
            auto rc = vkCreateSampler(device, &ci, nullptr, &st->object);
            return reply(out, rc, rc == VK_SUCCESS ? samplers.insert(st) : 0, 1);
        }
        case DescriptorOp::CreateBufferView: {
            BufferViewWire wire{};
            auto buffer = owned(host.buffers, req.object, req.device);
            if (!r.take(wire) || r.left || !buffer || wire.offset >= buffer->size || !wire.range ||
                (wire.range != VK_WHOLE_SIZE && wire.range > buffer->size - wire.offset)) return -1;
            VkBufferViewCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
            ci.buffer = buffer->buffer;
            ci.format = VkFormat(wire.format);
            ci.offset = wire.offset;
            ci.range = wire.range;
            auto st = std::make_shared<TexelView>();
            st->range = buffer->range.sub(wire.offset, wire.range);
            st->owner_device = req.device;
            st->device = device;
            auto rc = vkCreateBufferView(device, &ci, nullptr, &st->object);
            return reply(out, rc, rc == VK_SUCCESS ? views.insert(st) : 0, 1);
        }
        case DescriptorOp::QueryLayout:
        case DescriptorOp::CreateLayout:
            return layout_request(device, req, r, out, owner->enabled, owner->extensions & kPushDescriptor,
                                  owner->enabled.imageCubeArray && owner->physical->shadow ? &owner->physical->shadow : nullptr,
                                  (owner->extensions & kMaintenance3) ? owner->physical->layout_support : nullptr);
        case DescriptorOp::CreatePool: {
            static_assert(sizeof(VkDescriptorPoolSize) == 8);
            std::vector<VkDescriptorPoolSize> sizes;
            if (!r.array(req.count, sizes) || r.left || !req.extra ||
                (req.flags & ~VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT)) return -1;
            VkDescriptorPoolCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            ci.flags = req.flags;
            ci.maxSets = req.extra;
            ci.poolSizeCount = req.count;
            ci.pPoolSizes = sizes.data();
            auto st = std::make_shared<Pool>();
            st->owner_device = req.device;
            st->device = device;
            st->can_free = req.flags & VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
            auto rc = vkCreateDescriptorPool(device, &ci, nullptr, &st->object);
            return reply(out, rc, rc == VK_SUCCESS ? pools.insert(st) : 0, 1);
        }
        case DescriptorOp::Allocate: return allocate(device, req, r, out);
        case DescriptorOp::Free: return free_sets(device, req, r, out);
        case DescriptorOp::Update:
            return update(host, device, req, r) ? reply(out, VK_SUCCESS) : -1;
        case DescriptorOp::DestroyPool:
        case DescriptorOp::ResetPool: {
            auto pool = owned(pools, req.object, req.device);
            if (!pool || r.left) return -1;
            if (req.op == DescriptorOp::ResetPool) {
                auto rc = vkResetDescriptorPool(device, pool->object, 0);
                if (rc != VK_SUCCESS) return reply(out, rc);
            } else {
                vkDestroyDescriptorPool(device, pool->object, nullptr);
                pools.erase(req.object);
            }
            for (auto handle : pool->live) sets.erase(handle);
            pool->live.clear();
            return reply(out, VK_SUCCESS);
        }
        case DescriptorOp::DestroyLayout: {
            auto st = owned(layouts, req.object, req.device);
            if (!st || r.left) return -1;
            // A recorded push may allocate its first native snapshot after
            // the public layout handle was destroyed by the application.
            if (!st->shadow && !st->push) {
                vkDestroyDescriptorSetLayout(device, st->object, nullptr);
                st->object = VK_NULL_HANDLE;
            }
            layouts.erase(req.object);
            return reply(out, VK_SUCCESS);
        }
        case DescriptorOp::DestroySampler: {
            auto st = owned(samplers, req.object, req.device);
            if (!st || r.left) return -1;
            vkDestroySampler(device, st->object, nullptr);
            samplers.erase(req.object);
            return reply(out, VK_SUCCESS);
        }
        case DescriptorOp::DestroyBufferView: {
            auto st = owned(views, req.object, req.device);
            if (!st || r.left) return -1;
            vkDestroyBufferView(device, st->object, nullptr);
            views.erase(req.object);
            return reply(out, VK_SUCCESS);
        }
        }
        return -1;
    }
};
