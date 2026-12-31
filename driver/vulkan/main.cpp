// pntvk: Android-side Vulkan daemon for Windows Vulkan programs (driver/vulkan).
// Mirrors pntgpu (driver/gpu/server.cpp):
//   descriptor 3: SOCK_SEQPACKET control socket to the kernel (queries + memory FD passing)
//   descriptor 4: shared memfd containing pntvk::Header + pntvk::kRingSize command ring
//
// Supports `pntvk --probe` to check Vulkan availability and print basic device info.
#include <fcntl.h>
#if defined(__OHOS__) && defined(PW12_TEST)
#include <dlfcn.h>
#endif
#include <linux/futex.h>
#include <linux/memfd.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#ifdef __OHOS__
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#include <vulkan/vulkan_ohos.h>
#endif

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../common/vk_dxgi.hpp"
#include "../common/vk_frame.hpp"
#include "../common/vk_protocol.hpp"
#include "cube_array_shader.hpp"
#include "cube_reference.hpp"
#include "daemon_loop.hpp"
#include "draw_parameters.hpp"
#include "handle_table.hpp"
#include "ring.hpp"
#include "server_dispatch.hpp"
#include "triangle.hpp"

using namespace pntvk;

namespace {

void wake_all(volatile u32* word) {
    syscall(SYS_futex, word, FUTEX_WAKE, INT32_MAX, nullptr, nullptr, 0);
}

static_assert(sizeof(VkPhysicalDeviceFeatures) == sizeof(PhysicalDeviceFeaturesPayload));

// A compression feature guarantees these optimal tiling capabilities for
// every member. Some implementations have only a subset. Applications can
// still query and use those formats individually even with the flag clear.
static bool compression_family(VkPhysicalDevice pd, VkFormat first, VkFormat last) {
    constexpr auto required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
    for (u32 i = first; i <= u32(last); ++i) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(pd, VkFormat(i), &properties);
        if ((properties.optimalTilingFeatures & required) != required) return false;
    }
    return true;
}

// Vulkan 1.0 storage image extended formats. The feature guarantees
// optimal-tiling storage support for the entire group. Even without that
// guarantee, each format and its texel buffer path are queried separately.
static constexpr VkFormat extended_storage[] = {
    VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R16_SFLOAT,
    VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    VK_FORMAT_R16G16_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R16_UNORM, VK_FORMAT_R8_UNORM,
    VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R8G8_SNORM,
    VK_FORMAT_R16_SNORM, VK_FORMAT_R8_SNORM,
    VK_FORMAT_R16G16_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R16_SINT, VK_FORMAT_R8_SINT,
    VK_FORMAT_A2B10G10R10_UINT_PACK32, VK_FORMAT_R16G16_UINT, VK_FORMAT_R8G8_UINT,
    VK_FORMAT_R16_UINT, VK_FORMAT_R8_UINT,
};

// Expose a feature only when its complete path is present in the bridge.
// Other core features remain false even if the host driver advertises them.
static VkPhysicalDeviceFeatures supported_features(VkPhysicalDevice device, const VkPhysicalDeviceProperties& props) {
    const auto& limits = props.limits;
    VkPhysicalDeviceFeatures native{}, supported{};
    vkGetPhysicalDeviceFeatures(device, &native);
    supported.fullDrawIndexUint32 = native.fullDrawIndexUint32;
    // Some Maleoon compilers use coordinate W for both the cube index
    // and depth reference. Never expose their native array comparison path.
    supported.imageCubeArray = native.imageCubeArray && props.vendorID != 0x19e5;
    supported.independentBlend = native.independentBlend;
    supported.vertexPipelineStoresAndAtomics = native.vertexPipelineStoresAndAtomics;
    supported.fragmentStoresAndAtomics = native.fragmentStoresAndAtomics;
    supported.multiDrawIndirect = native.multiDrawIndirect;
    supported.drawIndirectFirstInstance = native.drawIndirectFirstInstance;
    // SampleRateShading also enables explicit sample/offset interpolation.
    // A float cannot represent an endpoint closer than 2^-25 below 0.5.
    const auto bits = limits.subPixelInterpolationOffsetBits;
    const auto ulp = std::ldexp(1.0, -int(std::min(bits, 32u)));
    supported.sampleRateShading = native.sampleRateShading && bits >= 4 &&
        limits.minInterpolationOffset <= -0.5f && limits.maxInterpolationOffset >= 0.5 - ulp;
    supported.depthClamp = native.depthClamp;
    supported.depthBiasClamp = native.depthBiasClamp;
    supported.fillModeNonSolid = native.fillModeNonSolid;
    supported.depthBounds = native.depthBounds;
    supported.alphaToOne = native.alphaToOne;
    supported.samplerAnisotropy = native.samplerAnisotropy;
    // Vulkan 1.0 requires at least eight distances if clipping is enabled.
    // The guest requests this native feature explicitly at device creation.
    supported.shaderClipDistance = native.shaderClipDistance && limits.maxClipDistances >= 8 &&
                                   limits.maxCombinedClipAndCullDistances >= 8;
    supported.textureCompressionBC = native.textureCompressionBC &&
        compression_family(device, VK_FORMAT_BC1_RGB_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK);
    supported.textureCompressionETC2 = native.textureCompressionETC2 &&
        compression_family(device, VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, VK_FORMAT_EAC_R11G11_SNORM_BLOCK);
    supported.textureCompressionASTC_LDR = native.textureCompressionASTC_LDR &&
        compression_family(device, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_SRGB_BLOCK);
    supported.shaderStorageImageExtendedFormats = native.shaderStorageImageExtendedFormats;
    supported.shaderInt16 = native.shaderInt16;
    // Native buffer ranges and view bounds are preserved on every write.
    // The four core forms use dynamically uniform indices into fixed-size
    // arrays. No nonuniform access or partially bound sets are implied.
    supported.robustBufferAccess = native.robustBufferAccess;
    supported.shaderUniformBufferArrayDynamicIndexing = native.shaderUniformBufferArrayDynamicIndexing;
    supported.shaderSampledImageArrayDynamicIndexing = native.shaderSampledImageArrayDynamicIndexing;
    supported.shaderStorageBufferArrayDynamicIndexing = native.shaderStorageBufferArrayDynamicIndexing;
    supported.shaderStorageImageArrayDynamicIndexing = native.shaderStorageImageArrayDynamicIndexing;
    supported.occlusionQueryPrecise = native.occlusionQueryPrecise;
    return supported;
}

#include "mapped_memory.hpp"
#include "memory_use.hpp"
#include "image_formats.hpp"
#include "shader_types.hpp"

// Query the extension names once per physical device. Reuse this list
// for 1.1 promotion fallbacks and private presentation, including when a
// second logical device is created. Never retain pointers into the list.
struct NativeExtensions {
    std::vector<VkExtensionProperties> names;

    explicit NativeExtensions(VkPhysicalDevice pd) {
        u32 n = 0;
        if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr) != VK_SUCCESS || !n) return;
        names.resize(n);
        if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, names.data()) != VK_SUCCESS) n = 0;
        names.resize(n);
    }

    bool has(const char* name) const {
        return std::any_of(names.begin(), names.end(), [&](const auto& e) { return !std::strcmp(e.extensionName, name); });
    }
};

struct PhysicalDeviceState {
    const char* native_present = nullptr;
    ImageFormatApi format_api;
    cube_array::Support shadow;
    VkPhysicalDevice device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    DeviceIds ids{};
    SubgroupLimits subgroups{};
    VkPhysicalDeviceFeatures features{};
    u32 extensions = 0;
    u32 point_clipping = 0;
    PFN_vkGetDescriptorSetLayoutSupport layout_support = nullptr;
    Maintenance3Limits maintenance3{};
    MultiviewLimits multiview{};
    u32 shader_features = 0;
    draw_parameters::Support draw_parameters;
    VkPhysicalDeviceMemoryProperties memory{};
    u32 graphics_family = 0;
    VkQueueFamilyProperties queue{};
    bool compute() const { return queue.queueFlags & VK_QUEUE_COMPUTE_BIT; }

    // The loader, instance and physical device versions are independent.
    // Use the negotiated entry points and effective limits of this device,
    // including resources reserved for shader translation. Never infer a
    // core version from a model name or another device on the same host.
    u32 guest_api_version(u32 instance_version) const {
        const auto& l = props.limits;
        const auto push = draw_parameters.offset ? draw_parameters.offset : l.maxPushConstantsSize;
        if (std::min(instance_version, props.apiVersion) < VK_API_VERSION_1_1 ||
            (extensions & kCore11) != kCore11 || !compute() || !subgroups.size ||
            !features.robustBufferAccess || !(features.textureCompressionETC2 ||
                features.textureCompressionASTC_LDR || features.textureCompressionBC) ||
            multiview.views < 6 || multiview.instance_index < (1u << 27) - 1 ||
            push < 128 || std::min(kMaxBoundSets, l.maxBoundDescriptorSets) < 4 ||
            l.maxFramebufferLayers < 256) return VK_API_VERSION_1_0;
        for (const auto* uuid : {ids.device, ids.driver})
            if (std::none_of(uuid, uuid + VK_UUID_SIZE, [](u8 b) { return b != 0; }))
                return VK_API_VERSION_1_0;
        return VK_API_VERSION_1_1;
    }
};

#include "memory_requirements.hpp"
#include "transfer_scratch.hpp"
#include "native_present.hpp"

struct IndirectCountApi {
    PFN_vkCmdDrawIndirectCountKHR draw = nullptr;
    PFN_vkCmdDrawIndexedIndirectCountKHR indexed = nullptr;

    bool load(VkDevice device) {
        draw = reinterpret_cast<PFN_vkCmdDrawIndirectCountKHR>(vkGetDeviceProcAddr(device, "vkCmdDrawIndirectCountKHR"));
        indexed = reinterpret_cast<PFN_vkCmdDrawIndexedIndirectCountKHR>(
            vkGetDeviceProcAddr(device, "vkCmdDrawIndexedIndirectCountKHR"));
        return draw && indexed;
    }
};

// A singleton logical device still supports non-zero workgroup bases and
// DeviceIndex in shaders. Use real commands on the existing Vulkan device.
struct DeviceGroupApi {
    PFN_vkCmdSetDeviceMask mask = nullptr;
    PFN_vkCmdDispatchBase dispatch = nullptr;

    bool load(VkDevice device) {
        mask = reinterpret_cast<PFN_vkCmdSetDeviceMask>(vkGetDeviceProcAddr(device, "vkCmdSetDeviceMask"));
        dispatch = reinterpret_cast<PFN_vkCmdDispatchBase>(vkGetDeviceProcAddr(device, "vkCmdDispatchBase"));
        return mask && dispatch;
    }
};
static_assert(kDispatchBase == VK_PIPELINE_CREATE_DISPATCH_BASE_BIT);
static_assert(kViewFromDevice == VK_PIPELINE_CREATE_VIEW_INDEX_FROM_DEVICE_INDEX_BIT);

struct LogicalDeviceState {
    DeviceGroupApi group_api;
    IndirectCountApi count_api;
    u32 max_views = 0;
    u32 extensions = 0;
    MemoryApi memory_api;
    PFN_vkTrimCommandPool trim_pool = nullptr;  // set only for guest VK_KHR_maintenance1
    NativePresentSupport present_support;
    u32 draw_offset = 0;
    PFN_vkGetBufferDeviceAddress get_address = nullptr;
    VkPhysicalDeviceFeatures enabled{};
    std::shared_ptr<PhysicalDeviceState> physical;
    SubmissionState submissions;
    TransferScratch scratch;
    std::vector<u8> submit_packet;
    u32 submit_size = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    u32 queue_family = 0;
};

struct ShaderModuleState {
    cube_array::Code deferred;
    bool draw_parameters = false;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
};

struct BufferState {
    ResourceMemory requirements;
    std::unique_ptr<NativePresentBuffer> native;
    u64 bound_at_zero = 0;

    void destroy() {
        if (native) native.reset();
        else if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
    }

    bool addressable = false;
    VkDeviceAddress argument_address = 0;
    MemorySlice range;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    u64 size = 0;
};

struct ImageState {
    ResourceMemory requirements;
    VkExtent3D extent{};
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkImageCreateFlags flags = 0;
    VkImageUsageFlags usage = 0;
    ViewFormats views{};
    bool presentable = false;
    u32 mips = 1, layers = 1;

    u32 mip_depth(u32 level) const {
        return level < mips && level < 32 ? std::max(1u, extent.depth >> level) : 0u;
    }

    bool slice_view(const CreateImageViewReq& req) const {
        if (!(flags & VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT)) return false;
        const auto depth = mip_depth(req.base_mip_level);
        if (req.base_array_layer >= depth) return false;
        const auto available = depth - req.base_array_layer;
        const auto slices = req.layer_count == VK_REMAINING_ARRAY_LAYERS ? available : req.layer_count;
        const auto levels = req.level_count == VK_REMAINING_MIP_LEVELS ? mips - req.base_mip_level : req.level_count;
        return levels == 1 && slices && slices <= available &&
               (req.view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY || (req.view_type == VK_IMAGE_VIEW_TYPE_2D && slices == 1));
    }

    u32 pitch_slice_limit = 0;
    MemorySlice range;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool linear = false;
};

struct ImageViewState {
    u32 layers = 1;
    std::shared_ptr<cube_array::View> shadow;
    MemorySlice range;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

struct FenceState {
    u64 serial = 0;
    bool initially_signaled = false;

    // An unsubmitted fence is either signaled at creation or cannot
    // signal until a new submission arrives. Reset removes either state.
    u64 wait_order() const { return serial ? serial : initially_signaled ? 0 : UINT64_MAX; }

    void reset() {
        serial = 0;
        initially_signaled = false;
    }

    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
};

struct SemaphoreState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkSemaphore semaphore = VK_NULL_HANDLE;
};

struct CommandPoolState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
};

struct SubpassState {
    u32 color_count = 0, samples = 0;
    bool has_depth = false;
};

// Only multiview passes allocate these. A framebuffer attachment may
// have fewer layers when only lower views actually reference it.
struct PassViews {
    std::vector<u32> masks, attachment_masks;
};

struct RenderPassState {
    std::shared_ptr<const PassViews> views;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkRenderPass rp = VK_NULL_HANDLE;
    u32 attachment_count = 0;
    std::vector<SubpassState> subpasses;
};

struct FramebufferState {
    std::vector<MemorySlice> ranges;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
};

#include "record_reader.hpp"
#include "descriptors.hpp"
#include "push_descriptors.hpp"

struct PipelineLayoutState {
    std::shared_ptr<DescriptorResources::PushPlan> push_plan;
    cube_array::Layouts shadow;
    draw_parameters::Layout parameters;
    ~PipelineLayoutState() {
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    }
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    u32 set_count = 0;
};

struct PipelineState {
    // A later indirect draw may need the layout even after the guest
    // destroyed its own handle. Release it with the last dependent pipeline.
    std::shared_ptr<PipelineLayoutState> parameter_layout;
    bool compute = false, dispatch_base = false;
    std::vector<VertexAccess> attributes;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
};

struct CommandBufferState {
    std::unique_ptr<DescriptorResources::PushState> pushes;
    u64 present_image = 0, present_buffer = 0;
    draw_parameters::Binding parameters;
    CommandUsage usage;
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    bool recording = false, executable = false, secondary = false, dispatch_base = false;
    u32 flags = 0;
    CommandInheritance inheritance{};
    u64 active_framebuffer = 0;
    u32 subpass = 0, subpass_count = 0, contents = 0;
    std::shared_ptr<const PassViews> views;

    // Executing secondaries and entering a multiview subpass invalidate
    // bindings, never the accumulated resource accesses of earlier draws.
    void discard_bindings() {
        dispatch_base = false;
        usage.discard_bindings();
        if (pushes) pushes->discard();
        parameters = {};
    }

    u32 query_slots() const {
        return views ? u32(std::popcount(views->masks[subpass])) : 1;
    }

    // Reset, re-recording or freeing a secondary invalidates earlier
    // primaries using it. Do not keep the secondary or its pool alive.
    struct Child { std::weak_ptr<CommandBufferState> state; u64 revision; };
    std::vector<Child> children;
    u64 revision = 0;

    bool children_valid() const {
        for (const auto& child : children) {
            auto s = child.state.lock();
            if (!s || !s->executable || child.revision != s->revision) return false;
        }
        return true;
    }

    bool can_submit() const {
        return !secondary && !recording && executable && children_valid();
    }

    void invalidate() {
        ++revision;
        present_image = present_buffer = 0;
        children.clear();
        pushes.reset();
        views.reset();
        usage.reset();
        parameters = {};
        clear_fragments();
        active_framebuffer = 0;
        contents = subpass = subpass_count = flags = 0;
        inheritance = {};
        recording = executable = dispatch_base = false;
    }

    u32 received = 0;
    std::vector<u8> fragments;

    void clear_fragments() {
        received = 0;
        std::vector<u8>().swap(fragments);
    }
};

#include "memory_binding.hpp"
#include "recording.hpp"
#include "attachments.hpp"
#include "events.hpp"
#include "submission.hpp"
#include "pipeline_cache.hpp"
#include "compute.hpp"
#include "queries.hpp"

struct VulkanDaemon final : ControlHandler, Backend {
    Header* header = nullptr;
    FrameMap frame;
    VkInstance instance = VK_NULL_HANDLE;
    u32 api_version = VK_API_VERSION_1_0;
    std::vector<VkExtensionProperties> instance_exts;
    std::vector<u64> physical_handles;
    bool has_device_ids = true;
    std::vector<PhysicalDeviceInfo> device_info;
    HandleTable<PhysicalDeviceState> physicals;
    HandleTable<LogicalDeviceState> devices;
    HandleTable<ShaderModuleState> shaders;
    HandleTable<BufferState> buffers;
    HandleTable<MemoryState> memories;
    HandleTable<ImageState> images;
    HandleTable<ImageViewState> image_views;
    HandleTable<FenceState> fences;
    HandleTable<SemaphoreState> semaphores;
    HandleTable<CommandPoolState> command_pools;
    HandleTable<RenderPassState> render_passes;
    std::vector<VkClearValue> clear_values;  // reused by serial render pass commands
    HandleTable<FramebufferState> framebuffers;
    HandleTable<PipelineLayoutState> pipeline_layouts;
    DescriptorResources descriptors;
    SubmissionDecoder submit_decoder;
    PipelineObjects pipeline_objects;
    QueryPools queries;
    DeviceEvents events;
    HandleTable<PipelineState> pipelines;
    HandleTable<CommandBufferState> command_buffers;
    u32 next_mem_id = 1;
    std::unordered_map<u32, u64> exports;

    bool init(bool probe) {
        auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
        if (!version || version(&api_version) != VK_SUCCESS) api_version = VK_API_VERSION_1_0;
        u32 ext_count = 0;
        if (vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr) == VK_SUCCESS && ext_count) {
            instance_exts.resize(ext_count);
            if (vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, instance_exts.data()) != VK_SUCCESS) {
                instance_exts.clear();
            } else {
                instance_exts.resize(ext_count);
            }
        }

        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "PocketNT pntvk";
        app.apiVersion = api_version;

        VkInstanceCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci.pApplicationInfo = &app;
        if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS) {
            if (probe) std::puts("no: vkCreateInstance failed");
            return false;
        }

        u32 dev_count = 0;
        if (vkEnumeratePhysicalDevices(instance, &dev_count, nullptr) != VK_SUCCESS || dev_count == 0) {
            if (probe) std::puts("no: no Vulkan physical device");
            return false;
        }
        std::vector<VkPhysicalDevice> devs(dev_count);
        if (vkEnumeratePhysicalDevices(instance, &dev_count, devs.data()) != VK_SUCCESS || dev_count == 0) {
            if (probe) std::puts("no: vkEnumeratePhysicalDevices failed");
            return false;
        }
        devs.resize(dev_count);

        // The guest sees a Vulkan 1.0 extension backed by a core 1.1
        // feature. If the host cannot report the flag, leave it disabled.
        PFN_vkGetPhysicalDeviceFeatures2 features2 = nullptr;
        if (api_version >= VK_API_VERSION_1_1)
            features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2"));
        for (VkPhysicalDevice pd : devs) {
            auto st = std::make_shared<PhysicalDeviceState>();
            st->device = pd;
            vkGetPhysicalDeviceProperties(pd, &st->props);
            st->features = supported_features(pd, st->props);
            st->extensions |= kPushDescriptor;  // Emulated on core descriptor sets in command buffers.
            const auto version = std::min(api_version, st->props.apiVersion);
            const NativeExtensions native(pd);
            VkPhysicalDeviceSubgroupProperties subgroups{};
            subgroups.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
#ifdef __OHOS__
            // Native presentation uses core external-memory and dedicated allocation structures.
            if (version >= VK_API_VERSION_1_1 && native.has(VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME))
                st->native_present = VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME;
#endif
            // A Vulkan 1.2 version alone does not guarantee drawIndirectCount.
            // The advertised KHR extension is a feature alias and enables it.
            if (native.has(VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME) &&
                vkGetInstanceProcAddr(instance, "vkCmdDrawIndirectCountKHR") &&
                vkGetInstanceProcAddr(instance, "vkCmdDrawIndexedIndirectCountKHR"))
                st->extensions |= kDrawIndirectCount;
            if (st->format_api.load(instance, version, native.has(VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME)))
                st->extensions |= kImageFormatList;
            if (std::min(api_version, st->props.apiVersion) >= VK_API_VERSION_1_1) {
                // Core 1.1 accepts SPV_KHR_storage_buffer_storage_class without
                // extra device features. SPIR-V 1.0 modules pass through as-is.
                // Relaxed block offsets are also mandatory in native 1.1;
                // neither extension requires a logical device feature bit.
                st->extensions |= kStorageBufferStorageClass | kRelaxedLayout;
                if (vkGetInstanceProcAddr(instance, "vkGetBufferMemoryRequirements2") &&
                    vkGetInstanceProcAddr(instance, "vkGetImageMemoryRequirements2"))
                    st->extensions |= kMemoryRequirements2 | kDedicatedAllocation;
                if (vkGetInstanceProcAddr(instance, "vkBindBufferMemory2") &&
                    vkGetInstanceProcAddr(instance, "vkBindImageMemory2"))
                    st->extensions |= kBindMemory2;
                if (vkGetInstanceProcAddr(instance, "vkTrimCommandPool")) st->extensions |= kMaintenance1;
                if ((st->extensions & kBindMemory2) && vkGetInstanceProcAddr(instance, "vkCmdSetDeviceMask") &&
                    vkGetInstanceProcAddr(instance, "vkCmdDispatchBase")) st->extensions |= kDeviceGroup;
                auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                    vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2"));
                if (properties) {
                    VkPhysicalDevicePointClippingProperties clipping{};
                    clipping.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES;
                    clipping.pointClippingBehavior = VK_POINT_CLIPPING_BEHAVIOR_MAX_ENUM;
                    VkPhysicalDeviceMaintenance3Properties limits{};
                    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES;
                    clipping.pNext = &limits;
                    VkPhysicalDeviceMultiviewProperties views{};
                    views.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES;
                    limits.pNext = &views;
                    VkPhysicalDeviceIDProperties ids{};
                    ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
                    views.pNext = &ids;
                    ids.pNext = &subgroups;
                    VkPhysicalDeviceProperties2 details{};
                    details.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                    details.pNext = &clipping;
                    properties(pd, &details);
                    std::memcpy(st->ids.device, ids.deviceUUID, VK_UUID_SIZE);
                    std::memcpy(st->ids.driver, ids.driverUUID, VK_UUID_SIZE);
                    if (views.maxMultiviewViewCount >= 6 && views.maxMultiviewInstanceIndex >= (1u << 27) - 1)
                        st->multiview = {views.maxMultiviewViewCount, views.maxMultiviewInstanceIndex};
                    st->layout_support = reinterpret_cast<PFN_vkGetDescriptorSetLayoutSupport>(
                        vkGetInstanceProcAddr(instance, "vkGetDescriptorSetLayoutSupport"));
                    st->maintenance3.max_allocation = std::min<u64>(limits.maxMemoryAllocationSize, kMaxMemoryMapBytes);
                    st->maintenance3.guaranteed_slots = limits.maxPerSetDescriptors;
                    if (clipping.pointClippingBehavior == VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES ||
                        clipping.pointClippingBehavior == VK_POINT_CLIPPING_BEHAVIOR_USER_CLIP_PLANES_ONLY) {
                        st->extensions |= kMaintenance2;
                        st->point_clipping = clipping.pointClippingBehavior;
                    }
                }
            }
            if (features2 && maleoon_916(st->props) && std::min(api_version, st->props.apiVersion) >= VK_API_VERSION_1_2) {
                st->shadow.probe(instance, pd, st->props.limits, features2);
                st->features.imageCubeArray = bool(st->shadow);
            }
            // The physical guarantee must hold even on logical devices
            // that opt into the private cube-array binding. Larger layouts
            // can still be queried individually, without pipeline limits.
            auto& slots = st->maintenance3.guaranteed_slots;
            if (st->shadow) slots = std::min(st->shadow.sampled, slots / (1 + st->shadow.stride));
            slots = std::min(slots, kMaxSlotsPerSet);
            if (st->layout_support && slots >= 1024 && st->maintenance3.max_allocation >= (1ull << 30))
                st->extensions |= kMaintenance3;
            if (features2 && st->props.apiVersion >= VK_API_VERSION_1_1) {
                VkPhysicalDeviceShaderDrawParametersFeatures draw{};
                draw.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;
                VkPhysicalDeviceFeatures2 info{};
                info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
                VkPhysicalDeviceMultiviewFeatures views{};
                views.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
                views.pNext = &draw;
                info.pNext = &views;
                NativeShaderTypes types;
                types.query(draw, std::min(api_version, st->props.apiVersion));
                features2(pd, &info);
                st->shader_features = types.collect(st->extensions);
                if (views.multiview && st->multiview.views) st->extensions |= kMultiview;
                else st->multiview = {};
                const bool stale_base = maleoon_916(st->props) || maleoon_920(st->props);
                if (draw.shaderDrawParameters &&
                    (!stale_base || st->draw_parameters.probe(instance, version, pd, st->props.limits.maxPushConstantsSize,
                                                             features2, native.has(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))))
                    st->extensions |= kShaderDrawParameters;
            }
            vkGetPhysicalDeviceMemoryProperties(pd, &st->memory);
            u32 qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
            if (!qn) continue;
            std::vector<VkQueueFamilyProperties> queues(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, queues.data());
            queues.resize(qn);
            // Only one graphics queue is created. Map its physical family to
            // family zero in the ICD, including on devices with transfer first.
            auto graphics = [](const auto& q) { return q.queueCount && (q.queueFlags & VK_QUEUE_GRAPHICS_BIT); };
            auto it = std::find_if(queues.begin(), queues.end(), [&](const auto& q) {
                return graphics(q) && (q.queueFlags & VK_QUEUE_COMPUTE_BIT);
            });
            if (it == queues.end()) it = std::find_if(queues.begin(), queues.end(), graphics);
            if (it == queues.end()) continue;
            st->graphics_family = static_cast<u32>(it - queues.begin());
            st->queue = *it;
            st->subgroups = subgroup_limits(subgroups, st->compute());
            if (st->features.shaderStorageImageExtendedFormats) {
                for (auto format : extended_storage) {
                    if (!(format_properties(*st, format).optimal_features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
                        st->features.shaderStorageImageExtendedFormats = VK_FALSE;
                        break;
                    }
                }
            }
            // Storage images and texel buffers use the same bridge route as
            // compute. Check both mandatory atomic formats on that route.
            if (st->features.vertexPipelineStoresAndAtomics || st->features.fragmentStoresAndAtomics) {
                for (auto format : {VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT}) {
                    const auto f = format_properties(*st, format);
                    if (!(f.optimal_features & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT) ||
                        !(f.buffer_features & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT)) {
                        st->features.vertexPipelineStoresAndAtomics = VK_FALSE;
                        st->features.fragmentStoresAndAtomics = VK_FALSE;
                        break;
                    }
                }
            }
            // An instance extension applies to every physical device. Older
            // hosts and drivers returning blank IDs must not advertise it.
            const uint8_t empty[VK_UUID_SIZE]{};
            if (!std::memcmp(st->ids.device, empty, VK_UUID_SIZE) ||
                !std::memcmp(st->ids.driver, empty, VK_UUID_SIZE)) has_device_ids = false;
            const u64 h = physicals.insert(std::move(st));
            if (h) physical_handles.push_back(h);
        }

        if (physical_handles.empty()) return false;
        if (probe) {
            auto first = physicals.get(physical_handles[0]);
            const u32 v = first ? first->props.apiVersion : api_version;
            std::printf("gpu %s\nvulkan %u.%u.%u\ndevices %zu\nok\n",
                        first ? first->props.deviceName : "unknown",
                        VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v),
                        physical_handles.size());
        }
        return true;
    }

#if defined(__OHOS__) && defined(PW12_TEST)
    // Diagnostic transport. The application has to package the host library
    // explicitly. Never open a path or dispatch an address supplied by a guest.
    using D3D12Process = int (*)(PFN_vkGetInstanceProcAddr, const void *, uint32_t, void *, uint32_t *);
    void *d3d12_library = nullptr;
    D3D12Process d3d12_process = nullptr;
    static constexpr u32 kD3D12Query = 0x50573132u;
    using D3D12Upload = int (*)(u64);
    using D3D12GetUpload = D3D12Upload (*)();
    D3D12Upload d3d12_upload = nullptr;
    using D3D12Present = i32 (*)(u32, u32, u32, u32, u32, void*, u32);
    D3D12Present d3d12_present = nullptr;

    using D3D12GetDevice = i32 (*)(VkPhysicalDevice*, VkDevice*);
    using D3D12PresentShared = i32 (*)(u32, u32, u32, u32, u32, VkBuffer, u32);
    D3D12GetDevice d3d12_get_device = nullptr;
    D3D12PresentShared d3d12_present_shared = nullptr;
    std::unique_ptr<NativePresentBuffer> dxgi_frame;
    bool dxgi_lost = false;

    bool create_dxgi_target(u64 dims, u32& id, int& fd) {
        const CreatePresentBufferReq request{0, u32(dims >> 32), u32(dims)};
        if (!request.width || request.width > 4096 || !request.height || request.height > 4096 ||
            !d3d12_get_device || !d3d12_present_shared || dxgi_lost) return false;
        // All calls on this channel are serialized, and the previous
        // Present waited for its fence before returning.
        dxgi_frame.reset();
        VkPhysicalDevice physical{};
        VkDevice logical{};
        if (d3d12_get_device(&physical, &logical) != 0) return false;
        NativePresentSupport support;
        support.load(logical);
        if (!support.properties) return false;
        VkPhysicalDeviceMemoryProperties types{};
        vkGetPhysicalDeviceMemoryProperties(physical, &types);
        auto target = std::make_unique<NativePresentBuffer>();
        if (!target->create(support, logical, types, request)) return false;
        id = 1;
        fd = target->fd;
        target->fd = -1;
        dxgi_frame = std::move(target);
        return true;
    }

    i32 present_dxgi(const u8* in, u32 bytes, std::vector<u8>& out, bool shared) {
        if (!d3d12_present || bytes != sizeof(DXGIPresent)) return -1;
        DXGIPresent request;
        std::memcpy(&request, in, sizeof(request));
        if (!request.valid()) return -1;
        const auto desc = request.frame();
        i32 status;
        if (shared) {
            if (!dxgi_frame || !d3d12_present_shared ||
                desc.bytes() > u64(dxgi_frame->width) * dxgi_frame->height * 4) return -1;
            status = d3d12_present_shared(request.queue, request.image, request.width, request.height,
                                          request.format, dxgi_frame->buffer, desc.bytes());
            if (status == i32(0x887a0005u)) {  // DXGI_ERROR_DEVICE_REMOVED
                // A failed fence may still own this allocation. Leave it
                // to the dying driver instead of destroying an in-flight buffer.
                dxgi_lost = true;
                (void)dxgi_frame.release();
            }
        } else {
            // Includes an older backend or an import/mapping failure. Never
            // retry on this path once a native Present has been submitted.
            dxgi_frame.reset();
            status = frame.reserve(desc, true)
                ? d3d12_present(request.queue, request.image, request.width, request.height,
                                request.format, frame.data, desc.bytes())
                : i32(0x8007000eu);
        }
        out.resize(sizeof(status));
        std::memcpy(out.data(), &status, sizeof(status));
        return 0;
    }


    i32 d3d12_query(const u8 *in, u32 size, std::vector<u8>& out) {
        if (size < 64 || size > kMaxQueryBytes) return -1;
        if (!d3d12_library) {
            d3d12_library = dlopen("libpw_d3d12_host.so", RTLD_NOW | RTLD_LOCAL);
            if (!d3d12_library) {
                std::fprintf(stderr, "[pw12] host library unavailable: %s\n", dlerror());
                return -1;
            }
            d3d12_present = reinterpret_cast<D3D12Present>(dlsym(d3d12_library, "ParallelWinD3D12PresentV1"));
            d3d12_get_device = reinterpret_cast<D3D12GetDevice>(dlsym(d3d12_library, "ParallelWinD3D12GetDeviceV1"));
            d3d12_present_shared = reinterpret_cast<D3D12PresentShared>(
                dlsym(d3d12_library, "ParallelWinD3D12PresentSharedV1"));
            d3d12_process = reinterpret_cast<D3D12Process>(dlsym(d3d12_library, "ParallelWinD3D12ProcessV1"));
            if (auto get = reinterpret_cast<D3D12GetUpload>(dlsym(d3d12_library, "ParallelWinD3D12GetUploadV1")))
                d3d12_upload = get();
        }
        if (!d3d12_process) return -1;
        u32 n = kMaxQueryBytes;
        out.resize(n);
        if (d3d12_process(vkGetInstanceProcAddr, in, size, out.data(), &n) || n < 64 || n > kMaxQueryBytes) {
            out.clear();
            return -1;
        }
        out.resize(n);
        return 0;
    }
#endif

    ~VulkanDaemon() override {
#if defined(__OHOS__) && defined(PW12_TEST)
        if (d3d12_library) {
            dxgi_frame.reset();  // the imported VkBuffer belongs to the vkd3d device
            auto shutdown = reinterpret_cast<void (*)()>(dlsym(d3d12_library, "ParallelWinD3D12ShutdownV1"));
            if (shutdown) shutdown();
        }
#endif
        // The process ends with it, and the driver frees what programs left behind, devices too.
        instance = VK_NULL_HANDLE;
    }

    static u64 read_handle(const u8* in, u32 in_size) {
        if (in_size < sizeof(u64)) return 0;
        u64 h = 0;
        std::memcpy(&h, in, sizeof(h));
        return h;
    }

    // Filter both resource queries through the same set of bridge features.
    // Compressed images retain their native encoding and format capabilities.
    static FormatProperties format_properties(const PhysicalDeviceState& pd, u32 format) {
        if (!format || format > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return {};
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(pd.device, VkFormat(format), &p);
        const VkFormatFeatureFlags transfer = (pd.extensions & kMaintenance1) ?
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT : 0;
        if (format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK) {
            const auto sampled = transfer | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
            return {p.linearTilingFeatures & sampled, p.optimalTilingFeatures & sampled, 0};
        }
        VkFormatFeatureFlags images = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | transfer;
        VkFormatFeatureFlags buffers = VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT | VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
        if (pd.compute()) {
            switch (format) {
            // Packed ABGR requires storage texel buffers, independently of
            // storage images. Preserve the native format of each buffer view.
            case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
            case VK_FORMAT_A8B8G8R8_SNORM_PACK32:
            case VK_FORMAT_A8B8G8R8_UINT_PACK32:
            case VK_FORMAT_A8B8G8R8_SINT_PACK32:
                buffers |= VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
                break;
            case VK_FORMAT_R32G32B32A32_SFLOAT:
            case VK_FORMAT_R32G32_SFLOAT:
            case VK_FORMAT_R32G32_SINT:
            case VK_FORMAT_R32G32_UINT:
            case VK_FORMAT_R16G16B16A16_SFLOAT:
            case VK_FORMAT_R32_SFLOAT:
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_R8G8B8A8_SNORM:
            case VK_FORMAT_R32G32B32A32_SINT:
            case VK_FORMAT_R16G16B16A16_SINT:
            case VK_FORMAT_R8G8B8A8_SINT:
            case VK_FORMAT_R32_SINT:
            case VK_FORMAT_R32G32B32A32_UINT:
            case VK_FORMAT_R16G16B16A16_UINT:
            case VK_FORMAT_R8G8B8A8_UINT:
            case VK_FORMAT_R32_UINT:
                if (format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32_SINT) {
                    images |= VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT;
                    buffers |= VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT;
                }
                images |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
                buffers |= VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
                break;
            default:
                if (std::find(std::begin(extended_storage), std::end(extended_storage), format) != std::end(extended_storage)) {
                    images |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
                    buffers |= VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
                }
                break;
            }
        }
        return {p.linearTilingFeatures & images, p.optimalTilingFeatures & images, p.bufferFeatures & buffers};
    }

    static u32 sample_counts(const VkPhysicalDeviceLimits& limits, u32 counts) {
        return counts & (limits.maxSampleMaskWords >= 2 ? 0x7fu : 0x3fu);
    }

    static VkImageCreateFlags image_flags(u32 type, u32 extensions) {
        static_assert(kImageCreateAlias == VK_IMAGE_CREATE_ALIAS_BIT);
        static_assert(kImageCreateBlockTexelViewCompatible == VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT);
        static_assert(kImageCreateExtendedUsage == VK_IMAGE_CREATE_EXTENDED_USAGE_BIT);
        VkImageCreateFlags flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        if (extensions & kBindMemory2) flags |= VK_IMAGE_CREATE_ALIAS_BIT;
        if (extensions & kMaintenance2)
            flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        if (type == VK_IMAGE_TYPE_2D) flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        if (type == VK_IMAGE_TYPE_3D && (extensions & kMaintenance1)) flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        return flags;
    }

    static bool supports_image_usage(const PhysicalDeviceState& pd, const FormatQuery& req,
                                     const VkImageFormatListCreateInfo& views) {
        if (!req.format || req.format > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return false;
        auto features = [&](u32 format) {
            const auto props = format_properties(pd, format);
            return req.tiling == VK_IMAGE_TILING_LINEAR ? props.linear_features : props.optimal_features;
        };
        VkFormatFeatureFlags needed = 0;
        if (pd.extensions & kMaintenance1) {
            if (req.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) needed |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
            if (req.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) needed |= VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        }
        if (req.usage & VK_IMAGE_USAGE_SAMPLED_BIT) needed |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if (req.usage & VK_IMAGE_USAGE_STORAGE_BIT) needed |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
        if (req.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) needed |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        if (req.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) needed |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
        constexpr auto input = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
        u32 have = 0;
        auto supported = [&] {
            return have && (have & needed) == needed && (!(req.usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) || (have & input));
        };
        if ((req.flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) && views.viewFormatCount) {
            // A supplied list restricts which views may contribute usage.
            for (u32 i = 0; i < views.viewFormatCount; ++i) have |= features(views.pViewFormats[i]);
            return supported();
        }
        have = features(req.format);
        if (supported()) return true;
        if (!(req.flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) || !(req.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT))
            return false;

        // Extended usage combines capabilities across compatible views. The
        // bridge filters some native storage formats, so check the same
        // filtered properties here before the final native image query.
        auto bytes = texel_bytes(VkFormat(req.format));
        const auto block = compressed_block(VkFormat(req.format));
        if (block.bytes) {
            constexpr u32 first = VK_FORMAT_BC1_RGB_UNORM_BLOCK;
            have |= features(first + ((req.format - first) ^ 1u));
            if (supported()) return true;
            if (req.flags & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT) bytes = block.bytes;
        }
        // Within the 1.0 color formats, uncompressed compatibility classes
        // are determined by the texel size. Depth/stencil has no alternatives.
        if (!bytes) return false;
        for (u32 f = 1; f < VK_FORMAT_D16_UNORM; ++f) {
            if (f == req.format || texel_bytes(VkFormat(f)) != bytes) continue;
            have |= features(f);
            if (supported()) return true;
        }
        return false;
    }

    static ImageFormatReply image_format_properties(const PhysicalDeviceState& pd, const FormatQuery& req,
                                                      const ViewFormats& views) {
        constexpr ImageFormatReply unsupported{{}, VK_ERROR_FORMAT_NOT_SUPPORTED, 0};
        constexpr u32 usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT |
                              VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
        const auto flags = image_flags(req.type, pd.extensions);
        if (!req.usage || (req.usage & ~usage) || (req.flags & ~flags) || req.type > VK_IMAGE_TYPE_3D ||
            req.tiling > VK_IMAGE_TILING_LINEAR) return unsupported;
        ImageFormatList list;
        if (!list.decode(pd.extensions, req.format, req.flags, views) || !supports_image_usage(pd, req, list.info))
            return unsupported;
        VkImageFormatProperties p{};
        const auto rc = list.properties(pd.format_api, pd.device, req, p);
        if (rc != VK_SUCCESS) return {{}, rc, 0};
        u32 samples = sample_counts(pd.props.limits, p.sampleCounts);
        if ((req.usage & VK_IMAGE_USAGE_STORAGE_BIT) || req.type != VK_IMAGE_TYPE_2D ||
            req.tiling != VK_IMAGE_TILING_OPTIMAL || (req.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT))
            samples &= VK_SAMPLE_COUNT_1_BIT;
        if (!samples) return unsupported;
        return {{p.maxExtent.width, p.maxExtent.height, p.maxExtent.depth, p.maxMipLevels, p.maxArrayLayers,
                 samples, std::min<u64>(p.maxResourceSize, kMaxMemoryMapBytes)}, VK_SUCCESS, 0};
    }

    static bool mutable_swapchain(const PhysicalDeviceState& pd, const PresentSupport& caps) {
        constexpr u32 required = kMaintenance2 | kImageFormatList;
        if (!caps.formats || (pd.extensions & required) != required) return false;
        // Check UNORM/sRGB pairs against the same usages and size limits as
        // Win32 presentation, not just the native driver's extension names.
        for (u32 i = 0; i < std::size(kPresentFormats); ++i) {
            if (!(caps.formats & (1u << i))) continue;
            ViewFormats views{};
            views.add(kPresentFormats[i]);
            if (caps.formats & (1u << (i ^ 1u))) views.add(kPresentFormats[i ^ 1u]);
            const FormatQuery req{0, kPresentFormats[i], VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, caps.usage,
                                  VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, 0};
            const auto result = image_format_properties(pd, req, views);
            if (result.result != VK_SUCCESS || result.properties.max_width < caps.max_width ||
                result.properties.max_height < caps.max_height || !(result.properties.sample_counts & VK_SAMPLE_COUNT_1_BIT))
                return false;
        }
        return true;
    }

    static PresentSupport present_support(const PhysicalDeviceState& pd) {
        const auto required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        bool can_read = false;
        for (u32 i = 0; i < pd.memory.memoryTypeCount; ++i)
            if ((pd.memory.memoryTypes[i].propertyFlags & required) == required) can_read = true;
        if (!can_read) return {};

        constexpr u32 usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        PresentSupport support{0, kPresentLimit, kPresentLimit, usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        for (u32 i = 0; i < std::size(kPresentFormats); ++i) {
            VkImageFormatProperties p{};
            if (vkGetPhysicalDeviceImageFormatProperties(pd.device, VkFormat(kPresentFormats[i]), VK_IMAGE_TYPE_2D,
                                                        VK_IMAGE_TILING_OPTIMAL, usage, 0, &p) != VK_SUCCESS)
                continue;
            // Presentable images support transfer destinations only if all
            // advertised formats accept that extra usage at native extent.
            VkImageFormatProperties writable{};
            if (vkGetPhysicalDeviceImageFormatProperties(pd.device, VkFormat(kPresentFormats[i]), VK_IMAGE_TYPE_2D,
                                                        VK_IMAGE_TILING_OPTIMAL, support.usage, 0, &writable) != VK_SUCCESS ||
                writable.maxExtent.width < std::min(kPresentLimit, p.maxExtent.width) ||
                writable.maxExtent.height < std::min(kPresentLimit, p.maxExtent.height))
                support.usage = usage;
            support.formats |= 1u << i;
            support.max_width = std::min(support.max_width, p.maxExtent.width);
            support.max_height = std::min(support.max_height, p.maxExtent.height);
        }
        return support;
    }

    // Presentation is synchronous. The image and staging allocation stay
    // unavailable to the application until the GPU and win32k have both read them.
    VkResult present(const PresentFrameReq& req, const u8* waits) {
        auto dev = devices.get(req.device);
        auto cs = command_buffers.get(req.cmd);
        if (!dev || !cs || !cs->can_submit() || cs->owner_device != req.device || !req.bytes())
            return VK_ERROR_DEVICE_LOST;
        // Only publish the exact image and transfer target recorded by
        // CmdPresentCopy. Re-recording invalidates the association.
        auto image = images.get(cs->present_image);
        auto dst = buffers.get(cs->present_buffer);
        if (!image || !dst || image->owner_device != req.device || dst->owner_device != req.device ||
            image->extent.width != req.width || image->extent.height != req.height ||
            u32(image->format) != req.format || dst->size != req.bytes()) return VK_ERROR_DEVICE_LOST;
        std::shared_ptr<MemoryState> mem;
        if (req.native_buffer) {
            if (req.memory || req.native_buffer != cs->present_buffer || !dst->native || dst->native->fd >= 0)
                return VK_ERROR_DEVICE_LOST;
        } else {
            mem = memories.get(req.memory);
            if (!mem || dst->native || dst->bound_at_zero != req.memory || mem->owner_device != req.device ||
                req.bytes() > mem->size || mem->view) return VK_ERROR_DEVICE_LOST;
        }
        std::vector<VkSemaphore> semaphores_to_wait(req.wait_count);
        std::vector<VkPipelineStageFlags> stages(req.wait_count, VK_PIPELINE_STAGE_TRANSFER_BIT);
        for (u32 i = 0; i < req.wait_count; ++i) {
            u64 id;
            std::memcpy(&id, waits + i * sizeof(id), sizeof(id));
            auto sem = semaphores.get(id);
            if (!sem || sem->owner_device != req.device) return VK_ERROR_DEVICE_LOST;
            semaphores_to_wait[i] = sem->semaphore;
        }
        // Finish all mapping before enqueueing. A failed allocation must
        // leave the application's wait semaphores and image ownership intact.
        void* src = nullptr;
        if (mem) {
            if (!frame.reserve(req, true)) return VK_ERROR_OUT_OF_HOST_MEMORY;
            const auto map = vkMapMemory(dev->device, mem->memory, 0, VK_WHOLE_SIZE, 0, &src);
            if (map != VK_SUCCESS) return map == VK_ERROR_MEMORY_MAP_FAILED ? VK_ERROR_OUT_OF_HOST_MEMORY : map;
        }
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.waitSemaphoreCount = req.wait_count;
        si.pWaitSemaphores = semaphores_to_wait.data();
        si.pWaitDstStageMask = stages.data();
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cs->cmd;
        VkResult rc = vkQueueSubmit(dev->queue, 1, &si, VK_NULL_HANDLE);
        if (rc == VK_SUCCESS) rc = vkQueueWaitIdle(dev->queue);
        if (rc == VK_SUCCESS) {
            dev->submissions.finish(memories, dev->submissions.serial);
            // Native transfers are complete now. win32k owns the CPU
            // mapping and its cache maintenance. Only the fallback copies.
            if (mem) {
                // Do not retry a present whose waits were consumed.
                if (!mem->invalidate_present()) rc = VK_ERROR_DEVICE_LOST;
                else std::memcpy(frame.data, src, req.bytes());
            }
        }
        if (mem) vkUnmapMemory(dev->device, mem->memory);
        return rc;
    }

    i32 on_query(Op op, const u8* in, u32 in_size, std::vector<u8>& out) override {
        out.clear();
#if defined(__OHOS__) && defined(PW12_TEST)
        if (static_cast<u32>(op) == kDXGIPresent) return present_dxgi(in, in_size, out, false);
        if (static_cast<u32>(op) == kDXGISharedPresent) return present_dxgi(in, in_size, out, true);
        if (static_cast<u32>(op) == kD3D12Query) return d3d12_query(in, in_size, out);
#endif
        switch (op) {
        case Op::Ping:
            return 0;
        case Op::GetInstanceVersion: {
            out.resize(sizeof(u32));
            std::memcpy(out.data(), &api_version, sizeof(u32));
            return 0;
        }
        case Op::EnumerateInstanceExtensions: {
            const size_t max_items = kMaxQueryBytes / sizeof(ExtensionPropertyPayload);
            const size_t count = std::min(instance_exts.size(), max_items);
            out.resize(count * sizeof(ExtensionPropertyPayload));
            for (size_t i = 0; i < count; ++i) {
                ExtensionPropertyPayload p{};
                std::strncpy(p.name, instance_exts[i].extensionName, sizeof(p.name) - 1);
                p.spec_version = instance_exts[i].specVersion;
                std::memcpy(out.data() + i * sizeof(p), &p, sizeof(p));
            }
            return 0;
        }
        case Op::EnumeratePhysicalDevices: {
            if (device_info.empty()) {
                for (auto h : physical_handles) {
                    auto pd = physicals.get(h);
                    const auto caps = present_support(*pd);
                    if (mutable_swapchain(*pd, caps)) pd->extensions |= kMutableSwapchain;
                    device_info.push_back({h, pd->extensions, pd->point_clipping, caps,
                                           pd->maintenance3, pd->shader_features, pd->props.limits.maxFramebufferLayers,
                                           pd->multiview, pd->ids, pd->subgroups,
                                           pd->guest_api_version(api_version), 0});
                }
            }
            out.resize(device_info.size() * sizeof(PhysicalDeviceInfo));
            if (!out.empty()) std::memcpy(out.data(), device_info.data(), out.size());
            return 0;
        }
        case Op::GetPhysicalDeviceProperties: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            PhysicalDevicePropsPayload p{};
            p.api_version = st->props.apiVersion;
            p.driver_version = st->props.driverVersion;
            p.vendor_id = st->props.vendorID;
            p.device_id = st->props.deviceID;
            p.device_type = static_cast<u32>(st->props.deviceType);
            p.max_image_dimension_2d = st->props.limits.maxImageDimension2D;
            p.max_bound_descriptor_sets = std::min(kMaxBoundSets, st->props.limits.maxBoundDescriptorSets);
            p.max_push_constants_size = st->draw_parameters.offset ? st->draw_parameters.offset
                                                                  : st->props.limits.maxPushConstantsSize;
            p.min_uniform_buffer_offset_alignment = st->props.limits.minUniformBufferOffsetAlignment;
            p.min_storage_buffer_offset_alignment = st->props.limits.minStorageBufferOffsetAlignment;
            const auto& limits = st->props.limits;
            if (st->compute()) {
                p.compute.shared_memory = limits.maxComputeSharedMemorySize;
                p.compute.invocations = limits.maxComputeWorkGroupInvocations;
                for (unsigned i = 0; i < 3; ++i) {
                    p.compute.counts[i] = limits.maxComputeWorkGroupCount[i];
                    p.compute.sizes[i] = limits.maxComputeWorkGroupSize[i];
                }
                p.compute.storage_images_per_stage = std::min(kMaxSlotsPerSet, limits.maxPerStageDescriptorStorageImages);
                p.compute.storage_images_per_set = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetStorageImages);
            }
            p.descriptors.max_image_dimension_cube = limits.maxImageDimensionCube;
            p.descriptors.max_texel_buffer_elements = limits.maxTexelBufferElements;
            p.descriptors.max_uniform_buffer_range = limits.maxUniformBufferRange;
            p.descriptors.max_storage_buffer_range = limits.maxStorageBufferRange;
            p.descriptors.max_sampler_allocation_count = limits.maxSamplerAllocationCount;
            p.descriptors.max_per_stage_descriptor_samplers = std::min(kMaxSlotsPerSet, limits.maxPerStageDescriptorSamplers);
            p.descriptors.max_per_stage_descriptor_uniform_buffers = std::min(kMaxSlotsPerSet, limits.maxPerStageDescriptorUniformBuffers);
            p.descriptors.max_per_stage_descriptor_storage_buffers = std::min(kMaxSlotsPerSet, limits.maxPerStageDescriptorStorageBuffers);
            p.descriptors.max_per_stage_descriptor_sampled_images = std::min(kMaxSlotsPerSet, limits.maxPerStageDescriptorSampledImages);
            p.descriptors.max_per_stage_resources = limits.maxPerStageResources;
            p.descriptors.max_descriptor_set_samplers = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetSamplers);
            p.descriptors.max_descriptor_set_uniform_buffers = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetUniformBuffers);
            p.descriptors.max_descriptor_set_uniform_buffers_dynamic = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetUniformBuffersDynamic);
            p.descriptors.max_descriptor_set_storage_buffers = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetStorageBuffers);
            p.descriptors.max_descriptor_set_storage_buffers_dynamic = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetStorageBuffersDynamic);
            p.descriptors.max_descriptor_set_sampled_images = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetSampledImages);
            p.descriptors.max_per_stage_input_attachments = std::min(kMaxSlotsPerSet, limits.maxPerStageDescriptorInputAttachments);
            p.descriptors.max_descriptor_set_input_attachments = std::min(kMaxSlotsPerSet, limits.maxDescriptorSetInputAttachments);
            p.descriptors.max_sampler_lod_bias = limits.maxSamplerLodBias;
            p.descriptors.max_sampler_anisotropy = st->features.samplerAnisotropy ? limits.maxSamplerAnisotropy : 1.0f;
            p.descriptors.min_texel_offset = limits.minTexelOffset;
            p.descriptors.max_texel_offset = limits.maxTexelOffset;
            p.descriptors.min_texel_gather_offset = limits.minTexelGatherOffset;
            p.descriptors.max_texel_gather_offset = limits.maxTexelGatherOffset;
            p.descriptors.min_texel_buffer_offset_alignment = limits.minTexelBufferOffsetAlignment;
            if (st->shadow) st->shadow.expose(p);
            p.graphics.max_image_dimension1d = limits.maxImageDimension1D;
            p.graphics.max_image_dimension3d = limits.maxImageDimension3D;
            p.graphics.max_image_array_layers = limits.maxImageArrayLayers;
            p.graphics.max_memory_allocation_count = limits.maxMemoryAllocationCount;
            p.graphics.max_vertex_input_attributes = limits.maxVertexInputAttributes;
            p.graphics.max_vertex_input_bindings = limits.maxVertexInputBindings;
            p.graphics.max_vertex_input_attribute_offset = limits.maxVertexInputAttributeOffset;
            p.graphics.max_vertex_input_binding_stride = limits.maxVertexInputBindingStride;
            p.graphics.max_vertex_output_components = limits.maxVertexOutputComponents;
            if (st->features.shaderClipDistance)
                p.graphics.max_clip_distances = std::min(limits.maxClipDistances, limits.maxCombinedClipAndCullDistances);
            p.graphics.max_fragment_input_components = limits.maxFragmentInputComponents;
            p.graphics.max_color_attachments = std::min(kMaxColorAttachments, limits.maxColorAttachments);
            p.graphics.max_fragment_output_attachments = std::min(kMaxColorAttachments, limits.maxFragmentOutputAttachments);
            p.graphics.max_fragment_combined_output_resources = limits.maxFragmentCombinedOutputResources;
            p.graphics.sub_pixel_precision_bits = limits.subPixelPrecisionBits;
            p.graphics.sub_texel_precision_bits = limits.subTexelPrecisionBits;
            p.graphics.mipmap_precision_bits = limits.mipmapPrecisionBits;
            p.graphics.max_draw_indexed_index_value = limits.maxDrawIndexedIndexValue;
            p.graphics.max_draw_indirect_count = st->features.multiDrawIndirect ? limits.maxDrawIndirectCount : 1;
            p.graphics.max_viewport_dimensions[0] = limits.maxViewportDimensions[0];
            p.graphics.max_viewport_dimensions[1] = limits.maxViewportDimensions[1];
            p.graphics.viewport_bounds_range[0] = limits.viewportBoundsRange[0];
            p.graphics.viewport_bounds_range[1] = limits.viewportBoundsRange[1];
            p.graphics.viewport_sub_pixel_bits = limits.viewportSubPixelBits;
            p.graphics.max_framebuffer_width = limits.maxFramebufferWidth;
            p.graphics.max_framebuffer_height = limits.maxFramebufferHeight;
            if (st->queue.timestampValidBits) {
                p.graphics.timestamp_period = limits.timestampPeriod;
                p.graphics.timestamp_all_stages = limits.timestampComputeAndGraphics;
            }
            p.graphics.max_sample_mask_words = std::min(2u, limits.maxSampleMaskWords);
            p.graphics.framebuffer_color_samples = sample_counts(limits, limits.framebufferColorSampleCounts);
            p.graphics.framebuffer_depth_samples = sample_counts(limits, limits.framebufferDepthSampleCounts);
            p.graphics.framebuffer_stencil_samples = sample_counts(limits, limits.framebufferStencilSampleCounts);
            p.graphics.framebuffer_empty_samples = sample_counts(limits, limits.framebufferNoAttachmentsSampleCounts);
            p.graphics.sampled_color_samples = sample_counts(limits, limits.sampledImageColorSampleCounts);
            p.graphics.sampled_integer_samples = sample_counts(limits, limits.sampledImageIntegerSampleCounts);
            p.graphics.sampled_depth_samples = sample_counts(limits, limits.sampledImageDepthSampleCounts);
            p.graphics.sampled_stencil_samples = sample_counts(limits, limits.sampledImageStencilSampleCounts);
            p.graphics.discrete_queue_priorities = limits.discreteQueuePriorities;
            if (st->features.sampleRateShading) {
                p.graphics.min_interpolation_offset = limits.minInterpolationOffset;
                p.graphics.max_interpolation_offset = limits.maxInterpolationOffset;
                p.graphics.sub_pixel_interpolation_offset_bits = limits.subPixelInterpolationOffsetBits;
            }
            p.graphics.strict_lines = limits.strictLines;
            p.graphics.standard_sample_locations = limits.standardSampleLocations;
            p.graphics.buffer_image_granularity = limits.bufferImageGranularity;
            p.graphics.optimal_buffer_copy_offset_alignment = limits.optimalBufferCopyOffsetAlignment;
            p.graphics.optimal_buffer_copy_row_pitch_alignment = limits.optimalBufferCopyRowPitchAlignment;
            p.graphics.non_coherent_atom_size = limits.nonCoherentAtomSize;
            std::strncpy(p.device_name, st->props.deviceName, sizeof(p.device_name) - 1);
            std::memcpy(p.pipeline_cache_uuid, st->props.pipelineCacheUUID, sizeof(p.pipeline_cache_uuid));
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceQueueFamilies: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            QueueFamilyPropsPayload p{};
            p.queue_flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT;
            if (st->compute()) p.queue_flags |= VK_QUEUE_COMPUTE_BIT;
            p.queue_count = 1;
            p.timestamp_valid_bits = st->queue.timestampValidBits;
            p.min_image_transfer_granularity[0] = st->queue.minImageTransferGranularity.width;
            p.min_image_transfer_granularity[1] = st->queue.minImageTransferGranularity.height;
            p.min_image_transfer_granularity[2] = st->queue.minImageTransferGranularity.depth;
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceMemoryProperties: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            MemoryPropertiesPayload p{};
            p.memory_type_count = std::min<u32>(st->memory.memoryTypeCount, kMaxMemoryTypes);
            p.memory_heap_count = std::min<u32>(st->memory.memoryHeapCount, kMaxMemoryHeaps);
            for (u32 i = 0; i < p.memory_type_count; ++i) {
                p.memory_types[i].property_flags = st->memory.memoryTypes[i].propertyFlags;
                p.memory_types[i].heap_index = st->memory.memoryTypes[i].heapIndex;
            }
            for (u32 i = 0; i < p.memory_heap_count; ++i) {
                p.memory_heaps[i].size = st->memory.memoryHeaps[i].size;
                p.memory_heaps[i].flags = st->memory.memoryHeaps[i].flags;
            }
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::GetPhysicalDeviceFeatures: {
            auto st = physicals.get(read_handle(in, in_size));
            if (!st) return -1;
            out.resize(sizeof(st->features));
            std::memcpy(out.data(), &st->features, out.size());
            return 0;
        }
        case Op::GetFormatProperties:
        case Op::GetImageFormatProperties: {
            if (in_size != sizeof(FormatQuery) &&
                (op != Op::GetImageFormatProperties || in_size != sizeof(ImageFormatQuery))) return -1;
            ImageFormatQuery packet{};
            std::memcpy(&packet, in, in_size);
            const auto& req = packet.base;
            auto pd = physicals.get(req.physical_device);
            if (!pd) return -1;
            if (op == Op::GetFormatProperties) {
                const auto result = format_properties(*pd, req.format);
                out.resize(sizeof(result));
                std::memcpy(out.data(), &result, sizeof(result));
            } else {
                const auto result = image_format_properties(*pd, req, packet.views);
                out.resize(sizeof(result));
                std::memcpy(out.data(), &result, sizeof(result));
            }
            return 0;
        }
        case Op::PresentFrame: {
            if (in_size < sizeof(PresentFrameReq)) return -1;
            PresentFrameReq req{};
            std::memcpy(&req, in, sizeof(req));
            if (in_size != req.packet_size()) return -1;
            const i32 result = present(req, in + sizeof(req));
            out.resize(sizeof(result));
            std::memcpy(out.data(), &result, sizeof(result));
            return 0;
        }
        case Op::ReleaseFrame:
            frame.reset();
            return 0;
        case Op::CreateDevice: {
            CreateDeviceReq req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            auto pd = physicals.get(req.physical);
            if (!pd) return -1;
            auto reply = [&](VkResult result, u64 device = 0) {
                const CreateDeviceReply res{result, 0, device};
                out.resize(sizeof(res));
                std::memcpy(out.data(), &res, sizeof(res));
                return 0;
            };
            if (req.extensions & ~(pd->extensions | kSwapchain)) return reply(VK_ERROR_EXTENSION_NOT_PRESENT);
            if ((req.extensions & kMutableSwapchain) && (req.extensions & kMutableDependencies) != kMutableDependencies)
                return reply(VK_ERROR_EXTENSION_NOT_PRESENT);
            if (!shader_types::valid_extensions(req.extensions)) return reply(VK_ERROR_EXTENSION_NOT_PRESENT);
            if (!shader_types::valid_features(req.shader_features) ||
                req.multiview > 1 || (req.multiview && !(req.extensions & kMultiview)) ||
                (req.shader_features & ~(pd->shader_features & shader_types::enabled_groups(req.extensions))))
                return reply(VK_ERROR_FEATURE_NOT_PRESENT);
            PhysicalDeviceFeaturesPayload available{};
            std::memcpy(&available, &pd->features, sizeof(available));
            for (u32 i = 0; i < 55; ++i)
                if (req.features.fields[i] > available.fields[i]) return reply(VK_ERROR_FEATURE_NOT_PRESENT);
            VkPhysicalDeviceFeatures enabled{};
            std::memcpy(&enabled, &req.features, sizeof(enabled));
            const u32 qfam = pd->graphics_family;
            const float prio = 1.0f;
            VkDeviceQueueCreateInfo qci{};
            qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            qci.queueFamilyIndex = qfam;
            qci.queueCount = 1;
            qci.pQueuePriorities = &prio;
            VkDeviceCreateInfo dci{};
            dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
            dci.queueCreateInfoCount = 1;
            dci.pQueueCreateInfos = &qci;
            VkDevice dev = VK_NULL_HANDLE;
            dci.pEnabledFeatures = &enabled;
            VkPhysicalDeviceShaderDrawParametersFeatures draw{};
            const char* extensions[4]{};
            if (req.extensions & kDrawIndirectCount)
                extensions[dci.enabledExtensionCount++] = VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME;
            if ((req.extensions & kImageFormatList) && pd->format_api.khr)
                extensions[dci.enabledExtensionCount++] = VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME;
            VkPhysicalDeviceBufferDeviceAddressFeatures address{};
            if (req.extensions & kShaderDrawParameters) {
                draw.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;
                draw.shaderDrawParameters = VK_TRUE;
                dci.pNext = &draw;
                if (pd->draw_parameters.offset) {
                    draw.pNext = &address;
                    address.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
                    address.bufferDeviceAddress = VK_TRUE;
                    if (pd->draw_parameters.khr)
                        extensions[dci.enabledExtensionCount++] = VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME;
                }
            }
            VkPhysicalDeviceDescriptorIndexingFeatures indexing{};
            if (pd->shadow && enabled.imageCubeArray) {
                enabled.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
                cube_array::Support::enable(dci, indexing);
            }
            NativeShaderTypes types;
            types.enable(req.shader_features, dci);
            VkPhysicalDeviceMultiviewFeatures views{};
            if (req.multiview) {
                views.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
                views.multiview = VK_TRUE;
                views.pNext = const_cast<void*>(dci.pNext);
                dci.pNext = &views;
            }
            // The native import is private and optional. An advertised
            // but unusable extension must not prevent device creation.
            const char* native = (req.extensions & kSwapchain) ? pd->native_present : nullptr;
            if (native) extensions[dci.enabledExtensionCount++] = native;
            dci.ppEnabledExtensionNames = extensions;
            auto rc = vkCreateDevice(pd->device, &dci, nullptr, &dev);
            if (rc != VK_SUCCESS && native && rc != VK_ERROR_DEVICE_LOST) {
                --dci.enabledExtensionCount;
                native = nullptr;
                dev = VK_NULL_HANDLE;
                rc = vkCreateDevice(pd->device, &dci, nullptr, &dev);
            }
            if (rc != VK_SUCCESS) return reply(rc);
            auto st = std::make_shared<LogicalDeviceState>();
            st->extensions = req.extensions;
            if (req.multiview) st->max_views = pd->multiview.views;
            if (!st->memory_api.load(dev, req.extensions) ||
                ((req.extensions & kDeviceGroup) && !st->group_api.load(dev)) ||
                ((req.extensions & kDrawIndirectCount) && !st->count_api.load(dev))) {
                vkDestroyDevice(dev, nullptr);
                return reply(VK_ERROR_EXTENSION_NOT_PRESENT);
            }
            if (native) st->present_support.load(dev);
            if (req.extensions & kMaintenance1) {
                st->trim_pool = reinterpret_cast<PFN_vkTrimCommandPool>(vkGetDeviceProcAddr(dev, "vkTrimCommandPool"));
                if (!st->trim_pool) {
                    vkDestroyDevice(dev, nullptr);
                    return reply(VK_ERROR_EXTENSION_NOT_PRESENT);
                }
            }
            if (address.bufferDeviceAddress) {
                st->draw_offset = pd->draw_parameters.offset;
                st->get_address = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(
                    vkGetDeviceProcAddr(dev, pd->draw_parameters.function_name()));
                if (!st->get_address) {
                    vkDestroyDevice(dev, nullptr);
                    return reply(VK_ERROR_EXTENSION_NOT_PRESENT);
                }
            }
            st->enabled = enabled;
            st->device = dev;
            st->physical = pd;
            st->queue_family = qfam;
            vkGetDeviceQueue(dev, qfam, 0, &st->queue);
            const u64 dh = devices.insert(std::move(st));
            if (!dh) {
                vkDestroyDevice(dev, nullptr);
                return reply(VK_ERROR_OUT_OF_HOST_MEMORY);
            }
            return reply(VK_SUCCESS, dh);
        }
        case Op::DestroyDevice: {
            const u64 dh = read_handle(in, in_size);
            auto st = devices.get(dh);
            if (!st) return -1;
            devices.erase(dh);
            if (st->device != VK_NULL_HANDLE) {
                vkDeviceWaitIdle(st->device);
                auto owned = [dh](const auto& o) { return o.owner_device == dh; };
                (void)command_buffers.take_if(owned);
                for (auto& p : command_pools.take_if(owned)) vkDestroyCommandPool(p->device, p->pool, nullptr);
                for (auto& pl : pipelines.take_if(owned)) vkDestroyPipeline(pl->device, pl->pipeline, nullptr);
                (void)pipeline_layouts.take_if(owned);
                queries.destroy_device(dh);
                events.destroy_device(dh);
                st->scratch.destroy(st->device);
                descriptors.destroy_device(dh);
                pipeline_objects.destroy_device(dh);
                for (auto& fb : framebuffers.take_if(owned)) vkDestroyFramebuffer(fb->device, fb->fb, nullptr);
                for (auto& rp : render_passes.take_if(owned)) vkDestroyRenderPass(rp->device, rp->rp, nullptr);
                for (auto& iv : image_views.take_if(owned)) vkDestroyImageView(iv->device, iv->view, nullptr);
                for (auto& im : images.take_if(owned)) vkDestroyImage(im->device, im->image, nullptr);
                for (auto& b : buffers.take_if(owned)) b->destroy();
                for (auto& sh : shaders.take_if(owned)) vkDestroyShaderModule(sh->device, sh->module, nullptr);
                for (auto& f : fences.take_if(owned)) vkDestroyFence(f->device, f->fence, nullptr);
                for (auto& s : semaphores.take_if(owned)) vkDestroySemaphore(s->device, s->semaphore, nullptr);
                for (auto& m : memories.take_if(owned)) {
                    if (m->view) exports.erase(m->view->token);
                    m->view.reset();
                    vkFreeMemory(m->device, m->memory, nullptr);
                }
                vkDestroyDevice(st->device, nullptr);
            }
            return 0;
        }
        case Op::DeviceWaitIdle: {
            auto st = devices.get(read_handle(in, in_size));
            if (!st || st->device == VK_NULL_HANDLE) return -1;
            if (vkDeviceWaitIdle(st->device) != VK_SUCCESS) return -1;
            st->submissions.finish(memories, st->submissions.serial);
            return 0;
        }
        case Op::QueueWaitIdle: {
            auto st = devices.get(read_handle(in, in_size));
            if (!st || st->queue == VK_NULL_HANDLE) return -1;
            if (vkQueueWaitIdle(st->queue) != VK_SUCCESS) return -1;
            st->submissions.finish(memories, st->submissions.serial);
            return 0;
        }
        case Op::RunTriangleTest: {
            const u64 ph = in_size >= sizeof(u64) ? read_handle(in, in_size)
                                                  : (physical_handles.empty() ? 0 : physical_handles[0]);
            auto pd = physicals.get(ph);
            if (!pd) return -1;
            TriangleTestPayload res{};
            (void)run_triangle_test(pd->device, &res);
            out.resize(sizeof(res));
            std::memcpy(out.data(), &res, sizeof(res));
            return 0;
        }
        case Op::QueryPool: return queries.control(*this, {in, in_size}, out);
        case Op::Event: return events.control(*this, {in, in_size}, out);
        case Op::PipelineObjects: return pipeline_objects.control(*this, {in, in_size}, out);
        case Op::CreateShaderModule: {
            if (in_size < sizeof(CreateShaderModuleReq)) return -1;
            CreateShaderModuleReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev || req.code_size != in_size - sizeof(req)) return -1;
            u64 handle = 0;
            if (pipeline_objects.shader(*this, *dev, req.device, in + sizeof(req), req.code_size, handle) != VK_SUCCESS)
                return -1;
            out.resize(sizeof(handle));
            std::memcpy(out.data(), &handle, sizeof(handle));
            return 0;
        }
        case Op::DestroyShaderModule: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = shaders.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            shaders.erase(req.handle);
            if (st->module != VK_NULL_HANDLE) vkDestroyShaderModule(st->device, st->module, nullptr);
            return 0;
        }
        case Op::CreatePresentBuffer: {
            if (in_size != sizeof(CreatePresentBufferReq)) return -1;
            CreatePresentBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev || !req.width || req.width > kPresentLimit || !req.height || req.height > kPresentLimit) return -1;
            CreatePresentBufferReply reply{};
            auto native = std::make_unique<NativePresentBuffer>();
            if (native->create(dev->present_support, dev->device, dev->physical->memory, req)) {
                auto b = std::make_shared<BufferState>();
                b->device = dev->device;
                b->owner_device = req.device;
                b->size = u64(req.width) * req.height * 4;
                b->buffer = native->buffer;
                b->native = std::move(native);
                reply.buffer = buffers.insert(std::move(b));
            }
            out.resize(sizeof(reply));
            std::memcpy(out.data(), &reply, sizeof(reply));
            return 0;
        }
        case Op::CreateBuffer: {
            if (in_size < sizeof(CreateBufferReq)) return -1;
            CreateBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev || !req.size) return -1;
            VkBufferCreateInfo bci{};
            bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bci.size = req.size;
            bci.usage = req.usage;
            const bool indirect = dev->draw_offset && (bci.usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
            if (indirect) bci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
            bci.sharingMode = static_cast<VkSharingMode>(req.sharing_mode);
            VkBuffer buf = VK_NULL_HANDLE;
            if (vkCreateBuffer(dev->device, &bci, nullptr, &buf) != VK_SUCCESS || buf == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<BufferState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->buffer = buf;
            st->addressable = indirect;
            st->size = req.size;
            const u64 h = buffers.insert(std::move(st));
            if (!h) {
                vkDestroyBuffer(dev->device, buf, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyBuffer: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            buffers.erase(req.handle);
            st->destroy();
            return 0;
        }
        case Op::GetBufferMemoryRequirements: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            const auto& p = st->requirements.get(dev->memory_api, st->device, st->buffer, VK_NULL_HANDLE);
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::MapAllocation: {
            MapAllocationReq req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            auto m = memories.get(req.memory);
            if (!m || m->owner_device != req.device) return -1;
            MapAllocationReply reply{m->begin_map(req.offset, req.size), 0, 0};
            if (reply.result == VK_SUCCESS) {
                do {
                    reply.token = kMappedAllocation | (next_mem_id++ & (kStagedBlob - 1));
                } while (exports.contains(reply.token));
                reply.view_size = m->view->bytes;
                m->view->token = reply.token;
                exports.emplace(reply.token, req.memory);
            }
            out.resize(sizeof(reply));
            std::memcpy(out.data(), &reply, sizeof(reply));
            return 0;
        }
        case Op::UnmapAllocation: {
            DestroyResourceReq req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            auto m = memories.get(req.handle);
            if (!m || m->owner_device != req.device || !m->view) return -1;
            if (m->coherent()) m->upload(m->view->begin, m->view->end);
            exports.erase(m->view->token);
            m->view.reset();
            return 0;
        }
        case Op::SyncMapped: {
            RecordReader ranges{in, in_size};
            SyncMappedReq req{};
            if (!ranges.take(req) || !req.count || req.flush > 1 ||
                u64(req.count) * sizeof(MappedRange) != ranges.left) return -1;
            VkResult result = VK_SUCCESS;
            for (u32 i = 0; i < req.count; ++i) {
                MappedRange r{};
                if (!ranges.take(r)) return -1;
                auto m = memories.get(r.memory);
                if (!m || m->owner_device != req.device) return -1;
                result = m->synchronize(r.offset, r.size, req.flush);
                if (result != VK_SUCCESS) break;
            }
            out.resize(sizeof(result));
            std::memcpy(out.data(), &result, sizeof(result));
            return 0;
        }
        case Op::SubresourceLayout: {
            SubresourceReq req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            auto image = images.get(req.image);
            if (!image || image->owner_device != req.device || !image->linear) return -1;
            VkImageSubresource sub{req.aspect, req.level, req.layer};
            VkSubresourceLayout layout{};
            vkGetImageSubresourceLayout(image->device, image->image, &sub, &layout);
            const SubresourceLayout reply{layout.offset, layout.size, layout.rowPitch, layout.arrayPitch, layout.depthPitch};
            out.resize(sizeof(reply));
            std::memcpy(out.data(), &reply, sizeof(reply));
            return 0;
        }
        case Op::AllocateMemory: {
            if (in_size != sizeof(AllocateMemoryReq)) return -1;
            AllocateMemoryReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto reply = [&](VkResult result, u64 memory = 0) {
                const AllocateMemoryReply res{result, 0, memory};
                out.resize(sizeof(res));
                std::memcpy(out.data(), &res, sizeof(res));
                return 0;
            };
            auto dev = devices.get(req.device);
            if (!dev || req.reserved || !req.size || req.memory_type_index >= dev->physical->memory.memoryTypeCount ||
                (req.dedicated_buffer && req.dedicated_image)) return reply(VK_ERROR_INITIALIZATION_FAILED);
            if (req.size > kMaxMemoryMapBytes) return reply(VK_ERROR_OUT_OF_DEVICE_MEMORY);

            VkMemoryAllocateInfo mai{};
            mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = req.memory_type_index;
            VkMemoryDedicatedAllocateInfo dedicated{};
            bool may_need_address = true;
            if (req.dedicated_buffer || req.dedicated_image) {
                if (!dev->memory_api.dedicated) return reply(VK_ERROR_EXTENSION_NOT_PRESENT);
                dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
                mai.pNext = &dedicated;
                auto fits = [&](ResourceMemory& requirements) {
                    requirements.get(dev->memory_api, dev->device, dedicated.buffer, dedicated.image);
                    return requirements.fits(req.size, req.memory_type_index, 0);
                };
                if (req.dedicated_buffer) {
                    auto buffer = buffers.get(req.dedicated_buffer);
                    if (!buffer || buffer->native || buffer->owner_device != req.device)
                        return reply(VK_ERROR_INITIALIZATION_FAILED);
                    dedicated.buffer = buffer->buffer;
                    may_need_address = buffer->addressable;
                    if (!fits(buffer->requirements)) return reply(VK_ERROR_INITIALIZATION_FAILED);
                } else {
                    auto image = images.get(req.dedicated_image);
                    if (!image || image->owner_device != req.device) return reply(VK_ERROR_INITIALIZATION_FAILED);
                    dedicated.image = image->image;
                    may_need_address = false;
                    if (!fits(image->requirements)) return reply(VK_ERROR_INITIALIZATION_FAILED);
                }
            }

            // Keep device addresses available to indirect draws. For a
            // regular suballocation its eventual resource is still unknown.
            VkMemoryAllocateFlagsInfo flags{};
            if (dev->draw_offset && may_need_address) {
                flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
                flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
                flags.pNext = mai.pNext;
                mai.pNext = &flags;
            }
            VkDeviceMemory mem = VK_NULL_HANDLE;
            const VkResult rc = vkAllocateMemory(dev->device, &mai, nullptr, &mem);
            if (rc != VK_SUCCESS) return reply(rc);
            if (!mem) return reply(VK_ERROR_OUT_OF_DEVICE_MEMORY);
            auto st = std::make_shared<MemoryState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->memory = mem;
            st->type_index = req.memory_type_index;
            st->dedicated_buffer = req.dedicated_buffer;
            st->dedicated_image = req.dedicated_image;
            st->properties = dev->physical->memory.memoryTypes[req.memory_type_index].propertyFlags;
            st->atom = std::max<u64>(1, dev->physical->props.limits.nonCoherentAtomSize);
            st->size = req.size;
            const u64 h = memories.insert(std::move(st));
            if (!h) {
                vkFreeMemory(dev->device, mem, nullptr);
                return reply(VK_ERROR_OUT_OF_HOST_MEMORY);
            }
            return reply(VK_SUCCESS, h);
        }
        case Op::GetDeviceMemoryCommitment: {
            DestroyResourceReq req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            auto st = memories.get(req.handle);
            if (!st || st->owner_device != req.device ||
                !(st->properties & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) return -1;
            VkDeviceSize committed{};
            vkGetDeviceMemoryCommitment(st->device, st->memory, &committed);
            out.resize(sizeof(committed));
            std::memcpy(out.data(), &committed, sizeof(committed));
            return 0;
        }
        case Op::FreeMemory: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = memories.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            if (st->view) exports.erase(st->view->token);
            st->view.reset();
            if (!st->pending.empty()) {
                if (auto dev = devices.get(req.device)) dev->submissions.pending.erase(req.handle);
            }
            memories.erase(req.handle);
            if (st->memory != VK_NULL_HANDLE) vkFreeMemory(st->device, st->memory, nullptr);
            return 0;
        }
        case Op::BindBufferMemory:
        case Op::BindImageMemory: {
            if (!in_size || in_size > kMaxQueryBytes || in_size % sizeof(BindMemoryReq)) return -1;
            const u32 count = in_size / sizeof(BindMemoryReq);
            u64 device{};
            std::memcpy(&device, in, sizeof(device));
            auto dev = devices.get(device);
            if (!dev) return -1;
            const i32 result = op == Op::BindBufferMemory ?
                bind_memory_packet(*dev, device, in, count, buffers, memories) :
                bind_memory_packet(*dev, device, in, count, images, memories);
            out.resize(sizeof(result));
            std::memcpy(out.data(), &result, sizeof(result));
            return 0;
        }
        case Op::CreateImage: {
            if (in_size != sizeof(CreateImageReq) && in_size != sizeof(ImageWithFormatsReq)) return -1;
            ImageWithFormatsReq packet{};
            std::memcpy(&packet, in, in_size);
            const auto& req = packet.base;
            auto dev = devices.get(req.device);
            if (!dev || !req.width || !req.height || !req.depth || !req.mip_levels || !req.array_layers ||
                req.image_type > VK_IMAGE_TYPE_3D || (req.image_type == VK_IMAGE_TYPE_3D && req.array_layers != 1) ||
                (req.flags & ~image_flags(req.image_type, dev->extensions))) return -1;
            if (req.presentable && (req.presentable != 1 || !(dev->extensions & kSwapchain) ||
                                    !(req.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))) return -1;
            if ((req.usage & VK_IMAGE_USAGE_STORAGE_BIT) && !dev->physical->compute()) return -1;
            if (!sample_bit(req.samples)) return -1;
            if (req.samples != VK_SAMPLE_COUNT_1_BIT &&
                (req.image_type != VK_IMAGE_TYPE_2D || req.tiling != VK_IMAGE_TILING_OPTIMAL || req.mip_levels != 1 ||
                 (req.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) || (req.usage & VK_IMAGE_USAGE_STORAGE_BIT))) return -1;
            VkImageCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ImageFormatList list;
            if (!list.decode(dev->extensions, req.format, req.flags, packet.views)) return -1;
            if (list.info.viewFormatCount) ici.pNext = &list.info;
            ici.flags = req.flags;
            ici.imageType = static_cast<VkImageType>(req.image_type);
            ici.format = static_cast<VkFormat>(req.format);
            ici.extent = {req.width, req.height, req.depth};
            ici.mipLevels = req.mip_levels;
            ici.arrayLayers = req.array_layers;
            ici.samples = static_cast<VkSampleCountFlagBits>(req.samples);
            ici.tiling = static_cast<VkImageTiling>(req.tiling);
            ici.usage = req.usage;
            ici.sharingMode = static_cast<VkSharingMode>(req.sharing_mode);
            ici.initialLayout = static_cast<VkImageLayout>(req.initial_layout);
            VkImage img = VK_NULL_HANDLE;
            if (vkCreateImage(dev->device, &ici, nullptr, &img) != VK_SUCCESS || img == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<ImageState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->image = img;
            st->extent = ici.extent;
            st->type = ici.imageType;
            st->flags = ici.flags;
            st->usage = ici.usage;
            st->views = packet.views;
            st->presentable = req.presentable != 0;
            st->mips = ici.mipLevels;
            st->layers = ici.arrayLayers;
            st->linear = ici.tiling == VK_IMAGE_TILING_LINEAR;
            st->format = ici.format;
            if (maleoon_916(dev->physical->props) &&
                (ici.format < VK_FORMAT_D16_UNORM || ici.format > VK_FORMAT_D32_SFLOAT_S8_UINT))
                st->pitch_slice_limit = std::max(ici.arrayLayers, ici.extent.depth);
            st->samples = ici.samples;
            const u64 h = images.insert(std::move(st));
            if (!h) {
                vkDestroyImage(dev->device, img, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyImage: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = images.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            images.erase(req.handle);
            if (st->image != VK_NULL_HANDLE) vkDestroyImage(st->device, st->image, nullptr);
            return 0;
        }
        case Op::GetImageMemoryRequirements: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = images.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            const auto& p = st->requirements.get(dev->memory_api, st->device, VK_NULL_HANDLE, st->image);
            out.resize(sizeof(p));
            std::memcpy(out.data(), &p, sizeof(p));
            return 0;
        }
        case Op::CreateImageView: {
            if (in_size < sizeof(CreateImageViewReq)) return -1;
            CreateImageViewReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto ist = images.get(req.image);
            if (!ist || ist->owner_device != req.device) return -1;
            if (ist->views.any() && !ist->views.has(req.format)) return -1;
            // For 2D views into a volume, baseArrayLayer selects a depth
            // slice of the chosen mip, not a layer of the parent image.
            if (ist->type == VK_IMAGE_TYPE_3D && req.view_type != VK_IMAGE_VIEW_TYPE_3D && !ist->slice_view(req))
                return -1;
            u32 shadow_layers = 0;
            if (req.view_type == VK_IMAGE_VIEW_TYPE_CUBE || req.view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
                if (!(ist->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) || req.base_array_layer >= ist->layers)
                    return -1;
                const auto left = ist->layers - req.base_array_layer;
                const auto count = req.layer_count == VK_REMAINING_ARRAY_LAYERS ? left : req.layer_count;
                if (!count || count > left || count % 6 || (req.view_type == VK_IMAGE_VIEW_TYPE_CUBE && count != 6))
                    return -1;
                if (req.view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
                    auto dev = devices.get(req.device);
                    if (!dev || !dev->enabled.imageCubeArray) return -1;
                    if (dev->physical->shadow && (req.aspect_mask & VK_IMAGE_ASPECT_DEPTH_BIT)) shadow_layers = count;
                }
            }
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            VkImageViewUsageCreateInfo restriction{};
            if (req.usage) {
                auto dev = devices.get(req.device);
                if (!dev || !(dev->extensions & kMaintenance2) || (req.usage & ~ist->usage)) return -1;
                restriction.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
                restriction.usage = req.usage;
                // PRESENT_SRC on a Win32 swapchain becomes TRANSFER_SRC
                // for the private copy. This hidden usage must also remain
                // valid on a restricted view used as a render-pass attachment.
                if (ist->presentable) restriction.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                ivci.pNext = &restriction;
            }
            ivci.image = ist->image;
            ivci.viewType = static_cast<VkImageViewType>(req.view_type);
            ivci.format = static_cast<VkFormat>(req.format);
            ivci.components = {VkComponentSwizzle(req.components[0]), VkComponentSwizzle(req.components[1]),
                               VkComponentSwizzle(req.components[2]), VkComponentSwizzle(req.components[3])};
            ivci.subresourceRange = {req.aspect_mask, req.base_mip_level, req.level_count,
                                     req.base_array_layer, req.layer_count};
            VkImageView view = VK_NULL_HANDLE;
            if (vkCreateImageView(ist->device, &ivci, nullptr, &view) != VK_SUCCESS || view == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<ImageViewState>();
            st->owner_device = req.device;
            st->device = ist->device;
            st->view = view;
            st->layers = req.layer_count;
            if (req.layer_count == VK_REMAINING_ARRAY_LAYERS) {
                const u32 end = ist->type == VK_IMAGE_TYPE_3D && req.view_type != VK_IMAGE_VIEW_TYPE_3D ?
                    ist->mip_depth(req.base_mip_level) : ist->layers;
                if (req.base_array_layer < end) st->layers = end - req.base_array_layer;
            }
            if (shadow_layers && (!req.usage || (req.usage & VK_IMAGE_USAGE_SAMPLED_BIT)))
                st->shadow = std::make_shared<cube_array::View>(ist->device, ivci, shadow_layers, req.usage);
            st->range = ist->range;
            const u64 h = image_views.insert(std::move(st));
            if (!h) {
                vkDestroyImageView(ist->device, view, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyImageView: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = image_views.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            image_views.erase(req.handle);
            if (st->view != VK_NULL_HANDLE) vkDestroyImageView(st->device, st->view, nullptr);
            return 0;
        }
        case Op::CreateFence: {
            if (in_size < sizeof(CreateFenceReq)) return -1;
            CreateFenceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            VkFenceCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            fci.flags = req.flags;
            VkFence f = VK_NULL_HANDLE;
            if (vkCreateFence(dev->device, &fci, nullptr, &f) != VK_SUCCESS || f == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<FenceState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->fence = f;
            st->initially_signaled = (req.flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
            const u64 h = fences.insert(std::move(st));
            if (!h) {
                vkDestroyFence(dev->device, f, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyFence: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            fences.erase(req.handle);
            if (st->fence != VK_NULL_HANDLE) vkDestroyFence(st->device, st->fence, nullptr);
            return 0;
        }
        case Op::GetFenceStatus: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            const i32 status = static_cast<i32>(vkGetFenceStatus(st->device, st->fence));
            if (status == VK_SUCCESS && st->serial) {
                if (auto dev = devices.get(req.device)) dev->submissions.finish(memories, st->serial);
            }
            out.resize(sizeof(i32));
            std::memcpy(out.data(), &status, sizeof(status));
            return 0;
        }
        case Op::WaitForFences: {
            if (in_size < sizeof(WaitFenceReq)) return -1;
            WaitFenceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.fence);
            if (!st || st->owner_device != req.device) return -1;
            const i32 res = static_cast<i32>(vkWaitForFences(st->device, 1, &st->fence, VK_TRUE, req.timeout_ns));
            if (res == VK_SUCCESS && st->serial) {
                if (auto dev = devices.get(req.device)) dev->submissions.finish(memories, st->serial);
            }
            out.resize(sizeof(i32));
            std::memcpy(out.data(), &res, sizeof(res));
            return 0;
        }
        case Op::ResetFences: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = fences.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            if (vkResetFences(st->device, 1, &st->fence) != VK_SUCCESS) return -1;
            st->reset();
            return 0;
        }
        case Op::CreateSemaphore: {
            const u64 dh = read_handle(in, in_size);
            auto dev = devices.get(dh);
            if (!dev) return -1;
            VkSemaphoreCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            VkSemaphore sem = VK_NULL_HANDLE;
            if (vkCreateSemaphore(dev->device, &sci, nullptr, &sem) != VK_SUCCESS || sem == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<SemaphoreState>();
            st->owner_device = dh;
            st->device = dev->device;
            st->semaphore = sem;
            const u64 h = semaphores.insert(std::move(st));
            if (!h) {
                vkDestroySemaphore(dev->device, sem, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroySemaphore: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = semaphores.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            semaphores.erase(req.handle);
            if (st->semaphore != VK_NULL_HANDLE) vkDestroySemaphore(st->device, st->semaphore, nullptr);
            return 0;
        }
        case Op::CreateCommandPool: {
            if (in_size < sizeof(CreateCommandPoolReq)) return -1;
            CreateCommandPoolReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            VkCommandPoolCreateInfo cpci{};
            cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            if (req.queue_family_index) return -1;
            cpci.queueFamilyIndex = dev->queue_family;
            cpci.flags = req.flags;
            VkCommandPool pool = VK_NULL_HANDLE;
            if (vkCreateCommandPool(dev->device, &cpci, nullptr, &pool) != VK_SUCCESS || pool == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<CommandPoolState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->pool = pool;
            const u64 h = command_pools.insert(std::move(st));
            if (!h) {
                vkDestroyCommandPool(dev->device, pool, nullptr);
                return -1;
            }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(u64));
            return 0;
        }
        case Op::DestroyCommandPool: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_pools.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            command_pools.erase(req.handle);
            (void)command_buffers.take_if([&](const CommandBufferState& c) { return c.pool == st->pool; });  // they go with it
            if (st->pool != VK_NULL_HANDLE) vkDestroyCommandPool(st->device, st->pool, nullptr);
            return 0;
        }
        case Op::TrimCommandPool: {
            if (in_size != sizeof(ResetCommandPoolReq)) return -1;
            ResetCommandPoolReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            auto pool = command_pools.get(req.pool);
            if (!dev || !dev->trim_pool || req.flags || req.reserved || !pool || pool->owner_device != req.device)
                return -1;
            dev->trim_pool(dev->device, pool->pool, 0);
            return 0;
        }
        case Op::ResetCommandPool: {
            if (in_size < sizeof(ResetCommandPoolReq)) return -1;
            ResetCommandPoolReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_pools.get(req.pool);
            if (!st || st->owner_device != req.device) return -1;
            if (vkResetCommandPool(st->device, st->pool, req.flags) != VK_SUCCESS) return -1;
            command_buffers.for_each([&](CommandBufferState& cs) {
                if (cs.owner_device != req.device || cs.pool != st->pool) return;
                cs.invalidate();
            });
            return 0;
        }
        case Op::GetRenderAreaGranularity: {
            DestroyResourceReq req{};
            if (in_size != sizeof(req)) return -1;
            std::memcpy(&req, in, sizeof(req));
            auto pass = render_passes.get(req.handle);
            if (!pass || pass->owner_device != req.device) return -1;
            VkExtent2D result{};
            vkGetRenderAreaGranularity(pass->device, pass->rp, &result);
            out.resize(sizeof(result));
            std::memcpy(out.data(), &result, sizeof(result));
            return 0;
        }
        case Op::CreateRenderPass: {
            if (in_size < sizeof(CreateRenderPassReq)) return -1;
            CreateRenderPassReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            PassPacket packet;
            if (!packet.decode({in + sizeof(req), u32(in_size - sizeof(req))}, req,
                               dev->extensions & kMaintenance2, dev->max_views))
                return -1;
            if (dev->draw_offset) {
                for (auto& dep : packet.dependencies) {
                    dep.srcStageMask = draw_parameters::stages(dep.srcStageMask);
                    dep.dstStageMask = draw_parameters::stages(dep.dstStageMask);
                    dep.srcAccessMask = draw_parameters::access(dep.srcAccessMask);
                    dep.dstAccessMask = draw_parameters::access(dep.dstAccessMask);
                }
            }
            const auto& limits = dev->physical->props.limits;
            for (const auto& sub : packet.subpasses)
                if (sub.colorAttachmentCount > limits.maxColorAttachments ||
                    sub.inputAttachmentCount > limits.maxPerStageDescriptorInputAttachments) return -1;
            VkRenderPass rp = VK_NULL_HANDLE;
            if (vkCreateRenderPass(dev->device, &packet.info, nullptr, &rp) != VK_SUCCESS || rp == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<RenderPassState>();
            st->owner_device = req.device;
            st->device = dev->device;
            st->rp = rp;
            st->attachment_count = req.attachment_count;
            st->subpasses = std::move(packet.states);
            st->views = std::move(packet.views);
            const u64 h = render_passes.insert(std::move(st));
            if (!h) { vkDestroyRenderPass(dev->device, rp, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyRenderPass: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = render_passes.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            render_passes.erase(req.handle);
            vkDestroyRenderPass(st->device, st->rp, nullptr);
            return 0;
        }
        case Op::CreateFramebuffer: {
            if (in_size < sizeof(CreateFramebufferReq)) return -1;
            CreateFramebufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto rps = render_passes.get(req.render_pass);
            if (!rps || rps->owner_device != req.device || rps->attachment_count != req.attachment_count ||
                !req.width || !req.height || !req.layers || (rps->views && req.layers != 1)) return -1;
            RecordReader arrays{in + sizeof(req), u32(in_size - sizeof(req))};
            auto st = std::make_shared<FramebufferState>();
            std::vector<VkImageView> views(req.attachment_count);
            for (u32 i = 0; i < req.attachment_count; ++i) {
                u64 h;
                if (!arrays.take(h)) return -1;
                auto ivs = image_views.get(h);
                if (!ivs || ivs->owner_device != req.device) return -1;
                if (rps->views && ivs->layers < 32 && (rps->views->attachment_masks[i] >> ivs->layers)) return -1;
                views[i] = ivs->view;
                if (ivs->range.memory) st->ranges.push_back(ivs->range);
            }
            if (arrays.left) return -1;
            VkFramebufferCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fci.renderPass = rps->rp;
            fci.attachmentCount = req.attachment_count;
            fci.pAttachments = views.data();
            fci.width = req.width;
            fci.height = req.height;
            fci.layers = req.layers;
            VkFramebuffer fb = VK_NULL_HANDLE;
            if (vkCreateFramebuffer(rps->device, &fci, nullptr, &fb) != VK_SUCCESS || fb == VK_NULL_HANDLE) return -1;
            st->owner_device = req.device;
            st->device = rps->device;
            st->fb = fb;
            const u64 h = framebuffers.insert(std::move(st));
            if (!h) { vkDestroyFramebuffer(rps->device, fb, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyFramebuffer: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = framebuffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            framebuffers.erase(req.handle);
            vkDestroyFramebuffer(st->device, st->fb, nullptr);
            return 0;
        }
        case Op::Descriptors: return descriptors.control(*this, {in, in_size}, out);
        case Op::CreatePipelineLayout: {
            RecordReader arrays{in, in_size};
            PipelineLayoutReq req{};
            std::vector<VkPushConstantRange> ranges;
            if (!arrays.take(req) || req.set_count > kMaxBoundSets) return -1;
            const u64 dh = req.device;
            auto dev = devices.get(dh);
            if (!dev) return -1;
            auto st = std::make_shared<PipelineLayoutState>();
            if (dev->extensions & kPushDescriptor) st->push_plan = std::make_shared<DescriptorResources::PushPlan>();
            VkDescriptorSetLayout sets[kMaxBoundSets]{};
            for (u32 i = 0; i < req.set_count; ++i) {
                u64 handle = 0;
                if (!arrays.take(handle)) return -1;
                auto source = descriptors.layout(handle, req.device, st->shadow, i);
                if (!source || (st->push_plan && !st->push_plan->add(source))) return -1;
                sets[i] = source->object;
            }
            if (!arrays.array(req.push_count, ranges) || arrays.left) return -1;
            if (st->push_plan) st->push_plan->constants = ranges;
            if (!st->parameters.prepare(dev->draw_offset, ranges)) return -1;
            VkPipelineLayoutCreateInfo lci{};
            lci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            lci.setLayoutCount = req.set_count;
            lci.pSetLayouts = sets;
            lci.pushConstantRangeCount = u32(ranges.size());
            lci.pPushConstantRanges = ranges.data();
            VkPipelineLayout lo = VK_NULL_HANDLE;
            if (vkCreatePipelineLayout(dev->device, &lci, nullptr, &lo) != VK_SUCCESS || lo == VK_NULL_HANDLE) return -1;
            st->owner_device = dh;
            st->device = dev->device;
            st->layout = lo;
            st->set_count = req.set_count;
            const u64 h = pipeline_layouts.insert(std::move(st));
            if (!h) return -1;
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyPipelineLayout: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = pipeline_layouts.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            pipeline_layouts.erase(req.handle);
            return 0;
        }
        case Op::CreateComputePipeline: {
            const auto reply = create_compute(*this, {in, in_size});
            out.resize(sizeof(reply));
            std::memcpy(out.data(), &reply, sizeof(reply));
            return 0;
        }
        case Op::CreateGraphicsPipeline: {
            if (in_size < sizeof(CreateGraphicsPipelineReq)) return -1;
            CreateGraphicsPipelineReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto rps = render_passes.get(req.render_pass);
            auto los = pipeline_layouts.get(req.layout);
            auto vsh = shaders.get(req.vert_shader);
            auto fsh = shaders.get(req.frag_shader);
            if (!rps || req.subpass >= rps->subpasses.size() || !los || !vsh || (req.frag_shader && !fsh)) return -1;
            const auto& sub = rps->subpasses[req.subpass];
            auto dev = devices.get(req.device);
            if (!dev) return -1;
            const auto& enabled = dev->enabled;
            if (rps->owner_device != req.device || los->owner_device != req.device ||
                vsh->owner_device != req.device || (fsh && fsh->owner_device != req.device)) return -1;
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            cube_array::Linked linked[2];
            if (!linked[0].link(*vsh, los->shadow, stages[0].module)) return -1;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            if (fsh && !linked[1].link(*fsh, los->shadow, stages[1].module)) return -1;
            stages[1].pName = "main";
            const auto& state = req.state;
            if ((state.depth_stencil.bounds_test && !enabled.depthBounds) ||
                (state.depth_clamp && !enabled.depthClamp) || (state.bias_clamp != 0 && !enabled.depthBiasClamp) ||
                state.polygon_mode > VK_POLYGON_MODE_POINT || (state.polygon_mode && !enabled.fillModeNonSolid) ||
                (state.alpha_to_one && !enabled.alphaToOne) || (state.sample_shading && !enabled.sampleRateShading))
                return -1;
            RecordReader arrays{in + sizeof(req), u32(in_size - sizeof(req))};
            VkPipelineColorBlendAttachmentState colors[kMaxColorAttachments]{};
            BlendAttachment first{};
            for (u32 i = 0; i < sub.color_count; ++i) {
                BlendAttachment a{};
                if (!arrays.take(a) || a.src_color > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE ||
                    a.dst_color > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE || a.src_alpha > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE ||
                    a.dst_alpha > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE || a.color_op > VK_BLEND_OP_MAX ||
                    a.alpha_op > VK_BLEND_OP_MAX || (a.write_mask & ~15u)) return -1;
                if (!i) first = a;
                else if (!enabled.independentBlend && std::memcmp(&a, &first, sizeof(a))) return -1;
                colors[i] = {a.blend, VkBlendFactor(a.src_color), VkBlendFactor(a.dst_color), VkBlendOp(a.color_op),
                             VkBlendFactor(a.src_alpha), VkBlendFactor(a.dst_alpha), VkBlendOp(a.alpha_op), a.write_mask};
            }
            std::vector<VkVertexInputBindingDescription> bindings;
            std::vector<VkVertexInputAttributeDescription> attributes;
            if (!arrays.array(state.binding_count, bindings) || !arrays.array(state.attribute_count, attributes) ||
                (state.dynamic_mask & ~kDynamicStates) ||
                (state.flags & ~(3u | ((dev->extensions & kDeviceGroup) ? kViewFromDevice : 0u)))) return -1;
            PipelineStageParameters parameters[2];
            if (!parameters[0].decode(arrays, stages[0]) || (fsh && !parameters[1].decode(arrays, stages[1])) ||
                arrays.left) return -1;
            VkPipelineVertexInputStateCreateInfo vis{};
            vis.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            vis.vertexBindingDescriptionCount = state.binding_count;
            vis.pVertexBindingDescriptions = bindings.data();
            vis.vertexAttributeDescriptionCount = state.attribute_count;
            vis.pVertexAttributeDescriptions = attributes.data();
            VkPipelineInputAssemblyStateCreateInfo ias{};
            ias.primitiveRestartEnable = state.primitive_restart;
            ias.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            ias.topology = static_cast<VkPrimitiveTopology>(req.topology);
            VkViewport vp{req.viewport[0], req.viewport[1], req.viewport[2], req.viewport[3], req.viewport[4], req.viewport[5]};
            VkRect2D sc{{req.scissor_x, req.scissor_y}, {req.scissor_width, req.scissor_height}};
            VkPipelineViewportStateCreateInfo vps{};
            vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            vps.viewportCount = 1;
            vps.pViewports = &vp;
            vps.scissorCount = 1;
            vps.pScissors = &sc;
            VkPipelineRasterizationStateCreateInfo rs{};
            rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            rs.depthClampEnable = state.depth_clamp;
            rs.polygonMode = VkPolygonMode(state.polygon_mode);
            rs.cullMode = req.cull_mode;
            rs.frontFace = static_cast<VkFrontFace>(req.front_face);
            rs.lineWidth = req.line_width;
            rs.depthBiasEnable = state.depth_bias;
            rs.depthBiasConstantFactor = state.bias_constant;
            rs.depthBiasClamp = state.bias_clamp;
            rs.depthBiasSlopeFactor = state.bias_slope;
            VkPipelineMultisampleStateCreateInfo ms{};
            ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            if (!sample_bit(state.samples) || (sub.samples && state.samples != sub.samples)) return -1;
            ms.rasterizationSamples = VkSampleCountFlagBits(state.samples);
            ms.pSampleMask = state.sample_mask;
            ms.alphaToCoverageEnable = state.alpha_to_coverage;
            ms.alphaToOneEnable = state.alpha_to_one;
            ms.sampleShadingEnable = state.sample_shading;
            ms.minSampleShading = state.min_sample_shading;
            VkPipelineColorBlendStateCreateInfo cb{};
            cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            cb.attachmentCount = sub.color_count;
            cb.pAttachments = colors;
            std::memcpy(cb.blendConstants, state.blend_constants, sizeof(cb.blendConstants));
            const auto depth = decode_depth_stencil(state.depth_stencil);
            VkDynamicState dynamic[9]{};
            VkPipelineDynamicStateCreateInfo ds{};
            ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            ds.pDynamicStates = dynamic;
            for (u32 i = 0; i < std::size(dynamic); ++i)
                if (state.dynamic_mask & (1u << i)) dynamic[ds.dynamicStateCount++] = VkDynamicState(i);
            VkGraphicsPipelineCreateInfo pci{};
            pci.flags = state.flags;
            pci.pDynamicState = ds.dynamicStateCount ? &ds : nullptr;
            pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            pci.stageCount = fsh ? 2 : 1;
            pci.pStages = stages;
            pci.pVertexInputState = &vis;
            pci.pInputAssemblyState = &ias;
            pci.pViewportState = &vps;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pColorBlendState = sub.color_count ? &cb : nullptr;
            pci.pDepthStencilState = sub.has_depth ? &depth : nullptr;
            pci.layout = los->layout;
            pci.renderPass = rps->rp;
            pci.subpass = req.subpass;
            VkPipeline pl = VK_NULL_HANDLE;
            const auto cache = pipeline_objects.get(req.device, req.cache);
            if (req.cache && !cache) return -1;
            if (vkCreateGraphicsPipelines(rps->device, cache, 1, &pci, nullptr, &pl) != VK_SUCCESS || pl == VK_NULL_HANDLE)
                return -1;
            auto st = std::make_shared<PipelineState>();
            st->owner_device = req.device;
            st->device = rps->device;
            st->pipeline = pl;
            if (vsh->draw_parameters) st->parameter_layout = los;
            for (const auto& a : attributes) {
                for (const auto& b : bindings) {
                    if (a.binding != b.binding) continue;
                    const u64 size = texel_bytes(a.format);
                    st->attributes.push_back({b.binding, b.stride, b.inputRate == VK_VERTEX_INPUT_RATE_INSTANCE,
                                              a.offset, a.offset + size});
                    break;
                }
            }
            const u64 h = pipelines.insert(std::move(st));
            if (!h) { vkDestroyPipeline(rps->device, pl, nullptr); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::DestroyPipeline: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = pipelines.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            pipelines.erase(req.handle);
            vkDestroyPipeline(st->device, st->pipeline, nullptr);
            return 0;
        }
        case Op::AllocateCommandBuffers: {
            if (in_size < sizeof(AllocateCmdBufReq)) return -1;
            AllocateCmdBufReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto ps = command_pools.get(req.command_pool);
            if (!ps || ps->owner_device != req.device || req.level > VK_COMMAND_BUFFER_LEVEL_SECONDARY) return -1;
            VkCommandBufferAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            ai.commandPool = ps->pool;
            ai.level = static_cast<VkCommandBufferLevel>(req.level);
            ai.commandBufferCount = 1;
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            if (vkAllocateCommandBuffers(ps->device, &ai, &cmd) != VK_SUCCESS || cmd == VK_NULL_HANDLE) return -1;
            auto st = std::make_shared<CommandBufferState>();
            st->owner_device = req.device;
            st->device = ps->device;
            st->pool = ps->pool;
            st->cmd = cmd;
            st->secondary = ai.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
            const u64 h = command_buffers.insert(std::move(st));
            if (!h) { vkFreeCommandBuffers(ps->device, ps->pool, 1, &cmd); return -1; }
            out.resize(sizeof(u64));
            std::memcpy(out.data(), &h, sizeof(h));
            return 0;
        }
        case Op::FreeCommandBuffers: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            command_buffers.erase(req.handle);
            vkFreeCommandBuffers(st->device, st->pool, 1, &st->cmd);
            return 0;
        }
        case Op::RecordBatch:
            return replay_batch(*this, in, in_size) ? 0 : -1;
        case Op::ResetCommandBuffer:
        case Op::BeginCommandBuffer: {
            if (in_size < sizeof(BeginCmdBufReq)) return -1;
            BeginCmdBufReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_buffers.get(req.cmd);
            if (!st || st->owner_device != req.device) return -1;
            if (op == Op::ResetCommandBuffer) {
                if (vkResetCommandBuffer(st->cmd, req.flags) != VK_SUCCESS) return -1;
                st->invalidate();
                return 0;
            }
            if (req.secondary != u32(st->secondary) || (req.flags & ~7u) ||
                in_size != sizeof(req) + (st->secondary ? sizeof(CommandInheritance) : 0)) return -1;
            VkCommandBufferBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            bi.flags = req.flags;
            VkCommandBufferInheritanceInfo inherited{};
            CommandInheritance context{};
            std::shared_ptr<const PassViews> inherited_views;
            if (st->secondary) {
                std::memcpy(&context, in + sizeof(req), sizeof(context));
                bi.pInheritanceInfo = &inherited;
                inherited.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
                if (req.flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) {
                    auto pass = render_passes.get(context.render_pass);
                    if (!pass || pass->owner_device != req.device || context.subpass >= pass->subpasses.size()) return -1;
                    inherited.renderPass = pass->rp;
                    inherited_views = pass->views;
                    inherited.subpass = context.subpass;
                    if (context.framebuffer) {
                        auto fb = framebuffers.get(context.framebuffer);
                        if (!fb || fb->owner_device != req.device) return -1;
                        inherited.framebuffer = fb->fb;
                    }
                }
            }
            if (vkBeginCommandBuffer(st->cmd, &bi) != VK_SUCCESS) return -1;
            st->invalidate();
            st->recording = true;
            st->inheritance = context;
            if (inherited_views) {
                st->views = std::move(inherited_views);
                st->subpass = context.subpass;
            }
            st->flags = req.flags;
            return 0;
        }
        case Op::EndCommandBuffer: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto st = command_buffers.get(req.handle);
            if (!st || st->owner_device != req.device) return -1;
            if (!st->recording || st->received || st->active_framebuffer || !st->children_valid()) return -1;
            st->recording = false;
            st->usage.finish();
            st->executable = vkEndCommandBuffer(st->cmd) == VK_SUCCESS;
            return st->executable ? 0 : -1;
        }
        case Op::CmdBeginRenderPass: {
            if (in_size < sizeof(CmdBeginRenderPassReq)) return -1;
            CmdBeginRenderPassReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto rps = render_passes.get(req.render_pass);
            auto fbs = framebuffers.get(req.framebuffer);
            if (!cs || !rps || !fbs || cs->secondary || cs->active_framebuffer ||
                req.contents > VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS) return -1;
            if (cs->owner_device != req.device || rps->owner_device != req.device || fbs->owner_device != req.device) return -1;
            if (req.clear_count > kMaxPassAttachments ||
                in_size - sizeof(req) != req.clear_count * sizeof(VkClearValue)) return -1;
            if (clear_values.size() < req.clear_count) clear_values.resize(req.clear_count);
            if (req.clear_count) std::memcpy(clear_values.data(), in + sizeof(req), req.clear_count * sizeof(VkClearValue));
            VkRenderPassBeginInfo bi{};
            bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            bi.renderPass = rps->rp;
            bi.framebuffer = fbs->fb;
            bi.renderArea = {{req.x, req.y}, {req.width, req.height}};
            bi.clearValueCount = req.clear_count;
            bi.pClearValues = clear_values.data();
            for (const auto& range : fbs->ranges) {
                cs->usage.reads.add(range);
                cs->usage.writes.add(range);
            }
            vkCmdBeginRenderPass(cs->cmd, &bi, VkSubpassContents(req.contents));
            cs->active_framebuffer = req.framebuffer;
            cs->contents = req.contents;
            cs->subpass = 0;
            cs->subpass_count = u32(rps->subpasses.size());
            if (rps->views) {
                cs->views = rps->views;
                cs->discard_bindings();
            }
            return 0;
        }
        case Op::CmdEndRenderPass: {
            if (in_size < sizeof(DestroyResourceReq)) return -1;
            DestroyResourceReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.handle);
            if (!cs || cs->owner_device != req.device || !cs->active_framebuffer ||
                cs->subpass + 1 != cs->subpass_count) return -1;
            vkCmdEndRenderPass(cs->cmd);
            cs->views.reset();
            cs->active_framebuffer = 0;
            return 0;
        }
        case Op::CmdBindPipeline: {
            if (in_size < sizeof(CmdBindPipelineReq)) return -1;
            CmdBindPipelineReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto pl = pipelines.get(req.pipeline);
            if (!cs || !pl || cs->owner_device != req.device || pl->owner_device != req.device) return -1;
            if (req.bind_point != (pl->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS)) return -1;
            if (pl->compute) cs->dispatch_base = pl->dispatch_base;
            else {
                cs->usage.attributes = pl->attributes;
                const auto& layout = pl->parameter_layout;
                cs->parameters = {};
                if (layout) {
                    cs->parameters.layout = layout->layout;
                    cs->parameters.offset = layout->parameters.offset;
                }
            }
            vkCmdBindPipeline(cs->cmd, static_cast<VkPipelineBindPoint>(req.bind_point), pl->pipeline);
            return 0;
        }
        case Op::CmdDraw: {
            if (in_size < sizeof(CmdDrawReq)) return -1;
            CmdDrawReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            cs->usage.draw(false, false, req.first_vertex, req.vertex_count, req.first_instance, req.instance_count);
            cs->parameters.direct_draw(cs->cmd);
            vkCmdDraw(cs->cmd, req.vertex_count, req.instance_count, req.first_vertex, req.first_instance);
            return 0;
        }
        case Op::CmdDrawIndexed: {
            if (in_size < sizeof(CmdDrawIndexedReq)) return -1;
            CmdDrawIndexedReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            cs->usage.draw(true, false, req.first_index, req.index_count, req.first_instance, req.instance_count);
            cs->parameters.direct_draw(cs->cmd);
            vkCmdDrawIndexed(cs->cmd, req.index_count, req.instance_count, req.first_index, req.vertex_offset,
                             req.first_instance);
            return 0;
        }
        case Op::SubmitBatch:
        case Op::FenceArray: {
            const i32 result = op == Op::SubmitBatch ? submit_decoder.submit(*this, {in, in_size})
                                                     : submit_decoder.sync(*this, {in, in_size});
            out.resize(sizeof(result));
            std::memcpy(out.data(), &result, sizeof(result));
            return 0;
        }
        case Op::QueueSubmit: {
            if (in_size < sizeof(SubmitCmdReq)) return -1;
            SubmitCmdReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto dev = devices.get(req.device);
            auto cs = command_buffers.get(req.cmd);
            if (!dev || (req.cmd && (!cs || cs->owner_device != req.device || !cs->can_submit()))) return -1;
            VkFence fence = VK_NULL_HANDLE;
            if (req.fence) {
                auto fs = fences.get(req.fence);
                if (!fs || fs->owner_device != req.device) return -1;
                fence = fs->fence;
            }
            VkSemaphore wait_sem = VK_NULL_HANDLE, sig_sem = VK_NULL_HANDLE;
            VkPipelineStageFlags wait_stage = dev->draw_offset ? draw_parameters::stages(req.wait_stage) : req.wait_stage;
            if (req.wait_semaphore) {
                auto ws = semaphores.get(req.wait_semaphore);
                if (!ws || ws->owner_device != req.device) return -1;
                wait_sem = ws->semaphore;
            }
            if (req.signal_semaphore) {
                auto ss = semaphores.get(req.signal_semaphore);
                if (!ss || ss->owner_device != req.device) return -1;
                sig_sem = ss->semaphore;
            }
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.waitSemaphoreCount = wait_sem ? 1 : 0;
            si.pWaitSemaphores = wait_sem ? &wait_sem : nullptr;
            si.pWaitDstStageMask = wait_sem ? &wait_stage : nullptr;
            si.commandBufferCount = cs ? 1 : 0;  // signal acquisition without a command buffer
            si.pCommandBuffers = cs ? &cs->cmd : nullptr;
            si.signalSemaphoreCount = sig_sem ? 1 : 0;
            si.pSignalSemaphores = sig_sem ? &sig_sem : nullptr;
            EventPlan pending;
            if (cs && !pending.prepare(events.objects, req.device, cs->usage.events)) return -1;
            if (cs) cs->usage.upload(memories);
            if (vkQueueSubmit(dev->queue, 1, &si, fence) != VK_SUCCESS) return -1;
            pending.submitted();
            auto& q = dev->submissions;
            ++q.serial;
            if (cs) cs->usage.submitted(memories, q);
            if (auto fs = fences.get(req.fence)) fs->serial = q.serial;
            return 0;
        }
        case Op::CmdPresentCopy:
        case Op::CmdCopyImageToBuffer: {
            if (in_size < sizeof(CmdCopyImageToBufferReq)) return -1;
            CmdCopyImageToBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto im = images.get(req.src_image);
            auto buf = buffers.get(req.dst_buffer);
            if (!cs || !im || !buf) return -1;
            if (cs->owner_device != req.device || im->owner_device != req.device || buf->owner_device != req.device) return -1;
            if (!req.width || !req.height || !req.depth) return -1;
            if (op == Op::CmdPresentCopy) {
                if (!cs->recording || cs->secondary || cs->present_buffer ||
                    req.width != im->extent.width || req.height != im->extent.height || req.depth != 1 ||
                    req.src_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || req.aspect_mask != VK_IMAGE_ASPECT_COLOR_BIT ||
                    req.layer_count != 1 || req.base_layer || req.mip_level || req.x || req.y || req.z ||
                    req.buffer_offset || req.row_length || req.image_height || buf->size != u64(req.width) * req.height * 4)
                    return -1;
                if (buf->native && (buf->native->fd >= 0 || buf->native->width != req.width ||
                                    buf->native->height != req.height)) return -1;
            } else if (buf->native) return -1;
            VkBufferImageCopy region{};
            region.bufferOffset = req.buffer_offset;
            region.bufferRowLength = req.row_length;
            region.bufferImageHeight = req.image_height;
            region.imageSubresource = {req.aspect_mask, req.mip_level, req.base_layer, req.layer_count};
            region.imageOffset = {req.x, req.y, req.z};
            region.imageExtent = {req.width, req.height, req.depth};
            if (op == Op::CmdPresentCopy) {
                VkImageMemoryBarrier b{};
                b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = im->image;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vkCmdPipelineBarrier(cs->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &b);
            }
            if (op != Op::CmdPresentCopy) {
                cs->usage.reads.add(im->range);
                if (!cs->usage.writes.image_copy(buf->range, region, im->format)) return -1;
            }
            if (!copy_image_regions(cs->cmd, *im, static_cast<VkImageLayout>(req.src_layout), *buf, false,
                                    1, &region)) return -1;
            if (op == Op::CmdPresentCopy) {
                cs->present_image = req.src_image;
                cs->present_buffer = req.dst_buffer;
                VkBufferMemoryBarrier b{};
                b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.buffer = buf->buffer;
                b.size = VK_WHOLE_SIZE;
                vkCmdPipelineBarrier(cs->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                     0, 0, nullptr, 1, &b, 0, nullptr);
            }
            return 0;
        }
        case Op::ReadMemory: {
            if (in_size < sizeof(MemoryIoReq)) return -1;
            MemoryIoReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto mst = memories.get(req.memory);
            if (!mst || mst->owner_device != req.device) return -1;
            if (!req.size || req.size > kMaxQueryBytes || req.offset > mst->size || req.size > mst->size - req.offset)
                return -1;
            void* mapped = nullptr;
            if (vkMapMemory(mst->device, mst->memory, req.offset, req.size, 0, &mapped) != VK_SUCCESS || !mapped)
                return -1;
            out.resize(req.size);
            std::memcpy(out.data(), mapped, req.size);
            vkUnmapMemory(mst->device, mst->memory);
            return 0;
        }
        case Op::WriteMemory: {
            if (in_size < sizeof(MemoryIoReq)) return -1;
            MemoryIoReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto mst = memories.get(req.memory);
            if (!mst || mst->owner_device != req.device) return -1;
            if (!req.size || req.size > kMaxQueryBytes || req.offset > mst->size || req.size > mst->size - req.offset)
                return -1;
            if (sizeof(req) + req.size > in_size) return -1;
            void* mapped = nullptr;
            if (vkMapMemory(mst->device, mst->memory, req.offset, req.size, 0, &mapped) != VK_SUCCESS || !mapped)
                return -1;
            std::memcpy(mapped, in + sizeof(req), req.size);
            vkUnmapMemory(mst->device, mst->memory);
            return 0;
        }
        case Op::CmdBindVertexBuffers: {
            if (in_size < sizeof(CmdBindVertexBufferReq)) return -1;
            CmdBindVertexBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto buf = buffers.get(req.buffer);
            if (!cs || !buf || cs->owner_device != req.device || buf->owner_device != req.device) return -1;
            cs->usage.vertices[req.binding] = buf->range.sub(req.offset);
            const VkDeviceSize off = req.offset;
            vkCmdBindVertexBuffers(cs->cmd, req.binding, 1, &buf->buffer, &off);
            return 0;
        }
        case Op::CmdBindIndexBuffer: {
            if (in_size < sizeof(CmdBindIndexBufferReq)) return -1;
            CmdBindIndexBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto buf = buffers.get(req.buffer);
            if (!cs || !buf || cs->owner_device != req.device || buf->owner_device != req.device) return -1;
            cs->usage.indices = buf->range.sub(req.offset);
            cs->usage.index_size = req.index_type == VK_INDEX_TYPE_UINT16 ? 2 : 4;
            vkCmdBindIndexBuffer(cs->cmd, buf->buffer, req.offset, static_cast<VkIndexType>(req.index_type));
            return 0;
        }
        case Op::CmdCopyBuffer: {
            if (in_size < sizeof(CmdCopyBufferReq)) return -1;
            CmdCopyBufferReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            auto src = buffers.get(req.src_buffer);
            auto dst = buffers.get(req.dst_buffer);
            if (!cs || !src || !dst || cs->owner_device != req.device || src->owner_device != req.device ||
                dst->owner_device != req.device || !req.size) return -1;
            if (req.src_offset > src->size || req.size > src->size - req.src_offset) return -1;
            if (req.dst_offset > dst->size || req.size > dst->size - req.dst_offset) return -1;
            VkBufferCopy copy{req.src_offset, req.dst_offset, req.size};
            cs->usage.reads.add(src->range.sub(copy.srcOffset, copy.size));
            cs->usage.writes.add(dst->range.sub(copy.dstOffset, copy.size));
            vkCmdCopyBuffer(cs->cmd, src->buffer, dst->buffer, 1, &copy);
            return 0;
        }
        case Op::CmdSetViewport: {
            if (in_size < sizeof(CmdSetViewportReq)) return -1;
            CmdSetViewportReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            VkViewport vp{req.x, req.y, req.width, req.height, req.min_depth, req.max_depth};
            vkCmdSetViewport(cs->cmd, 0, 1, &vp);
            return 0;
        }
        case Op::CmdSetScissor: {
            if (in_size < sizeof(CmdSetScissorReq)) return -1;
            CmdSetScissorReq req{};
            std::memcpy(&req, in, sizeof(req));
            auto cs = command_buffers.get(req.cmd);
            if (!cs || cs->owner_device != req.device) return -1;
            VkRect2D sc{{req.x, req.y}, {req.width, req.height}};
            vkCmdSetScissor(cs->cmd, 0, 1, &sc);
            return 0;
        }
        default:
            return -1;
        }
    }

    bool on_map_memory(u32 flags, u64 size, u32& out_id, int& out_fd) override {
#if defined(__OHOS__) && defined(PW12_TEST)
        if (flags == kD3D12Query) {
            out_id = flags;
            out_fd = d3d12_upload ? d3d12_upload(size) : -1;
            return out_fd >= 0;
        }
        if (flags == kDXGIFrameFd) return create_dxgi_target(size, out_id, out_fd);
#endif
        if (flags == kPresentBufferFd) {
            // arg is the generation-keyed buffer handle for this operation.
            auto b = buffers.get(size);
            if (!b || !b->native || b->native->fd < 0) return false;
            out_id = 1;
            out_fd = b->native->fd;
            b->native->fd = -1;
            return true;
        }
        if (flags & kMappedAllocation) {
            const auto token = flags & ~kMappedLowAddress;
            if (token & kStagedBlob) return pipeline_objects.export_blob(token, size, out_id, out_fd);
            auto it = exports.find(token);
            if (it == exports.end()) return false;
            auto m = memories.get(it->second);
            if (!m || !m->view || m->view->token != token || m->view->bytes != size || m->view->fd < 0) return false;
            out_id = token;
            out_fd = m->view->fd;
            m->view->fd = -1;
            exports.erase(it);
            return true;
        }
        if (!size || size > kMaxMemoryMapBytes || (size & 0xFFFull) != 0) return false;
        int fd = static_cast<int>(syscall(SYS_memfd_create, "pntvk-mem", MFD_CLOEXEC));
        if (fd < 0) return false;
        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            ::close(fd);
            return false;
        }
        out_id = next_mem_id++;
        out_fd = fd;
        return true;
    }

    bool on_command(const Command& hdr, const u8* payload, u32 size) override {
        if (hdr.op == Op::Ping && size >= sizeof(SerialCmd)) {
            SerialCmd cmd{};
            std::memcpy(&cmd, payload, sizeof(cmd));
            if (header) {
                __atomic_store_n(&header->completed, cmd.serial, __ATOMIC_RELEASE);
                if (__atomic_load_n(&header->waiting, __ATOMIC_ACQUIRE) != 0) wake_all(&header->completed);
            }
            return true;
        }
        return true;
    }
};

}  // namespace

#ifdef __OHOS__
// A native child already owns its IPC descriptors. Use the handles received
// from the launcher without replacing unrelated descriptors in that process.
extern "C" __attribute__((visibility("default"))) int HondowsVulkanRun(int socket_fd, int ring_fd) {
#else
int main(int argc, char** argv) {
    constexpr int socket_fd = kSocketFd, ring_fd = kRingFd;
    if (argc > 1 && std::strcmp(argv[1], "--probe") == 0) {
        VulkanDaemon daemon;
        return daemon.init(true) ? 0 : 1;
    }
    if (argc > 1 && std::strcmp(argv[1], "--triangle") == 0) {
        VulkanDaemon daemon;
        if (!daemon.init(false) || daemon.physical_handles.empty()) return 1;
        auto first = daemon.physicals.get(daemon.physical_handles[0]);
        return first && run_triangle_test(first->device) ? 0 : 1;
    }

#endif
    const size_t map_size = static_cast<size_t>(kHeaderBytes) + kRingSize;
    void* map = mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, ring_fd, 0);
    if (map == MAP_FAILED) return 1;

    auto* header = reinterpret_cast<Header*>(map);
    VulkanDaemon daemon;
    daemon.header = header;
    daemon.frame.fd = ring_fd;
    header->version = kProtocolVersion;
    if (!daemon.init(false)) {
        __atomic_store_n(&header->lost, 1u, __ATOMIC_RELEASE);
        // Completing the handshake on failure lets the caller see lost
        // without sleeping until its startup timeout.
        __atomic_store_n(&header->ready, 1u, __ATOMIC_RELEASE);
        wake_all(&header->ready);
        munmap(map, map_size);
        return 1;
    }
    header->api_version = daemon.api_version;
    header->max_physical_devices = static_cast<u32>(daemon.physical_handles.size());
    header->has_device_ids = daemon.has_device_ids;
    __atomic_store_n(&header->ready, 1u, __ATOMIC_RELEASE);
    wake_all(&header->ready);

    RingView ring{reinterpret_cast<u8*>(map) + kHeaderBytes, kRingSize, &header->head, &header->tail};
    for (;;) {
        const int cr = serve_control_once(socket_fd, daemon);
        if (cr < 0) break;
        const DispatchStatus rs = serve_ring_once(*header, ring, daemon, 64);
        if (rs == DispatchStatus::Malformed || rs == DispatchStatus::HandlerError) break;
        if (cr == 0 && rs == DispatchStatus::Empty) {
            pollfd p{socket_fd, POLLIN, 0};
            (void)poll(&p, 1, 2);
            if (p.revents & (POLLHUP | POLLERR | POLLNVAL)) break;
        }
    }

    __atomic_store_n(&header->lost, 1u, __ATOMIC_RELEASE);
    wake_all(&header->completed);
    munmap(map, map_size);
    return 0;
}
