// The guest exposes only KHR names at API 1.0. Never infer the availability
// of their native implementation solely from the loader's version.
struct MemoryApi {
    PFN_vkGetBufferMemoryRequirements2 buffer = nullptr;
    PFN_vkGetImageMemoryRequirements2 image = nullptr;
    PFN_vkBindBufferMemory2 bind_buffer = nullptr;
    PFN_vkBindImageMemory2 bind_image = nullptr;
    bool dedicated = false;

    bool load(VkDevice device, u32 extensions) {
        if (extensions & kBindMemory2) {
            bind_buffer = reinterpret_cast<PFN_vkBindBufferMemory2>(vkGetDeviceProcAddr(device, "vkBindBufferMemory2"));
            bind_image = reinterpret_cast<PFN_vkBindImageMemory2>(vkGetDeviceProcAddr(device, "vkBindImageMemory2"));
            if (!bind_buffer || !bind_image) return false;
        }
        dedicated = (extensions & kDedicatedAllocation) != 0;
        if (!(extensions & kMemoryRequirements2)) return !dedicated;
        buffer = reinterpret_cast<PFN_vkGetBufferMemoryRequirements2>(
            vkGetDeviceProcAddr(device, "vkGetBufferMemoryRequirements2"));
        image = reinterpret_cast<PFN_vkGetImageMemoryRequirements2>(
            vkGetDeviceProcAddr(device, "vkGetImageMemoryRequirements2"));
        return buffer && image;
    }
};

// The image and buffer paths have identical binding rules for the supported
// resource types. No sparse, imported, disjoint or aliasable dedicated memory
// is advertised. Keep the native query with the resource, never the guest ID.
struct ResourceMemory {
    MemoryRequirementsPayload value{};
    bool bound = false;

    const MemoryRequirementsPayload& get(const MemoryApi& api, VkDevice device,
                                         VkBuffer buffer, VkImage image) {
        if (value.size) return value;
        VkMemoryDedicatedRequirements dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
        VkMemoryRequirements2 out{};
        out.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
        if (api.dedicated) out.pNext = &dedicated;
        if (buffer) {
            if (api.buffer) {
                VkBufferMemoryRequirementsInfo2 info{};
                info.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
                info.buffer = buffer;
                api.buffer(device, &info, &out);
            } else vkGetBufferMemoryRequirements(device, buffer, &out.memoryRequirements);
        } else {
            if (api.image) {
                VkImageMemoryRequirementsInfo2 info{};
                info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
                info.image = image;
                api.image(device, &info, &out);
            } else vkGetImageMemoryRequirements(device, image, &out.memoryRequirements);
        }
        const auto& mr = out.memoryRequirements;
        value = {mr.size, mr.alignment, mr.memoryTypeBits,
                 (dedicated.prefersDedicatedAllocation ? kPrefersDedicated : 0u) |
                 (dedicated.requiresDedicatedAllocation ? kRequiresDedicated : 0u)};
        return value;
    }

    bool fits(u64 size, u32 type, u64 offset) const {
        return value.size && value.alignment && offset <= size && value.size <= size - offset &&
               !(offset % value.alignment) && type < 32 && (value.memory_type_bits & (1u << type));
    }

    bool can_bind(const MemoryState& memory, u64 buffer, u64 image, u64 offset) const {
        if (bound || !fits(memory.size, memory.type_index, offset)) return false;
        if (!memory.dedicated_buffer && !memory.dedicated_image) return !(value.dedicated & kRequiresDedicated);
        return !offset && memory.dedicated_buffer == buffer && memory.dedicated_image == image;
    }
};
