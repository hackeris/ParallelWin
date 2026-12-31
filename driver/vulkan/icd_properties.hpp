// VK_KHR_get_physical_device_properties2. Keep the caller's sType, pNext
// and unrecognized output structures intact. The base values always come
// from the same filtered device as the original Vulkan 1.0 queries.
struct VkPhysicalDeviceFeatures2Abi {
    uint32_t sType;
    void* pNext;
    VkPhysicalDeviceFeatures features;
};
struct VkPhysicalDeviceProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkPhysicalDeviceProperties properties;
};
struct VkFormatProperties2Abi {
    uint32_t sType;
    void* pNext;
    pntvk::FormatProperties formatProperties;
};
struct VkPhysicalDeviceImageFormatInfo2Abi {
    uint32_t sType;
    const void* pNext;
    uint32_t format, type, tiling, usage, flags;
};
struct VkImageFormatProperties2Abi {
    uint32_t sType;
    void* pNext;
    pntvk::ImageFormatProperties imageFormatProperties;
};
struct VkQueueFamilyProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkQueueFamilyProperties queueFamilyProperties;
};
struct VkPhysicalDeviceMemoryProperties2Abi {
    uint32_t sType;
    void* pNext;
    VkPhysicalDeviceMemoryProperties memoryProperties;
};

struct VkPhysicalDeviceMultiviewFeaturesAbi {
    uint32_t sType;
    void* pNext;
    VkBool32 multiview, multiviewGeometryShader, multiviewTessellationShader;
};
struct VkPhysicalDeviceMultiviewPropertiesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t maxMultiviewViewCount, maxMultiviewInstanceIndex;
};
constexpr uint32_t kMultiviewFeatures = 1000053001, kMultiviewProperties = 1000053002;

struct VkPhysicalDeviceMaintenance3PropertiesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t maxPerSetDescriptors;
    VkDeviceSize maxMemoryAllocationSize;
};
constexpr uint32_t kMaintenance3Properties = 1000168000;
struct VkPhysicalDevicePointClippingPropertiesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t pointClippingBehavior;
};
constexpr uint32_t kPointClipping = 1000117000, kInputAspects = 1000117001, kViewUsage = 1000117002;

struct VkDeviceGroupDeviceCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t physicalDeviceCount;
    const VkPhysicalDevice* pPhysicalDevices;
};

namespace feature_chain {
constexpr uint32_t loader_device = 48, features2 = 1000059000;
constexpr uint32_t shader_draw_parameters = 1000063000, descriptor_indexing = 1000161001;
constexpr uint32_t subgroup_properties = 1000094000;
constexpr uint32_t protected_features = 1000145001, protected_properties = 1000145002;
constexpr uint32_t ycbcr_features = 1000156004, ycbcr_image_properties = 1000156005;

// Apps can query unsupported extension flags, then
// reuse the same zeroed feature chain when creating a device. Neither a
// disabled feature nor a loader record is a request to enable an extension.
size_t disabled_bytes(uint32_t type) {
    switch (type) {
    case protected_features:
    case ycbcr_features: return sizeof(VkBool32);
    case descriptor_indexing: return 20 * sizeof(VkBool32);
    default: return 0;
    }
}

// Each of these KHR structures has the usual sType/pNext header
// followed by contiguous VkBool32 fields. Read and write only those
// fields, leaving padding, pNext and any unknown output records intact.
uint32_t shader_group(uint32_t type) {
    switch (type) {
    case 1000083000: return pntvk::shader_types::storage16;
    case 1000177000: return pntvk::shader_types::storage8;
    case 1000082000: return pntvk::shader_types::arithmetic;
    case 1000120000: return pntvk::shader_types::pointers;
    default: return 0;
    }
}

bool requested(const VkDeviceCreateInfoAbi& ci, const InstanceObject* instance, VkPhysicalDevice pd,
               pntvk::CreateDeviceReq& req) {
    auto* core = ci.pEnabledFeatures;
    for (auto* node = static_cast<const Header*>(ci.pNext); node; node = static_cast<const Header*>(node->pNext)) {
        if (node->sType == loader_device) continue;
        if (node->sType == 1000070001) {  // VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO
            const auto& group = *reinterpret_cast<const VkDeviceGroupDeviceCreateInfoAbi*>(node);
            if (!instance || !instance->group_creation) return false;
            // Zero means the physicalDevice argument alone. No extra host
            // state is required for the equivalent explicit singleton.
            if (group.physicalDeviceCount &&
                (group.physicalDeviceCount != 1 || !group.pPhysicalDevices || group.pPhysicalDevices[0] != pd))
                return false;
            continue;
        }
        if (node->sType == features2) {
            if (!instance || !instance->properties2 || core) return false;
            core = &reinterpret_cast<const VkPhysicalDeviceFeatures2Abi*>(node)->features;
            continue;
        }
        if (node->sType == shader_draw_parameters) {
            // Vulkan 1.0 enables this capability by extension name alone.
            // Core 1.1 requires an explicit feature request. Do not reserve
            // push constants or rewrite shaders on devices that opt out.
            VkBool32 field;
            std::memcpy(&field, reinterpret_cast<const uint8_t*>(node) + sizeof(Header), sizeof(field));
            if (field > 1) return false;
            if (field && !(req.extensions & pntvk::kShaderDrawParameters)) {
                const auto* gpu = static_cast<const PhysicalObject*>(pd);
                if (!core11_enabled(gpu) || !(gpu->extensions & pntvk::kShaderDrawParameters)) return false;
                req.extensions |= pntvk::kShaderDrawParameters;
            }
            continue;
        }
        if (node->sType == kMultiviewFeatures) {
            const auto* f = reinterpret_cast<const VkPhysicalDeviceMultiviewFeaturesAbi*>(node);
            if (f->multiview > 1 || f->multiviewGeometryShader || f->multiviewTessellationShader ||
                (f->multiview && !(req.extensions & pntvk::kMultiview))) return false;
            req.multiview = f->multiview;
            continue;
        }
        const auto* flags = reinterpret_cast<const uint8_t*>(node) + sizeof(Header);
        if (auto group = shader_group(node->sType)) {
            for (; group; group &= group - 1, flags += sizeof(VkBool32)) {
                VkBool32 value;
                std::memcpy(&value, flags, sizeof(value));
                if (value > 1) return false;
                if (value) req.shader_features |= group & -group;
            }
            continue;
        }
        const auto bytes = disabled_bytes(node->sType);
        if (!bytes || std::any_of(flags, flags + bytes, [](uint8_t v) { return v != 0; })) return false;
    }
    if (!pntvk::shader_types::valid_features(req.shader_features) ||
        (req.shader_features & ~pntvk::shader_types::enabled_groups(req.extensions))) return false;
    if (core) std::memcpy(&req.features, core, sizeof(req.features));
    return true;
}
}  // namespace feature_chain

void VKAPI_CALL pnt_vkGetPhysicalDeviceFeatures2KHR(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2Abi* out) {
    if (!out) return;
    pnt_vkGetPhysicalDeviceFeatures(pd, &out->features);
    using namespace feature_chain;
    for (auto* node = static_cast<Header*>(out->pNext); node; node = static_cast<Header*>(node->pNext)) {
        auto* flags = reinterpret_cast<uint8_t*>(node) + sizeof(Header);
        if (node->sType == shader_draw_parameters) {
            VkBool32 field = pd && (static_cast<const PhysicalObject*>(pd)->extensions & pntvk::kShaderDrawParameters);
            std::memcpy(flags, &field, sizeof(field));
        } else if (node->sType == kMultiviewFeatures) {
            auto* f = reinterpret_cast<VkPhysicalDeviceMultiviewFeaturesAbi*>(node);
            f->multiview = pd && (static_cast<const PhysicalObject*>(pd)->extensions & pntvk::kMultiview);
            f->multiviewGeometryShader = f->multiviewTessellationShader = 0;
        } else if (auto group = shader_group(node->sType)) {
            const auto* gpu = static_cast<const PhysicalObject*>(pd);
            const auto available = gpu ? gpu->shader_features & pntvk::shader_types::enabled_groups(gpu->extensions) : 0;
            for (; group; group &= group - 1, flags += sizeof(VkBool32)) {
                const VkBool32 value = (available & (group & -group)) != 0;
                std::memcpy(flags, &value, sizeof(value));
            }
        } else if (auto bytes = disabled_bytes(node->sType)) {
            if ((node->sType == protected_features || node->sType == ycbcr_features) &&
                !core11_enabled(static_cast<const PhysicalObject*>(pd))) continue;
            std::memset(flags, 0, bytes);
        }
    }
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceProperties2KHR(VkPhysicalDevice pd, VkPhysicalDeviceProperties2Abi* out) {
    if (!out) return;
    pnt_vkGetPhysicalDeviceProperties(pd, &out->properties);
    auto* physical = static_cast<const PhysicalObject*>(pd);
    if (!physical) return;
    using feature_chain::Header;
    for (auto* node = static_cast<Header*>(out->pNext); node; node = static_cast<Header*>(node->pNext)) {
        const auto* instance = static_cast<const InstanceObject*>(physical->instance);
        const bool core11 = core11_enabled(physical);
        if (node->sType == feature_chain::subgroup_properties && core11) {
            // The subgroup payload is four consecutive u32 fields in Vulkan
            // order. Copy just those fields, preserving the output chain.
            std::memcpy(reinterpret_cast<uint8_t*>(node) + sizeof(Header),
                        &physical->subgroups, sizeof(physical->subgroups));
        }
        if (node->sType == feature_chain::protected_properties && core11)
            std::memset(reinterpret_cast<uint8_t*>(node) + sizeof(Header), 0, sizeof(VkBool32));
        if (node->sType == kIdProperties && (core11 || instance->external_caps)) {
            auto& id = *reinterpret_cast<VkPhysicalDeviceIDPropertiesAbi*>(node);
            std::memcpy(id.deviceUUID, physical->ids.device, sizeof(id.deviceUUID));
            std::memcpy(id.driverUUID, physical->ids.driver, sizeof(id.driverUUID));
            // There is no established mapping to a Windows DXGI adapter.
            std::memset(id.deviceLUID, 0, sizeof(id.deviceLUID));
            id.deviceNodeMask = id.deviceLUIDValid = 0;
        }
        if (node->sType == 1000080000 && (physical->extensions & pntvk::kPushDescriptor)) {
            // VkPhysicalDevicePushDescriptorPropertiesKHR ends in a single
            // uint32_t. Leave the following ABI padding untouched.
            std::memcpy(reinterpret_cast<uint8_t*>(node) + sizeof(Header), &pntvk::kMaxPushDescriptors, sizeof(uint32_t));
        }
        if (node->sType == kMultiviewProperties && (physical->extensions & pntvk::kMultiview)) {
            auto* limits = reinterpret_cast<VkPhysicalDeviceMultiviewPropertiesAbi*>(node);
            limits->maxMultiviewViewCount = physical->multiview.views;
            limits->maxMultiviewInstanceIndex = physical->multiview.instance_index;
        }
        if (node->sType == kMaintenance3Properties && (physical->extensions & pntvk::kMaintenance3)) {
            auto* limits = reinterpret_cast<VkPhysicalDeviceMaintenance3PropertiesAbi*>(node);
            limits->maxPerSetDescriptors = physical->maintenance3.guaranteed_slots;
            limits->maxMemoryAllocationSize = physical->maintenance3.max_allocation;
        }
        if (node->sType == kPointClipping && (physical->extensions & pntvk::kMaintenance2))
            reinterpret_cast<VkPhysicalDevicePointClippingPropertiesAbi*>(node)->pointClippingBehavior =
                physical->point_clipping;
    }
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceFormatProperties2KHR(VkPhysicalDevice pd, uint32_t format,
                                                            VkFormatProperties2Abi* out) {
    if (out) pnt_vkGetPhysicalDeviceFormatProperties(pd, format, &out->formatProperties);
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceImageFormatProperties2KHR(VkPhysicalDevice pd,
        const VkPhysicalDeviceImageFormatInfo2Abi* info, VkImageFormatProperties2Abi* out) {
    if (!info || !out) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    // A zero handleType is exactly the ordinary image format query. The
    // external image properties output, if present, must then be ignored.
    const auto* external = find_input<VkPhysicalDeviceExternalImageFormatInfoAbi>(info->pNext, kExternalImageInfo);
    if (external && external->handleType) {
        out->imageFormatProperties = {};
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    auto rc = image_format_query(pd, info->format, info->type, info->tiling, info->usage, info->flags,
                                 info->pNext, &out->imageFormatProperties);
    if (rc == VK_SUCCESS && core11_enabled(static_cast<const PhysicalObject*>(pd))) {
        // All supported image formats have one plane. The count is valid
        // even if samplerYcbcrConversion itself is unsupported.
        using feature_chain::Header;
        for (auto* node = static_cast<Header*>(out->pNext); node; node = static_cast<Header*>(node->pNext)) {
            if (node->sType == feature_chain::ycbcr_image_properties) {
                uint32_t count = 1;
                std::memcpy(reinterpret_cast<uint8_t*>(node) + sizeof(Header), &count, sizeof(count));
            }
        }
    }
    return rc;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceQueueFamilyProperties2KHR(VkPhysicalDevice pd, uint32_t* count,
                                                                 VkQueueFamilyProperties2Abi* out) {
    if (!count) return;
    if (!out) return pnt_vkGetPhysicalDeviceQueueFamilyProperties(pd, count, nullptr);
    // The bridge exposes a single unified family.
    *count = std::min(*count, 1u);
    if (*count) pnt_vkGetPhysicalDeviceQueueFamilyProperties(pd, count, &out->queueFamilyProperties);
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties2Abi* out) {
    if (out) pnt_vkGetPhysicalDeviceMemoryProperties(pd, &out->memoryProperties);
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceSparseImageFormatProperties2KHR(VkPhysicalDevice, const void*,
                                                                       uint32_t* count, void*) {
    if (count) *count = 0;  // same non-sparse images as the original query
}
