// Keep the Vulkan allocation intact: buffers and images can share the same
// memory at different offsets. Only the guest's CPU view uses an exported fd.
// The stored baseline allows a readback and an upload to share an allocation
// without copying stale bytes over a newer GPU result.
struct MemorySlice {
    u64 memory = 0, begin = 0, end = 0;

    MemorySlice sub(u64 offset, u64 size = VK_WHOLE_SIZE) const {
        if (!memory || !size || offset >= end - begin) return {};
        const u64 start = begin + offset;
        return {memory, start, start + std::min(size, end - start)};
    }
};

struct MappedShadow {
    VkDevice device = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 begin = 0, end = 0, bytes = 0;
    u32 token = 0;
    int fd = -1;
    u8* base = nullptr;
    u8* guest = nullptr;
    u8* native = nullptr;
    std::unique_ptr<u8[]> baseline;

    ~MappedShadow() {
        if (native) vkUnmapMemory(device, memory);
        if (base) ::munmap(base, bytes);
        if (fd >= 0) ::close(fd);
    }

    VkResult create(VkDevice owner, VkDeviceMemory allocation, u64 offset, u64 size, bool coherent) {
        device = owner;
        memory = allocation;
        begin = offset;
        end = offset + size;
        const u64 prefix = offset % kMapAlignment;
        if (size > kMaxMemoryMapBytes - prefix) return VK_ERROR_MEMORY_MAP_FAILED;
        bytes = (prefix + size + kMapAlignment - 1) & ~u64(kMapAlignment - 1);
        fd = static_cast<int>(syscall(SYS_memfd_create, "pntvk-map", MFD_CLOEXEC));
        if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(bytes)) != 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
        void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED) return VK_ERROR_OUT_OF_HOST_MEMORY;
        base = static_cast<u8*>(p);
        guest = base + prefix;
        if (coherent) {
            baseline.reset(new (std::nothrow) u8[size]);
            if (!baseline) return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        // Map the full allocation on the native side. Flush/invalidate ranges
        // may extend past the guest mapping to reach a whole native cache atom.
        void* ptr = nullptr;
        const VkResult rc = vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &ptr);
        if (rc != VK_SUCCESS) return rc;
        if (!ptr) return VK_ERROR_MEMORY_MAP_FAILED;
        native = static_cast<u8*>(ptr) + offset;
        return VK_SUCCESS;
    }

    void readback(u64 first, u64 last) {
        first = std::max(first, begin);
        last = std::min(last, end);
        if (first >= last) return;
        const u64 at = first - begin;
        std::memcpy(guest + at, native + at, last - first);
        if (baseline) std::memcpy(baseline.get() + at, guest + at, last - first);
    }

    // Compare only submitted source intervals, in bounded chunks. Never
    // touch native bytes in an interval still awaiting a GPU completion.
    void upload(u64 first, u64 last) {
        first = std::max(first, begin);
        last = std::min(last, end);
        if (first >= last) return;
        u64 at = first - begin;
        if (!baseline) {
            std::memcpy(native + at, guest + at, last - first);
            return;
        }
        while (at < last - begin) {
            const size_t size = std::min<u64>(last - begin - at, kMapAlignment - at % kMapAlignment);
            auto* saved = baseline.get() + at;
            if (std::memcmp(guest + at, saved, size)) {
                std::memcpy(saved, guest + at, size);
                std::memcpy(native + at, saved, size);
            }
            at += size;
        }
    }
};

struct MemoryState {
    u64 dedicated_buffer = 0, dedicated_image = 0;
    u32 type_index = 0;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 size = 0, atom = 1;
    VkMemoryPropertyFlags properties = 0;
    std::unique_ptr<MappedShadow> view;

    bool coherent() const {
        constexpr auto mask = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        return (properties & mask) == mask;
    }

    // CmdPresentCopy already supplies the TRANSFER_WRITE -> HOST_READ
    // dependency. Only invalidate after queue completion. The private
    // staging allocation is mapped in full, including any tail padding,
    // so the range covers the last non-coherent atom even on odd widths.
    bool invalidate_present() const {
        if (coherent()) return true;
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = memory;
        range.size = VK_WHOLE_SIZE;
        return vkInvalidateMappedMemoryRanges(device, 1, &range) == VK_SUCCESS;
    }

    MemorySlice slice(u64 handle, u64 offset, u64 count) const {
        return coherent() ? MemorySlice{handle, 0, size}.sub(offset, count) : MemorySlice{};
    }

    // A later write supersedes only its intersecting part of an earlier
    // write. A fence must never expose a newer, still in-flight destination.
    struct Pending { u64 end, serial; };
    std::map<u64, Pending> pending;

    void split(u64 at) {
        auto it = pending.upper_bound(at);
        if (it == pending.begin()) return;
        --it;
        if (it->first < at && at < it->second.end) {
            pending.emplace(at, it->second);
            it->second.end = at;
        }
    }

    void submitted(u64 first, u64 last, u64 serial) {
        split(first);
        split(last);
        pending.erase(pending.lower_bound(first), pending.lower_bound(last));
        pending.emplace(first, Pending{last, serial});
    }

    void completed(u64 serial) {
        for (auto it = pending.begin(); it != pending.end();) {
            if (it->second.serial > serial) {
                ++it;
                continue;
            }
            if (view) view->readback(it->first, it->second.end);
            it = pending.erase(it);
        }
    }

    template<class F>
    void available(u64 first, u64 last, F fn) const {
        auto it = pending.lower_bound(first);
        if (it != pending.begin()) --it;
        for (; it != pending.end() && first < last && it->first < last; ++it) {
            if (it->second.end <= first) continue;
            if (first < it->first) fn(first, it->first);
            first = std::max(first, it->second.end);
        }
        if (first < last) fn(first, last);
    }

    void upload(u64 first, u64 last) {
        if (!view) return;
        available(first, last, [&](u64 a, u64 b) { view->upload(a, b); });
    }

    // Keep one range per indirect draw batch. The caller may interleave
    // unrelated data or GPU output between two consecutive argument blocks.
    void upload_strided(u64 first, u64 last, u32 unit, u32 stride) {
        if (!view || first >= view->end || view->begin >= last) return;
        available(std::max(first, view->begin), std::min(last, view->end), [&](u64 a, u64 b) {
            u64 pos = first + (a - first) / stride * stride;
            if (pos + unit <= a) pos += stride;
            for (; pos < b; pos += stride)
                view->upload(std::max(a, pos), std::min(b, pos + unit));
        });
    }

    VkResult begin_map(u64 offset, u64 count) {
        if (view || !(properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) || offset >= size || !count)
            return VK_ERROR_MEMORY_MAP_FAILED;
        if (count == VK_WHOLE_SIZE) count = size - offset;
        if (count > size - offset) return VK_ERROR_MEMORY_MAP_FAILED;
        auto next = std::make_unique<MappedShadow>();
        auto rc = next->create(device, memory, offset, count, coherent());
        if (rc != VK_SUCCESS) return rc;
        if (coherent()) {
            if (!pending.empty()) std::memset(next->baseline.get(), 0, count);
            available(offset, offset + count, [&](u64 a, u64 b) { next->readback(a, b); });
        } else {
            // Host writes from an earlier map are still present. Device writes
            // require an explicit vkInvalidateMappedMemoryRanges from the guest.
            next->readback(offset, offset + count);
        }
        view = std::move(next);
        return VK_SUCCESS;
    }

    VkResult synchronize(u64 offset, u64 count, bool flush) {
        if (!view || offset < view->begin || offset >= view->end || !count) return VK_ERROR_MEMORY_MAP_FAILED;
        if (count == VK_WHOLE_SIZE) count = view->end - offset;
        if (count > view->end - offset) return VK_ERROR_MEMORY_MAP_FAILED;
        const u64 end = offset + count;
        if (flush) upload(offset, end);
        // Coherent readback is already performed at GPU completion. An
        // explicit invalidate must not erase later writes in the CPU view.
        if (coherent()) return VK_SUCCESS;
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = memory;
        range.offset = offset - offset % atom;
        const u64 padding = end % atom ? std::min(atom - end % atom, size - end) : 0;
        range.size = end + padding - range.offset;
        if (flush) return vkFlushMappedMemoryRanges(device, 1, &range);
        auto rc = vkInvalidateMappedMemoryRanges(device, 1, &range);
        if (rc == VK_SUCCESS) view->readback(offset, end);
        return rc;
    }
};

struct SubmissionState {
    u64 serial = 0, completed = 0;
    std::unordered_set<u64> pending;

    void finish(HandleTable<MemoryState>& memories, u64 target) {
        if (target <= completed) return;
        completed = target;
        for (auto it = pending.begin(); it != pending.end();) {
            auto memory = memories.get(*it);
            if (memory) memory->completed(target);
            if (!memory || memory->pending.empty()) it = pending.erase(it);
            else ++it;
        }
    }
};
