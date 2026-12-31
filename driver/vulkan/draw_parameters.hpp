// The base-parameter correction is private to the Vulkan daemon. No host
// address or auxiliary Vulkan feature crosses the guest ABI.
#pragma once

#include <vulkan/vulkan.h>
#include "draw_parameter_shader.hpp"

namespace pntvk::draw_parameters {

struct Support {
    u32 offset = 0;
    bool khr = false;

    const char* function_name() const {
        return khr ? "vkGetBufferDeviceAddressKHR" : "vkGetBufferDeviceAddress";
    }

    bool probe(VkInstance instance, u32 api, VkPhysicalDevice pd, u32 bytes,
               PFN_vkGetPhysicalDeviceFeatures2 query, bool has_extension) {
        if (bytes < 128 + private_bytes) return false;
        khr = api < VK_API_VERSION_1_2;
        if (khr && !has_extension) return false;
        if (!vkGetInstanceProcAddr(instance, function_name())) return false;
        VkPhysicalDeviceBufferDeviceAddressFeatures address{};
        address.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
        VkPhysicalDeviceFeatures2 info{};
        info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        info.pNext = &address;
        query(pd, &info);
        if (!address.bufferDeviceAddress) return false;
        offset = (bytes - private_bytes) & ~15u;
        return true;
    }
};

struct Layout {
    u32 offset = 0, vertex_start = 0;

    // One push range per stage. Separate the vertex stage from shared
    // ranges, then extend only its range to cover the private tail.
    bool prepare(u32 reserve, std::vector<VkPushConstantRange>& ranges) {
        if (!reserve) return true;
        offset = vertex_start = reserve;
        for (auto& range : ranges) {
            if (!range.stageFlags || !range.size || range.offset >= reserve || range.size > reserve - range.offset)
                return false;
            if (!(range.stageFlags & VK_SHADER_STAGE_VERTEX_BIT)) continue;
            if (vertex_start != reserve) return false;
            vertex_start = range.offset;
            if (range.stageFlags == VK_SHADER_STAGE_ALL)
                range.stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;
            range.stageFlags &= ~VK_SHADER_STAGE_VERTEX_BIT;
        }
        std::erase_if(ranges, [](const auto& range) { return !range.stageFlags; });
        ranges.push_back({VK_SHADER_STAGE_VERTEX_BIT, vertex_start, reserve + private_bytes - vertex_start});
        return true;
    }

    bool guest_write(u32 start, u32 bytes, u32& stages) const {
        if (!offset) return true;
        if (start >= offset || bytes > offset - start) return false;
        if (stages == VK_SHADER_STAGE_ALL) stages = VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT;
        // Every stage covering the written bytes must be named. Guest
        // ranges after the old vertex range now overlap its extension.
        if (start >= vertex_start) stages |= VK_SHADER_STAGE_VERTEX_BIT;
        else if (start + bytes > vertex_start) return false;
        return true;
    }
};

struct Binding {
    VkPipelineLayout layout = VK_NULL_HANDLE;
    u32 offset = 0;
    bool direct = false;

    void push(VkCommandBuffer cmd, VkDeviceAddress address, u32 stride) {
        const u32 words[] = {u32(address), u32(address >> 32), u32(stride / sizeof(u32)), 0};
        static_assert(sizeof(words) == private_bytes);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, offset, sizeof(words), words);
        direct = !stride;
    }

    void direct_draw(VkCommandBuffer cmd) {
        if (layout && !direct) push(cmd, 0, 0);
    }

    // The caller already checked the complete strided range and offset.
    bool indirect_draw(VkCommandBuffer cmd, VkDeviceAddress buffer, u64 start, u32 stride, bool indexed) {
        if (!layout) return true;
        if (!buffer) return false;
        const u32 first = indexed ? offsetof(VkDrawIndexedIndirectCommand, vertexOffset)
                                  : offsetof(VkDrawIndirectCommand, firstVertex);
        push(cmd, buffer + start + first, stride);
        return true;
    }
};

// The indirect argument stream is now consumed by both draw-indirect
// and vertex-shader operations, including in event and subpass barriers.
inline u32 stages(u32 mask) {
    return (mask & VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) ? mask | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT : mask;
}
inline u32 access(u32 mask) {
    return (mask & VK_ACCESS_INDIRECT_COMMAND_READ_BIT) ? mask | VK_ACCESS_SHADER_READ_BIT : mask;
}
}  // namespace pntvk::draw_parameters
