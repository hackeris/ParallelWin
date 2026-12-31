// Image-format lists are native in 1.2 and available on some 1.1 devices.
// The guest has its own Win32 swapchain and never requests a platform WSI
// extension from the native device.
struct ImageFormatApi {
    PFN_vkGetPhysicalDeviceImageFormatProperties2 query = nullptr;
    bool khr = false;

    bool load(VkInstance instance, u32 version, bool has_extension) {
        if (version < VK_API_VERSION_1_1) return false;
        khr = version < VK_API_VERSION_1_2;
        if (khr && !has_extension) return false;
        query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
            vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceImageFormatProperties2"));
        return query != nullptr;
    }
};

struct ImageFormatList {
    VkImageFormatListCreateInfo info{};
    VkFormat native[kLastImageFormat];

    static bool compatible(VkFormat base, VkFormat view, VkImageCreateFlags flags) {
        if (base == view) return true;
        if (const auto size = texel_bytes(base)) return size == texel_bytes(view);
        const auto block = compressed_block(base);
        if (!block.bytes) return false;
        constexpr u32 first = VK_FORMAT_BC1_RGB_UNORM_BLOCK;
        if (u32(view) == first + ((u32(base) - first) ^ 1u)) return true;
        return (flags & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT) && texel_bytes(view) == block.bytes;
    }

    bool decode(u32 extensions, u32 base, VkImageCreateFlags flags, const ViewFormats& views) {
        static_assert(kLastImageFormat == VK_FORMAT_ASTC_12x12_SRGB_BLOCK);
        static_assert(kImageCreateMutableFormat == VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
        if (!views.any()) return true;
        if (!(extensions & kImageFormatList) || !base || base > kLastImageFormat ||
            (views.words[kLastImageFormat / 32] >> (kLastImageFormat % 32))) return false;
        info.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        info.pViewFormats = native;
        for (u32 f = 1; f <= kLastImageFormat; ++f) {
            if (!views.has(f)) continue;
            if (!compatible(VkFormat(base), VkFormat(f), flags)) return false;
            native[info.viewFormatCount++] = VkFormat(f);
        }
        return info.viewFormatCount <= 1 || (flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    }

    VkResult properties(const ImageFormatApi& api, VkPhysicalDevice pd, const FormatQuery& req,
                        VkImageFormatProperties& out) const {
        if (!info.viewFormatCount)
            return vkGetPhysicalDeviceImageFormatProperties(pd, VkFormat(req.format), VkImageType(req.type),
                                                            VkImageTiling(req.tiling), req.usage, req.flags, &out);
        if (!api.query) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        VkPhysicalDeviceImageFormatInfo2 input{};
        input.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
        input.pNext = &info;
        input.format = VkFormat(req.format);
        input.type = VkImageType(req.type);
        input.tiling = VkImageTiling(req.tiling);
        input.usage = req.usage;
        input.flags = req.flags;
        VkImageFormatProperties2 result{};
        result.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        const auto rc = api.query(pd, &input, &result);
        if (rc == VK_SUCCESS) out = result.imageFormatProperties;
        return rc;
    }
};
