// Private GPU-to-win32k transfer target. The application still sees only
// ordinary VkSwapchainKHR images. The cached native BLOB and its dedicated
// allocation live as long as the swapchain's private transfer buffer.
struct NativePresentSupport {
#ifdef __OHOS__
    PFN_vkGetNativeBufferPropertiesOHOS properties = nullptr;
#endif

    void load(VkDevice dev) {
#ifdef __OHOS__
        properties = reinterpret_cast<PFN_vkGetNativeBufferPropertiesOHOS>(
            vkGetDeviceProcAddr(dev, "vkGetNativeBufferPropertiesOHOS"));
#else
        (void)dev;
#endif
    }
};

struct NativePresentBuffer {
    VkDevice device = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u32 width = 0, height = 0;
    int fd = -1;
#ifdef __OHOS__
    OH_NativeBuffer* native = nullptr;
#endif

    NativePresentBuffer() = default;
    NativePresentBuffer(const NativePresentBuffer&) = delete;
    NativePresentBuffer& operator=(const NativePresentBuffer&) = delete;
    ~NativePresentBuffer() {
        if (fd >= 0) close(fd);
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
#ifdef __OHOS__
        if (native) OH_NativeBuffer_Unreference(native);
#endif
    }

    bool create(const NativePresentSupport& support, VkDevice dev, const VkPhysicalDeviceMemoryProperties& types,
                const CreatePresentBufferReq& req) {
#ifdef __OHOS__
        if (!support.properties) return false;
        device = dev;
        width = req.width;
        height = req.height;
        const u64 bytes = u64(width) * height * 4;
        VkExternalMemoryBufferCreateInfo external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
        external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
        VkBufferCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        ci.pNext = &external;
        ci.size = bytes;
        ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkBuffer b{};
        if (vkCreateBuffer(dev, &ci, nullptr, &b) != VK_SUCCESS) return false;
        buffer = b;
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(dev, buffer, &requirements);
        if (requirements.size < bytes || requirements.size > INT32_MAX) return false;
        OH_NativeBuffer_Config config{};
        config.width = i32(requirements.size);
        config.height = 1;
        config.format = NATIVEBUFFER_PIXEL_FMT_BLOB;
        config.usage = NATIVEBUFFER_USAGE_MEM_DMA | NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_HW_RENDER |
                       NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE |
                       NATIVEBUFFER_USAGE_MEM_MMZ_CACHE | NATIVEBUFFER_USAGE_CPU_READ_OFTEN;
        native = OH_NativeBuffer_Alloc(&config);
        if (!native) return false;
        VkNativeBufferPropertiesOHOS properties{};
        properties.sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS;
        if (support.properties(dev, native, &properties) != VK_SUCCESS ||
            properties.allocationSize < requirements.size) return false;
        const u32 compatible = requirements.memoryTypeBits & properties.memoryTypeBits;
        u32 type = UINT32_MAX;
        for (u32 i = 0; i < types.memoryTypeCount; ++i) {
            const auto flags = types.memoryTypes[i].propertyFlags;
            if (!(compatible & (1u << i)) ||
                (flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) continue;
            if (type == UINT32_MAX) type = i;
            if (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) {
                type = i;
                break;
            }
        }
        if (type == UINT32_MAX) return false;
        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.buffer = buffer;
        VkImportNativeBufferInfoOHOS imported{};
        imported.sType = VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS;
        imported.pNext = &dedicated;
        imported.buffer = native;
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.pNext = &imported;
        ai.allocationSize = properties.allocationSize;
        ai.memoryTypeIndex = type;
        VkDeviceMemory m{};
        if (vkAllocateMemory(dev, &ai, nullptr, &m) != VK_SUCCESS) return false;
        memory = m;
        if (vkBindBufferMemory(dev, buffer, memory, 0) != VK_SUCCESS) return false;
        auto* window = OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(native);
        if (!window) return false;
        const BufferHandle* handle = OH_NativeWindow_GetBufferHandleFromNative(window);
        if (handle && handle->fd >= 0 && handle->size > 0 && u64(handle->size) >= bytes)
            fd = fcntl(handle->fd, F_DUPFD_CLOEXEC, 0);
        OH_NativeWindow_DestroyNativeWindowBuffer(window);
        return fd >= 0;
#else
        (void)support;
        (void)dev;
        (void)types;
        (void)req;
        return false;
#endif
    }
};
