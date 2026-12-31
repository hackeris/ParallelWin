// Control packets for driver objects contain the fixed header followed by
// copied arrays. Reject oversized input before dereferencing any array.
struct ObjectQuery {
    std::vector<uint8_t> bytes;
    VkResult status = VK_SUCCESS;

    void append_bytes(const void* src, uint64_t count) {
        if (status != VK_SUCCESS || !count) return;
        if (count > pntvk::kMaxQueryBytes - bytes.size()) {
            status = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        if (!src) {
            status = VK_ERROR_INITIALIZATION_FAILED;
            return;
        }
        const size_t at = bytes.size();
        bytes.resize(at + static_cast<size_t>(count));
        std::memcpy(bytes.data() + at, src, static_cast<size_t>(count));
    }

    template<class T>
    void append(const T& item) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        append_bytes(&item, sizeof(T));
    }

    VkResult send(pntvk::Op op, void* out, uint32_t size) {
        if (status != VK_SUCCESS) return status;
        auto* c = get_client();
        uint32_t written = 0;
        if (!c || c->is_lost()) return VK_ERROR_DEVICE_LOST;
        if (!c->query(op, bytes.data(), static_cast<uint32_t>(bytes.size()), out, size, &written) || written != size)
            return c->is_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_INITIALIZATION_FAILED;
        return VK_SUCCESS;
    }

    VkResult create(pntvk::Op op, uint64_t* out) {
        if (!out) return VK_ERROR_INITIALIZATION_FAILED;
        *out = 0;
        const VkResult result = send(op, out, sizeof(*out));
        return result == VK_SUCCESS && !*out ? VK_ERROR_INITIALIZATION_FAILED : result;
    }
};
