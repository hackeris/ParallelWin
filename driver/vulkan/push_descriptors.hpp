// VK_KHR_push_descriptor on ordinary Vulkan 1.0 descriptor sets. Each push
// records a distinct immutable snapshot. Native pools belong to the command
// buffer, so reset/re-record/free and secondary command buffers have exactly
// the same retirement boundary as their draws. This also lets push layouts
// share the cube-array workaround and mapped-memory tracking with normal sets.
struct DescriptorResources::PushPlan {
    std::vector<std::shared_ptr<Layout>> layouts;
    std::vector<VkPushConstantRange> constants;
    u32 index = kMaxBoundSets;

    bool add(const std::shared_ptr<Layout>& layout) {
        if (layout->push) {
            if (index != kMaxBoundSets) return false;
            index = u32(layouts.size());
        }
        layouts.push_back(layout);
        return true;
    }

    bool compatible(const PushPlan& other, u32 last) const {
        if (this == &other) return true;
        if (last >= layouts.size() || last >= other.layouts.size() || constants.size() != other.constants.size()) return false;
        for (u32 i = 0; i <= last; ++i)
            if (!layouts[i]->matches(*other.layouts[i])) return false;
        for (const auto& range : constants) {
            if (std::none_of(other.constants.begin(), other.constants.end(), [&](const auto& r) {
                return r.stageFlags == range.stageFlags && r.offset == range.offset && r.size == range.size;
            })) return false;
        }
        return true;
    }
};

// Copies follow writes in vkUpdateDescriptorSets. Never copy over a new
// write, copy an uninitialized slot, or target an immutable sampler binding.
inline void DescriptorResources::inherit(Increment& push, u64 changed) {
    const u64 keep = push.defined & ~changed;
    push.defined |= changed;
    if (!keep || !push.previous) return;
    auto& dst = *push.target;
    for (const auto& b : dst.layout->bindings) {
        for (u32 i = 0; i < b.count;) {
            if (!(keep & (u64(1) << (b.first + i)))) { ++i; continue; }
            const u32 start = i;
            while (i < b.count && (keep & (u64(1) << (b.first + i)))) ++i;
            dst.copy(b.first + start, *push.previous, b.first + start, i - start);
            VkCopyDescriptorSet c{};
            c.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
            c.srcSet = push.previous->object;
            c.dstSet = dst.object;
            c.srcBinding = c.dstBinding = b.binding;
            c.srcArrayElement = c.dstArrayElement = start;
            c.descriptorCount = i - start;
            copies.push_back(c);
        }
    }
}

struct DescriptorResources::PushState {
    struct Batch {
        static constexpr u32 capacity = 32;
        std::shared_ptr<Layout> layout;
        std::vector<VkDescriptorPool> pools;
        VkDescriptorSet pending[capacity]{};
        u32 available = 0;

        ~Batch() {
            for (auto pool : pools) vkDestroyDescriptorPool(layout->device, pool, nullptr);
        }

        bool grow(u32 count) {
            u32 slots[VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT + 1]{};
            for (const auto& b : layout->bindings) slots[b.type] += b.count * count;
            VkDescriptorPoolSize sizes[VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT + 1]{};
            VkDescriptorPoolCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            ci.maxSets = count;
            ci.pPoolSizes = sizes;
            for (u32 i = 0; i <= VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; ++i)
                if (slots[i]) sizes[ci.poolSizeCount++] = {VkDescriptorType(i), slots[i]};
            VkDescriptorPool pool{};
            if (vkCreateDescriptorPool(layout->device, &ci, nullptr, &pool) != VK_SUCCESS) return false;
            VkDescriptorSetLayout sources[capacity];
            std::fill_n(sources, count, layout->object);
            VkDescriptorSetAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ai.descriptorPool = pool;
            ai.descriptorSetCount = count;
            ai.pSetLayouts = sources;
            // As with public sets, allocate the optional alias binding only
            // when an actual cube array is present at bind time.
            u32 none[capacity]{};
            VkDescriptorSetVariableDescriptorCountAllocateInfo variable{};
            if (layout->shadow) {
                variable.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
                variable.descriptorSetCount = count;
                variable.pDescriptorCounts = none;
                ai.pNext = &variable;
            }
            if (vkAllocateDescriptorSets(layout->device, &ai, pending) != VK_SUCCESS) {
                vkDestroyDescriptorPool(layout->device, pool, nullptr);
                return false;
            }
            pools.push_back(pool);
            available = count;
            return true;
        }

        VkDescriptorSet take(const std::shared_ptr<Layout>& source) {
            if (!layout) layout = source;
            if (!available && !grow(pools.empty() ? 4 : capacity) && !grow(1)) return VK_NULL_HANDLE;
            return pending[--available];
        }
    };

    struct Bank {
        std::shared_ptr<PushPlan> plan;
        std::shared_ptr<Set> current;
        u64 defined = 0;
        u64 bound = 0;

        void clear() {
            plan.reset();
            current.reset();
            defined = 0;
        }
    };

    std::map<Layout*, Batch> batches;
    // The cube alias has its own descriptor pool. Retain it across further
    // pushes even when the ordinary set's CPU metadata becomes unnecessary.
    std::vector<std::unique_ptr<cube_array::Snapshot>> aliases;
    Bank banks[2];

    void retire(Bank& bank) {
        if (bank.current && bank.current->shadow && bank.current->shadow->pool)
            aliases.emplace_back(std::move(bank.current->shadow));
        bank.clear();
    }

    void discard() {
        for (auto& bank : banks) {
            retire(bank);
            bank.bound = 0;
        }
    }

    bool bind(const PushPlan& next, const DescriptorBind& req, CommandUsage& usage) {
        if (req.bind_point > VK_PIPELINE_BIND_POINT_COMPUTE || !req.count || req.first >= kMaxBoundSets ||
            req.count > kMaxBoundSets - req.first) return false;
        auto& bank = banks[req.bind_point];
        // Binding a higher set preserves a compatible lower one. Rebinding
        // a lower set disturbs higher sets if the previous binding for that
        // lower index came from an incompatible layout.
        for (u32 i = req.first; i < req.first + req.count; ++i) {
            if (next.index == i) return false;
            const auto bit = u64(1) << i;
            if (bank.plan) {
                const u32 old = bank.plan->index;
                if (i == old || ((i > old || (bank.bound & bit)) && !bank.plan->compatible(next, std::min(i, old)))) {
                    usage.descriptors[req.bind_point][old] = {};
                    retire(bank);
                }
            }
            bank.bound |= bit;
        }
        return true;
    }

    template<class Host>
    bool push(Host& host, DescriptorResources& resources, VkCommandBuffer cmd, VkPipelineLayout layout,
              const std::shared_ptr<PushPlan>& plan, const DescriptorPush& req, RecordReader r, CommandUsage& usage) {
        if (req.set >= plan->layouts.size() || req.set != plan->index) return false;
        auto& bank = banks[req.bind_point];
        if (bank.plan && !bank.plan->compatible(*plan, req.set)) {
            usage.descriptors[req.bind_point][bank.plan->index] = {};
            retire(bank);
        }
        const auto& source = plan->layouts[req.set];
        auto set = std::make_shared<Set>();
        set->owner_device = source->owner_device;
        set->device = source->device;
        set->layout = source;
        set->ranges.resize(source->slots);
        set->object = batches[source.get()].take(source);
        if (!set->object) return false;
        DescriptorReq update{set->owner_device, 0, DescriptorOp::Update, req.count, 0, 0};
        Increment delta{set, bank.current.get(), bank.defined};
        if (!resources.update(host, set->device, update, r, &delta)) return false;
        auto native = set->object;
        if (set->shadow && !set->shadow->bind(set->device, *source->shadow, source->object, native))
            return false;
        DescriptorBind bind{req.layout, req.set, 1, 0, req.bind_point};
        if (!resources.bind_resolved(cmd, layout, bind, usage, &native, &set)) return false;
        retire(bank);
        bank.plan = plan;
        bank.current = std::move(set);
        bank.defined = delta.defined;
        bank.bound |= u64(1) << req.set;
        return true;
    }
};
