// Scalar and batch calls share validation and state updates. A packet carries
// at most kMaxBindings records. Only the native call needs contiguous Vk infos.
template<class Resource>
VkResult bind_memory_packet(LogicalDeviceState& dev, u64 device, const u8* in, u32 count,
                            HandleTable<Resource>& resources, HandleTable<MemoryState>& memories) {
    constexpr bool image = std::is_same_v<Resource, ImageState>;
    using Info = std::conditional_t<image, VkBindImageMemoryInfo, VkBindBufferMemoryInfo>;
    const auto& api = dev.memory_api;
    if (count > 1 && !api.bind_buffer) return VK_ERROR_EXTENSION_NOT_PRESENT;
    struct Target {
        std::shared_ptr<Resource> object;
        MemorySlice range;
        u64 memory;
    };
    Target targets[8];
    Info entries[8];
    std::unique_ptr<Target[]> many;
    std::unique_ptr<Info[]> infos;
    if (count > 8) {
        many.reset(new (std::nothrow) Target[count]);
        infos.reset(new (std::nothrow) Info[count]);
        if (!many || !infos) return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    auto* selected = many ? many.get() : targets;
    auto* native = infos ? infos.get() : entries;

    // The daemon runs one query at a time. Reserve targets during preflight
    // to detect duplicates without a second handle lookup or a hash table.
    u32 prepared = 0;
    auto invalid = [&] {
        for (u32 i = 0; i < prepared; ++i) selected[i].object->requirements.bound = false;
        return VK_ERROR_INITIALIZATION_FAILED;
    };
    for (u32 i = 0; i < count; ++i) {
        BindMemoryReq req{};
        std::memcpy(&req, in + i * sizeof(req), sizeof(req));
        auto object = resources.get(req.resource);
        auto memory = memories.get(req.memory);
        if (!object || !memory || object->owner_device != req.device || memory->owner_device != req.device ||
            req.device != device) return invalid();
        auto& entry = native[i];
        entry = {};
        entry.memory = memory->memory;
        entry.memoryOffset = req.offset;
        auto& requirements = object->requirements;
        if constexpr (image) {
            entry.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
            entry.image = object->image;
            requirements.get(api, dev.device, VK_NULL_HANDLE, object->image);
        } else {
            if (object->native || (object->addressable && !dev.get_address)) return invalid();
            entry.sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO;
            entry.buffer = object->buffer;
            requirements.get(api, dev.device, object->buffer, VK_NULL_HANDLE);
        }
        if (!requirements.can_bind(*memory, image ? 0 : req.resource, image ? req.resource : 0, req.offset))
            return invalid();

        auto& target = selected[i];
        if constexpr (image) {
            if (object->linear && memory->coherent()) target.range = memory->slice(req.memory, req.offset, requirements.value.size);
        } else target.range = memory->slice(req.memory, req.offset, object->size);
        target.memory = req.memory;
        target.object = std::move(object);
        requirements.bound = true;
        ++prepared;
    }
    VkResult rc;
    if constexpr (image) {
        rc = api.bind_image ? api.bind_image(dev.device, count, native) :
             vkBindImageMemory(dev.device, native->image, native->memory, native->memoryOffset);
    } else {
        rc = api.bind_buffer ? api.bind_buffer(dev.device, count, native) :
             vkBindBufferMemory(dev.device, native->buffer, native->memory, native->memoryOffset);
    }
    if (rc != VK_SUCCESS) {
        // If a native batch failed, its objects have indeterminate bindings.
        // They can only be destroyed. A failed single bind can be retried.
        if (count == 1) selected->object->requirements.bound = false;
        return rc;
    }
    for (u32 i = 0; i < count; ++i) {
        auto& object = *selected[i].object;
        object.range = selected[i].range;
        if constexpr (!image) {
            object.bound_at_zero = native[i].memoryOffset ? 0 : selected[i].memory;
            if (object.addressable) {
                VkBufferDeviceAddressInfo address{};
                address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
                address.buffer = object.buffer;
                object.argument_address = dev.get_address(dev.device, &address);
                if (!object.argument_address) return VK_ERROR_DEVICE_LOST;
            }
        }
    }
    return VK_SUCCESS;
}
