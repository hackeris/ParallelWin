// For large reset-only pools keep one small batch of real native sets.
// Their private capacity is separate from the application's budget. A
// change of layout never consumes a public slot or requires a vkFree on
// a pool that must remain free of fragmentation until reset.
struct DescriptorBudget {
    static constexpr uint32_t types = 11;  // Core Vulkan 1.0, sampler through input attachment.
    uint32_t sets = 0;
    uint32_t slots[types]{};

    bool add(uint32_t type, uint32_t n) {
        if (type >= types || n > UINT32_MAX - slots[type]) return false;
        slots[type] += n;
        return true;
    }

    uint32_t fits(const DescriptorBudget& cost) const {
        uint32_t n = cost.sets ? sets / cost.sets : 0;
        for (uint32_t i = 0; i < types; ++i) {
            if (cost.slots[i]) n = std::min(n, slots[i] / cost.slots[i]);
        }
        return n;
    }

    void consume(const DescriptorBudget& cost) {
        sets -= cost.sets;
        for (uint32_t i = 0; i < types; ++i) slots[i] -= cost.slots[i];
    }
};

struct DescriptorStock {
    static constexpr uint32_t limit = 64;
    DescriptorBudget capacity, remaining, extra;
    uint64_t layout = 0;
    uint64_t ready[limit]{};
    uint32_t available = 0, batch = 1;

    void reset() {
        // Retain only the layout ID and demand estimate across frames.
        // The host invalidates all handles at reset, including unused ones.
        remaining = capacity;
        available = 0;
    }
};

struct DescriptorLayout : DescriptorBudget {
    bool push = false;
    std::vector<uint32_t> immutable;
};

// Keep only the fields needed to skip ignored caller pointers, even
// after destruction of the original descriptor set layout.
struct PushLayoutInfo {
    uint32_t index = pntvk::kMaxBoundSets;
    std::vector<uint32_t> immutable;
    bool fixed(uint32_t binding) const {
        return std::find(immutable.begin(), immutable.end(), binding) != immutable.end();
    }
};

struct DescriptorPools {
    std::unordered_map<uint64_t, std::shared_ptr<PushLayoutInfo>> pushes;

    std::shared_ptr<PushLayoutInfo> push_layout(uint64_t handle, uint32_t set) {
        std::lock_guard lock(mutex);
        auto it = pushes.find(handle);
        return it != pushes.end() && it->second->index == set ? it->second : nullptr;
    }

    std::mutex mutex;
    std::unordered_map<uint64_t, DescriptorLayout> layouts;
    std::unordered_map<uint64_t, DescriptorStock> pools;
};
