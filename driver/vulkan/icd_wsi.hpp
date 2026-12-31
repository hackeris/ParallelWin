// Win32 presentation for the direct PocketNT ICD. The host sees only regular
// Vulkan images. win32k owns the HWND and composites the finished pixels.
// Included once inside icd_dll.cpp, alongside its self-contained Vulkan ABI.
namespace wsi {

using pntvk::u32;
using pntvk::u64;
using pntvk::Op;
using pntvk::IcdClient;
using pntvk::PresentSupport;
using pntvk::kPresentFormats;
using pntvk::kSurfaceLost;
using pntvk::kOutOfDate;

constexpr VkResult kWindowInUse = -1000000001, kNotReady = 1, kOutOfDeviceMemory = -2;
constexpr u32 kIdentity = 1, kOpaque = 1, kFifo = 2, kSrgbNonlinear = 0;
constexpr u32 kTransferSrc = 1, kTransferDst = 2;
constexpr u32 kLocal = 1;  // VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR
constexpr u32 kMinImages = 2, kMaxImages = 4;
constexpr VkExtensionProperties device_ext{"VK_KHR_swapchain", 70};

struct Extent { u32 width, height; };
struct Format { u32 format, colorSpace; };
struct Win32SurfaceCreateInfo {
    u32 sType;
    const void* pNext;
    u32 flags;
    HINSTANCE hinstance;
    HWND hwnd;
};
struct SurfaceCapabilities {
    u32 minImageCount, maxImageCount;
    Extent currentExtent, minImageExtent, maxImageExtent;
    u32 maxImageArrayLayers, supportedTransforms, currentTransform, supportedCompositeAlpha, supportedUsageFlags;
};
struct SwapchainCreateInfo {
    u32 sType;
    const void* pNext;
    u32 flags;
    u64 surface;
    u32 minImageCount, imageFormat, imageColorSpace;
    Extent imageExtent;
    u32 imageArrayLayers, imageUsage, imageSharingMode, queueFamilyIndexCount;
    const u32* pQueueFamilyIndices;
    u32 preTransform, compositeAlpha, presentMode, clipped;
    u64 oldSwapchain;
};
struct PresentInfo {
    u32 sType;
    const void* pNext;
    u32 waitSemaphoreCount;
    const u64* pWaitSemaphores;
    u32 swapchainCount;
    const u64* pSwapchains;
    const u32* pImageIndices;
    VkResult* pResults;
};
static_assert(sizeof(SurfaceCapabilities) == 52);
static_assert(sizeof(SwapchainCreateInfo) == (sizeof(void*) == 8 ? 104 : 88));
static_assert(sizeof(PresentInfo) == (sizeof(void*) == 8 ? 64 : 32));

template <class T>
VkResult enumerate(u32* count, T* out, const T* values, u32 total) {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    if (!out) {
        *count = total;
        return VK_SUCCESS;
    }
    *count = std::min<u32>(*count, total);
    std::copy_n(values, *count, out);
    return *count < total ? VK_INCOMPLETE : VK_SUCCESS;
}

bool support(VkPhysicalDevice pd, PresentSupport& caps) {
    if (!pd) return false;
    caps = static_cast<const PhysicalObject*>(pd)->support;
    return true;
}

struct Surface {
    VkInstance instance;
    u64 hwnd;

    VkResult extent(Extent& size) const {
        pntvk::Escape e{};
        e.op = pntvk::Escape::SurfaceExtent;
        e.p = hwnd;
        if (invoke_escape(e)) return kSurfaceLost;
        size = {e.a, e.b};
        return VK_SUCCESS;
    }

    VkResult check(Extent expected) const {
        Extent size{};
        if (extent(size) != VK_SUCCESS) return kSurfaceLost;
        return size.width == expected.width && size.height == expected.height ? VK_SUCCESS : kOutOfDate;
    }
};

pntvk::HandleTable<Surface> surfaces;

VkResult VKAPI_CALL create_surface(VkInstance instance, const Win32SurfaceCreateInfo* ci, const void*, u64* out) {
    if (!instance || !ci || !out || ci->flags) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    auto s = std::make_shared<Surface>(Surface{instance, reinterpret_cast<uintptr_t>(ci->hwnd)});
    Extent extent{};
    if (!s->hwnd || s->extent(extent) != VK_SUCCESS) return kSurfaceLost;
    *out = surfaces.insert(std::move(s));
    return VK_SUCCESS;
}

void VKAPI_CALL destroy_surface(VkInstance instance, u64 surface, const void*) {
    auto s = surfaces.get(surface);
    if (s && s->instance == instance) surfaces.erase(surface);
}

VkBool32 VKAPI_CALL win32_support(VkPhysicalDevice pd, u32 family) {
    PresentSupport caps{};
    return !family && support(pd, caps) && caps.formats;
}

VkResult describe(VkPhysicalDevice pd, u64 surface, Extent& extent, PresentSupport& caps) {
    auto s = surfaces.get(surface);
    if (!pd || !s || s->instance != static_cast<DispatchableObject*>(pd)->instance ||
        s->extent(extent) != VK_SUCCESS) return kSurfaceLost;
    return support(pd, caps) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

VkResult VKAPI_CALL surface_support(VkPhysicalDevice pd, u32 family, u64 surface, VkBool32* out) {
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    Extent size{};
    PresentSupport caps{};
    auto result = describe(pd, surface, size, caps);
    *out = !family && caps.formats;
    return result;
}

VkResult VKAPI_CALL capabilities(VkPhysicalDevice pd, u64 surface, SurfaceCapabilities* out) {
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    Extent size{};
    PresentSupport caps{};
    auto result = describe(pd, surface, size, caps);
    if (result != VK_SUCCESS) return result;
    if (!caps.formats || size.width > caps.max_width || size.height > caps.max_height) return kSurfaceLost;
    // Only native-size presentation. Minimized windows have a zero extent and
    // must wait for a nonempty client area before creating the next chain.
    *out = {kMinImages, kMaxImages, size, size, size, 1, kIdentity, kIdentity, kOpaque, caps.usage};
    return VK_SUCCESS;
}

VkResult VKAPI_CALL formats(VkPhysicalDevice pd, u64 surface, u32* count, Format* out) {
    Extent size{};
    PresentSupport caps{};
    auto result = describe(pd, surface, size, caps);
    if (result != VK_SUCCESS) return result;
    Format list[std::size(kPresentFormats)];
    u32 n = 0;
    for (u32 i = 0; i < std::size(kPresentFormats); ++i)
        if (caps.formats & (1u << i)) list[n++] = {kPresentFormats[i], kSrgbNonlinear};
    return enumerate(count, out, list, n);
}

VkResult VKAPI_CALL modes(VkPhysicalDevice pd, u64 surface, u32* count, u32* out) {
    Extent size{};
    PresentSupport caps{};
    auto result = describe(pd, surface, size, caps);
    if (result != VK_SUCCESS) return result;
    return enumerate(count, out, &kFifo, caps.formats ? 1 : 0);
}

struct Image {
    u64 image = 0, memory = 0, copy = 0;
    bool acquired = false;
};

struct Swapchain {
    std::shared_ptr<Surface> surface;
    u64 device = 0, pool = 0, buffer = 0, staging = 0;
    Extent size{};
    u32 format = 0, next = 0, image_flags = 0, usage = 0;
    pntvk::ViewFormats view_formats{};
    std::vector<Image> images;

    std::mutex mu;
    std::condition_variable changed;
    bool retired = false;

    // A native buffer is usable only after win32k has independently
    // mapped it. Any allocation, descriptor, or mapping failure falls back
    // before recording commands or touching the previous swapchain.
    bool shared_buffer(IcdClient& c) {
        const pntvk::CreatePresentBufferReq req{device, size.width, size.height};
        pntvk::CreatePresentBufferReply reply{};
        u32 written = 0;
        if (!c.query(Op::CreatePresentBuffer, &req, sizeof(req), &reply, sizeof(reply), &written) ||
            written != sizeof(reply) || !reply.buffer) return false;
        if (reply.mapped != 1 || reply.reserved) {
            c.destroy_buffer(device, reply.buffer);
            return false;
        }
        buffer = reply.buffer;
        return true;
    }

    // The FIFO owns one private transfer buffer. CPU reads touch every
    // pixel, so prefer cached memory even when an invalidate is necessary.
    // Swapchain images themselves remain device-local and unmapped.
    bool allocate(IcdClient& c, const DeviceObject& dev, const SwapchainCreateInfo& ci,
                  const pntvk::ViewFormats& views, bool mutable_format) {
        device = dev.remote_handle;
        size = ci.imageExtent;
        format = ci.imageFormat;
        usage = ci.imageUsage;
        view_formats = views;
        image_flags = mutable_format ? pntvk::kImageCreateMutableFormat | pntvk::kImageCreateExtendedUsage : 0;
        const bool aliasable = dev.aliases && (dev.extensions & pntvk::kBindMemory2);
        pntvk::MemoryPropertiesPayload props{};
        if (!c.get_physical_device_memory_properties(dev.physical, props)) return false;
        auto allocate_for = [&](const pntvk::MemoryRequirementsPayload& req, u32 required, u32 preferred,
                                u64 image, u64& out) {
            u32 index = UINT32_MAX;
            for (u32 i = 0; i < props.memory_type_count; ++i) {
                const u32 flags = props.memory_types[i].property_flags;
                if (!(req.memory_type_bits & (1u << i)) || (flags & required) != required) continue;
                if ((flags & preferred) == preferred) {
                    index = i;
                    break;
                }
                if (index == UINT32_MAX) index = i;
            }
            if (index == UINT32_MAX) return false;
            pntvk::AllocateMemoryReq alloc{device, req.size, index, 0, 0, 0};
            // A dedicated allocation cannot back a second image. There
            // are no external handles here, so "prefers" is only a hint.
            if (image && aliasable && (req.dedicated & pntvk::kRequiresDedicated)) return false;
            if (req.dedicated && (!image || !aliasable)) {
                alloc.dedicated_image = image;
                if (!image) alloc.dedicated_buffer = buffer;
            }
            pntvk::AllocateMemoryReply reply{};
            if (!c.allocate_memory(alloc, reply) || reply.result) return false;
            out = reply.memory;
            return true;
        };

        pntvk::MemoryRequirementsPayload req{};
        constexpr u32 device_local = 1, visible = 2, coherent = 4, cached = 8;
        if (!c.create_command_pool(device, 0, 0, pool)) return false;
        if (!shared_buffer(c)) {
            if (!c.create_buffer(device, u64(size.width) * size.height * 4, kTransferDst, 0, buffer) ||
                !c.get_buffer_memory_requirements(device, buffer, req) ||
                (!allocate_for(req, visible | cached, coherent, 0, staging) &&
                 !allocate_for(req, visible | coherent, 0, 0, staging)) ||
                !c.bind_memory(Op::BindBufferMemory, {device, buffer, staging, 0})) return false;
        }

        // Present reads the original format. Only application views vary.
        const u32 flags = image_flags | (aliasable ? pntvk::kImageCreateAlias : 0u);
        const pntvk::CreateImageReq create{device, 1, format, size.width, size.height, 1, 1, 1, 1, 0,
                                          ci.imageUsage | kTransferSrc, 0, 0, flags, 1};
        images.resize(ci.minImageCount);
        for (Image& im : images) {
            if (!c.create_image(create, views, im.image) || !c.get_image_memory_requirements(device, im.image, req) ||
                !allocate_for(req, 0, device_local, im.image, im.memory) ||
                !c.bind_memory(Op::BindImageMemory, {device, im.image, im.memory, 0}) ||
                !c.allocate_command_buffer(device, pool, 0, im.copy) || !c.begin_command_buffer(device, im.copy, 0))
                return false;
            pntvk::CmdCopyImageToBufferReq copy{};
            copy.device = device;
            copy.cmd = im.copy;
            copy.src_image = im.image;
            copy.dst_buffer = buffer;
            copy.src_layout = 6;  // VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
            copy.aspect_mask = copy.layer_count = copy.depth = 1;
            copy.width = size.width;
            copy.height = size.height;
            if (!c.query(Op::CmdPresentCopy, &copy, sizeof(copy), nullptr, 0) ||
                !c.end_command_buffer(device, im.copy)) return false;
        }
        return true;
    }

    void release(IcdClient& c) {
        if (pool) c.destroy_command_pool(device, pool);  // frees the private copy commands
        for (const Image& im : images) {
            if (im.image) c.destroy_image(device, im.image);
            if (im.memory) c.free_memory(device, im.memory);
        }
        if (buffer) c.destroy_buffer(device, buffer);
        if (staging) c.free_memory(device, staging);
    }
};

pntvk::HandleTable<Swapchain> chains;
std::mutex windows_mu;
std::unordered_map<u64, u64> active;  // one non-retired swapchain per HWND

VkResult VKAPI_CALL create_swapchain(VkInstance device, const SwapchainCreateInfo* ci, const void*, u64* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    auto* dev = static_cast<DeviceObject*>(device);
    if (!dev->support.formats) return VK_ERROR_EXTENSION_NOT_PRESENT;
    auto surface = surfaces.get(ci->surface);
    if (!surface || surface->instance != dev->instance) return kSurfaceLost;

    std::lock_guard registry(windows_mu);
    auto current = active.find(surface->hwnd);
    if (ci->oldSwapchain) {
        auto old = chains.get(ci->oldSwapchain);
        if (!old || old->device != dev->remote_handle || old->surface != surface ||
            current == active.end() || current->second != ci->oldSwapchain) return kOutOfDate;
        // Vulkan retires the old chain even when creation fails. An image
        // acquired before retirement may still be presented.
        std::lock_guard lk(old->mu);
        old->retired = true;
        old->changed.notify_all();
        active.erase(current);
    } else if (current != active.end()) {
        return kWindowInUse;
    }

    if (const auto* group = find_input<VkDeviceGroupSwapchainCreateInfoKHRAbi>(ci->pNext, single_device::kSwapchain))
        if (!single_device::enabled(dev) || group->modes != kLocal) return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto size = ci->imageExtent;
    if (auto rc = surface->check(size); rc != VK_SUCCESS) return rc;
    if (!size.width || !size.height || size.width > dev->support.max_width || size.height > dev->support.max_height)
        return kOutOfDate;
    bool available = false;
    for (u32 i = 0; i < std::size(kPresentFormats); ++i)
        if (ci->imageFormat == kPresentFormats[i] && (dev->support.formats & (1u << i))) available = true;
    constexpr u32 mutable_bit = 0x4;  // VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR
    const bool mutable_format = (ci->flags & mutable_bit) != 0;
    pntvk::ViewFormats views{};
    if (!available || (ci->flags & ~mutable_bit) ||
        (mutable_format && !(dev->extensions & pntvk::kMutableSwapchain)) ||
        !collect_view_formats(ci->pNext, dev->extensions, mutable_format, views) ||
        (mutable_format && !views.has(ci->imageFormat)) ||
        ci->minImageCount < kMinImages || ci->minImageCount > kMaxImages ||
        ci->imageColorSpace != kSrgbNonlinear || ci->imageArrayLayers != 1 || !ci->imageUsage || (ci->imageUsage & ~dev->support.usage) ||
        ci->imageSharingMode || ci->preTransform != kIdentity || ci->compositeAlpha != kOpaque || ci->presentMode != kFifo)
        return VK_ERROR_FEATURE_NOT_PRESENT;

    auto* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto chain = std::make_shared<Swapchain>();
    chain->surface = surface;
    if (!chain->allocate(*c, *dev, *ci, views, mutable_format)) {
        chain->release(*c);
        return c->is_lost() ? VK_ERROR_DEVICE_LOST : kOutOfDeviceMemory;
    }
    *out = chains.insert(std::move(chain));
    active.emplace(surface->hwnd, *out);
    return VK_SUCCESS;
}

void VKAPI_CALL destroy_swapchain(VkInstance device, u64 handle, const void*) {
    std::lock_guard registry(windows_mu);
    auto chain = chains.get(handle);
    if (!chain || chain->device != handle_of(device)) return;
    std::lock_guard lk(chain->mu);
    chain->retired = true;
    chain->changed.notify_all();
    auto current = active.find(chain->surface->hwnd);
    if (current != active.end() && current->second == handle) active.erase(current);
    chains.erase(handle);
    if (auto* c = get_client()) {
        chain->release(*c);
        if (!chains.count()) c->query(Op::ReleaseFrame, nullptr, 0, nullptr, 0);
    }
}

VkResult VKAPI_CALL swapchain_images(VkInstance device, u64 handle, u32* count, u64* out) {
    auto chain = chains.get(handle);
    if (!chain || chain->device != handle_of(device)) return kOutOfDate;
    u64 list[kMaxImages];
    u32 n = 0;
    for (auto& im : chain->images) list[n++] = im.image;
    return enumerate(count, out, list, n);
}

VkResult VKAPI_CALL acquire(VkInstance device, u64 handle, u64 timeout, u64 semaphore, u64 fence, u32* out) {
    if (!out || (!fence && !semaphore)) return VK_ERROR_INITIALIZATION_FAILED;
    auto chain = chains.get(handle);
    if (!chain || chain->device != handle_of(device)) return kOutOfDate;
    std::unique_lock lk(chain->mu);
    auto available = [&] {
        return chain->retired || std::any_of(chain->images.begin(), chain->images.end(), [](const Image& im) {
            return !im.acquired;
        });
    };
    if (!available()) {
        if (!timeout) return kNotReady;
        if (timeout == UINT64_MAX) chain->changed.wait(lk, available);
        else if (!chain->changed.wait_for(lk, std::chrono::nanoseconds(std::min<u64>(timeout, INT64_MAX / 2)), available))
            return VK_TIMEOUT;
    }
    if (chain->retired) return kOutOfDate;
    if (auto rc = chain->surface->check(chain->size); rc != VK_SUCCESS) return rc;
    const u32 count = static_cast<u32>(chain->images.size());
    while (chain->images[chain->next].acquired) chain->next = (chain->next + 1) % count;
    auto* c = get_client();
    // The slot is already idle. Signal real Vulkan objects, including when
    // the application acquires with a fence and no semaphore.
    if (!c || !c->queue_submit({chain->device, 0, fence, 0, semaphore, 0, 0})) return VK_ERROR_DEVICE_LOST;
    *out = chain->next;
    chain->images[chain->next].acquired = true;
    chain->next = (chain->next + 1) % count;
    return VK_SUCCESS;
}

VkResult present_image(IcdClient& c, u64 device, u64 handle, u32 index, u32 wait_count, const u64* waits) {
    auto chain = chains.get(handle);
    if (!chain || chain->device != device) return kOutOfDate;
    std::lock_guard lk(chain->mu);
    if (index >= chain->images.size() || !chain->images[index].acquired) return VK_ERROR_INITIALIZATION_FAILED;
    auto& im = chain->images[index];
    const pntvk::PresentFrameReq frame{device, im.copy, chain->staging, chain->surface->hwnd,
                                      chain->size.width, chain->size.height, chain->format, wait_count,
                                      chain->staging ? 0 : chain->buffer};
    if (!frame.packet_size()) return VK_ERROR_OUT_OF_HOST_MEMORY;
    std::vector<uint8_t> packet(frame.packet_size());
    std::memcpy(packet.data(), &frame, sizeof(frame));
    if (wait_count) std::memcpy(packet.data() + sizeof(frame), waits, wait_count * sizeof(u64));
    VkResult result = VK_ERROR_DEVICE_LOST;
    u32 written = 0;
    if (!c.query(Op::PresentFrame, packet.data(), frame.packet_size(), &result, sizeof(result), &written) ||
        written != sizeof(result)) return VK_ERROR_DEVICE_LOST;
    if (result == VK_SUCCESS || result == kOutOfDate || result == kSurfaceLost) {
        im.acquired = false;
        chain->changed.notify_one();
    }
    return result;
}

VkResult VKAPI_CALL present(VkInstance queue, const PresentInfo* info) {
    if (!queue || !info || !info->swapchainCount || !info->pSwapchains || !info->pImageIndices ||
        (info->waitSemaphoreCount && !info->pWaitSemaphores)) return VK_ERROR_INITIALIZATION_FAILED;
    auto* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    if (const auto* group = find_input<VkDeviceGroupPresentInfoKHRAbi>(info->pNext, single_device::kPresent)) {
        if (!single_device::enabled(static_cast<DispatchableObject*>(queue)->queue_owner) ||
            group->swapchainCount != info->swapchainCount || group->mode != kLocal || !group->pDeviceMasks)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        for (u32 i = 0; i < group->swapchainCount; ++i)
            if (group->pDeviceMasks[i] != 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    const u64 device = handle_of(queue);
    // Consume the wait list once in the first transfer. This also happens
    // if the HWND is lost or resized before win32k gets to blit the pixels.
    VkResult result = VK_SUCCESS;
    for (u32 i = 0; i < info->swapchainCount; ++i) {
        const auto rc = present_image(*c, device, info->pSwapchains[i], info->pImageIndices[i],
                                      i ? 0 : info->waitSemaphoreCount, info->pWaitSemaphores);
        if (info->pResults) info->pResults[i] = rc;
        if (rc != VK_SUCCESS && rc != kSurfaceLost && rc != kOutOfDate) {
            if (info->pResults) std::fill_n(info->pResults + i + 1, info->swapchainCount - i - 1, rc);
            return rc;
        }
        if (result == VK_SUCCESS || (rc == kSurfaceLost && result == kOutOfDate)) result = rc;
    }
    return result;
}

// Both native images must be identically created and share the same
// non-dedicated memory. The application owns only the new VkImage; the
// swapchain retains the allocation and its original presentation commands.
VkResult create_alias(DeviceObject& dev, IcdClient& client, u64 handle, pntvk::CreateImageReq req,
                      const pntvk::ViewFormats& views, u64* out) {
    auto chain = chains.get(handle);
    if (!dev.aliases || !chain || chain->device != dev.remote_handle ||
        req.flags != chain->image_flags || req.format != chain->format || req.usage != chain->usage ||
        req.width != chain->size.width || req.height != chain->size.height || req.depth != 1 || req.image_type != 1 ||
        req.mip_levels != 1 || req.array_layers != 1 || req.samples != 1 || req.tiling || req.sharing_mode ||
        req.initial_layout) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (chain->view_formats.any())
        for (u32 i = 0; i < std::size(views.words); ++i)
            if (views.words[i] & ~chain->view_formats.words[i]) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (dev.extensions & pntvk::kBindMemory2) req.flags |= pntvk::kImageCreateAlias;
    req.usage |= kTransferSrc;
    req.presentable = 1;
    if (!client.create_image(req, chain->view_formats, *out)) return VK_ERROR_INITIALIZATION_FAILED;
    dev.aliases->add(*out, handle);
    return VK_SUCCESS;
}

bool bind_alias(DeviceObject& dev, const VkBindImageMemorySwapchainInfoKHRAbi* bind, pntvk::BindMemoryReq& req) {
    const auto handle = dev.aliases ? dev.aliases->get(req.resource) : 0;
    if (!handle) return !bind;
    if (!bind || bind->swapchain != handle || req.memory) return false;
    auto chain = chains.get(handle);
    if (!chain || chain->device != dev.remote_handle || bind->imageIndex >= chain->images.size()) return false;
    req.memory = chain->images[bind->imageIndex].memory;
    req.offset = 0;
    return true;
}

VkResult VKAPI_CALL group_capabilities(VkInstance device, VkDeviceGroupPresentCapabilitiesKHRAbi* out) {
    if (!device || !out) return VK_ERROR_INITIALIZATION_FAILED;
    std::fill_n(out->presentMask, std::size(out->presentMask), 0u);
    if (static_cast<DeviceObject*>(device)->can_present) out->presentMask[0] = 1;
    out->modes = kLocal;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL group_modes(VkInstance device, u64 surface, VkFlags* out) {
    if (!device || !out) return VK_ERROR_INITIALIZATION_FAILED;
    auto s = surfaces.get(surface);
    Extent size{};
    if (!s || s->instance != static_cast<DeviceObject*>(device)->instance || s->extent(size) != VK_SUCCESS)
        return kSurfaceLost;
    *out = kLocal;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL rectangles(VkPhysicalDevice pd, u64 surface, u32* count, VkRect2DAbi* out) {
    PresentSupport caps{};
    Extent size{};
    auto result = describe(pd, surface, size, caps);
    if (result != VK_SUCCESS) return result;
    const VkRect2DAbi full{{0, 0}, {size.width, size.height}};
    return enumerate(count, out, &full, caps.formats && size.width && size.height ? 1u : 0u);
}

VkResult VKAPI_CALL acquire2(VkInstance device, const VkAcquireNextImageInfoKHRAbi* info, u32* out) {
    if (!info || info->deviceMask != 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    return acquire(device, info->swapchain, info->timeout, info->semaphore, info->fence, out);
}

PFN_vkVoidFunction group_device_proc(const char* name, bool swapchain) {
    if (!std::strcmp(name, "vkGetDeviceGroupPresentCapabilitiesKHR")) return reinterpret_cast<PFN_vkVoidFunction>(group_capabilities);
    if (!std::strcmp(name, "vkGetDeviceGroupSurfacePresentModesKHR")) return reinterpret_cast<PFN_vkVoidFunction>(group_modes);
    if (swapchain && !std::strcmp(name, "vkAcquireNextImage2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(acquire2);
    return nullptr;
}

PFN_vkVoidFunction physical_proc(InstanceObject* instance, const char* name) {
    if (!instance || !instance->surface) return nullptr;
    if (!std::strcmp(name, "vkGetPhysicalDevicePresentRectanglesKHR") && extension_available(*instance, pntvk::kDeviceGroup))
        return reinterpret_cast<PFN_vkVoidFunction>(rectangles);
    if (instance->win32 && !std::strcmp(name, "vkGetPhysicalDeviceWin32PresentationSupportKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(win32_support);
    if (!std::strcmp(name, "vkGetPhysicalDeviceSurfaceSupportKHR")) return reinterpret_cast<PFN_vkVoidFunction>(surface_support);
    if (!std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) return reinterpret_cast<PFN_vkVoidFunction>(capabilities);
    if (!std::strcmp(name, "vkGetPhysicalDeviceSurfaceFormatsKHR")) return reinterpret_cast<PFN_vkVoidFunction>(formats);
    if (!std::strcmp(name, "vkGetPhysicalDeviceSurfacePresentModesKHR")) return reinterpret_cast<PFN_vkVoidFunction>(modes);
    return nullptr;
}

PFN_vkVoidFunction device_proc(const char* name) {
    if (!std::strcmp(name, "vkCreateSwapchainKHR")) return reinterpret_cast<PFN_vkVoidFunction>(create_swapchain);
    if (!std::strcmp(name, "vkDestroySwapchainKHR")) return reinterpret_cast<PFN_vkVoidFunction>(destroy_swapchain);
    if (!std::strcmp(name, "vkGetSwapchainImagesKHR")) return reinterpret_cast<PFN_vkVoidFunction>(swapchain_images);
    if (!std::strcmp(name, "vkAcquireNextImageKHR")) return reinterpret_cast<PFN_vkVoidFunction>(acquire);
    if (!std::strcmp(name, "vkQueuePresentKHR")) return reinterpret_cast<PFN_vkVoidFunction>(present);
    return nullptr;
}

}  // namespace wsi
