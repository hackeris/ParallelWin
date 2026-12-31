// pntgpu: runs what the Direct3D driver of one Windows process (driver/umd) asks for on the phone's
// Vulkan driver. It is an ordinary Android program next to the kernel, because Vulkan drivers need
// Android's own C library, and a Windows process has none.
//
//   descriptor 3: a socket to the kernel of that process; the end of it is the end of us
//   descriptor 4: the shared memory with the ring (common/protocol.hpp)
//   descriptors 1 and 2: the log. Vulkan drivers print there too, some to standard output
//
// `pntgpu --probe` only finds out whether the driver has what this takes, and draws a little to be sure. It prints
// what it is, and in the end "ok" or "no" and the reason; a driver that crashes ends it before that.
#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#endif
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#ifdef __ANDROID__
#include <vulkan/vulkan_android.h>
#endif
#ifdef __OHOS__
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#include <vulkan/vulkan_ohos.h>
#endif

#include <algorithm>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../common/protocol.hpp"
#include "bptc.hpp"
#include "dxbc.hpp"
#include "statistics.hpp"
#include "formats.hpp"
#include "snorm8.hpp"

using namespace gpu;

namespace {

void log(const char* f, ...) __attribute__((format(printf, 1, 2)));
void log(const char* f, ...) {
    char s[600];
    va_list a;
    va_start(a, f);
    int n = vsnprintf(s, sizeof s - 1, f, a);
    va_end(a);
    n = std::min(n, int(sizeof s) - 2);
    s[n++] = '\n';
    (void)!write(2, s, size_t(n));
}
bool g_verbose = false, g_probe = false;
struct ProbeFailure {};

Header* g_header;
u8* g_ring;

void wake(volatile u32* at) { syscall(SYS_futex, at, FUTEX_WAKE, INT32_MAX, nullptr, nullptr, 0); }

[[noreturn]] void die(const char* why, int code = 0) {
    if (g_probe) {
        printf("no: %s (%d)\n", why, code);
        fflush(stdout);
        throw ProbeFailure{};
    }
    log("[gpu] %s (%d)", why, code);
    if (g_header) {
        g_header->lost = 1;
        g_header->ready = 1;
        wake(&g_header->ready);
        g_header->completed = g_header->completed + 1;  // whoever waits looks again
        wake(&g_header->completed);
    }
    _exit(1);
}
#define VK(x)                                      \
    do {                                           \
        if (VkResult r_ = (x); r_ != VK_SUCCESS) die(#x, r_); \
    } while (0)

// ---- the device ----

VkInstance g_instance;
VkPhysicalDevice g_physical;
VkDevice g_dev;
VkQueue g_queue;
VkPhysicalDeviceMemoryProperties g_memory;
bool g_custom_border = false, g_stream_queries = false;
u32 g_raster_streams = 1;
bool g_one_stream = false;
constexpr u32 kNoRaster = ~0u;  // D3D11_SO_NO_RASTERIZED_STREAM
VkPhysicalDeviceProperties g_props;
u32 g_view_bits;  // a view of a typed buffer holds 2 to the power of this texels
PFN_vkGetMemoryFdKHR p_fd;
#ifdef __OHOS__
PFN_vkGetNativeBufferPropertiesOHOS p_native_buffer;
#endif
PFN_vkCmdBindTransformFeedbackBuffersEXT p_bind_xfb;
PFN_vkCmdBeginTransformFeedbackEXT p_begin_xfb;
PFN_vkCmdEndTransformFeedbackEXT p_end_xfb;
PFN_vkCmdDrawIndirectByteCountEXT p_draw_xfb;
bool g_divisor = false, g_zero_divisor = false, g_null = false;
u32 g_divisor_limit = 1;
// A GPU before Vulkan 1.3, or without what this needs of it: render passes and framebuffers instead of dynamic
// rendering, the state in the pipelines, and things with nothing in them where a descriptor would be null.
bool g_old = false;
bool g_dma_buf = false;
bool g_host_query_reset = false;
u32 g_queue_family = 0;
u32 g_timestamp_bits = 0;
PFN_vkGetMemoryFdPropertiesKHR p_fd_types;
#ifdef __ANDROID__
PFN_vkGetAndroidHardwareBufferPropertiesANDROID p_android;
#endif
VkPhysicalDeviceFeatures g_can;
bool g_tile_blend = false;

// These are of Vulkan 1.2 and 1.3: an older driver may have them as extensions.
#define PNT_LATER(X)                                                                                                        \
    X(vkResetQueryPool) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdSetViewportWithCount) X(vkCmdSetScissorWithCount) \
    X(vkCmdSetCullMode) X(vkCmdSetFrontFace) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetDepthCompareOp) \
    X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp) X(vkCmdBindVertexBuffers2)
namespace later_vk {
#define X(f) PFN_##f f;
PNT_LATER(X)
#undef X
void load() {
    auto one = [](auto& p, std::string name) {
        for (const char* end : {"", "EXT", "KHR"})
            if (auto f = vkGetDeviceProcAddr(g_dev, (name + end).c_str())) {
                p = reinterpret_cast<std::remove_reference_t<decltype(p)>>(f);
                return;
            }
    };
#define X(f) one(f, #f);
    PNT_LATER(X)
#undef X
}
}  // namespace later_vk
#define vkResetQueryPool later_vk::vkResetQueryPool
#define vkCmdBeginRendering later_vk::vkCmdBeginRendering
#define vkCmdEndRendering later_vk::vkCmdEndRendering
#define vkCmdSetViewportWithCount later_vk::vkCmdSetViewportWithCount
#define vkCmdSetScissorWithCount later_vk::vkCmdSetScissorWithCount
#define vkCmdSetCullMode later_vk::vkCmdSetCullMode
#define vkCmdSetFrontFace later_vk::vkCmdSetFrontFace
#define vkCmdSetDepthTestEnable later_vk::vkCmdSetDepthTestEnable
#define vkCmdSetDepthWriteEnable later_vk::vkCmdSetDepthWriteEnable
#define vkCmdSetDepthCompareOp later_vk::vkCmdSetDepthCompareOp
#define vkCmdSetStencilTestEnable later_vk::vkCmdSetStencilTestEnable
#define vkCmdSetStencilOp later_vk::vkCmdSetStencilOp
#define vkCmdBindVertexBuffers2 later_vk::vkCmdBindVertexBuffers2

// For development: POCKETNT_GPU_LACKS=null,bc makes this GPU one that lacks these, as others do.
bool lacks(const char* what) {
    const char* all = getenv("POCKETNT_GPU_LACKS");
    return all && ("," + std::string(all) + ",").find("," + std::string(what) + ",") != std::string::npos;
}

// The memory type that has what is asked for, or ~0u. Pass 1 takes what it can get: a phone's GPU is free
// to have no memory of some kinds for some uses. Adreno offers a buffer only memory visible to the
// processor and coherent, none of it cached.
u32 find_memory(u32 bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid = 0) {
    for (int pass = 0; pass < 2; ++pass)
        for (u32 i = 0; i < g_memory.memoryTypeCount; ++i) {
            auto f = g_memory.memoryTypes[i].propertyFlags;
            if ((bits >> i & 1) && (f & want) == want && (pass || !(f & (avoid | VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))))
                return i;
        }
    return ~0u;
}
// The drivers of Mali up to r43 or so lose track of what they have compressed in images that are drawn to and read in one layout,
// VK_IMAGE_LAYOUT_GENERAL: parts of Edge's pages were patterns, in units of the compression (r38 on a Mali-G57, #148).
bool g_uncompressed = false, g_compression_control = false;
bool g_list_formats = false;  // images say which formats their views may have
// Samsung Xclipse (Exynos RDNA) exposes no host-visible memory for buffers carrying
// VkExternalMemoryBufferCreateInfo, so try Plain first and persist VkPipelineCache.
bool g_xclipse = false;

u32 memory_type(u32 bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid = 0) {
    u32 t = find_memory(bits, want, avoid);
    if (t == ~0u) die("no such memory");
    return t;
}

VkImageCreateFlags image_flags(const Format& format, bool depth) {
    if (depth) return 0;
    if (format.block > 1 && !format.decode) return VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    return VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
}

VkImageUsageFlags image_usage(u32 bind, bool depth) {
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (bind & 0x8) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (bind & 0x20) {
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (g_old && !g_can.dualSrcBlend) usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    }
    if (depth && (bind & 0x40)) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (bind & 0x80) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    return usage;
}

bool g_signed_target = false;
bool g_compare_r32 = false, g_compare_r16 = false;

#ifdef __OHOS__
void init_multisample_caps(bool tell) {
    // DXGI requires the same sample-count mask for the entire RGBA8
    // family. The signed view needs both renderable and sampleable images.
    const u8 fp = g_header->formats[10], raw = g_header->formats[28], signed8 = g_header->formats[31];
    g_signed_target = !(signed8 & Target) && (signed8 & Sampled) &&
                      (raw & Sampled) && (raw & Target) && (fp & Target) && (fp & Blendable) && (fp & Sampled);
    if (g_signed_target) g_header->formats[31] |= Target | Blendable;
    u8 family_counts[kDxgiFormats];
    std::fill(std::begin(family_counts), std::end(family_counts), kSampleCounts);
    auto query = [](const Format& format, bool depth, bool sampled) -> u8 {
        VkImageFormatProperties props{};
        const u32 bind = (depth ? 0x40 : 0x20) | (sampled ? 0x8 : 0);
        const VkFormat vk = depth ? format.depth : format.color;
        if (vkGetPhysicalDeviceImageFormatProperties(g_physical, vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                image_usage(bind, depth), image_flags(format, depth), &props) != VK_SUCCESS) return 0;
        VkSampleCountFlags counts = props.sampleCounts;
        if (sampled && depth && format.view == 3) counts &= g_props.limits.sampledImageStencilSampleCounts;
        return counts & kSampleCounts;
    };
    for (u32 i = 1; i < kDxgiFormats; ++i) {
        const u8 features = g_header->formats[i];
        const Format format = format_of(g_signed_target && i == 31 ? 10 : i);
        if (format.block > 1 || !(format.color || format.depth)) continue;
        const bool color = (features & Target) && i != 40 && i != 55;  // typed depth-only formats
        const bool depth = features & Depth;
        const u32 family = multisample_family(i);
        if (!color && !depth) {
            // A required view (such as SNORM) may be unavailable as an attachment.
            // D3D11 rejects the device if only the other renderable members expose MSAA.
            family_counts[family] = 0;
            continue;
        }
        u8 counts = kSampleCounts;
        u8 load = kSampleCounts;
        if (color) {
            counts &= query(format, false, false);
            load &= query(format, false, true);
        }
        if (depth) {
            counts &= query(format, true, false);
            load &= query(format, true, true);
        }
        if (g_signed_target && i == 31)
            counts &= g_can.sampleRateShading ? load & query(format_of(28), false, true) : 0;
        family_counts[family] &= counts;
        const bool plane = i == 21 || i == 22 || i == 46 || i == 47;
        const bool depth_only = i == 20 || i == 40 || i == 45 || i == 55;
        g_header->samples[i] = {u8(plane ? 0 : counts), u8(depth_only ? 0 : load)};
    }
    for (u32 i = 1; i < kDxgiFormats; ++i) {
        auto& caps = g_header->samples[i];
        const u8 counts = family_counts[multisample_family(i)];
        caps.target &= counts;
        // The DDI exposes shader reads as a single bit, for all advertised counts.
        caps.load = (caps.load & counts) == counts ? counts : 0;
    }
    g_header->sample_caps_version = kPerFormatSamples;
    if (tell) log("[gpu] MSAA sample masks: RGBA8 %u, BGRA8 %u, D24S8 %u, D32 %u",
                  g_header->samples[28].target, g_header->samples[87].target,
                  g_header->samples[45].target, g_header->samples[40].target);
}
#endif

void init_device() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    u32 loader_api = VK_API_VERSION_1_0;
    auto instance_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(vkGetInstanceProcAddr(nullptr, "vkEnumerateInstanceVersion"));
    if (instance_version) VK(instance_version(&loader_api));
    if (loader_api < VK_API_VERSION_1_1) die("Vulkan loader is older than 1.1", int(loader_api));
    const u32 max_api = getenv("POCKETNT_GPU_API_1_2") ? VK_API_VERSION_1_2 : VK_API_VERSION_1_3;
    app.apiVersion = std::min(loader_api, max_api);
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ic.pApplicationInfo = &app;
    VK(vkCreateInstance(&ic, nullptr, &g_instance));
    u32 n = 1;
    vkEnumeratePhysicalDevices(g_instance, &n, &g_physical);
    if (!n) die("no Vulkan device");
    vkGetPhysicalDeviceProperties(g_physical, &g_props);
    if (g_probe) {
        auto v = g_props.apiVersion;
        printf("gpu %s\nvulkan %u.%u.%u\ndriver %x\n", g_props.deviceName, VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v),
               VK_API_VERSION_PATCH(v), g_props.driverVersion);
        fflush(stdout);  // it may crash after this
    } else if (g_verbose) {
        auto v = g_props.apiVersion;
        log("[gpu] %s, Vulkan %u.%u.%u, driver %x", g_props.deviceName, VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v),
            VK_API_VERSION_PATCH(v), g_props.driverVersion);
    }
    if (lacks("texels")) g_props.limits.maxTexelBufferElements = 65536;
    g_view_bits = std::min<u32>(27, u32(std::bit_width(g_props.limits.maxTexelBufferElements)) - 1);
    dxbc::texels_in_view(g_view_bits);
    if (lacks("align")) g_props.limits.minTexelBufferOffsetAlignment = std::max<VkDeviceSize>(g_props.limits.minTexelBufferOffsetAlignment, 64);
    if (g_props.apiVersion < VK_API_VERSION_1_1) die("Vulkan is older than 1.1", int(g_props.apiVersion));
    const auto api = std::min(g_props.apiVersion, app.apiVersion);
    const bool new_api = api >= VK_API_VERSION_1_3;
    // Arm's own list of faults (SDEN-3735689) and what others found: up to r47, vkCmdBindVertexBuffers2 gives the strides to the wrong
    // buffers, so that nothing is drawn where it should be (#148, #67); state set while drawing goes wrong up to r44 and, on GPUs such
    // as the G57, again up to r50 (#182); and so does rendering without a render pass, up to r51.
    const bool old_mali = g_props.vendorID == 0x13B5 && VK_API_VERSION_MAJOR(g_props.driverVersion) < 52;
    g_old = !new_api || old_mali || getenv("POCKETNT_GPU_OLD");
    g_xclipse = g_props.vendorID == 0x144Du || strstr(g_props.deviceName, "Xclipse") != nullptr;
    if (g_xclipse && (g_probe || g_verbose)) log("[gpu] xclipse fast path: plain memory, persistent pipeline cache");
    u32 family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_physical, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> families(family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(g_physical, &family_count, families.data());
    constexpr VkQueueFlags render_flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    const auto family = std::find_if(families.begin(), families.end(), [](const auto& f) {
        return f.queueCount && (f.queueFlags & render_flags) == render_flags;
    });
    if (family == families.end()) die("the Vulkan device has no graphics and compute queue");
    g_queue_family = static_cast<u32>(family - families.begin());
    g_timestamp_bits = family->timestampValidBits;
    vkGetPhysicalDeviceMemoryProperties(g_physical, &g_memory);
    if (g_verbose)
        for (u32 i = 0; i < g_memory.memoryTypeCount; ++i)
            log("[gpu] memory type %u: flags %x, heap %u", i, u32(g_memory.memoryTypes[i].propertyFlags), g_memory.memoryTypes[i].heapIndex);
    n = 0;
    vkEnumerateDeviceExtensionProperties(g_physical, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> have(n);
    vkEnumerateDeviceExtensionProperties(g_physical, nullptr, &n, have.data());
    std::vector<const char*> use;
    auto want = [&](const char* name) {
        for (auto& e : have)
            if (!strcmp(e.extensionName, name)) {
                use.push_back(name);
                return true;
            }
        if (g_probe || g_verbose) log("[gpu] no %s", name);  // not into the output of every program
        return false;
    };
    if (api >= VK_API_VERSION_1_3 || want("VK_KHR_format_feature_flags2")) {
        auto comparison_supported = [](VkFormat format) {
            VkFormatProperties3 extended{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
            VkFormatProperties2 properties{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &extended};
            vkGetPhysicalDeviceFormatProperties2(g_physical, format, &properties);
            return (extended.optimalTilingFeatures & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT) != 0;
        };
        g_compare_r32 = comparison_supported(VK_FORMAT_R32_SFLOAT);
        g_compare_r16 = comparison_supported(VK_FORMAT_R16_UNORM);
    }
    if (want("VK_KHR_external_memory_fd")) g_dma_buf = want("VK_EXT_external_memory_dma_buf");
#ifdef __ANDROID__
    if (want("VK_ANDROID_external_memory_android_hardware_buffer")) want("VK_EXT_queue_family_foreign");
#endif
#ifdef __OHOS__
    const bool native_buffer = want(VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME);
#endif
    if (g_verbose) log("[gpu] %s, %u vertex bindings", g_props.deviceName, g_props.limits.maxVertexInputBindings);
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
    VkPhysicalDeviceVulkan11Features v11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &v12};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v11};
    void** tail = &v13.pNext;
    VkPhysicalDeviceShaderDrawParametersFeatures draw{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};
    VkPhysicalDeviceHostQueryResetFeatures reset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, &draw};
    VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures demote{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES, &reset};
    if (!new_api) {  // what the newer versions took in
        f.pNext = &demote;
        tail = &draw.pNext;
        const bool in_1_2 = api >= VK_API_VERSION_1_2;
        for (const char* name : {"VK_KHR_shader_float_controls", "VK_KHR_spirv_1_4"})
            if (!want(name) && !in_1_2) die(name);
        if (!in_1_2 && !want("VK_EXT_host_query_reset")) demote.pNext = &draw;
        if (!want("VK_EXT_shader_demote_to_helper_invocation")) f.pNext = demote.pNext;
        want("VK_KHR_sampler_mirror_clamp_to_edge");
        want("VK_EXT_shader_viewport_index_layer");
        dxbc::write_older();
        dxbc::check_buffers();
    }
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    VkPhysicalDeviceRobustness2FeaturesEXT robust{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT divisor{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    VkPhysicalDeviceMaintenance5FeaturesKHR m5{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR};
    auto chain = [&](auto& s) { *tail = &s, tail = &s.pNext; };
    bool has_xfb = want("VK_EXT_transform_feedback");
    if (has_xfb) chain(xfb);
    VkPhysicalDeviceProvokingVertexFeaturesEXT provoking{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT};
    if (want("VK_EXT_provoking_vertex")) {
        VkPhysicalDeviceProvokingVertexPropertiesEXT pv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &pv};
        vkGetPhysicalDeviceProperties2(g_physical, &props);
        // D3D draws and different GL programs may share a render pass.
        if (pv.provokingVertexModePerPipeline) chain(provoking);
    }
    if (want("VK_EXT_robustness2")) chain(robust);
    const bool ext_divisor = want("VK_EXT_vertex_attribute_divisor");
    const bool khr_divisor = !ext_divisor && want("VK_KHR_vertex_attribute_divisor");
    if (ext_divisor || khr_divisor) chain(divisor);
    if (want("VK_KHR_maintenance5")) chain(m5);
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    if (want("VK_EXT_custom_border_color")) chain(border);
    VkPhysicalDeviceImageCompressionControlFeaturesEXT compression{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT};
    g_uncompressed = (g_props.vendorID == 0x13B5 && VK_API_VERSION_MAJOR(g_props.driverVersion) < 44) || lacks("compression");
    if (g_uncompressed && want("VK_EXT_image_compression_control")) chain(compression);
    VkPhysicalDeviceShaderTileImageFeaturesEXT tile{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_FEATURES_EXT};
    if (!g_old && !lacks("tile-blend") && want(VK_EXT_SHADER_TILE_IMAGE_EXTENSION_NAME)) chain(tile);
    vkGetPhysicalDeviceFeatures2(g_physical, &f);
    if (tile.shaderTileImageColorReadAccess && v13.dynamicRendering && !f.features.dualSrcBlend) {
        VkPhysicalDeviceShaderTileImagePropertiesEXT tile_props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &tile_props};
        vkGetPhysicalDeviceProperties2(g_physical, &props);
        g_tile_blend = tile_props.shaderTileImageCoherentReadAccelerated;
    }
    tile.shaderTileImageColorReadAccess = g_tile_blend;
    tile.shaderTileImageDepthReadAccess = tile.shaderTileImageStencilReadAccess = VK_FALSE;
    bool draws_streamed = false;
    if (has_xfb && xfb.transformFeedback) {
        VkPhysicalDeviceTransformFeedbackPropertiesEXT xp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 pp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &xp};
        vkGetPhysicalDeviceProperties2(g_physical, &pp);
        g_stream_queries = xp.transformFeedbackQueries;
#ifdef __OHOS__
        // D3D11 geometry streams can be replayed independently on a
        // single-stream device if the pre-raster stages have no UAV writes.
        g_one_stream = !f.features.vertexPipelineStoresAndAtomics &&
            (!xfb.geometryStreams || !xp.transformFeedbackRasterizationStreamSelect || xp.maxTransformFeedbackStreams < 4);
#endif
        if (xfb.geometryStreams && xp.transformFeedbackRasterizationStreamSelect)
            g_raster_streams = xp.maxTransformFeedbackStreams;
        draws_streamed = xp.transformFeedbackDraw && !lacks("streamed");
    }
    g_compression_control = compression.imageCompressionControl;
    if (g_uncompressed && (g_probe || g_verbose)) log("[gpu] images are not compressed%s", g_compression_control ? ", as the driver is told" : "");
    g_custom_border = border.customBorderColors && border.customBorderColorWithoutFormat;
    g_divisor = divisor.vertexAttributeInstanceRateDivisor && !lacks("divisor");
    if (g_divisor) {
        VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT ext{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT};
        VkPhysicalDeviceVertexAttributeDivisorPropertiesKHR khr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = ext_divisor ? static_cast<void*>(&ext) : static_cast<void*>(&khr);
        vkGetPhysicalDeviceProperties2(g_physical, &props);
        // A KHR host can limit native non-unit divisors to firstInstance=0.
        // Indirect packets have no CPU-visible bound on this value.
        if (khr_divisor && !khr.supportsNonZeroFirstInstance) g_divisor = false;
        g_divisor_limit = g_divisor ? (ext_divisor ? ext.maxVertexAttribDivisor : khr.maxVertexAttribDivisor) : 1;
        g_zero_divisor = g_divisor && divisor.vertexAttributeInstanceRateZeroDivisor;
    }
    g_null = robust.nullDescriptor && !lacks("null");
    if (!v13.dynamicRendering) g_old = true;
    if ((new_api ? !v13.shaderDemoteToHelperInvocation : !demote.shaderDemoteToHelperInvocation) || lacks("demote")) dxbc::kill_pixels();
    // Qualcomm's own driver 512.615, and no other: many phones have a 512, and only this one was tried. The first number has 10 bits, more
    // than VK_API_VERSION_MAJOR takes.
    if (g_props.vendorID == 0x5143 && g_props.driverVersion >> 12 == (512u << 10 | 615)) {
        // A pixel shader that reads a texture, passes another input on and calculates nothing gets that input wrong for some pixels
        // (Direct2D's bitmaps with PRIMITIVE_BLEND_COPY: holes in PowerPoint's small slides). The scene `passed on` shows it.
        dxbc::work_on_inputs();
        g_list_formats = want("VK_KHR_image_format_list") || g_props.apiVersion >= VK_API_VERSION_1_2;  // for create_image
    }
    const bool tell = g_probe || g_verbose;  // not into the output of every program
    if (tell && (g_old || !g_null)) log("[gpu] %s, null descriptors %u", g_old ? "as for Vulkan 1.1" : "dynamic rendering", g_null);
    f.features.robustBufferAccess = VK_FALSE;  // the arenas are the process's own memory
    robust.robustBufferAccess2 = VK_FALSE;
    if (lacks("clip")) f.features.shaderClipDistance = f.features.shaderCullDistance = VK_FALSE;
    dxbc::clip_in_pixels(!f.features.shaderClipDistance, !f.features.shaderCullDistance);
    if (lacks("host-query-reset")) v12.hostQueryReset = reset.hostQueryReset = VK_FALSE;
    if (lacks("geometry")) f.features.geometryShader = VK_FALSE;
    if (lacks("dual-src")) f.features.dualSrcBlend = VK_FALSE;
    if (lacks("logic-op")) f.features.logicOp = VK_FALSE;
    g_can = f.features;
    float priority = 1;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueFamilyIndex = g_queue_family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &q;
    dc.enabledExtensionCount = u32(use.size());
    dc.ppEnabledExtensionNames = use.data();
    VK(vkCreateDevice(g_physical, &dc, nullptr, &g_dev));
    vkGetDeviceQueue(g_dev, g_queue_family, 0, &g_queue);
    later_vk::load();
    g_host_query_reset = vkResetQueryPool && (new_api ? v12.hostQueryReset : reset.hostQueryReset);
    if (tell) log("[gpu] requested Vulkan %u.%u, queue %u, host query reset %u, geometry %u, dual-source blend %u, logic op %u",
                  VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api), g_queue_family, g_host_query_reset,
                  g_can.geometryShader, g_can.dualSrcBlend, g_can.logicOp);
    if (tell && g_tile_blend) log("[gpu] dual-source shader blending uses coherent color attachment reads");
    auto proc = [&](auto& p, const char* name) { p = reinterpret_cast<std::remove_reference_t<decltype(p)>>(vkGetDeviceProcAddr(g_dev, name)); };
    proc(p_fd, "vkGetMemoryFdKHR");
#ifdef __OHOS__
    if (native_buffer) proc(p_native_buffer, "vkGetNativeBufferPropertiesOHOS");
#endif
    if (has_xfb && xfb.transformFeedback) {
        proc(p_bind_xfb, "vkCmdBindTransformFeedbackBuffersEXT");
        proc(p_begin_xfb, "vkCmdBeginTransformFeedbackEXT");
        proc(p_end_xfb, "vkCmdEndTransformFeedbackEXT");
        if (draws_streamed) proc(p_draw_xfb, "vkCmdDrawIndirectByteCountEXT");
    }
#ifdef __ANDROID__
    proc(p_android, "vkGetAndroidHardwareBufferPropertiesANDROID");
#endif
    if (!p_fd
#ifdef __ANDROID__
        && !p_android
#endif
#ifdef __OHOS__
        && !p_native_buffer
#endif
    ) die("no Vulkan external memory API");
    proc(p_fd_types, "vkGetMemoryFdPropertiesKHR");

    auto missing = [](std::initializer_list<VkFormat> formats, VkFormatFeatureFlags need) {
        for (VkFormat f : formats) {
            VkFormatProperties p;
            vkGetPhysicalDeviceFormatProperties(g_physical, f, &p);
            if ((p.optimalTilingFeatures & need) != need) return true;
        }
        return false;
    };
    constexpr VkFormatFeatureFlags kTexture = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    g_decode_bc = lacks("bc") || missing({VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK,
                                          VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK}, kTexture);
    g_decode_rgtc = lacks("rgtc") || missing({VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC4_SNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_BC5_SNORM_BLOCK}, kTexture);
    g_decode_bptc = lacks("bptc") || missing({VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_FORMAT_BC6H_SFLOAT_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK}, kTexture);
    g_alpha_in_red = !m5.maintenance5 || missing({VK_FORMAT_A8_UNORM_KHR}, kTexture | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    g_no_d24 = lacks("d24") || missing({VK_FORMAT_D24_UNORM_S8_UINT}, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    if (tell && (g_decode_bc || g_decode_rgtc || g_decode_bptc))
        log("[gpu] unpacks%s%s%s itself", g_decode_bc ? " BC1-3" : "", g_decode_rgtc ? " BC4-5" : "", g_decode_bptc ? " BC6-7" : "");
    if (tell && g_no_d24) log("[gpu] depth of 24 bits is of 32");
    for (u32 i = 1; i < 132; ++i) {
        Format x = format_of(i);
        u8 r = 0;
        VkFormatProperties p{}, d{};
        if (x.color) vkGetPhysicalDeviceFormatProperties(g_physical, x.color, &p);
        if (x.depth) vkGetPhysicalDeviceFormatProperties(g_physical, x.depth, &d);
        auto o = p.optimalTilingFeatures | (x.color ? 0 : d.optimalTilingFeatures);
        if (o & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) r |= Sampled;
        if (o & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) r |= Filtered;
        if (o & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) r |= Target;
        if (o & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) r |= Blendable;
        if (o & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) r |= Storage;
        if (d.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) r |= Depth;
        if (p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) r |= Vertex;
        if (x.block > 1) r &= Sampled | Filtered;
        if (x.decode) r |= Decoded;
        g_header->formats[i] = r;
        if (x.block > 1 && !(r & Sampled)) log("[gpu] block format %u is missing", i);
    }
#ifdef __OHOS__
    init_multisample_caps(tell);
    if (g_props.vendorID == 0x19E5) {
        dxbc::pack_cube_reference();
        dxbc::block_distances();
    }
    // Maleoon 916 reads and writes imported OH_NativeBuffer memory, but
    // buffer atomics can return zero without updating it or lose the device.
    // Keep atomics on regular Vulkan allocations on this family of drivers.
    g_header->buffer_caps = g_props.vendorID == 0x19E5 ? kLocalUavBuffers : 0;
    if (provoking.provokingVertexLast && (!xfb.transformFeedback || provoking.transformFeedbackPreservesProvokingVertex))
        g_header->buffer_caps |= kGlRasterControl;
#else
    auto s = g_props.limits.framebufferColorSampleCounts & g_props.limits.framebufferDepthSampleCounts;
    g_header->max_samples = s & 0xE;
#endif
    g_header->timestamp_frequency = g_timestamp_bits ? u64(1e9 / g_props.limits.timestampPeriod) : 0;
}

// ---- memory ----

struct Arena {
    VkDeviceMemory memory;
    VkBuffer buffer;
    u8* map;
    u64 size;
    bool cached;
    bool sync_cache;  // exported memory that needs explicit CPU cache maintenance

#ifdef __OHOS__
    OH_NativeBuffer* native_buffer;
#endif
};
std::mutex g_arena_mu;
Arena g_arenas[1024];
std::atomic<u32> g_arena_count{0};

// Linux' own memory, for drivers that import memory but export none (Mali). What is not cached needs no flushing,
// although Vulkan may have only a cached type for it. Since Linux 5.10 there is a file for each kind of memory, before
// it was all /dev/ion (this interface of it is that of Linux 4.12). Says whether what it got is cached.
int linux_memory(u64 size, bool& cached) {
    size = (size + 0xFFF) & ~u64(0xFFF);
    struct {
        u64 size;
        u32 fd, fd_flags;
        u64 heap_flags;
    } h{size, 0, O_RDWR | O_CLOEXEC, 0};
    static const int heaps[2] = {open("/dev/dma_heap/system-uncached", O_RDONLY | O_CLOEXEC), open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC)};
    if (!cached && heaps[0] >= 0 && ioctl(heaps[0], _IOWR('H', 0, decltype(h)), &h) == 0) return int(h.fd);
    if (heaps[1] >= 0 && ioctl(heaps[1], _IOWR('H', 0, decltype(h)), &h) == 0) return cached = true, int(h.fd);

    static const int ion = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (ion < 0) return -1;
    struct Heap {
        char name[32];
        u32 type, id, reserved[3];
    };
    struct Heaps {
        u32 count, reserved0;
        u64 at;
        u32 reserved1, reserved2;
    };
    struct Request {
        u64 size;
        u32 heaps, flags, fd, unused;
    };
    static const u32 system_heaps = [] {
        Heap h[32]{};
        Heaps q{32, 0, reinterpret_cast<u64>(h), 0, 0};
        u32 r = 0;
        if (ioctl(ion, _IOWR('I', 8, Heaps), &q) == 0)
            for (u32 i = 0; i < std::min(q.count, 32u); ++i)
                if (h[i].type == 0 && h[i].id < 32) r |= 1u << h[i].id;
        return r;
    }();
    Request r{size, system_heaps, cached ? 1u : 0u, 0, 0};
    if (!system_heaps || ioctl(ion, _IOWR('I', 0, Request), &r) != 0) return -1;
    return int(r.fd);
}

#ifdef __ANDROID__
// Android's own memory, which every driver has to take. Its file comes out where Android passes such memory to another process.
int android_memory(u64 size, AHardwareBuffer*& b) {
    AHardwareBuffer_Desc d{};
    d.width = u32(size);
    d.height = d.layers = 1;
    d.format = AHARDWAREBUFFER_FORMAT_BLOB;
    d.usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;
    if (size > INT32_MAX || AHardwareBuffer_allocate(&d, &b)) return b = nullptr, -1;
    int ends[2], fd = -1;
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends)) return -1;
    if (AHardwareBuffer_sendHandleToUnixSocket(b, ends[0]) == 0) {
        std::vector<u8> bytes(1 << 16);
        alignas(cmsghdr) char ctl[CMSG_SPACE(64 * sizeof(int))];
        iovec io{bytes.data(), bytes.size()};
        msghdr m{};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        m.msg_control = ctl;
        m.msg_controllen = sizeof ctl;
        if (recvmsg(ends[1], &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT) >= 0)
            for (cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
                if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
                for (size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int); ++i) {
                    int f;
                    memcpy(&f, CMSG_DATA(c) + i * sizeof f, sizeof f);
                    // Others are what the allocator notes about it.
                    const off_t room = fd < 0 ? lseek(f, 0, SEEK_END) : -1;
                    if (room >= off_t(size)) fd = f;
                    else close(f);
                }
            }
    }
    close(ends[0]);
    close(ends[1]);
    return fd;
}

#endif

// How memory comes to be both the GPU's and the program's. No way works with every driver.
enum Way : u32 {
    Exported,  // what Vulkan has for this
    Plain,     // the same, but the buffer is not told: Xclipse has only memory out of the processor's reach for one that is
    DmaBuf,    // exported as what Linux' drivers share among themselves
    Imported,  // the other way round: Linux' memory, given to the driver
#ifdef __ANDROID__
    Android,
#endif
#ifdef __OHOS__
    NativeBuffer,
#endif
    kWays
};
constexpr const char* kWayNames[] = {"exported", "plain", "dmabuf", "imported"
#ifdef __ANDROID__
    , "android"
#endif
#ifdef __OHOS__
    , "native-buffer"
#endif
};

#ifdef __OHOS__
int share_native_buffer(const ArenaRequest& q, Arena& a, const char*& why, bool cached) {
    a = {};
    a.size = q.size;
    int fd = -1;
    auto fail = [&](const char* reason) {
        why = reason;
        if (a.map) munmap(a.map, q.size);
        if (a.buffer) vkDestroyBuffer(g_dev, a.buffer, nullptr);
        if (a.memory) vkFreeMemory(g_dev, a.memory, nullptr);
        if (a.native_buffer) OH_NativeBuffer_Unreference(a.native_buffer);
        if (fd >= 0) close(fd);
        a = {};
        return -1;
    };
    if (!p_native_buffer) return fail("no VK_OHOS_external_memory");
    VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS};
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &external, 0, q.size, 0x1FF};
    if (p_begin_xfb) buffer.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
    if (vkCreateBuffer(g_dev, &buffer, nullptr, &a.buffer) != VK_SUCCESS) return fail("cannot create an external Vulkan buffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_dev, a.buffer, &req);
    if (req.size > INT32_MAX) return fail("native buffer size exceeds the platform limit");
    OH_NativeBuffer_Config config{};
    config.width = static_cast<int32_t>(req.size);
    config.height = 1;
    config.format = NATIVEBUFFER_PIXEL_FMT_BLOB;
    config.usage = NATIVEBUFFER_USAGE_MEM_DMA | NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_HW_RENDER |
                   NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE;
    if (cached) config.usage |= NATIVEBUFFER_USAGE_MEM_MMZ_CACHE | NATIVEBUFFER_USAGE_CPU_READ_OFTEN;
    a.native_buffer = OH_NativeBuffer_Alloc(&config);
    if (!a.native_buffer) return fail("cannot allocate a native BLOB buffer");
    VkNativeBufferPropertiesOHOS props{VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
    if (p_native_buffer(g_dev, a.native_buffer, &props) != VK_SUCCESS || props.allocationSize < req.size)
        return fail("cannot import the native buffer's memory properties");
    const u32 type = find_memory(req.memoryTypeBits & props.memoryTypeBits, 0);
    if (type == ~0u) return fail("the native buffer has no compatible memory type");
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, VK_NULL_HANDLE, a.buffer};
    VkImportNativeBufferInfoOHOS imported{VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, &dedicated, a.native_buffer};
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imported, props.allocationSize, type};
    if (vkAllocateMemory(g_dev, &allocation, nullptr, &a.memory) != VK_SUCCESS ||
        vkBindBufferMemory(g_dev, a.buffer, a.memory, 0) != VK_SUCCESS) return fail("cannot bind the native buffer to Vulkan");

    auto* window_buffer = OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(a.native_buffer);
    if (!window_buffer) return fail("cannot obtain the native buffer handle");
    const BufferHandle* handle = OH_NativeWindow_GetBufferHandleFromNative(window_buffer);
    if (handle && handle->fd >= 0 && handle->size > 0 && static_cast<u64>(handle->size) >= q.size)
        fd = fcntl(handle->fd, F_DUPFD_CLOEXEC, 0);
    OH_NativeWindow_DestroyNativeWindowBuffer(window_buffer);
    if (fd < 0) return fail("no exportable native buffer descriptor");
    void* pixels = mmap(nullptr, q.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) return fail("cannot map the native buffer descriptor");
    a.map = static_cast<u8*>(pixels);
    // The DMA mapping is shared with win32k, independent of vkMapMemory.
    // Use CacheRanges around GPU writes, including any CPU-dirty lines.
    a.sync_cache = cached;
    if (g_probe && q.kind == Readback)
        log("[gpu] native readback cache %d, flags %x", int(cached), g_memory.memoryTypes[type].propertyFlags);
    // CPU access uses the NativeBuffer descriptor, even when Vulkan exposes the import as device-local.
    return fd;
}
#endif

int share_memory(const ArenaRequest& q, Way way, Arena& a, const char*& why) {
#ifdef __OHOS__
    if (way == NativeBuffer) {
        if (q.kind == Readback) {
            const int fd = share_native_buffer(q, a, why, true);
            if (fd >= 0) return fd;
            if (g_probe || g_verbose) log("[gpu] cached native readback unavailable: %s", why);
        }
        return share_native_buffer(q, a, why, false);
    }
#endif
    const auto handle =
#ifdef __ANDROID__
        way == Android ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID :
#endif
        way >= DmaBuf ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    a = {};
    a.size = q.size;
    a.cached = q.kind == Readback;
    int fd = -1;
#ifdef __ANDROID__
    const bool android = way == Android;
    AHardwareBuffer* theirs = nullptr;
#endif
    auto fail = [&](const char* reason) {
        why = reason;
#ifdef __ANDROID__
        if (theirs) AHardwareBuffer_release(theirs);
#endif
        if (a.map) munmap(a.map, q.size);
        if (a.buffer) vkDestroyBuffer(g_dev, a.buffer, nullptr);
        if (a.memory) vkFreeMemory(g_dev, a.memory, nullptr);  // and what is mapped of it
        if (fd >= 0) close(fd);
        a = {};
        return -1;
    };
#ifdef __ANDROID__
    if (way == Android && !p_android) return fail("no Android hardware buffer import");
#else
    constexpr bool android = false;
#endif
    if ((way == DmaBuf || way == Imported) && !g_dma_buf) return fail("no VK_EXT_external_memory_dma_buf");
    if (way != Imported && !android && !p_fd) return fail("no vkGetMemoryFdKHR");
    if (way == Imported && !p_fd_types) return fail("no vkGetMemoryFdPropertiesKHR");

    VkExternalMemoryBufferCreateInfo xb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, VkExternalMemoryHandleTypeFlags(handle)};
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, way == Plain ? nullptr : &xb, 0, q.size, 0x1FF};
    if (p_begin_xfb) bc.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
    if (vkCreateBuffer(g_dev, &bc, nullptr, &a.buffer)) return a.buffer = {}, fail("no such buffer");
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(g_dev, a.buffer, &r);
    // Shared memory has to be the buffer's own: Adreno refuses to bind a share of a larger block
    // (VK_ERROR_INVALID_EXTERNAL_HANDLE), as Vulkan lets a driver do that says DEDICATED_ONLY.
    VkMemoryDedicatedAllocateInfo own{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, VK_NULL_HANDLE, a.buffer};
    VkExportMemoryAllocateInfo xa{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &own, VkExternalMemoryHandleTypeFlags(handle)};
    VkImportMemoryFdInfoKHR xi{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, nullptr, handle, -1};
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &xa, r.size, 0};
    bool snooped = false;  // cached, and Vulkan has to say that the GPU sees to it
    if (way == Imported) {
        ma.pNext = &xi;
        VkPhysicalDeviceExternalBufferInfo eq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, nullptr, 0, bc.usage, handle};
        VkExternalBufferProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
        vkGetPhysicalDeviceExternalBufferProperties(g_physical, &eq, &ep);
        if (ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) xi.pNext = &own;
        ma.allocationSize = std::max<u64>(r.size, q.size);
        bool cached = a.cached;
        fd = linux_memory(ma.allocationSize, cached);
        if (fd < 0) return fail("Linux gives no memory");
        snooped = cached && !a.cached;
        VkMemoryFdPropertiesKHR fp{VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
        if (p_fd_types(g_dev, handle, fd, &fp)) return fail("the driver does not know Linux' memory");
        r.memoryTypeBits &= fp.memoryTypeBits;
    }
#ifdef __ANDROID__
    VkImportAndroidHardwareBufferInfoANDROID ai{VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, nullptr, nullptr};
    if (way == Android) {
        a.cached = false;  // CacheRanges sees to it: Vulkan may not map this
        fd = android_memory(std::max<u64>(r.size, q.size), theirs);
        if (fd < 0) return fail("Android gives no memory");
        VkAndroidHardwareBufferPropertiesANDROID ap{VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
        if (p_android(g_dev, theirs, &ap)) return fail("the driver does not know Android's memory");
        r.memoryTypeBits &= ap.memoryTypeBits;
        ma.allocationSize = ap.allocationSize;
        ai.buffer = theirs;
        ma.pNext = &ai;
    }
#endif
    // Cached memory is quicker to read back, when there is any for the buffer (Adreno has none).
    constexpr u32 kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, kSame = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, kCached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    u32 t = ~0u;
    if (a.cached) t = find_memory(r.memoryTypeBits, kSeen | kCached);
    if (t == ~0u) t = find_memory(r.memoryTypeBits, kSeen | kSame, kCached);
    if (t == ~0u && way == Imported && !snooped) t = find_memory(r.memoryTypeBits, kSeen);
    if (t == ~0u && android) t = find_memory(r.memoryTypeBits, 0);
    if (t == ~0u) return fail("no memory that the processor sees");
    if (g_memory.memoryTypes[t].propertyFlags & kSame) a.cached = false;
    ma.memoryTypeIndex = t;
    if (way == Imported) xi.fd = dup(fd);  // the driver's, once it has taken the memory
    if (VkResult e = vkAllocateMemory(g_dev, &ma, nullptr, &a.memory)) {
        if (xi.fd >= 0) close(xi.fd);
        a.memory = {};
        log("[gpu] vkAllocateMemory %d", e);
        return fail("the driver gives or takes no memory");
    }
    if (vkBindBufferMemory(g_dev, a.buffer, a.memory, 0)) return fail("the memory does not fit the buffer");
    void* m = nullptr;
    const bool given = way == Imported || android;
    if (!given) {
        VkMemoryGetFdInfoKHR gi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, a.memory, handle};
        if (p_fd(g_dev, &gi, &fd)) return fd = -1, fail("the memory has no file");
    }
    // Flushing is Vulkan's, and only for memory that it has mapped. Otherwise the file is mapped, as in the program.
    if ((!given || a.cached) && vkMapMemory(g_dev, a.memory, 0, VK_WHOLE_SIZE, 0, &m)) return fail("the memory cannot be mapped");
    void* other = mmap(nullptr, q.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (other == MAP_FAILED) return fail("the file cannot be mapped");
    // The processor's cache is between the two: some drivers do not look into it although they say so.
    a.sync_cache = android || snooped;
    if (!m) {
#ifdef __ANDROID__
        if (theirs) AHardwareBuffer_release(theirs);  // Vulkan has its own hold on it
#endif
        a.map = static_cast<u8*>(other);
        return fd;
    }
    // Is it the same memory? The file of some drivers has something of their own at the start.
    auto *here = static_cast<volatile u32*>(m), *there = static_cast<volatile u32*>(other);
    bool same = true;
    const u64 last = q.size / 4 - 1;
    for (u64 at : {u64(0), last / 2, last}) {
        here[at] = 0x504E5400 + u32(at);
        __sync_synchronize();
        same &= there[at] == 0x504E5400 + u32(at);
        here[at] = 0;
    }
    munmap(other, q.size);
    if (!same) return fail("the file is other memory");
    if (a.cached) {  // or what was just written comes out of the processor's cache later, over what the GPU wrote
        VkMappedMemoryRange all{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, a.memory, 0, VK_WHOLE_SIZE};
        if (vkFlushMappedMemoryRanges(g_dev, 1, &all) || vkInvalidateMappedMemoryRanges(g_dev, 1, &all)) return fail("the memory cannot be flushed");
    }
    a.map = static_cast<u8*>(m);
    return fd;
}

int make_arena(const ArenaRequest& q) {
    static u32 way = kWays;  // the first that works is the one from then on; only one thread comes here
    if (q.size < 4) return -1;
    Arena a;
    const char* why = "";
    int fd = -1;
    if (way != kWays) {
        fd = share_memory(q, Way(way), a, why);
        if (fd < 0) log("[gpu] no memory of %llu bytes: %s", static_cast<unsigned long long>(q.size), why);
    } else {
        const char* wanted = getenv("POCKETNT_GPU_MEMORY");
        static constexpr Way kPlatformWays[] = {
            DmaBuf, Imported,
#ifdef __ANDROID__
            Android,
#endif
#ifdef __OHOS__
            NativeBuffer,
#endif
        };
        const Way second = g_xclipse ? Exported : Plain;
        const Way first = g_xclipse ? Plain : Exported;
        const auto try_way = [&](Way candidate) {
            if (fd >= 0 || (wanted && strcmp(wanted, kWayNames[candidate]))) return;
            fd = share_memory(q, candidate, a, why);
            if (fd >= 0) way = candidate;
            else if (g_probe || g_verbose) log("[gpu] memory, %s: %s", kWayNames[candidate], why);
        };
        try_way(first);
        try_way(second);
        for (Way candidate : kPlatformWays) try_way(candidate);
        if (fd >= 0 && (g_probe || g_verbose)) log("[gpu] memory is %s", kWayNames[way]);
    }
    if (fd < 0) return -1;
    std::lock_guard lk(g_arena_mu);
    u32 n = g_arena_count;
    if (n >= std::size(g_arenas) - 1) {  // the arena stays: this is the end of what a program can have
        close(fd);
        return -1;
    }
    // On an Adreno 610, the program's mapping and the GPU can see stale data in either direction even though Vulkan
    // reports HOST_COHERENT: seen with the drivers 0x8026705d and 0x80267068 (#382), so no driver of it is trusted.
    a.sync_cache |= way == Exported && g_props.vendorID == 0x5143 && g_props.deviceID >> 16 == 0x0601;
    g_arenas[n + 1] = a;  // number 0 is none
    g_arena_count = n + 1;
    return fd;
}

// The kernel's requests, on a thread of their own: whoever asks is about to write to that memory.
void socket_thread(int socket_fd) {
    for (;;) {
        ArenaRequest q;
        ssize_t n;
        do n = recv(socket_fd, &q, sizeof q, 0);
        while (n < 0 && errno == EINTR);
        if (n != sizeof q) _exit(0);  // the process has ended
        int fd = make_arena(q);
        u32 number = fd < 0 ? 0 : g_arena_count.load();
        msghdr m{};
        iovec io{&number, sizeof number};
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))];
        if (fd >= 0) {
            m.msg_control = ctl;
            m.msg_controllen = sizeof ctl;
            cmsghdr* c = CMSG_FIRSTHDR(&m);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(c), &fd, sizeof fd);
        }
        do n = sendmsg(socket_fd, &m, MSG_NOSIGNAL);
        while (n < 0 && errno == EINTR);
        if (n != sizeof number) _exit(0);
        if (fd >= 0) close(fd);
    }
}

// Memory for images: pieces of large blocks.
struct Piece {
    u32 block = ~0u;
    u64 offset = 0, size = 0;
};
struct MemoryBlock {
    VkDeviceMemory memory = {};
    u32 type = 0;
    std::vector<std::pair<u64, u64>> free;  // offset, size; in order
    u64 size = 0;
    bool pooled = false;
};
std::vector<MemoryBlock> g_blocks;

Piece take_memory(const VkMemoryRequirements& r, bool own = false) {
    u32 t = memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    u64 align = std::max<u64>(r.alignment, 4096), size = (r.size + 4095) & ~4095ull;
    constexpr u64 first_block = 8u << 20, max_block = 64u << 20;
    u64 next_block = first_block;
    for (u32 pass = 0; pass < 2; ++pass) {
        for (u32 b = 0; b < g_blocks.size() && !own; ++b) {
            auto& m = g_blocks[b];
            if (m.type != t || !m.memory) continue;
            if (m.pooled) next_block = std::max(next_block, std::min(max_block, m.size * 2));
            for (size_t i = 0; i < m.free.size(); ++i) {
                auto [at, room] = m.free[i];
                u64 start = (at + align - 1) & ~(align - 1);
                if (start + size > at + room) continue;
                m.free.erase(m.free.begin() + long(i));
                if (at + room > start + size) m.free.insert(m.free.begin() + long(i), {start + size, at + room - start - size});
                if (start > at) m.free.insert(m.free.begin() + long(i), {at, start - at});
                return {b, start, size};
            }
        }
        if (pass) break;
        MemoryBlock m;
        m.type = t;
        // Base pool growth on live blocks of this memory type. Large resources
        // keep their own allocation and do not raise the pool's block size.
        m.pooled = !own && size <= (16u << 20);
        m.size = m.pooled ? std::max(size, next_block) : size;
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, m.size, t};
        if (VkResult e = vkAllocateMemory(g_dev, &ma, nullptr, &m.memory)) die("out of memory", e);
        if (!own) m.free.push_back({0, m.size});
        u32 at = 0;
        while (at < g_blocks.size() && g_blocks[at].memory) ++at;
        if (at == g_blocks.size()) g_blocks.push_back({});
        g_blocks[at] = std::move(m);
        if (own) return {at, 0, size};
    }
    die("memory allocation");
}
void give_memory(const Piece& p) {
    if (p.block == ~0u) return;
    auto& m = g_blocks[p.block];
    auto it = std::lower_bound(m.free.begin(), m.free.end(), std::pair<u64, u64>{p.offset, 0});
    it = m.free.insert(it, {p.offset, p.size});
    if (auto next = it + 1; next != m.free.end() && it->first + it->second == next->first) it->second += next->second, m.free.erase(next);
    if (it != m.free.begin())
        if (auto before = it - 1; before->first + before->second == it->first) before->second += it->second, m.free.erase(it);
    if (m.free.size() == 1 && m.free[0].second == m.size) {
        vkFreeMemory(g_dev, m.memory, nullptr);
        m = {};
    }
}

// ---- objects ----

struct Image {
    VkImage image = {};
    Piece memory;
    ImageCmd is{};
    Format format;
    // When the GPU needs decoded texels we also retain the original blocks.
    // BC is lossy. Re-encoding the image would not reproduce a staging copy.
    std::vector<std::unique_ptr<u8[]>> blocks;  // allocated per uploaded subresource
    // Live view IDs follow the D3D resource, cached handles follow the
    // backing Vulkan image when DXGI rotates a flip-model swap chain.
    std::vector<u32> views;
    std::vector<std::pair<ViewCmd, VkImageView>> spare_views;
    bool deep = false;  // a depth format
    VkImage other{};    // the same memory in the other of UNORM and SRGB (create_image)
    VkFormat vk() const { return deep ? format.depth : format.color; }
    VkImageAspectFlags aspects() const {
        if (!deep) return VK_IMAGE_ASPECT_COLOR_BIT;
        bool s = format.depth == VK_FORMAT_D24_UNORM_S8_UINT || format.depth == VK_FORMAT_D32_SFLOAT_S8_UINT;
        return VK_IMAGE_ASPECT_DEPTH_BIT | (s ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    }
    u32 width(u32 mip) const { return std::max(1u, is.width >> mip); }
    u32 height(u32 mip) const { return std::max(1u, is.height >> mip); }
    u32 depth(u32 mip) const { return std::max(1u, is.depth >> mip); }
    VkExtent3D extent(u32 mip) const { return {width(mip), height(mip), depth(mip)}; }
};
// Owned by the same fence-retired objects as the views and buffers using
// them. No per-dispatch copies: a buffer has one address for all its roles.
struct LocalBuffer {
    VkBuffer buffer{};
    Piece memory;
    ~LocalBuffer() {
        if (buffer) vkDestroyBuffer(g_dev, buffer, nullptr);
        give_memory(memory);
    }
};
struct Buffer {
    Place at;
    u32 size = 0, bind = 0, stride = 0;
    std::shared_ptr<LocalBuffer> local;
    VkBuffer vk() const { return local ? local->buffer : g_arenas[at.arena].buffer; }
};
// CopyStructureCount identifies a hidden counter by its original arena
// location. The view still owns that token until DestroyView.
std::map<std::pair<u32, u32>, VkBuffer> g_local_counters;
struct View {
    ViewCmd is{};
    std::shared_ptr<LocalBuffer> counter;
    dxbc::Texels in;
    VkImageView view = {};
    std::vector<VkBufferView> texels;
    Place texels_at;
    VkFormat format = VK_FORMAT_UNDEFINED;
    u32 width = 0, height = 0, samples = 1, type = 0;
    std::shared_ptr<Image> image;
    bool signed8 = false;
    std::shared_ptr<Image> snorm;
    VkImageView snorm_view = {};
    std::vector<std::pair<u32, VkImageView>> other;  // the same as other dimensions
};
struct Variant {
    dxbc::Key key;
    dxbc::Info info;
    VkShaderModule module = {};
    VkDescriptorSetLayout set = {};
    std::vector<VkDescriptorPoolSize> sizes;
    std::vector<dxbc::Slot> constants;  // in the order of their bindings
    bool reads_texture[128] = {}, reads_sampler[16] = {};
};
struct StreamLayout {
    std::vector<dxbc::StreamOut> so;
    u32 so_stride[4] = {};
    u32 raster_stream = 0;
    u8 targets[4] = {};  // required output slots for each stream
    u8 target_count = 0;

    void add_output(dxbc::StreamOut e) {
        if (e.stream >= 4 || e.slot >= 4) return;
        so.push_back(e);
        targets[e.stream] |= 1u << e.slot;
        target_count = std::max(target_count, u8(e.slot + 1));
    }
};
struct StreamPass : StreamLayout {
    u32 stream = 0;
    u32 slot_count = 0;
    u32 slots[4] = {};
    bool last = false;
};
struct Shader : StreamLayout {
    std::vector<u32> code;
    dxbc::Stage stage;
    bool distances = false;
    std::vector<std::unique_ptr<Variant>> variants;
    bool failed = false;
    std::vector<StreamPass> passes;

    void split_streams() {
        if (!g_one_stream || stage != dxbc::Stage::Geometry) return;
        u32 mask = raster_stream < 4 ? 1u << raster_stream : 0;
        for (auto& e : so) if (e.stream < 4) mask |= 1u << e.stream;
        if (mask <= 1) return;
        // Replay the rasterized stream last, so pixel shader side effects
        // cannot alter another stream's inputs. D3D11 multistream GSs
        // produce independent point lists, each with its own SO counters.
        auto add = [&](u32 stream) {
            auto& p = passes.emplace_back();
            p.stream = stream;
            p.raster_stream = stream == raster_stream ? 0 : kNoRaster;
            for (u32 slot = 0; slot < 4; ++slot) {
                const auto before = p.so.size();
                for (auto e : so) {
                    if (e.stream != stream || e.slot != slot) continue;
                    e.stream = 0;
                    e.slot = u8(p.slot_count);
                    p.add_output(e);
                }
                if (p.so.size() != before) {
                    p.so_stride[p.slot_count] = so_stride[slot];
                    p.slots[p.slot_count++] = slot;
                }
            }
        };
        for (u32 i = 0; i < 4; ++i) if (i != raster_stream && (mask & (1u << i))) add(i);
        if (raster_stream < 4) add(raster_stream);
        passes.back().last = true;
    }
};
struct InputLayout {
    u32 fetch_slots = 0, fetch_regs = 0;  // buffers and attributes requiring shader fetch
    u32 zero_inputs = 0;
    std::vector<LayoutElement> elements;
    std::vector<u32> slots;  // Direct3D has 32 of them, the GPU may have only 16 bindings: those that are used, in a row
    u32 binding(u32 slot) const {
        return u32(std::find(slots.begin(), slots.end(), slot) - slots.begin());
    }
};
template <typename Cmd>
struct State {
    Cmd is{};
};

template <typename V>
struct Table {
    std::vector<std::shared_ptr<V>> at;
    std::shared_ptr<V>& operator[](u32 i) {
        if (i >= at.size()) at.resize(i + 64);
        return at[i];
    }
    V* get(u32 i) { return i && i < at.size() ? at[i].get() : nullptr; }
};
Table<Image> g_images;
Table<Buffer> g_buffers;
struct IndirectInputs {
    Buffer* args = nullptr;
    u32 offset = 0, bytes = 0;
} g_indirect;

u32 input_prefix(const Buffer& b, u32 offset) {
    const u64 alignment = std::max<u64>(4, g_props.limits.minStorageBufferOffsetAlignment);
    return u32((u64(b.at.offset) + offset) % alignment);
}

VkDescriptorBufferInfo input_view(const Buffer& b, u32 offset, u32 bytes) {
    const u64 prefix = input_prefix(b, offset);
    const u64 start = u64(b.at.offset) + offset - prefix;
    const u64 size = std::min<u64>(g_props.limits.maxStorageBufferRange, (prefix + bytes + 3) & ~3ull);
    return {b.vk(), start, size};
}

Table<View> g_views;
Table<Shader> g_shaders;
Table<InputLayout> g_layouts;
Table<State<BlendCmd>> g_blends;
Table<State<DepthCmd>> g_depths;
Table<State<RasterCmd>> g_rasters;
struct SamplerState {
    VkSampler sampler = {}, white = {};
    dxbc::BorderColor border;
    dxbc::ColorComparison comparison;
};
Table<SamplerState> g_samplers;

// ---- submissions ----

enum PoolKind { OcclusionPool, TimestampPool, StreamPool, StatisticsPool, kPools };
// The first eleven Vulkan statistic bits match the D3D11 counter order.
u32 statistics_mask() {
    u32 mask = 0x7ff;
    if (!g_can.geometryShader) mask &= ~0x18u;
    if (!g_can.tessellationShader) mask &= ~0x300u;
    return mask;
}
constexpr u32 kQuerySlots = 4096;  // of one pool
struct FreeSlot {
    VkQueryPool in;
    u32 at;
};
bool g_counts[kPools];  // the kinds that this GPU has
std::vector<FreeSlot> g_free_slots[kPools];
std::mutex g_slot_mu;

void add_query_pool(PoolKind kind) {
    static constexpr VkQueryType kTypes[] = {VK_QUERY_TYPE_OCCLUSION, VK_QUERY_TYPE_TIMESTAMP,
                                              VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, VK_QUERY_TYPE_PIPELINE_STATISTICS};
    VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, kTypes[kind], kQuerySlots, kind == StatisticsPool ? statistics_mask() : 0};
    VkQueryPool pool;
    VK(vkCreateQueryPool(g_dev, &qi, nullptr, &pool));
    for (u32 i = kQuerySlots; i--;) g_free_slots[kind].push_back({pool, i});
}

struct CounterMemory {
    VkBuffer buffer = {};
    u8* data = nullptr;
    u64 offset = 0, available = 0;
};
struct QuerySlot;
using Slots = std::vector<std::shared_ptr<QuerySlot>>;
struct Measured {
    stats::Results totals{};
    Slots geometry;
    CounterMemory pixels;
    std::vector<stats::Draw> draws;
    void reduce() {
        if (pixels.data) std::memcpy(&totals[7], pixels.data, sizeof(u64));
        for (auto& d : draws) d.reduce(totals);
        draws.clear();
        pixels = {};
    }
};
// A query of the GPU's. Those of Direct3D that run at the same time share it: Vulkan has one of a
// kind at a time, so each stretch between two edges gets its own.
struct QuerySlot {
    PoolKind pool;
    VkQueryPool in;
    u32 at;
    std::unique_ptr<Measured> measured;
    explicit QuerySlot(PoolKind p, VkCommandBuffer cmd) : pool(p) {
        if (p == StatisticsPool && !g_can.pipelineStatisticsQuery) {
            measured = std::make_unique<Measured>();
            return;
        }
        {
            std::lock_guard lk(g_slot_mu);
            auto& f = g_free_slots[p];
            // Waiting for one could take forever: only this thread, going on, lets go of those that
            // the open queries and the earlier submissions have.
            if (f.empty()) add_query_pool(p);
            in = f.back().in, at = f.back().at;
            f.pop_back();
        }
        if (g_host_query_reset) vkResetQueryPool(g_dev, in, at, 1);
        else vkCmdResetQueryPool(cmd, in, at, 1);
    }
    ~QuerySlot() {
        if (measured) return;
        std::lock_guard lk(g_slot_mu);
        g_free_slots[pool].push_back({in, at});
    }
};

struct Finished {  // a query whose results are due with a submission
    QueryType type;
    Place to;
    Slots slots;
};

// A whole arena can be 64 MB and still in use by other submissions. Clean and
// invalidate only the ranges this submission touches, once per cache line.
struct CacheRanges {
    struct Span { uintptr_t first, end; };
    std::vector<Span> spans;

    void add(Place p, u64 bytes) {
        if (p.arena >= std::size(g_arenas)) return;
        const auto& a = g_arenas[p.arena];
        if (!a.sync_cache || !bytes || p.offset >= a.size) return;
        const uintptr_t start = reinterpret_cast<uintptr_t>(a.map) + p.offset;
        const uintptr_t end = start + std::min(bytes, a.size - p.offset);
        if (!spans.empty() && spans.back().first <= start && start <= spans.back().end)
            spans.back().end = std::max(spans.back().end, end);
        else spans.push_back({start, end});
    }

    void sync() {
        if (spans.empty()) return;
        std::sort(spans.begin(), spans.end(), [](auto a, auto b) { return a.first < b.first; });
        uintptr_t ctr;
        asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
        const uintptr_t line = 4u << ((ctr >> 16) & 15);  // DminLine, in words
        uintptr_t next = 0;
        for (auto s : spans) {
            next = std::max(next, s.first & ~(line - 1));
            for (; next < s.end; next += line) asm volatile("dc civac, %0" :: "r"(next) : "memory");
        }
        asm volatile("dsb sy" ::: "memory");
        spans.clear();
    }
};

struct DepthStencilTransfer {
    TransferCmd command;
    u8* planes;
    u64 depth_bytes;
    bool guest_float, host_float;
};
template<bool upload>
void repack_depth_stencil(const DepthStencilTransfer& t);

struct ViewportTransform {
    float scale[4], bias[4], clip[4];
};
static_assert(sizeof(ViewportTransform) == 48);
using ViewportTable = std::array<ViewportTransform, 16>;

struct Submission {
    bool signal_guest = true;
    CacheRanges before, after;
    VkDescriptorBufferInfo view_table{};
    u8* view_data = nullptr;
    u32 view_used = 0;
    VkCommandPool pool = {};
    VkCommandBuffer cmd = {};
    VkFence fence = {};
    std::vector<VkDescriptorPool> pools;
    size_t pool_at = 0;
    std::vector<std::function<void()>> trash;
    std::vector<Finished> queries;
    Slots segments;
    CounterMemory page, constant_page;
    u64 statistics_bytes = 0;
    std::vector<Place> read_at;
    std::vector<u64> read_size;
    std::vector<DepthStencilTransfer> depth_stencil_reads;
    u32 serial = 0;
};
std::mutex g_mu;
std::condition_variable g_cv;
std::deque<Submission*> g_running;
std::vector<Submission*> g_idle;

void sync_range(const Place& p, u64 size, bool to_gpu) {
    auto& a = g_arenas[p.arena];
    if (!a.cached) return;
    u64 atom = std::max<u64>(g_props.limits.nonCoherentAtomSize, 1), start = p.offset / atom * atom, end = std::min(a.size, (p.offset + size + atom - 1) / atom * atom);
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, a.memory, start, end - start};
    if (to_gpu) vkFlushMappedMemoryRanges(g_dev, 1, &r);
    else vkInvalidateMappedMemoryRanges(g_dev, 1, &r);
}

void finish_query(const Finished& q) {
    auto* out = reinterpret_cast<QueryResult*>(g_arenas[q.to.arena].map + q.to.offset);
    u64 sum[11] = {};
    for (auto& s : q.slots) {
        if (s->measured) {
            for (u32 i = 0; i < 11; ++i) sum[i] += s->measured->totals[i];
            continue;
        }
        u64 v[11] = {};
        u32 mask = s->pool == StatisticsPool ? statistics_mask() : s->pool == StreamPool ? 3 : 1;
        const u32 bytes = __builtin_popcount(mask) * sizeof(u64);
        VK(vkGetQueryPoolResults(g_dev, s->in, s->at, 1, bytes, v, bytes, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        for (u32 i = 0; mask; ++i, mask &= mask - 1) sum[__builtin_ctz(mask)] += v[i];
    }
    if (q.type == QueryType::OcclusionAny) sum[0] = sum[0] != 0;
    for (u32 i = 0; i < (q.type == QueryType::Statistics ? 11u : 2u); ++i) out->value[i] = sum[i];
}

// Publish after all readbacks, cache maintenance and query counters. An
// event ending without GPU work still needs a serial for GetData and the
// kernel's fence waiters. Always publish under g_mu, in submission order.
void publish_serial(u32 serial) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    g_header->completed = serial;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (g_header->waiting) wake(&g_header->completed);
}

void completion_thread() {
    for (;;) {
        Submission* s;
        {
            std::unique_lock lk(g_mu);
            g_cv.wait(lk, [] { return !g_running.empty(); });
            s = g_running.front();
        }
        VkResult r = vkWaitForFences(g_dev, 1, &s->fence, VK_TRUE, ~0ull);
        if (r != VK_SUCCESS) die("the GPU has stopped", r);
        s->after.sync();
        for (size_t i = 0; i < s->read_at.size(); ++i) sync_range(s->read_at[i], s->read_size[i], false);
        for (const auto& t : s->depth_stencil_reads) repack_depth_stencil<false>(t);
        for (auto& segment : s->segments) {
            auto& stats = *segment->measured;
            // GSPrimitives includes every stream and primitives that
            // overflowed. Read the generated count, not the stored count.
            for (const auto& slot : stats.geometry) {
                u64 data[2]{};
                VK(vkGetQueryPoolResults(g_dev, slot->in, slot->at, 1, sizeof data, data, sizeof data,
                                         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
                stats.totals[4] += data[1];
            }
            stats.geometry.clear();
            stats.reduce();
        }
        s->segments.clear();
        s->page = {};
        s->statistics_bytes = 0;
        for (auto& q : s->queries) finish_query(q);
        std::lock_guard lk(g_mu);
        if (s->signal_guest) publish_serial(s->serial);
        g_running.pop_front();
        g_idle.push_back(s);
        g_cv.notify_all();
    }
}

Submission* g_now;
VkCommandBuffer g_cmd;

// Clean even a destination before submitting: a dirty CPU line must not evict
// over the GPU's result. Only GPU writes need a second pass after the fence.
void track(Place p, u64 size, bool written = false) {
    g_now->before.add(p, size);
    if (written) g_now->after.add(p, size);
}

Buffer* use_buffer(u32 id, bool written = false) {
    Buffer* b = g_buffers.get(id);
    if (b && !b->local) track(b->at, b->size, written);
    return b;
}

// Flushes internal to the renderer may reuse the D3D serial. Give each
// recording its own generation before allocating any descriptor sets.
u64 g_descriptor_generation = 0;

void start_submission() {
    Submission* s = nullptr;
    {
        std::unique_lock lk(g_mu);
        g_cv.wait(lk, [] { return !g_idle.empty() || g_running.size() < 6; });
        if (!g_idle.empty()) s = g_idle.back(), g_idle.pop_back();
    }
    if (!s) {
        s = new Submission;
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex = g_queue_family;
        VK(vkCreateCommandPool(g_dev, &pi, nullptr, &s->pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK(vkAllocateCommandBuffers(g_dev, &ai, &s->cmd));
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(g_dev, &fi, nullptr, &s->fence));
    } else {
        for (auto& t : s->trash) t();
        s->trash.clear();
        s->queries.clear();
        s->read_at.clear();
        s->read_size.clear();
        s->depth_stencil_reads.clear();
        vkResetFences(g_dev, 1, &s->fence);
        vkResetCommandPool(g_dev, s->pool, 0);
        for (auto p : s->pools) vkResetDescriptorPool(g_dev, p, 0);
        s->pool_at = 0;
    }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(vkBeginCommandBuffer(s->cmd, &bi));
    ++g_descriptor_generation;
    s->view_table = {};
    s->view_data = nullptr;
    s->view_used = 0;
    s->constant_page = {};
    g_now = s;
    g_cmd = s->cmd;
}
void later(std::function<void()> f) { g_now->trash.push_back(std::move(f)); }

VkDescriptorSet take_set(VkDescriptorSetLayout layout) {
    for (;; ++g_now->pool_at) {
        if (g_now->pool_at == g_now->pools.size()) {
            constexpr u32 n = 1024;
            VkDescriptorPoolSize z[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, n * 4}, {VK_DESCRIPTOR_TYPE_SAMPLER, n * 4}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n * 6},
                                        {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, n}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, n * 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, n},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, n}, {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, n},
                                        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n}};
            VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, n, u32(std::size(z)), z};
            VkDescriptorPool p;
            VK(vkCreateDescriptorPool(g_dev, &pi, nullptr, &p));
            g_now->pools.push_back(p);
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, g_now->pools[g_now->pool_at], 1, &layout};
        VkDescriptorSet s;
        if (vkAllocateDescriptorSets(g_dev, &ai, &s) == VK_SUCCESS) return s;
    }
}

// ---- barriers ----

void barrier() {  // everything before is seen by everything after
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}
bool g_dirty = false;  // something was written since the last barrier
void before_use() {
    if (g_dirty) barrier();
    g_dirty = false;
}

// ---- pipelines ----

constexpr u32 kStages = 6;  // as Direct3D numbers them: pixel, vertex, geometry, hull, domain, compute
constexpr VkShaderStageFlagBits kStageBits[] = {VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
                                                VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_COMPUTE_BIT};

VkDescriptorType descriptor_type(dxbc::Kind k) {
    using dxbc::Kind;
    switch (k) {
    case Kind::InputAttachment: return VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    case Kind::ConstantLimits:
    case Kind::Viewports: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case Kind::Constants: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    case Kind::Sampler: return VK_DESCRIPTOR_TYPE_SAMPLER;
    case Kind::Texture: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case Kind::TypedBuffer: return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    case Kind::Image: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case Kind::ImageBuffer: return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    default: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
}

// The descriptor set of a stage. A GPU may have only four: a domain shader then has that of the geometry shader.
u32 set_of(u32 stage) {
    static constexpr u8 kSet[kStages] = {1, 0, 2, 3, 4, 0};
    return stage == 4 && g_props.limits.maxBoundDescriptorSets < 5 ? 2 : kSet[stage];
}

// Empty windows use the zero buffer. Full windows need no shader checks.
bool short_window(u32 visible, u32 declared) { return visible && visible < declared; }

Variant* variant(Shader& s, dxbc::Key& key, const u32* textures, const u32* samplers, const u32* visible) {
    if (s.failed) return nullptr;
    // What is bound where the shader reads no typed buffer does not make another variant.
    auto only_read = [&](const Variant& v) {
        if (!v.info.reads_raster_samples) key.raster_samples = 1;
        std::erase_if(key.borders, [&](auto& p) {
            return std::none_of(v.info.slots.begin(), v.info.slots.end(),
                                [&](auto& x) { return x.kind == dxbc::Kind::Sampler && x.slot == p.first; });
        });
        std::erase_if(key.texels, [&](auto& p) {
            return std::none_of(v.info.slots.begin(), v.info.slots.end(), [&](auto& x) { return x.kind == dxbc::Kind::TypedBuffer && x.slot == p.first; });
        });
    };
    auto bound_resources = [&](const dxbc::Info& info) {
        for (u32 i = 0; i < std::size(info.constants); ++i)
            if (short_window(visible[i], info.constants[i])) key.limit_constants = true;
        if (!info.cube_slots.empty()) {
            // Bind ordinary native cube views of the same image. Limit
            // shader size and reserve a fair share for every other stage.
            const auto& limits = g_props.limits;
            u32 budget = std::min(limits.maxPerStageDescriptorSampledImages, limits.maxDescriptorSetSampledImages / 5);
            for (const auto& x : info.slots)
                if (x.binding < dxbc::kShadowCubes && (x.kind == dxbc::Kind::Texture || x.kind == dxbc::Kind::TypedBuffer))
                    budget -= std::min(budget, x.count);
            u32 remaining = u32(info.cube_slots.size());
            for (u32 slot : info.cube_slots) {
                --remaining;
                auto* view = g_views.get(textures[slot]);
                if (!view || !view->image || view->is.count < 6) continue;
                const u32 layers = view->is.count / 6;
                if (layers <= 8 && layers + remaining <= budget) {
                    key.shadow_cubes[slot] = layers;
                    budget -= layers;
                } else if (budget) {
                    key.shadow_cubes[slot] = dxbc::kCubeFaces;
                    --budget;
                }
            }
        }
        for (u32 pair : info.comparisons) {
            auto* view = g_views.get(textures[pair >> 4]);
            if (!view || !view->image) continue;
            if ((view->format != VK_FORMAT_R32_SFLOAT || g_compare_r32) &&
                (view->format != VK_FORMAT_R16_UNORM || g_compare_r16)) continue;
            auto* sampler = g_samplers.get(samplers[pair & 15]);
            if (!sampler || !sampler->comparison.func) continue;
            auto& c = key.color_comparisons[pair];
            c = sampler->comparison;
            c.unorm = view->format == VK_FORMAT_R16_UNORM;
            c.single_level = view->is.mips == 1 || view->is.mip + 1 >= view->image->is.mips;
        }
    };
    if (!s.variants.empty()) {
        only_read(*s.variants[0]);
        bound_resources(s.variants[0]->info);
    }
    for (auto& v : s.variants)
        if (v->key == key) return v.get();
    auto v = std::make_unique<Variant>();
    // Reserve an equal share of the pipeline limit for each graphics stage.
    const auto& limits = g_props.limits;
    key.sampler_limit = std::min(limits.maxPerStageDescriptorSamplers, limits.maxDescriptorSetSamplers / 5);
    std::vector<u32> spirv;
    std::string error;
    auto translate = [&]() {
        return dxbc::translate(s.code.data(), u32(s.code.size()), key, set_of(u32(s.stage)), spirv, v->info, error);
    };
    bool translated = translate();
    if (translated && s.variants.empty()) {
        // The first translation identifies declarations that need special handling.
        bound_resources(v->info);
        if (key.limit_constants || !key.color_comparisons.empty() || !key.shadow_cubes.empty()) {
            v->info = {};
            spirv.clear();
            translated = translate();
        }
    }
    if (!translated) {
        log("[gpu] a shader of stage %d cannot be translated: %s", int(s.stage), error.c_str());
        s.failed = true;
        return nullptr;
    }
    if (const char* to = getenv("POCKETNT_GPU_SPIRV")) {  // for looking at them
        static int n = 0;
        if (FILE* f = fopen((std::string(to) + "/" + std::to_string(n++) + ".spv").c_str(), "wb")) fwrite(spirv.data(), 4, spirv.size(), f), fclose(f);
    }
    only_read(*v);
    v->key = key;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, spirv.size() * 4, spirv.data()};
    VK(vkCreateShaderModule(g_dev, &mi, nullptr, &v->module));
    std::sort(v->info.slots.begin(), v->info.slots.end(), [](auto& a, auto& b) { return a.binding < b.binding; });
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (auto& x : v->info.slots) {
        b.push_back({x.binding, descriptor_type(x.kind), x.count, VkShaderStageFlags(kStageBits[int(s.stage)]), nullptr});
        if (x.kind == dxbc::Kind::Constants) v->constants.push_back(x);
        if (x.kind == dxbc::Kind::Sampler && x.slot < 16) v->reads_sampler[x.slot] = true;
        if (x.binding >= dxbc::kResources && x.binding < dxbc::kUavs && x.slot < 128) v->reads_texture[x.slot] = true;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, u32(b.size()), b.data()};
    VK(vkCreateDescriptorSetLayout(g_dev, &li, nullptr, &v->set));
    s.variants.push_back(std::move(v));
    return s.variants.back().get();
}

u64 hash(const void* p, size_t n, u64 h = 0xcbf29ce484222325) {
    auto* b = static_cast<const u8*>(p);
    for (; n >= 8; n -= 8, b += 8) {
        u64 v;
        memcpy(&v, b, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15;
        h ^= h >> 32;
    }
    for (; n; --n) h = (h ^ *b++) * 0x100000001b3;
    return h;
}
struct Bytes {
    std::vector<u8> b;
    bool operator==(const Bytes& o) const { return b == o.b; }
};
struct BytesHash {
    size_t operator()(const Bytes& k) const { return hash(k.b.data(), k.b.size()); }
};
VkPipelineCache g_cache;
u32 g_cache_new = 0;
constexpr size_t kMaxPipelineCacheBytes = 64u << 20;

std::string pipeline_cache_path() {
    if (const char* env = getenv("POCKETNT_GPU_CACHE"); env && *env) return env;
    char name[128];
    snprintf(name, sizeof(name), "pntgpu-%04x-%04x-%x.vkcache",
             g_props.vendorID, g_props.deviceID, g_props.driverVersion);
    return name;
}

bool valid_pipeline_cache_header(const std::vector<u8>& data) {
    if (data.size() < 32) return false;
    u32 header_len = 0, header_ver = 0, vendor = 0, device = 0;
    memcpy(&header_len, data.data() + 0, 4);
    memcpy(&header_ver, data.data() + 4, 4);
    memcpy(&vendor, data.data() + 8, 4);
    memcpy(&device, data.data() + 12, 4);
    if (header_len < 32 || header_ver != VK_PIPELINE_CACHE_HEADER_VERSION_ONE) return false;
    if (vendor != g_props.vendorID || device != g_props.deviceID) return false;
    return memcmp(data.data() + 16, g_props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

void init_pipeline_cache() {
    std::vector<u8> initial;
    const std::string path = pipeline_cache_path();
    if (FILE* f = fopen(path.c_str(), "rb")) {
        fseek(f, 0, SEEK_END);
        const long sz = ftell(f);
        if (sz >= 32 && static_cast<size_t>(sz) <= kMaxPipelineCacheBytes) {
            fseek(f, 0, SEEK_SET);
            initial.resize(static_cast<size_t>(sz));
            if (fread(initial.data(), 1, initial.size(), f) != initial.size() || !valid_pipeline_cache_header(initial)) {
                initial.clear();
            } else if (g_verbose) {
                log("[gpu] loaded pipeline cache (%zu bytes)", initial.size());
            }
        }
        fclose(f);
    }
    VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    if (!initial.empty()) {
        pc.initialDataSize = initial.size();
        pc.pInitialData = initial.data();
    }
    if (vkCreatePipelineCache(g_dev, &pc, nullptr, &g_cache) != VK_SUCCESS && !initial.empty()) {
        // Retry empty if a driver rejected an older cache blob.
        VkPipelineCacheCreateInfo empty{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        VK(vkCreatePipelineCache(g_dev, &empty, nullptr, &g_cache));
    }
}

void save_pipeline_cache() {
    if (!g_cache || g_cache_new == 0) return;
    size_t sz = 0;
    if (vkGetPipelineCacheData(g_dev, g_cache, &sz, nullptr) != VK_SUCCESS || sz < 32 || sz > kMaxPipelineCacheBytes) {
        g_cache_new = 0;
        return;
    }
    std::vector<u8> data(sz);
    if (vkGetPipelineCacheData(g_dev, g_cache, &sz, data.data()) != VK_SUCCESS || !sz) return;
    data.resize(sz);
    const std::string path = pipeline_cache_path();
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) {
        g_cache_new = 0;  // avoid retrying on read-only working directories
        return;
    }
    const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size() && fflush(f) == 0;
    fclose(f);
    if (ok && rename(tmp.c_str(), path.c_str()) == 0) {
        if (g_verbose) log("[gpu] saved pipeline cache (%zu bytes)", data.size());
    } else {
        unlink(tmp.c_str());
    }
    g_cache_new = 0;
}
std::unordered_map<Bytes, VkPipelineLayout, BytesHash> g_pipeline_layouts;
VkDescriptorSetLayout g_empty_set;

// Push constants shared by the two stages. The fragment shader reads
// the blend constant and primitive ID. The vertex shader reads the two
// base offsets when a list is submitted one primitive at a time.
constexpr VkShaderStageFlags kBlendStages = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;

VkPipelineLayout pipeline_layout(const VkDescriptorSetLayout* sets, u32 n, bool tile_blend = false) {
    Bytes k;
    k.b.assign(reinterpret_cast<const u8*>(sets), reinterpret_cast<const u8*>(sets + n));
    k.b.push_back(tile_blend);
    auto& l = g_pipeline_layouts[k];
    if (!l) {
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, n, sets};
        const VkPushConstantRange blend_factor{kBlendStages, 0, 4 * sizeof(float) + 3 * sizeof(u32)};
        if (tile_blend) {
            li.pushConstantRangeCount = 1;
            li.pPushConstantRanges = &blend_factor;
        }
        VK(vkCreatePipelineLayout(g_dev, &li, nullptr, &l));
    }
    return l;
}

// Render passes, for GPUs without dynamic rendering. Two passes fit each other when formats and samples are the
// same: the pipelines are made for one that loads everything.
struct PassKey {
    VkFormat color[8], deep;
    u32 input;           // read color 0 from the same subpass
    u32 samples, clears;  // clears: a bit for each colour, 0x100 depth, 0x200 stencil
};
struct PassHash {
    size_t operator()(const PassKey& k) const { return hash(&k, sizeof k); }
};
struct PassEqual {
    bool operator()(const PassKey& a, const PassKey& b) const { return !memcmp(&a, &b, sizeof a); }
};
VkRenderPass render_pass(const PassKey& k) {
    static std::unordered_map<PassKey, VkRenderPass, PassHash, PassEqual> all;
    auto [it, fresh] = all.try_emplace(k);
    if (!fresh) return it->second;
    VkAttachmentDescription a[9];
    VkAttachmentReference color[8], deep{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
    u32 n = 0, colors = 0;
    auto add = [&](VkFormat format, bool clear, bool clear_stencil) {
        auto load = [](bool c) { return c ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD; };
        a[n] = {0, format, VkSampleCountFlagBits(k.samples), load(clear), VK_ATTACHMENT_STORE_OP_STORE, load(clear_stencil), VK_ATTACHMENT_STORE_OP_STORE,
                VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        return n++;
    };
    for (u32 i = 0; i < 8; ++i) {
        color[i] = {VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
        if (k.color[i]) color[i].attachment = add(k.color[i], k.clears >> i & 1, false), colors = i + 1;
    }
    if (k.deep) deep.attachment = add(k.deep, k.clears & 0x100, k.clears & 0x200);
    VkSubpassDescription s{};
    s.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    s.colorAttachmentCount = colors;
    s.pColorAttachments = color;
    s.pDepthStencilAttachment = k.deep ? &deep : nullptr;
    VkRenderPassCreateInfo i{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0, n, a, 1, &s, 0, nullptr};
    // Read the previous primitive's result in the fragment shader. An
    // explicit by-region barrier in this subpass orders each such read.
    VkSubpassDependency self{0, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT};
    if (k.input) {
        s.inputAttachmentCount = 1;
        s.pInputAttachments = color;
        i.dependencyCount = 1;
        i.pDependencies = &self;
    }
    VK(vkCreateRenderPass(g_dev, &i, nullptr, &it->second));
    return it->second;
}

struct Baked {  // what newer GPUs are told while drawing
    u32 cull, front, depth_test, depth_write, depth_func, stencil;
    VkStencilOpState face[2];
    u32 stride[33];
};

struct PipelineKey {
    Variant* stage[5];
    u32 layout, topology;
    BlendTarget blend[8];
    u32 coverage, sample_mask, samples, snorm_work, alpha_in_red;
    VkFormat color[8], depth, stencil;
    u32 fill, clip, bias, raster_stream, provoking_last;
    Baked baked;
};
struct Pipeline {
    VkPipeline pipeline = {};
    VkPipelineLayout layout = {};
    u32 snorm_work = 0;
    bool tile_blend = false, input = false;
};
struct KeyHash {
    size_t operator()(const PipelineKey& k) const { return hash(&k, sizeof k); }
};
struct KeyEqual {
    bool operator()(const PipelineKey& a, const PipelineKey& b) const { return !memcmp(&a, &b, sizeof a); }
};
std::unordered_map<PipelineKey, Pipeline, KeyHash, KeyEqual> g_pipelines;

VkBlendFactor blend_factor(u32 f, bool alpha) {
    if (f >= 16 && !g_can.dualSrcBlend) f = f & 1 ? 6 : 5;  // one alpha for all colours
    switch (f) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 14: return alpha ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 15: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 16: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 17: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 18: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 19: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}

VkPrimitiveTopology topology_of(u32 t) {
    switch (t) {
    case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case 10: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case 11: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case 12: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case 13: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    }
    return t >= 33 ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

Pipeline make_pipeline(const PipelineKey& k) {
    Pipeline p;
    VkDescriptorSetLayout sets[5];
    std::fill_n(sets, 5, g_empty_set);
    u32 n = 0;
    for (u32 i = 0; i < 5; ++i) {
        auto* v = k.stage[i];
        if (!v || v->info.slots.empty()) continue;
        auto& set = sets[set_of(i)];
        if (set != g_empty_set) {
            log("[gpu] the geometry and the domain shader both have resources: too many for this GPU");
            return p;
        }
        set = v->set;
        n = std::max(n, set_of(i) + 1);
    }
    p.snorm_work = k.snorm_work;
    p.tile_blend = k.stage[0] && k.stage[0]->key.tile_blend.enabled();
    p.input = p.tile_blend && k.stage[0]->key.tile_blend.subpass;
    p.layout = pipeline_layout(sets, n, p.tile_blend);
    std::vector<VkPipelineShaderStageCreateInfo> stages;
    for (u32 i = 0; i < 5; ++i)
        if (k.stage[i]) stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, kStageBits[i], k.stage[i]->module, "main", nullptr});

    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputBindingDivisorDescriptionEXT> divisors;
    std::vector<VkVertexInputAttributeDescription> attributes;
    u32 covered = 0, needs = k.stage[1]->info.inputs;
    auto* l = g_layouts.get(k.layout);
    u32 nothing = l ? u32(l->slots.size()) : 0;
    if (l)
        for (auto& e : l->elements) {
            if (e.reg >= 32 || !(needs >> e.reg & 1) || (covered >> e.reg & 1)) continue;
            covered |= 1u << e.reg;
            u32 at = l->binding(e.slot);
            attributes.push_back({e.reg, at, format_of(e.format).color, e.offset});
            bool there = false;
            for (auto& b : bindings) there |= b.binding == at;
            if (there) continue;
            bindings.push_back({at, 0, e.per_instance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
            if (e.per_instance && e.step != 1) divisors.push_back({at, e.step});
        }
    if (needs & ~covered) {  // the layout does not have them: they read as nought
        static constexpr VkFormat kNothing[] = {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT};
        for (u32 i = 0; i < 32; ++i)
            if ((needs & ~covered) >> i & 1) attributes.push_back({i, nothing, kNothing[k.stage[1]->key.in[i]], 0});
        bindings.push_back({nothing, 0, VK_VERTEX_INPUT_RATE_INSTANCE});
    }
    if (g_old)
        for (auto& b : bindings) b.stride = b.binding < 33 ? k.baked.stride[b.binding] : 0;
    VkPipelineVertexInputDivisorStateCreateInfoEXT di{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT, nullptr, u32(divisors.size()), divisors.data()};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, divisors.empty() || !g_divisor ? nullptr : &di, 0,
                                            u32(bindings.size()), bindings.data(), u32(attributes.size()), attributes.data()};
    auto topology = topology_of(k.topology);
    bool strip = topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                 topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY || topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, topology, strip};
    VkPipelineTessellationStateCreateInfo ts{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, nullptr, 0, k.topology >= 33 ? k.topology - 32 : 1};
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineRasterizationStateStreamCreateInfoEXT select{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT};
    rs.rasterizerDiscardEnable = k.raster_stream == kNoRaster;
    if (!rs.rasterizerDiscardEnable && k.raster_stream) {
        select.rasterizationStream = k.raster_stream;
        rs.pNext = &select;
    }
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT, rs.pNext, VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT};
    if (k.provoking_last) rs.pNext = &provoking;
    rs.depthClampEnable = !k.clip && g_can.depthClamp;
    rs.polygonMode = k.fill == 2 && g_can.fillModeNonSolid ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    rs.depthBiasEnable = k.bias;
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VkSampleCountFlagBits(k.samples);
    ms.pSampleMask = &k.sample_mask;
    ms.alphaToCoverageEnable = k.coverage;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState at[8]{};
    u32 colors = 0;
    for (u32 i = 0; i < 8; ++i) {
        auto& b = k.blend[i];
        if (k.color[i]) colors = i + 1;
        static constexpr VkBlendOp kOps[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
        at[i] = {b.enable, blend_factor(b.src, false), blend_factor(b.dst, false), kOps[b.op % 6], blend_factor(b.src_alpha, true), blend_factor(b.dst_alpha, true),
                 kOps[b.op_alpha % 6], b.mask & 0xF};
        if (k.alpha_in_red & (1u << i)) {
            // The R8 attachment stores the D3D alpha channel. Use the
            // original source alpha and the red channel of the destination.
            auto alpha_factor = [](VkBlendFactor f) {
                if (f == VK_BLEND_FACTOR_DST_ALPHA) return VK_BLEND_FACTOR_DST_COLOR;
                if (f == VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA) return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
                return f;
            };
            at[i].colorWriteMask = (b.mask & 8) ? VK_COLOR_COMPONENT_R_BIT : 0;
            at[i].srcColorBlendFactor = alpha_factor(at[i].srcAlphaBlendFactor);
            at[i].dstColorBlendFactor = alpha_factor(at[i].dstAlphaBlendFactor);
            at[i].colorBlendOp = at[i].alphaBlendOp;
        }
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = colors;
    cb.pAttachments = at;
    static constexpr VkDynamicState kDynamic[] = {
        VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_CULL_MODE,
        VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, u32(std::size(kDynamic)), kDynamic};
    static constexpr VkDynamicState kFewer[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                                                VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_DEPTH_BIAS};
    if (g_old) {
        dy.dynamicStateCount = u32(std::size(kFewer));
        dy.pDynamicStates = kFewer;
        vp.viewportCount = vp.scissorCount = 1;
        rs.cullMode = k.baked.cull;
        rs.frontFace = VkFrontFace(k.baked.front);
        ds.depthTestEnable = k.baked.depth_test;
        ds.depthWriteEnable = k.baked.depth_write;
        ds.depthCompareOp = VkCompareOp(k.baked.depth_func);
        ds.stencilTestEnable = k.baked.stencil;
        ds.front = k.baked.face[0];
        ds.back = k.baked.face[1];
    }
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, nullptr, 0, colors, k.color, k.depth, k.stencil};
    VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    gi.stageCount = u32(stages.size());
    gi.pStages = stages.data();
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pTessellationState = k.stage[3] ? &ts : nullptr;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &dy;
    gi.layout = p.layout;
    if (g_old) {
        PassKey pass{};
        memcpy(pass.color, k.color, sizeof pass.color);
        pass.input = p.input;
        pass.deep = k.depth;
        pass.samples = k.samples;
        gi.pNext = nullptr;
        gi.renderPass = render_pass(pass);
    }
    if (VkResult r = vkCreateGraphicsPipelines(g_dev, g_cache, 1, &gi, nullptr, &p.pipeline)) {
        log("[gpu] a pipeline cannot be made (%d)", r);
        p.pipeline = {};
    } else {
        ++g_cache_new;
    }
    return p;
}

std::unordered_map<Variant*, Pipeline> g_compute;
Pipeline& compute_pipeline(Variant* v) {
    auto [it, fresh] = g_compute.try_emplace(v);
    auto& p = it->second;
    if (fresh) {
        p.layout = pipeline_layout(&v->set, 1);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, v->module, "main", nullptr};
        ci.layout = p.layout;
        if (VkResult r = vkCreateComputePipelines(g_dev, g_cache, 1, &ci, nullptr, &p.pipeline)) log("[gpu] a compute pipeline cannot be made (%d)", r);
        else ++g_cache_new;
    }
    return p;
}

// ---- a Direct3D device's state ----

struct Stage {
    dxbc::BorderColors borders;
    std::map<u32, dxbc::Texels> texels;
    u32 shader = 0;
    u32 constants[16] = {}, textures[128] = {}, samplers[16] = {};
    u32 constants_at[16] = {};         // where in its buffer each begins
    u32 visible[16] = {};              // intersection of the binding and the resource
    VkDescriptorBufferInfo constant_limits{};
    bool dirty = true;                 // the set has to be written again
    VkDescriptorSet set = {};          // the last one,
    Variant* set_for = nullptr;        // for this,
    VkBuffer set_buffers[16] = {};     // with constants from these arenas
    u32 offsets[16] = {};
    bool bound = false;
};
struct ActiveQuery {
    u32 id;
    QueryType type;
    Slots slots;
    PoolKind pool() const {
        if (type == QueryType::Statistics) return StatisticsPool;
        return type >= QueryType::StreamOut ? StreamPool : OcclusionPool;
    }
};
struct Context {
    // Other devices in this process may submit work between Begin and End.
    std::vector<ActiveQuery> queries;
    bool instrument = false;
    bool provoking_last = false;
    Stage stage[kStages];
    TargetsCmd targets{};
    UavsCmd compute{};
    VertexBuffer vertex[32] = {};
    u32 index = 0, index_format = 0, index_offset = 0;
    u32 topology = 0, layout = 0, blend = 0, blend_mask = ~0u, depth = 0, stencil_ref = 0, raster = 0;
    float factor[4] = {1, 1, 1, 1};
    ViewportsCmd viewports{};
    ScissorsCmd scissors{};
    StreamTargetsCmd streams{};
    u32 fetch_slots = 0;
    u32 distance_stages = 0;
    u32 stream_queries = 0;
    u32 separate_queries = 0;  // logical streams whose query overlaps occlusion
    const std::vector<StreamPass>* passes = nullptr;
    const StreamPass* replay = nullptr;
};
std::unordered_map<u32, std::unique_ptr<Context>> g_contexts;
Context* g_ctx;

// What the command buffer has. Everything is set again when `g_fresh` says so.
struct Recorded {
    u32 viewport_stage = 0;
    VkExtent2D render_size{};
    u32 snorm_work = 0;
    bool rendering = false, input = false;
    bool fresh = true;       // nothing is set in this command buffer
    bool state = true;       // some dynamic state changed
    bool vertices = true;
    bool pipeline_dirty = true;
    VkPipeline pipeline = {};
    VkPipelineLayout layout = {};
    Variant* stages[5] = {};
} g_rec;

struct Clear {
    std::shared_ptr<View> view;
    ClearCmd is;
};
std::vector<Clear> g_clears;  // wait for the next rendering to their view

std::shared_ptr<QuerySlot> g_counting[kPools];
bool g_restart = false;  // the queries that are open have to begin again

constexpr u32 kGeometryQuery = 1u << 4;

void update_statistics() {
    // On the 916 a simultaneous Xfb query suppresses the occlusion
    // result, even if the fragment shader ran. Track overlap when the
    // active queries change, not in the normal draw path.
    bool occlusion = false, instrument = false;
    u32 streams = 0;
    for (const auto& q : g_ctx->queries) {
        if (q.pool() == OcclusionPool) occlusion = true;
        if (q.pool() == StatisticsPool) instrument = !g_can.pipelineStatisticsQuery;
        if (q.pool() == StreamPool)
            streams |= q.type == QueryType::AnyStream ? 0xfu : 1u << (u32(q.type) - u32(QueryType::StreamOut));
    }
    // While a GS has an application stream declaration its output
    // cannot be replaced by our private position capture. Measure it
    // with the same Xfb query a concurrent SO_STATISTICS would use.
    if (instrument && g_one_stream && g_stream_queries) streams |= kGeometryQuery;
    g_ctx->stream_queries = streams;
    g_ctx->separate_queries = occlusion && g_one_stream && !g_can.pipelineStatisticsQuery &&
        g_props.vendorID == 0x19E5 ? streams : 0;
    if (instrument != g_ctx->instrument) {
        g_ctx->instrument = instrument;
        g_rec.pipeline_dirty = true;
    }
}

void sync_snorm(View& v, bool store);
std::vector<std::shared_ptr<View>> g_snorm_targets;

void end_rendering() {
    if (!g_rec.rendering) return;
    if (g_old) vkCmdEndRenderPass(g_cmd);
    else vkCmdEndRendering(g_cmd);
    g_rec.rendering = false;
    g_dirty = true;
    for (auto& view : g_snorm_targets) sync_snorm(*view, true);
    g_snorm_targets.clear();
}

VkClearValue clear_value(const ClearCmd& c, const View& v, bool working = false) {
    VkClearValue x{};
    if (v.is.kind == ViewKind::Depth) {
        x.depthStencil = {c.f[0], c.u[1]};
    } else if (v.type) {  // integers get the number itself
        for (int i = 0; i < 4; ++i) v.type == 1 ? x.color.uint32[i] = c.f[i] > 0 ? u32(c.f[i]) : 0 : x.color.int32[i] = int32_t(c.f[i]);
    } else if (v.signed8) {
        for (u32 i = 0; i < 4; ++i) {
            const int q = int(std::nearbyint(std::clamp(std::isnan(c.f[i]) ? 0.f : c.f[i], -1.f, 1.f) * 127.f));
            x.color.float32[i] = working ? float(q) / 127.f : float(u8(q)) / 255.f;
        }
    } else {
        memcpy(x.color.float32, c.f, 16);
        if (g_alpha_in_red && v.is.format == 65) x.color.float32[0] = c.f[3];
    }
    return x;
}

void render_to(const std::shared_ptr<View>* color, u32 n, const std::shared_ptr<View>& depth, VkExtent2D none, bool input = false, u32 snorm_work = 0) {
    g_rec.snorm_work = snorm_work;
    g_rec.input = input;
    before_use();
    VkRenderingAttachmentInfo a[8], d{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, s;
    u32 w = ~0u, h = ~0u, layers = ~0u;
    auto attach = [&](VkRenderingAttachmentInfo& i, const std::shared_ptr<View>& v, u32 aspect, bool working = false) {
        i = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (!v || !v->view) return;
        i.imageView = working ? v->snorm_view : v->view;
        i.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        i.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        i.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        w = std::min(w, v->width), h = std::min(h, v->height), layers = std::min(layers, std::max(1u, v->is.count));
        for (auto& c : g_clears)
            if (c.view == v && (!aspect || (c.is.flags & aspect))) {
                i.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                i.clearValue = clear_value(c.is, *v, working);
            }
    };
    for (u32 i = 0; i < n; ++i) {
        const bool working = snorm_work & (1u << i);
        attach(a[i], color[i], 0, working);
        if (!a[i].imageView || !working) continue;
        if (a[i].loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR) sync_snorm(*color[i], false);
        g_snorm_targets.push_back(color[i]);
    }
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    if (depth) {
        attach(d, depth, 1);
        attach(s, depth, 2);
        r.pDepthAttachment = &d;
        if (depth->image->aspects() & VK_IMAGE_ASPECT_STENCIL_BIT) r.pStencilAttachment = &s;
    }
    if (w == ~0u) w = none.width, h = none.height, layers = 1;
    if (w != g_rec.render_size.width || h != g_rec.render_size.height) {
        g_rec.render_size = {w, h};
        if (g_rec.viewport_stage) g_rec.state = true;
    }
    std::erase_if(g_clears, [&](auto& c) {
        if (c.view == depth) return true;
        for (u32 i = 0; i < n; ++i)
            if (color[i] == c.view) return true;
        return false;
    });
    if (g_old) {
        PassKey k{};
        k.input = input;
        k.samples = 1;
        VkImageView views[9];
        VkClearValue clears[9];
        u32 m = 0;
        for (u32 i = 0; i < n; ++i) {
            if (!a[i].imageView) continue;
            k.color[i] = (snorm_work & (1u << i)) ? VK_FORMAT_R16G16B16A16_SFLOAT : color[i]->format;
            k.samples = color[i]->samples;
            k.clears |= u32(a[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) << i;
            views[m] = a[i].imageView, clears[m++] = a[i].clearValue;
        }
        if (depth && d.imageView) {
            k.deep = depth->format;
            k.samples = depth->samples;
            k.clears |= (d.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? 0x100 : 0) | (r.pStencilAttachment && s.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? 0x200 : 0);
            clears[m].depthStencil = {d.clearValue.depthStencil.depth, r.pStencilAttachment ? s.clearValue.depthStencil.stencil : 0};
            views[m++] = d.imageView;
        }
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, render_pass(k), m, views,
                                   std::min(w, g_props.limits.maxFramebufferWidth), std::min(h, g_props.limits.maxFramebufferHeight), layers};
        VkFramebuffer f;
        VK(vkCreateFramebuffer(g_dev, &fi, nullptr, &f));
        later([f] { vkDestroyFramebuffer(g_dev, f, nullptr); });
        VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, fi.renderPass, f, {{0, 0}, {fi.width, fi.height}}, m, clears};
        vkCmdBeginRenderPass(g_cmd, &b, VK_SUBPASS_CONTENTS_INLINE);
        g_rec.rendering = true;
        return;
    }
    r.renderArea.extent = {w, h};
    r.layerCount = layers;
    r.colorAttachmentCount = n;
    r.pColorAttachments = a;
    vkCmdBeginRendering(g_cmd, &r);
    g_rec.rendering = true;
}

// Does the clears that no rendering has taken up.
void flush_clears() {
    if (g_clears.empty()) return;
    end_rendering();
    while (!g_clears.empty()) {
        auto v = g_clears.front().view;  // in their order: two can be of views of the same image
        if (v->is.kind == ViewKind::Depth) render_to(nullptr, 0, v, {});
        else render_to(&v, 1, nullptr, {});
        end_rendering();
        std::erase_if(g_clears, [&](auto& c) { return c.view == v; });
    }
}
// Before anything that is not drawing.
void outside() {
    flush_clears();
    end_rendering();
    before_use();
}

VkSampleCountFlagBits samples_of(u32 n) { return VkSampleCountFlagBits(n ? n : 1); }

bool begin_rendering(bool input, u32 snorm_work) {
    auto& t = g_ctx->targets;
    if (g_rec.rendering) return true;
    std::shared_ptr<View> c[8], d = t.depth ? g_views[t.depth] : nullptr;
    u32 n = 0;
    for (u32 i = 0; i < 8; ++i)
        if (t.target[i] && (c[i] = g_views[t.target[i]])) n = i + 1;
    // A clear of a view that is not among them could be of the same image.
    for (auto& x : g_clears) {
        bool here = x.view == d;
        for (u32 i = 0; i < n; ++i) here |= x.view == c[i];
        if (!here) {
            flush_clears();
            break;
        }
    }
    VkExtent2D none{1, 1};
    if (g_ctx->viewports.count) none = {u32(std::max(1.f, g_ctx->viewports.v[0][0] + g_ctx->viewports.v[0][2])), u32(std::max(1.f, g_ctx->viewports.v[0][1] + g_ctx->viewports.v[0][3]))};
    render_to(c, n, d, none, input, snorm_work);
    return true;
}

// ---- views ----

VkImageViewType view_type(u32 dim) {
    switch (dim) {
    case dxbc::Tex1D: return VK_IMAGE_VIEW_TYPE_1D;
    case dxbc::Tex1DArray: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    case dxbc::Tex2DArray: case dxbc::Tex2DMSArray: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case dxbc::Tex3D: return VK_IMAGE_VIEW_TYPE_3D;
    case dxbc::Cube: return VK_IMAGE_VIEW_TYPE_CUBE;
    case dxbc::CubeArray: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    }
    return VK_IMAGE_VIEW_TYPE_2D;
}

VkImageView make_view(const ViewCmd& c, Image& im, u32 dimension, VkFormat* format) {
    Format f = format_of(c.format);
    VkImageViewCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    i.image = im.image;
    i.viewType = view_type(dimension);
    i.format = im.deep ? im.format.depth : f.color;
    if (!i.format) {
        log("[gpu] a view of format %u", c.format);
        return {};
    }
    if (im.other && i.format != im.vk()) i.image = im.other;
    if (format) *format = i.format;
    auto aspect = im.aspects();
    if (im.deep && c.kind != ViewKind::Depth) aspect = f.view == 3 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    if (im.deep && f.view == 3) i.components = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE};
    if (f.view == 1 && c.kind == ViewKind::Texture) i.components.a = VK_COMPONENT_SWIZZLE_ONE;
    if (g_alpha_in_red && c.format == 65 && c.kind == ViewKind::Texture)
        i.components = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R};
    if (im.is.dimension == 3 && c.kind != ViewKind::Target) i.viewType = VK_IMAGE_VIEW_TYPE_3D;
    bool volume = i.viewType == VK_IMAGE_VIEW_TYPE_3D;
    u32 layers = volume ? 1 : std::max(1u, c.count);
    if (i.viewType == VK_IMAGE_VIEW_TYPE_1D || i.viewType == VK_IMAGE_VIEW_TYPE_2D) layers = 1;
    if (i.viewType == VK_IMAGE_VIEW_TYPE_CUBE) layers = 6;
    i.subresourceRange = {aspect, c.mip, std::max(1u, c.mips), volume ? 0 : c.first, layers};
    // The view may want less of the image than the image can do.
    VkImageViewUsageCreateInfo u{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    u.usage = c.kind == ViewKind::Texture ? VK_IMAGE_USAGE_SAMPLED_BIT : c.kind == ViewKind::Target ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
            : c.kind == ViewKind::Depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_STORAGE_BIT;
    if (c.kind == ViewKind::Target && g_old && !g_can.dualSrcBlend) u.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    i.pNext = &u;
    VkImageView v;
    if (VkResult r = vkCreateImageView(g_dev, &i, nullptr, &v)) {
        log("[gpu] a view of kind %d, format %u cannot be made (%d)", int(c.kind), c.format, r);
        return {};
    }
    return v;
}

// The driver interface does not say whether a view is of an array: the shader does.
VkImageView view_as(View& v, u32 dimension) {
    if (!v.image || dimension == v.is.dimension) return v.view;
    for (auto& [d, o] : v.other)
        if (d == dimension) return o;
    v.other.push_back({dimension, make_view(v.is, *v.image, dimension, nullptr)});
    return v.other.back().second;
}

VkImageView shadow_cube(View& v, u32 layer) {
    if (!v.image || layer >= v.is.count / 6) return {};
    if (!layer) return view_as(v, dxbc::Cube);
    const u32 key = dxbc::CubeArray + 1 + layer;
    for (const auto& [id, view] : v.other)
        if (id == key) return view;
    ViewCmd slice = v.is;
    slice.first += layer * 6;
    slice.count = 6;
    v.other.push_back({key, make_view(slice, *v.image, dxbc::Cube, nullptr)});
    return v.other.back().second;
}

std::shared_ptr<Image> allocate_image(const ImageCmd& c);

// Only blending without ordered framebuffer reads needs this attachment.
// Its contents are rounded back to SNORM at the end of each D3D draw.
bool ensure_snorm_attachment(View& v) {
    if (v.snorm_view) return true;
    if (!v.snorm) {
        ImageCmd work{};
        work.format = 10; // R16G16B16A16_FLOAT
        work.dimension = 2;
        work.width = v.width;
        work.height = v.height;
        work.layers = std::max(1u, v.is.count);
        work.samples = v.samples;
        work.mips = 1;
        work.bind = 0x28;
        v.snorm = allocate_image(work);
        if (!v.snorm) return false;
    }
    auto attachment = v.is;
    attachment.format = v.snorm->is.format;
    attachment.mip = attachment.first = 0;
    if (v.image->is.dimension == 1) attachment.dimension = v.is.count > 1 ? dxbc::Tex2DArray : dxbc::Tex2D;
    v.snorm_view = make_view(attachment, *v.snorm, attachment.dimension, nullptr);
    return v.snorm_view != VK_NULL_HANDLE;
}

std::shared_ptr<LocalBuffer> make_local_buffer(u32 size, u32 bind, Place upload, bool clear = true) {
    auto b = std::make_shared<LocalBuffer>();
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (bind) {
        usage |= VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        if (bind & 1) usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        if (bind & 2) usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        if ((bind & 0x10) && p_begin_xfb) usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    const VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, (u64(size) + 3) & ~3ull, usage};
    VK(vkCreateBuffer(g_dev, &info, nullptr, &b->buffer));
    VkMemoryRequirements required{};
    vkGetBufferMemoryRequirements(g_dev, b->buffer, &required);
    b->memory = take_memory(required);
    VK(vkBindBufferMemory(g_dev, b->buffer, g_blocks[b->memory.block].memory, b->memory.offset));

    // Both allocations are fresh. The upload is immutable until the
    // submission retires. Only subsequent commands need a barrier.
    end_rendering();
    if (upload.arena) {
        track(upload, size);
        sync_range(upload, size, true);
        const VkBufferCopy copy{upload.offset, 0, size};
        vkCmdCopyBuffer(g_cmd, g_arenas[upload.arena].buffer, b->buffer, 1, &copy);
    } else if (clear) vkCmdFillBuffer(g_cmd, b->buffer, 0, VK_WHOLE_SIZE, 0);
    g_dirty = true;
    return b;
}

void set_counter(const View& v, u32 value) {
    outside();
    if (v.counter) vkCmdUpdateBuffer(g_cmd, v.counter->buffer, 0, 4, &value);
    else {
        const auto at = v.is.counter;
        track(at, 4, true);
        vkCmdUpdateBuffer(g_cmd, g_arenas[at.arena].buffer, at.offset, 4, &value);
    }
    g_dirty = true;
}

void create_view(const ViewCmd& c) {
    auto v = std::make_shared<View>();
    v->is = c;
    if (c.counter.arena && (g_header->buffer_caps & kLocalUavBuffers)) {
        v->counter = make_local_buffer(4, 0, {});
        g_local_counters[{c.counter.arena, c.counter.offset}] = v->counter->buffer;
    }
    Format f = format_of(c.format);
    v->type = f.type;
    v->format = f.color;
    // Arena allocations are aligned to 256 bytes. FirstElement need not be: Adreno
    // rounds a 32-byte offset down to 0 when minTexelBufferOffsetAlignment is 64.
    if (c.dimension == dxbc::Buffer && c.kind == ViewKind::Texture && f.bytes && !(c.flags & 1)) {
        u32 align = u32(g_props.limits.minTexelBufferOffsetAlignment);
        v->in.prefix = c.first % (align / std::gcd(align, u32(f.bytes)));
        v->in.parts = std::clamp<u32>(u32((u64(c.count) + v->in.prefix + (1u << g_view_bits) - 1) >> g_view_bits), 1, dxbc::kMostParts);
    }
    if (c.dimension != dxbc::Buffer) {
        auto im = g_images[c.resource];
        if (!im) return;
        v->image = im;
        im->views.push_back(c.id);
        v->width = im->width(c.mip);
        v->height = im->height(c.mip);
        v->samples = std::max(1u, im->is.samples);
        v->signed8 = g_signed_target && c.kind == ViewKind::Target && c.format == 31;
        auto attachment = c;
        if (v->signed8) attachment.format = 28;
        v->view = make_view(attachment, *im, c.dimension, &v->format);
    }
    g_views[c.id] = v;
}

const std::vector<VkBufferView>& texel_views(View& v) {
    static const std::vector<VkBufferView> none;
    Buffer* b = use_buffer(v.is.resource, v.is.kind == ViewKind::Uav);
    if (!b || !v.format) return none;
    if (!v.texels.empty() && v.texels_at.arena == b->at.arena && v.texels_at.offset == b->at.offset) return v.texels;
    for (VkBufferView x : v.texels)
        if (x) later([x] { vkDestroyBufferView(g_dev, x, nullptr); });
    v.texels.assign(v.in.parts, VkBufferView{});
    const u64 bytes = format_of(v.is.format).bytes, most = 1ull << g_view_bits;
    u64 at = b->at.offset + u64(v.is.first - v.in.prefix) * bytes, left = u64(std::max(1u, v.is.count)) + v.in.prefix;
    for (VkBufferView& x : v.texels) {
        const u64 n = std::min(left, most);
        VkBufferViewCreateInfo i{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, nullptr, 0, b->vk(), v.format, at, n * bytes};
        if (VkResult r = vkCreateBufferView(g_dev, &i, nullptr, &x)) {
            log("[gpu] a buffer view of format %u cannot be made (%d)", v.is.format, r);
            x = {};
        }
        at += n * bytes, left -= n;
    }
    v.texels_at = b->at;
    return v.texels;
}

// ---- descriptors ----

VkSampler g_plain_sampler;

// Where nothing is bound, for GPUs without null descriptors: zeros to read, and another place to write to.
struct Nothing {
    VkBuffer buffer = {};
    VkBufferView texels = {};
    VkImageView view[dxbc::CubeArray + 1] = {};
} g_nothing[2];

void make_nothing() {
    if (g_null) return;
    for (int out = 0; out < 2; ++out) {
        auto& x = g_nothing[out];
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 65536, 0x1FF};
        VK(vkCreateBuffer(g_dev, &bi, nullptr, &x.buffer));
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(g_dev, x.buffer, &r);
        Piece p = take_memory(r);
        VK(vkBindBufferMemory(g_dev, x.buffer, g_blocks[p.block].memory, p.offset));
        vkCmdFillBuffer(g_cmd, x.buffer, 0, VK_WHOLE_SIZE, 0);
        VkBufferViewCreateInfo vi{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, nullptr, 0, x.buffer, VK_FORMAT_R32G32B32A32_SFLOAT, 0, VK_WHOLE_SIZE};
        VK(vkCreateBufferView(g_dev, &vi, nullptr, &x.texels));
        struct {
            VkImageType type;
            u32 layers, samples;
            std::initializer_list<u32> as;
        } kinds[] = {{VK_IMAGE_TYPE_1D, 1, 1, {dxbc::Tex1D, dxbc::Tex1DArray}}, {VK_IMAGE_TYPE_2D, 6, 1, {dxbc::Tex2D, dxbc::Tex2DArray, dxbc::Cube, dxbc::CubeArray}},
                     {VK_IMAGE_TYPE_2D, 1, 4, {dxbc::Tex2DMS, dxbc::Tex2DMSArray}}, {VK_IMAGE_TYPE_3D, 1, 1, {dxbc::Tex3D}}};
        for (auto& k : kinds) {
            if (out && k.samples > 1) continue;
            VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ic.flags = k.layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
            ic.imageType = k.type;
            ic.format = VK_FORMAT_R8G8B8A8_UNORM;
            ic.extent = {1, 1, 1};
            ic.mipLevels = 1;
            ic.arrayLayers = k.layers;
            ic.samples = VkSampleCountFlagBits(k.samples);
            ic.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | (out ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT);
            VkImage im;
            VK(vkCreateImage(g_dev, &ic, nullptr, &im));
            vkGetImageMemoryRequirements(g_dev, im, &r);
            p = take_memory(r);
            VK(vkBindImageMemory(g_dev, im, g_blocks[p.block].memory, p.offset));
            VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, k.layers};
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                   VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im, all};
            vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            VkClearColorValue none{};
            vkCmdClearColorImage(g_cmd, im, VK_IMAGE_LAYOUT_GENERAL, &none, 1, &all);
            for (u32 as : k.as) {
                if (as == dxbc::CubeArray && !g_can.imageCubeArray) continue;
                VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, im, view_type(as), ic.format, {}, all};
                if (as != dxbc::Cube && as != dxbc::CubeArray) v.subresourceRange.layerCount = 1;
                VK(vkCreateImageView(g_dev, &v, nullptr, &x.view[as]));
            }
        }
    }
    g_dirty = true;
}

std::pair<VkBuffer, void*> scratch(u64 size, VkBufferUsageFlags usage);

// A bounded stage needs only one word per binding, never a copy of the
// application's constants. Keep each table immutable until the fence.
const VkDescriptorBufferInfo* constant_limits(Stage& s) {
    if (s.constant_limits.buffer) return &s.constant_limits;
    auto& page = g_now->constant_page;
    const u64 stride = std::max<u64>(sizeof s.visible, g_props.limits.minUniformBufferOffsetAlignment);
    if (page.available < stride) {
        auto [buffer, data] = scratch(stride * 64, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        page = {buffer, static_cast<u8*>(data), 0, stride * 64};
    }
    s.constant_limits = {page.buffer, page.offset, sizeof s.visible};
    memcpy(page.data + page.offset, s.visible, sizeof s.visible);
    page.offset += stride;
    page.available -= stride;
    return &s.constant_limits;
}

// A material may recur after other draws in the same submission. Sets
// are immutable once recorded. Resource handles stay live until their
// submission retires, and a new recording never reuses the old sets.
VkDescriptorSet stage_set(VkDescriptorSetLayout layout, std::vector<VkWriteDescriptorSet>& writes) {
    constexpr u32 max_slots = 8;
    struct Entry {
        u64 generation;
        VkDescriptorSetLayout layout;
        VkDescriptorSet set;
        u64 data[3 * max_slots];
    };
    static Entry entries[128]{};
    Entry* remember = nullptr;
    if (writes.size() <= max_slots) {
        // The layout fixes the binding order, descriptor type and array
        // length. Compare every payload field, excluding struct padding.
        // Dynamic constant offsets are supplied separately when binding.
        u64 data[3 * max_slots];
        u32 n = 0;
        for (const auto& w : writes) {
            if (auto* b = w.pBufferInfo) {
                data[n++] = std::bit_cast<u64>(b->buffer);
                data[n++] = b->offset;
                data[n++] = b->range;
            } else if (auto* i = w.pImageInfo) {
                data[n++] = std::bit_cast<u64>(i->imageView);
                data[n++] = std::bit_cast<u64>(i->sampler);
                data[n++] = i->imageLayout;
            } else {
                data[n++] = std::bit_cast<u64>(*w.pTexelBufferView);
            }
        }
        const auto bytes = n * sizeof(*data);
        auto& e = entries[hash(data, bytes, std::bit_cast<u64>(layout)) % std::size(entries)];
        if (e.generation == g_descriptor_generation && e.layout == layout && !memcmp(e.data, data, bytes))
            return e.set;
        e.generation = g_descriptor_generation;
        e.layout = layout;
        memcpy(e.data, data, bytes);
        remember = &e;
    }
    const auto set = take_set(layout);
    for (auto& w : writes) w.dstSet = set;
    vkUpdateDescriptorSets(g_dev, u32(writes.size()), writes.data(), 0, nullptr);
    if (remember) remember->set = set;
    return set;
}

// Resolve views and track buffer ranges even on a descriptor cache hit.
void bind_stage(Stage& s, Variant* v, VkPipelineLayout layout, u32 set, VkPipelineBindPoint point, const u32* uavs, u32 uav_start, u32 uav_count) {
    u32 offsets[16], n = 0;
    VkBuffer buffers[16];
    bool same = !s.dirty && s.set_for == v;
    for (auto& c : v->constants) {
        Buffer* b = use_buffer(s.constants[c.slot]);
        buffers[n] = b ? b->vk() : VkBuffer{};
        offsets[n] = b ? b->at.offset + s.constants_at[c.slot] : 0;
        if (same && buffers[n] != s.set_buffers[n]) same = false;
        ++n;
    }
    if (!same) {
        const auto previous = s.set;
        s.set = {};
        if (!v->info.slots.empty()) {
            static std::vector<VkWriteDescriptorSet> w;
            static std::deque<VkDescriptorBufferInfo> bi;
            static std::deque<VkDescriptorImageInfo> ii;
            static std::deque<VkBufferView> tv;
            w.clear(), bi.clear(), ii.clear(), tv.clear();
            u32 cb = 0;
            for (auto& x : v->info.slots) {
                VkWriteDescriptorSet d{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, {}, x.binding, 0, 1, descriptor_type(x.kind)};
                auto buffer = [&](Place at, u64 offset, u64 size, const LocalBuffer* local = nullptr) {
                    if (local) bi.push_back({local->buffer, offset, size});
                    else if (at.arena) {
                        track({at.arena, u32(at.offset + offset)}, size, x.kind != dxbc::Kind::RawBuffer);
                        bi.push_back({g_arenas[at.arena].buffer, at.offset + offset, size});
                    } else bi.push_back({g_nothing[x.kind != dxbc::Kind::RawBuffer].buffer, 0, VK_WHOLE_SIZE});
                    d.pBufferInfo = &bi.back();
                };
                View* view = nullptr;
                if (x.kind == dxbc::Kind::InputAttachment) {
                    view = g_views.get(g_ctx->targets.target[0]);
                } else if (x.binding >= dxbc::kUavs && x.binding < dxbc::kBorder) {
                    u32 i = x.slot;
                    if (i >= uav_start && i < uav_start + uav_count) view = g_views.get(uavs[i - uav_start]);
                } else if ((x.binding >= dxbc::kResources && x.binding < dxbc::kUavs) ||
                           (x.binding >= dxbc::kShadowCubes && x.binding < dxbc::kArguments)) {
                    view = g_views.get(s.textures[x.slot]);
                }
                switch (x.kind) {
                case dxbc::Kind::InputAttachment:
                    ii.push_back({{}, view->view, VK_IMAGE_LAYOUT_GENERAL});
                    d.pImageInfo = &ii.back();
                    break;
                case dxbc::Kind::Constants:
                    bi.push_back({buffers[cb] ? buffers[cb] : g_nothing[0].buffer, 0, buffers[cb] ? 65536 : VK_WHOLE_SIZE});
                    ++cb;
                    d.pBufferInfo = &bi.back();
                    break;
                case dxbc::Kind::Sampler: {
                    auto* q = g_samplers.get(s.samplers[x.slot]);
                    const auto sampler = q ? (x.binding >= dxbc::kBorder ? q->white : q->sampler) : VK_NULL_HANDLE;
                    ii.push_back({sampler ? sampler : g_plain_sampler, {}, {}});
                    d.pImageInfo = &ii.back();
                    break;
                }
                case dxbc::Kind::Texture:
                    if (x.binding >= dxbc::kShadowCubes && x.dim == dxbc::Cube) {
                        for (u32 i = 0; i < x.count; ++i) {
                            const auto cube = view ? shadow_cube(*view, i) : VK_NULL_HANDLE;
                            ii.push_back({{}, cube ? cube : g_nothing[0].view[dxbc::Cube], VK_IMAGE_LAYOUT_GENERAL});
                            d.pImageInfo = &ii.back();
                            d.dstArrayElement = i;
                            if (i + 1 < x.count) w.push_back(d);
                        }
                        break;
                    }
                    [[fallthrough]];
                case dxbc::Kind::Image:
                    ii.push_back({{}, view ? view_as(*view, x.dim) : VkImageView{}, VK_IMAGE_LAYOUT_GENERAL});
                    if (!ii.back().imageView) ii.back().imageView = g_nothing[x.kind == dxbc::Kind::Image].view[x.dim];
                    d.pImageInfo = &ii.back();
                    break;
                case dxbc::Kind::TypedBuffer:
                case dxbc::Kind::ImageBuffer:
                    for (u32 i = 0; i < x.count; ++i) {
                        const std::vector<VkBufferView>* views = view && view->is.dimension == dxbc::Buffer ? &texel_views(*view) : nullptr;
                        tv.push_back(views && i < views->size() ? (*views)[i] : VkBufferView{});
                        if (!tv.back()) tv.back() = g_nothing[x.kind == dxbc::Kind::ImageBuffer].texels;
                        d.pTexelBufferView = &tv.back();
                        d.dstArrayElement = i;
                        if (i + 1 < x.count) w.push_back(d);
                    }
                    break;
                case dxbc::Kind::RawBuffer:
                case dxbc::Kind::RwBuffer: {
                    Buffer* b = view && view->is.dimension == dxbc::Buffer ? g_buffers.get(view->is.resource) : nullptr;
                    u32 unit = !b ? 0 : (view->is.flags & 1) ? 4 : b->stride ? b->stride : 4;
                    if (b) buffer(b->at, u64(view->is.first) * unit, std::max<u64>(4, u64(view->is.count) * unit), b->local.get());
                    else buffer({}, 0, 0);
                    break;
                }
                case dxbc::Kind::Counter:
                    buffer(view ? view->is.counter : Place{}, 0, 4, view ? view->counter.get() : nullptr);
                    break;
                case dxbc::Kind::Arguments:
                    bi.push_back(input_view(*g_indirect.args, g_indirect.offset, g_indirect.bytes));
                    d.pBufferInfo = &bi.back();
                    break;
                case dxbc::Kind::Instance: {
                    const auto& input = g_ctx->vertex[x.slot];
                    auto* b = use_buffer(input.buffer);
                    bi.push_back(input_view(*b, input.offset, b->size - input.offset));
                    d.pBufferInfo = &bi.back();
                    break;
                }
                case dxbc::Kind::ConstantLimits:
                    d.pBufferInfo = constant_limits(s);
                    break;
                case dxbc::Kind::Viewports:
                    d.pBufferInfo = &g_now->view_table;
                    break;
                case dxbc::Kind::Statistics: {
                    const auto& counter = g_counting[StatisticsPool]->measured->pixels;
                    bi.push_back({counter.buffer, counter.offset, 8});
                    d.pBufferInfo = &bi.back();
                    break;
                }
                }
                w.push_back(d);
            }
            s.set = stage_set(v->set, w);
        }
        s.dirty = false;
        s.set_for = v;
        memcpy(s.set_buffers, buffers, n * sizeof *buffers);
        if (s.set != previous) s.bound = false;
    }
    if (s.set && (!s.bound || memcmp(offsets, s.offsets, n * 4))) {
        vkCmdBindDescriptorSets(g_cmd, point, layout, set, 1, &s.set, n, offsets);
        memcpy(s.offsets, offsets, n * 4);
        s.bound = true;
    }
}

void touch_all() {  // a new command buffer, or another context
    g_rec.fresh = g_rec.state = g_rec.vertices = g_rec.pipeline_dirty = true;
    g_rec.pipeline = {};
    g_rec.layout = {};
    if (g_ctx)
        for (auto& s : g_ctx->stage) {
            s.dirty = true;
            s.bound = false;
            s.constant_limits = {};
        }
}

// ---- drawing ----

Pipeline* g_pipe;
Variant* g_vs[5];
u32 g_passes = 1;

// Vertex buffers of which an element is for more than one instance, or for all, on a GPU that has only the step of one:
// copies with an element for each.
struct Stepped {
    VkBuffer buffer = {};
};
Stepped g_stepped[33];

constexpr VkStencilOp kStencilOps[] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP,
                                       VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
void bake(Baked& b) {
    auto& x = *g_ctx;
    auto* raster = g_rasters.get(x.raster);
    auto* d = g_depths.get(x.depth);
    bool has = x.targets.depth != 0;
    b.cull = !raster || raster->is.cull == 3 ? VK_CULL_MODE_BACK_BIT : raster->is.cull == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
    b.front = raster && raster->is.ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    b.depth_test = has && (!d || d->is.enable);
    b.depth_write = has && (!d || d->is.write);
    b.depth_func = d && d->is.func ? VkCompareOp(d->is.func - 1) : VK_COMPARE_OP_LESS;
    b.stencil = has && d && d->is.stencil;
    for (int back = 0; back < 2 && b.stencil; ++back) {
        StencilFace f = back ? d->is.back : d->is.front;
        b.face[back].failOp = kStencilOps[f.fail % 9];
        b.face[back].passOp = kStencilOps[f.pass % 9];
        b.face[back].depthFailOp = kStencilOps[f.depth_fail % 9];
        b.face[back].compareOp = f.func ? VkCompareOp(f.func - 1) : VK_COMPARE_OP_ALWAYS;
    }
    if (auto* l = g_layouts.get(x.layout))
        for (u32 i = 0; i < l->slots.size() && i < 33; ++i) {
            auto& v = x.vertex[l->slots[i] & 31];
            b.stride[i] = g_buffers.get(v.buffer) ? std::min(v.stride, g_props.limits.maxVertexInputBindingStride) : 0;
        }
}

bool uses_second_source(const BlendTarget& blend) {
    for (u32 f : {blend.src, blend.dst, blend.src_alpha, blend.dst_alpha})
        if (f >= 16 && f <= 19) return true;
    return false;
}

// The legacy render pass can use an input attachment, but only where
// we can establish raster order by separating the primitives of a draw.
bool g_split_lists = false;
const BlendTarget* tile_blend(const Context& x) {
    if (!g_tile_blend && !g_split_lists) return nullptr;
    const auto* blend = g_blends.get(x.blend);
    const auto* target = g_views.get(x.targets.target[0]);
    if (!blend || !blend->is.target[0].enable || !target || !target->view || target->samples != 1 ||
        (!target->signed8 && !uses_second_source(blend->is.target[0])) ||
        !(g_header->formats[target->is.format] & Blendable)) return nullptr;
    switch (target->format) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_SRGB: break;
    default: return nullptr;
    }
    for (u32 i = 1; i < 8; ++i)
        if (g_views.get(x.targets.target[i])) return nullptr;
    return &blend->is.target[0];
}

// Blending with two sources, on a GPU that has not got it: first what is there times its factor, for which the shader's
// second colour comes out as its first, then the first colour is added. Whether that gives the same here. (A count of
// pixels that is under way counts these twice.)
bool g_first_pass = false;
enum class FeedbackPass { Combined, Feedback, Raster };
FeedbackPass g_feedback = FeedbackPass::Combined;
bool two_passes() {
    if (g_can.dualSrcBlend) return false;
    auto& x = *g_ctx;
    // The second pass emulates pixel blending. Replaying a discard draw
    // would duplicate work and the side effects of pre-raster shaders.
    if (x.replay && x.replay->raster_stream == kNoRaster) return false;
    if (auto* gs = g_shaders.get(x.stage[2].shader); gs && gs->raster_stream == kNoRaster) return false;
    if (tile_blend(x)) return false;
    auto* blend = g_blends.get(x.blend);
    if (!blend || !blend->is.target[0].enable || x.targets.uav_count) return false;  // what a shader writes, it writes once
    for (u32 i = 1; i < 8; ++i)
        if (g_views.get(x.targets.target[i])) return false;
    auto& b = blend->is.target[0];
    auto second = [](u32 f) { return f >= 16; };
    auto fixed = [](u32 f) { return f == 1 || f == 2 || f == 14 || f == 15; };
    auto own = [&](u32 f) { return fixed(f) || second(f) || (f >= 3 && f <= 6); };
    if (!second(b.dst) && !second(b.dst_alpha)) return false;
    if (b.op > 1 || b.op_alpha > 1 || !own(b.src) || !own(b.src_alpha)) return false;
    if (!(second(b.dst) || fixed(b.dst)) || !(second(b.dst_alpha) || fixed(b.dst_alpha))) return false;
    auto* d = g_depths.get(x.depth);
    return !x.targets.depth || (d && !d->is.stencil && (!d->is.enable || !d->is.write));
}

bool prepare_pipeline() {
    auto& x = *g_ctx;
    static PipelineKey k;
    if (!g_rec.pipeline_dirty && g_pipe) {
        // Vulkan 1.1 bakes only some of the dynamic state. A new vertex
        // offset, index buffer, viewport or stencil reference still has
        // to be bound, but usually leaves the pipeline itself unchanged.
        if (!g_old || !(g_rec.state || g_rec.vertices)) return g_pipe->pipeline != VK_NULL_HANDLE;
        Baked next{};
        bake(next);
        if (!memcmp(&next, &k.baked, sizeof next)) return g_pipe->pipeline != VK_NULL_HANDLE;
    }
    memset(&k, 0, sizeof k);
    g_pipe = nullptr;
    Shader* sh[5];
    for (u32 i = 0; i < 5; ++i) sh[i] = g_shaders.get(x.stage[i].shader);
    if (!sh[1]) return false;
    // Stream output comes with a geometry shader, or with what is only a copy of the shader before it.
    const StreamLayout* stream = x.replay ? static_cast<const StreamLayout*>(x.replay) : sh[2];
    const auto* so = stream && !stream->so.empty() ? stream : nullptr;
    // Take the stream from the declaration before eliding a pass-through
    // geometry shader. Rasterization is independent of the SO target binds.
    k.raster_stream = stream ? stream->raster_stream : 0;
    if (k.raster_stream != kNoRaster && k.raster_stream >= g_raster_streams) {
        static bool reported = false;
        if (!reported) log("[gpu] cannot rasterize geometry stream %u on this device", k.raster_stream);
        reported = true;
        return false;
    }
    if (g_feedback == FeedbackPass::Feedback) k.raster_stream = kNoRaster;
    if (k.raster_stream == kNoRaster) sh[0] = nullptr;
    if (sh[2] && sh[2]->stage != dxbc::Stage::Geometry) sh[2] = nullptr;
    bool tess = sh[3] && sh[4] && x.topology >= 33;
    if (!tess) sh[3] = sh[4] = nullptr;
    if ((sh[2] && !g_can.geometryShader) || (tess && !g_can.tessellationShader)) {
        static bool reported = false;
        if (!reported) log("[gpu] a draw needs shader stages that this Vulkan device does not support");
        reported = true;
        return false;
    }
    auto* blend = g_blends.get(x.blend);
    auto* raster = g_rasters.get(x.raster);
    u32 samples = 0;
    u32 signed_mask = 0;
    dxbc::Key key[5];
    for (u32 i = 0; i < 8; ++i) {
        k.blend[i] = {0, 2, 1, 1, 2, 1, 1, 0xF};
        auto* v = g_views.get(x.targets.target[i]);
        if (!v || !v->view) {
            k.blend[i].mask = 0;
            continue;
        }
        k.color[i] = v->format;
        samples = v->samples;
        if (!sh[0]) {
            k.blend[i].mask = 0;
            continue;
        }
        if (v->signed8) signed_mask |= 1u << i;
        key[0].out[i] = v->type;
        if (g_alpha_in_red && v->is.format == 65) k.alpha_in_red |= 1u << i;
        if (blend) k.blend[i] = blend->is.target[i];
        if (format_of(v->is.format).view == 1) {
            // X8 destinations have implicit alpha one even if a raw copy
            // left an arbitrary high byte in the BGRA backing image.
            auto opaque = [](u32 f) { return f == 7 ? 2u : f == 8 || f == 11 ? 1u : f; };
            auto& b = k.blend[i];
            b.src = opaque(b.src);
            b.dst = opaque(b.dst);
            b.mask &= 7;
        }
        if (v->type || !(g_header->formats[v->is.format] & Blendable)) k.blend[i].enable = 0;
    }
    key[0].alpha_in_red = k.alpha_in_red;
    if (k.blend[0].enable && g_can.dualSrcBlend) key[0].dual_source = uses_second_source(k.blend[0]);
    if (sh[0]) {
        if (const auto* b = tile_blend(x)) {
            key[0].tile_blend = {u8(b->src), u8(b->dst), u8(b->op), u8(b->src_alpha), u8(b->dst_alpha), u8(b->op_alpha), g_split_lists};
            key[0].dual_source = false;
            key[1].list_offsets = g_split_lists;
            k.blend[0].enable = 0;
        }
    }
    // Encode directly into the byte-compatible attachment whenever the pixel
    // shader owns the final value. This also keeps masked channels and pixels
    // outside the viewport bit-exact, including both representations of -1.
    if (signed_mask) {
        for (u32 i = 0; i < 8; ++i) {
            if (!(signed_mask & (1u << i))) continue;
            auto* v = g_views.get(x.targets.target[i]);
            if (k.blend[i].enable) {
                if (!ensure_snorm_attachment(*v)) return false;
                k.snorm_work |= 1u << i;
                k.color[i] = VK_FORMAT_R16G16B16A16_SFLOAT;
            } else {
                key[0].snorm8 |= 1u << i;
            }
        }
    }
    if (g_passes == 2) {
        auto& b = k.blend[0];
        if (g_first_pass) {
            auto first = [](u32 f) { return f >= 16 ? f - 13 : f; };  // SRC1_COLOR and the others -> SRC_COLOR
            b.src = b.src_alpha = 1;
            b.dst = first(b.dst), b.dst_alpha = first(b.dst_alpha);
            key[0].second_first = true;
        } else {
            b.dst = b.dst_alpha = 2;
        }
    }
    if (auto& b = k.blend[0]; b.enable && !g_first_pass && !g_can.dualSrcBlend && (b.src >= 16 || b.src_alpha >= 16)) {
        // When the destination term does not use the original source,
        // compute the SRC1-weighted source directly in the pixel shader.
        // The destination may already have been scaled by a first pass.
        auto independent = [](u32 f) { return f <= 2 || (f >= 7 && f <= 10) || f == 14 || f == 15; };
        if (independent(b.dst) && independent(b.dst_alpha)) {
            if (b.src >= 16 || (b.src_alpha >= 16 && (b.src == 5 || b.src == 6))) {
                key[0].second_rgb = b.src;
                b.src = 2;
            }
            if (b.src_alpha >= 16) {
                key[0].second_alpha = b.src_alpha;
                b.src_alpha = 2;
            }
            switch (k.color[0]) {
            case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB:
            case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8_UNORM: case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16_UNORM:
                key[0].second_unorm = true;
                break;
            default: break;
            }
        }
    }
    if (auto* v = g_views.get(x.targets.depth); v && v->view) {
        k.depth = v->format;
        if (v->image->aspects() & VK_IMAGE_ASPECT_STENCIL_BIT) k.stencil = v->format;
        samples = v->samples;
    }
    k.samples = std::max(1u, samples);
    key[0].raster_samples = k.samples;
    key[0].single_coverage = k.samples == 1 && blend && blend->is.coverage;
    k.sample_mask = x.blend_mask;
    k.provoking_last = x.provoking_last;
    k.fill = raster ? raster->is.fill : 3;
    k.clip = raster ? raster->is.depth_clip : 1;
    k.bias = raster && (raster->is.bias || raster->is.slope != 0);
    k.topology = x.topology;
    k.layout = x.layout;
    if (g_old) bake(k.baked);
    if (auto* l = g_layouts.get(x.layout)) {
        key[1].zero_inputs = l->zero_inputs;
        for (auto& e : l->elements)
            if (e.reg < 32) {
                key[1].in[e.reg] = format_of(e.format).type;
                if (e.format == 88) key[1].opaque_inputs |= 1u << e.reg;
            }
    } else key[1].zero_inputs = ~0u;
    if (g_indirect.args)
        key[1].first_instance = (input_prefix(*g_indirect.args, g_indirect.offset) + g_indirect.bytes) / 4 - 1;
    if (x.fetch_slots) {
        if (auto* layout = g_layouts.get(x.layout)) {
            for (const auto& e : layout->elements) {
                if (e.reg >= 32 || e.slot >= 32 || !(layout->fetch_regs & (1u << e.reg))) continue;
                const auto& v = x.vertex[e.slot];
                const auto* b = g_buffers.get(v.buffer);
                const u32 bytes = format_of(e.format).bytes;
                auto& a = key[1].stepped[e.reg];
                if (!b || !bytes || bytes > 16 || u64(v.offset) + e.offset + bytes > b->size) continue;
                const u32 prefix = input_prefix(*b, v.offset);
                a = {e.slot, e.format, v.stride, e.step, prefix + e.offset, bytes, (0u - b->size) & 3, !e.per_instance};
            }
        }
    }
    key[1].link_all = tess || sh[2];
    key[4].link_all = sh[2] != nullptr;
    const u32 last_stage = sh[2] ? 2 : tess ? 4 : 1;
    // The DDI object number can be reused after destroying a declaration.
    // Pass-through SO variants live on the preceding shader, so compare
    // the components and strides of the live declaration before lookup.
    if (so && g_feedback != FeedbackPass::Raster) {
        auto& last = key[last_stage];
        last.so = so->so;
        memcpy(last.so_stride, so->so_stride, sizeof last.so_stride);
    }
    if (x.instrument && !g_first_pass) {
        key[0].count_pixels = g_can.fragmentStoresAndAtomics;
        key[last_stage].capture_position = p_begin_xfb && !so && g_feedback != FeedbackPass::Raster;
    }
#ifdef __OHOS__
    key[2].gs_xfb_block = sh[2] && (!key[2].so.empty() || key[2].capture_position) && g_props.vendorID == 0x19E5;
    if (g_feedback == FeedbackPass::Feedback && (x.distance_stages & (1u << last_stage)))
        key[last_stage].feedback_only = true;
#endif
    if (sh[2] && g_one_stream) {
        key[2].gs_stream = x.replay ? x.replay->stream : 0;
        key[2].gs_point_size = g_can.shaderTessellationAndGeometryPointSize;
    }
    // The legacy render pass fixes viewportCount at one. Some Maleoon
    // drivers also report multiple viewports, but reject the corresponding
    // SPIR-V capability. Only shaders actually writing an index use the table.
    const bool one_view = g_old || !g_can.multiViewport || g_props.limits.maxViewports < 16 ||
                          (g_props.vendorID == 0x19e5 && g_props.deviceID == 0x10011000);
    if (one_view && g_can.shaderClipDistance) {
        key[last_stage].viewport_planes = std::min({8u, g_props.limits.maxClipDistances, g_props.limits.maxCombinedClipAndCullDistances});
        key[last_stage].viewport_depth_clip = k.clip;
    }
    key[3].patch = tess ? u8(x.topology - 32) : 0;
    for (u32 i : {1, 2, 3, 4, 0}) {  // the pixel shader last: it may have to clip
        g_vs[i] = nullptr;
        if (!sh[i]) continue;
        if (i == 3 && g_vs[1]) key[3].pass = g_vs[1]->info.outputs;
        if (i == 0 && one_view) key[i].viewport_input = g_vs[last_stage]->info.remaps_viewport ? 2 : 1;
        if (i == 0 && !g_can.shaderClipDistance) memcpy(key[0].clip, g_vs[sh[2] ? 2 : tess ? 4 : 1]->info.clip, sizeof key[0].clip);
        key[i].texels = x.stage[i].texels;
        key[i].borders = x.stage[i].borders;
        k.stage[i] = g_vs[i] = variant(*sh[i], key[i], x.stage[i].textures, x.stage[i].samplers, x.stage[i].visible);
        if (!k.stage[i]) return false;
#ifdef __OHOS__
        if (i == 3 && g_vs[i]->info.unit_quad_possible && g_props.vendorID == 0x19E5 &&
            (g_props.deviceID == 0x10011000 || (g_props.deviceID == 0x20001000 && g_props.driverVersion == 0xb910b669)))
            key[4].rotate_unit_quad = true;
#endif
    }
    // Explicit SV_Coverage takes precedence over alpha-to-coverage.
    k.coverage = k.samples > 1 && blend && blend->is.coverage && g_vs[0]
        && (g_vs[0]->info.outputs & 1) && !g_vs[0]->info.writes_coverage;
    auto [it, fresh] = g_pipelines.try_emplace(k);
    if (fresh) it->second = make_pipeline(k);
    g_pipe = &it->second;
    g_rec.pipeline_dirty = false;
    return g_pipe->pipeline != VK_NULL_HANDLE;
}

// Allocate immutable tables in submission-sized batches. A range is never
// overwritten while a recorded draw may still reference it.
void bind_viewport_table(const ViewportTable& table) {
    constexpr u32 entries = 64;
    auto& a = *g_now;
    const u64 align = g_props.limits.minUniformBufferOffsetAlignment;
    const u64 stride = (sizeof table + align - 1) & ~(align - 1);
    if (a.view_data && !memcmp(a.view_data + a.view_table.offset, &table, sizeof table)) return;
    if (!a.view_data || a.view_used == entries) {
        auto [b, map] = scratch(stride * entries, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        a.view_table = {b, 0, sizeof table};
        a.view_data = static_cast<u8*>(map);
        a.view_used = 0;
    }
    a.view_table.offset = stride * a.view_used++;
    memcpy(a.view_data + a.view_table.offset, &table, sizeof table);
    g_ctx->stage[g_rec.viewport_stage].dirty = true;
}

void remap_viewports(u32 n, VkViewport* v, VkRect2D* r) {
    const auto size = g_rec.render_size;
    const float width = float(std::max(1u, size.width)), height = float(std::max(1u, size.height));
    ViewportTable table{};
    for (u32 i = 0; i < table.size(); ++i) {
        auto& row = table[i];
        row.clip[0] = 1.f;
        row.clip[1] = -1.f; // empty index or scissor rejects every primitive
        if (i >= n || !r[i].extent.width || !r[i].extent.height) continue;
        const auto& a = v[i];
        const float left = a.x, top = a.y + a.height;
        const float w = a.width, h = -a.height;
        row.scale[0] = w / width;
        row.scale[1] = h / height;
        row.scale[2] = a.maxDepth - a.minDepth;
        row.scale[3] = 1;
        row.bias[0] = (2 * left + w) / width - 1;
        row.bias[1] = 1 - (2 * top + h) / height;
        row.bias[2] = a.minDepth;
        const float x = float(r[i].offset.x) - left, y = float(r[i].offset.y) - top;
        row.clip[0] = std::max(-1.f, 2 * x / w - 1);
        row.clip[1] = std::min(1.f, 2 * (x + float(r[i].extent.width)) / w - 1);
        row.clip[2] = std::max(-1.f, 1 - 2 * (y + float(r[i].extent.height)) / h);
        row.clip[3] = std::min(1.f, 1 - 2 * y / h);
    }
    bind_viewport_table(table);
    v[0] = {0, height, width, -height, 0, 1};
    r[0] = {{0, 0}, size};
}

void set_state() {
    auto& x = *g_ctx;
    VkViewport v[16];
    VkRect2D r[16];
    u32 n = std::clamp(x.viewports.count, 1u, 16u);
    auto* raster = g_rasters.get(x.raster);
    for (u32 i = 0; i < n; ++i) {
        auto* f = x.viewports.v[i];  // x, y, width, height, near, far; y grows the other way
        bool there = i < x.viewports.count && f[2] > 0 && f[3] > 0;
        v[i] = there ? VkViewport{f[0], f[1] + f[3], f[2], -f[3], f[4], f[5]} : VkViewport{0, 1, 1, -1, 0, 1};
        // The pixels whose middle is in the viewport. PowerVR draws a little past its edge otherwise.
        auto edge = [](float at) { return int(std::clamp(std::ceil(at - 0.5f), 0.f, 32768.f)); };
        int l = edge(f[0]), t = edge(f[1]), right = edge(f[0] + f[2]), bottom = edge(f[1] + f[3]);
        if (raster && raster->is.scissor) {
            auto* q = x.scissors.r[i];
            if (i >= x.scissors.count) there = false;
            else l = std::max(l, q[0]), t = std::max(t, q[1]), right = std::min(right, q[2]), bottom = std::min(bottom, q[3]);
        }
        there = there && right > l && bottom > t;
        r[i] = there ? VkRect2D{{l, t}, {u32(right - l), u32(bottom - t)}} : VkRect2D{};
    }
    if (g_rec.viewport_stage) {
        remap_viewports(n, v, r);
        n = 1;
    } else if (!g_can.multiViewport) n = 1;
    vkCmdSetBlendConstants(g_cmd, x.factor);
    if (g_old) {
        vkCmdSetViewport(g_cmd, 0, 1, v);
        vkCmdSetScissor(g_cmd, 0, 1, r);
        auto* d = g_depths.get(x.depth);
        vkCmdSetDepthBias(g_cmd, raster ? float(raster->is.bias) : 0, raster && g_can.depthBiasClamp ? raster->is.clamp : 0, raster ? raster->is.slope : 0);
        vkCmdSetStencilReference(g_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, x.stencil_ref);
        vkCmdSetStencilCompareMask(g_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, d ? d->is.read_mask : 0xFF);
        vkCmdSetStencilWriteMask(g_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, d ? d->is.write_mask : 0xFF);
        g_rec.state = false;
        return;
    }
    vkCmdSetViewportWithCount(g_cmd, n, v);
    vkCmdSetScissorWithCount(g_cmd, n, r);
    vkCmdSetCullMode(g_cmd, !raster || raster->is.cull == 3 ? VK_CULL_MODE_BACK_BIT : raster->is.cull == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE);
    vkCmdSetFrontFace(g_cmd, raster && raster->is.ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    vkCmdSetDepthBias(g_cmd, raster ? float(raster->is.bias) : 0, raster ? raster->is.clamp : 0, raster ? raster->is.slope : 0);
    auto* d = g_depths.get(x.depth);
    bool has = x.targets.depth != 0;
    vkCmdSetDepthTestEnable(g_cmd, has && (!d || d->is.enable));
    vkCmdSetDepthWriteEnable(g_cmd, has && (!d || d->is.write));
    vkCmdSetDepthCompareOp(g_cmd, d && d->is.func ? VkCompareOp(d->is.func - 1) : VK_COMPARE_OP_LESS);
    vkCmdSetStencilTestEnable(g_cmd, has && d && d->is.stencil);
    vkCmdSetStencilReference(g_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, x.stencil_ref);
    vkCmdSetStencilCompareMask(g_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, d ? d->is.read_mask : 0xFF);
    vkCmdSetStencilWriteMask(g_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, d ? d->is.write_mask : 0xFF);
    for (int back = 0; back < 2; ++back) {
        StencilFace f = d ? (back ? d->is.back : d->is.front) : StencilFace{1, 1, 1, 8};
        vkCmdSetStencilOp(g_cmd, back ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT, kStencilOps[f.fail % 9], kStencilOps[f.pass % 9], kStencilOps[f.depth_fail % 9],
                          f.func ? VkCompareOp(f.func - 1) : VK_COMPARE_OP_ALWAYS);
    }
    g_rec.state = false;
}

VkBuffer g_zeros;  // reads as nought

void set_vertices() {
    auto& x = *g_ctx;
    VkBuffer b[33];
    VkDeviceSize o[33], stride[33];
    u32 n = 0;
    if (auto* l = g_layouts.get(x.layout))
        for (u32 slot : l->slots) {
            if (n == g_props.limits.maxVertexInputBindings) break;
            auto& v = x.vertex[slot & 31];
            Buffer* q = use_buffer(v.buffer);
            if (g_stepped[n].buffer) {
                b[n] = g_stepped[n].buffer, o[n] = 0, stride[n] = v.stride, ++n;
                continue;
            }
            if (q && v.offset >= q->size) q = nullptr;
            b[n] = q ? q->vk() : g_zeros;
            o[n] = q ? q->at.offset + v.offset : 0;
            stride[n++] = q ? v.stride : 0;
        }
    if (n < g_props.limits.maxVertexInputBindings) b[n] = g_zeros, o[n] = stride[n] = 0, ++n;  // what a shader reads that the layout does not have
    if (g_old) vkCmdBindVertexBuffers(g_cmd, 0, n, b, o);
    else {
        if (lacks("strides")) std::reverse(stride, stride + n);
        vkCmdBindVertexBuffers2(g_cmd, 0, n, b, o, nullptr, stride);
    }
    if (Buffer* q = use_buffer(x.index))
        vkCmdBindIndexBuffer(g_cmd, q->vk(), q->at.offset + x.index_offset, x.index_format == 42 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    g_rec.vertices = false;
}

bool g_streaming = false;

// Suballocate only during an active query. A page is owned by one Vulkan
// submission so overlapping queries never wait for each other on the CPU.
CounterMemory counter_memory(u64 bytes) {
    auto& page = g_now->page;
    const u64 alignment = std::max<u64>(16, g_props.limits.minStorageBufferOffsetAlignment);
    bytes = (bytes + alignment - 1) & ~(alignment - 1);
    if (page.available < bytes) {
        auto usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (p_begin_xfb) usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
                                  VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
        const auto size = std::max<u64>(bytes, 65536);
        auto [buffer, data] = scratch(size, usage);
        g_now->statistics_bytes += size;
        page = {buffer, static_cast<u8*>(data), 0, size};
    }
    const auto result = page;
    page.data += bytes;
    page.offset += bytes;
    page.available -= bytes;
    return result;
}

Measured* current_statistics() {
    auto& q = g_counting[StatisticsPool];
    return q ? q->measured.get() : nullptr;
}

struct StreamCounters {
    VkBuffer buffer[4];
    VkDeviceSize offset[4];
    u32 count;
} g_stream_counters;

// At the first draw: a query with nothing in it makes PowerVR lose the device.
void start_queries(bool compute = false) {
    if (!g_restart) return;
    g_restart = false;
    if (g_ctx->queries.empty()) return;
    end_rendering();
    for (auto& q : g_ctx->queries) {
        // A pipeline statistics query can use Xfb internally. Only
        // begin the application's SO queries around its own captures.
        if (q.pool() == StreamPool) continue;
        if (compute && q.pool() != StatisticsPool) {
            g_restart = true;
            continue;
        }
        // Replayed GS outputs have their own primitive counts.
        // IA, shader invocations and samples count the draw once.
        const auto* pass = g_ctx->replay;
        if (pass && !pass->last && (q.pool() != StatisticsPool || !g_ctx->instrument)) continue;
        if (q.pool() == OcclusionPool && g_feedback == FeedbackPass::Feedback) {
            g_restart = true;
            continue;
        }
        auto& s = g_counting[q.pool()];
        if (!s) {
            if (!g_counts[q.pool()]) continue;
            s = std::make_shared<QuerySlot>(q.pool(), g_cmd);
            if (s->measured) {
                g_now->segments.push_back(s);
                if (g_can.fragmentStoresAndAtomics) {
                    auto& pixels = s->measured->pixels;
                    pixels = counter_memory(8);
                    std::memset(pixels.data, 0, 8);
                    g_ctx->stage[0].dirty = true;
                }
            } else {
                later([s] {});  // the commands name it, whoever still asks for the result
                vkCmdBeginQuery(g_cmd, s->in, s->at, s->pool == OcclusionPool && g_can.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
            }
        }
        // A stream capture can end its slot independently. An overlapping
        // occlusion query keeps its original slot and must count it once.
        if (q.slots.empty() || q.slots.back() != s) q.slots.push_back(s);
    }
}

void start_stream_query(Context& x) {
    const u32 stream = x.replay ? x.replay->stream : 0;
    const bool app = x.stream_queries & (1u << stream);
    auto* measured = (x.stream_queries & kGeometryQuery) && g_vs[2] ? current_statistics() : nullptr;
    if (!g_stream_queries || (!app && !measured)) return;
    auto& slot = g_counting[StreamPool];
    if (!slot) {
        end_rendering();
        // Maleoon can lose the preceding stream result if the next
        // query begins before the capture's memory barrier.
        if (g_props.vendorID == 0x19E5) before_use();
        slot = std::make_shared<QuerySlot>(StreamPool, g_cmd);
        later([slot] {});
        vkCmdBeginQuery(g_cmd, slot->in, slot->at, 0);
    }
    if (measured) measured->geometry.push_back(slot);
    if (app) for (auto& q : x.queries) {
        if (q.type != QueryType::AnyStream && u32(q.type) != u32(QueryType::StreamOut) + stream) continue;
        if (q.slots.empty() || q.slots.back() != slot) q.slots.push_back(slot);
    }
}

struct Drawing {
    u32 count = 0, instances = 0, start = 0;
    bool indexed = false;
    VkBuffer indirect = {};
    u64 at = 0;
    u32 skip = 0, stride = 0;
};
CounterMemory capture;

// Indirect arguments and strip restart markers may have been written by
// earlier commands. Snapshot them in queue order, never from a racing CPU map.
const u32* statistic_input(VkBuffer buffer, u64 at, u64 bytes) {
    outside();
    const auto memory = counter_memory(bytes);
    VkBufferCopy copy{at, memory.offset, bytes};
    vkCmdCopyBuffer(g_cmd, buffer, memory.buffer, 1, &copy);
    return reinterpret_cast<const u32*>(memory.data);
}

void record_statistics(const Drawing& input) {
    auto* measured = current_statistics();
    if (!measured) return;
    auto& d = measured->draws.emplace_back();
    auto& x = *g_ctx;
    d.topology = x.topology;
    d.count = input.count;
    d.instances = input.instances;
    if (input.indirect) {
        d.skip = input.skip;
        d.stride = input.stride;
        d.indirect = statistic_input(input.indirect, input.at, d.stride ? 4 : input.indexed ? 20 : 16);
    }
    auto* raster = g_rasters.get(x.raster);
    d.depth = !raster || raster->is.depth_clip;
    const bool strip = x.topology == 3 || x.topology == 5 || x.topology == 11 || x.topology == 13;
    if (strip && input.indexed) {
        if (Buffer* b = use_buffer(x.index)) {
            const u32 size = x.index_format == 42 ? 4 : 2;
            const u64 begin = u64(x.index_offset) + u64(input.start) * size;
            const u64 end = std::min<u64>(b->size, input.indirect ? b->size : begin + u64(input.count) * size);
            if (begin < end && end - begin <= 8u << 20) {
                // Copy commands start at a DWORD even for a 16-bit index.
                const u64 aligned = begin & ~3ULL;
                const auto* data = statistic_input(b->vk(), b->at.offset + aligned,
                                                   ((end + 3) & ~3ULL) - aligned);
                d.indices = reinterpret_cast<const u8*>(data) + (begin - aligned);
                d.index_size = size, d.index_bytes = end - begin;
            }
        }
    }
    const bool geometry = g_vs[2], tess = g_vs[3] && g_vs[4];
    if (geometry) d.geometry_instances = g_vs[2]->info.gs_instances;
    // If the application is capturing its own stream, do not replace it.
    // The IA, shader and dispatch counters remain independent of capture.
    if (!g_vs[geometry ? 2 : tess ? 4 : 1]->key.capture_position) return;
    if (geometry) d.arity = g_vs[2]->info.output_arity;
    else if (tess) d.arity = g_vs[3]->info.output_arity;
    else if (x.topology == 1) d.arity = 1;
    else if (x.topology == 2 || x.topology == 3 || x.topology == 10 || x.topology == 11) d.arity = 2;
    else d.arity = 3;
    // XFB unrolls strips into primitives. Dynamic counts and tessellation
    // have no CPU-side bound. Limit per-draw scratch rather than stalling
    // the GPU for a count. Such captures may undercount clipped primitives.
    constexpr u64 kLimit = 1u << 20;
    // A full-size allocation per indirect packet would make a batch
    // of small indirect draws consume many megabytes each. Index buffers
    // give a tighter bound only when the draw count itself is known.
    u64 capacity = input.indirect ? 65536 : kLimit;
    if (!input.indirect && !tess) {
        const auto primitives = stats::assembled(x.topology, input.count).primitives;
        const u64 max_per_primitive = geometry ? u64(d.geometry_instances) * g_vs[2]->info.max_vertices : 1;
        capacity = std::min(kLimit, primitives * input.instances) * max_per_primitive * d.arity;
    }
    d.capacity = std::clamp<u64>(capacity, 3, kLimit);
    const u64 bytes = 16 + u64(d.capacity) * sizeof(stats::Position);
    capture = counter_memory(bytes);
    capture.available = bytes;
    d.positions = reinterpret_cast<const stats::Position*>(capture.data + 16);
    d.length = reinterpret_cast<const u32*>(capture.data);
    std::memset(capture.data, 0, 4);
}

void close_slot(std::shared_ptr<QuerySlot>&);

bool before_draw(const Drawing& input) {
    if (!g_ctx || !prepare_pipeline()) return false;
    auto& x = *g_ctx;
    // Moving buffers and textures into place may need work outside of rendering: there is none now.
    if (g_rec.rendering && (g_rec.input != g_pipe->input || g_rec.snorm_work != g_pipe->snorm_work))
        end_rendering();
    start_queries();
    if (x.instrument && !g_first_pass && g_feedback != FeedbackPass::Raster && (!x.replay || x.replay->last))
        record_statistics(input);
    if (x.stream_queries && !g_first_pass && p_begin_xfb &&
        !g_vs[g_vs[2] ? 2 : g_vs[4] ? 4 : 1]->key.so.empty())
        start_stream_query(x);
    if (capture.buffer && g_counting[StreamPool]) {
        end_rendering();
        close_slot(g_counting[StreamPool]);
    }
    begin_rendering(g_pipe->input, g_pipe->snorm_work);
    if (g_pipe->tile_blend && (g_rec.state || g_rec.layout != g_pipe->layout))
        vkCmdPushConstants(g_cmd, g_pipe->layout, kBlendStages, 0, sizeof(x.factor), x.factor);
    if (g_rec.pipeline != g_pipe->pipeline) {
        vkCmdBindPipeline(g_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe->pipeline);
        g_rec.pipeline = g_pipe->pipeline;
        if (g_rec.layout != g_pipe->layout)
            for (u32 i = 0; i < 5; ++i) x.stage[i].bound = false;
        g_rec.layout = g_pipe->layout;
    }
    const u32 last = g_vs[2] ? 2 : g_vs[4] ? 4 : 1;
    const u32 stage = g_vs[last] && g_vs[last]->info.remaps_viewport ? last : 0;
    if (g_rec.viewport_stage != stage) {
        g_rec.viewport_stage = stage;
        if (stage) x.stage[stage].dirty = true;
        g_rec.state = true;
    }
    if (g_rec.state) set_state();
    for (u32 i = 0; i < 5; ++i)
        if (g_vs[i]) bind_stage(x.stage[i], g_vs[i], g_pipe->layout, set_of(i), VK_PIPELINE_BIND_POINT_GRAPHICS, x.targets.uav, x.targets.uav_start, x.targets.uav_count);
    if (g_rec.vertices) set_vertices();
    Shader* so = g_shaders.get(x.stage[2].shader);
    g_streaming = false;
    if (capture.buffer) {
        const VkDeviceSize at = capture.offset + 16, bytes = capture.available - 16;
        p_bind_xfb(g_cmd, 0, 1, &capture.buffer, &at, &bytes);
        p_begin_xfb(g_cmd, 0, 0, nullptr, nullptr);
    }
    if (p_begin_xfb && so && !so->so.empty() && !g_first_pass && g_feedback != FeedbackPass::Raster &&
        (!x.replay || !x.replay->so.empty())) {
        const StreamLayout& layout = x.replay ? static_cast<const StreamLayout&>(*x.replay) : *so;
        const u32 n = layout.target_count;
        u32 bound = 0, active = 0;
        for (u32 i = 0; i < n; ++i)
            if (x.streams.counter[i].arena && g_buffers.get(x.streams.buffer[i])) bound |= 1u << i;
        // One missing target gives the entire stream zero capacity. A
        // different stream with a complete set of slots can still write.
        for (u32 mask : layout.targets)
            if ((bound & mask) == mask) active |= mask;
        if (!active && !g_counting[StreamPool]) return true;
        VkBuffer b[4];
        VkDeviceSize o[4], z[4];
        auto& counters = g_stream_counters;
        counters.count = n;
        CounterMemory dummy;
        for (u32 i = 0; i < n; ++i) {
            if (active & (1u << i)) {
                Buffer* q = use_buffer(x.streams.buffer[i], true);
                const auto counter = x.streams.counter[i];
                track(counter, 4, true);
                b[i] = q->vk();
                o[i] = q->at.offset;
                z[i] = q->size;
                counters.buffer[i] = g_arenas[counter.arena].buffer;
                counters.offset[i] = counter.offset;
            } else {
                // Supply all declared Xfb bindings. A full private DWORD
                // retains the generated count without advancing any of
                // the application's cursors, including on an append.
                if (!dummy.data) dummy = counter_memory(8 * n);
                const u32 full = 4;
                std::memcpy(dummy.data + 8 * i, &full, sizeof full);
                b[i] = counters.buffer[i] = dummy.buffer;
                counters.offset[i] = dummy.offset + 8 * i;
                o[i] = counters.offset[i] + 4;
                z[i] = 4;
            }
        }
        p_bind_xfb(g_cmd, 0, n, b, o, z);
        p_begin_xfb(g_cmd, 0, n, counters.buffer, counters.offset);
        g_streaming = true;
    }
    return true;
}
void close_slot(std::shared_ptr<QuerySlot>& s) {
    if (!s) return;
    if (!s->measured) vkCmdEndQuery(g_cmd, s->in, s->at);
    s.reset();
}

void after_draw() {
    if (capture.buffer) {
        const VkDeviceSize offset = capture.offset;
        p_end_xfb(g_cmd, 0, 1, &capture.buffer, &offset);
        capture = {};
        end_rendering();
        g_dirty = true;
    }
    if (g_streaming) {
        const auto& counters = g_stream_counters;
        p_end_xfb(g_cmd, 0, counters.count, counters.buffer, counters.offset);
        end_rendering();  // the next draw may go on where this one stopped
        // Maleoon reports only the last capture in a stream query. Keep
        // one slot per capture so finish_query sums written and needed
        // separately, including a partially filled final buffer.
        if (g_counting[StreamPool] && (g_props.vendorID == 0x19E5 || g_ctx->instrument))
            close_slot(g_counting[StreamPool]);
        g_dirty = true;
    }
    // A subsequent blend must see a saturated, quantized destination. When
    // primitives overlap inside one draw without ordered reads, fixed-function
    // blending can still retain additional precision between those primitives.
    if (!g_snorm_targets.empty() && !g_first_pass) end_rendering();
}

// Memory of our own, such as for texels on their way to an image. Lives until the submission is done.
std::pair<VkBuffer, void*> scratch(u64 size, VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, usage};
    VkBuffer b;
    VkDeviceMemory m;
    void* p;
    VK(vkCreateBuffer(g_dev, &bi, nullptr, &b));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(g_dev, b, &r);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VK(vkAllocateMemory(g_dev, &ma, nullptr, &m));
    VK(vkBindBufferMemory(g_dev, b, m, 0));
    VK(vkMapMemory(g_dev, m, 0, VK_WHOLE_SIZE, 0, &p));
    later([b, m] {
        vkDestroyBuffer(g_dev, b, nullptr);
        vkFreeMemory(g_dev, m, nullptr);
    });
    return {b, p};
}

bool step_instances(u32 first, u32 count) {
    auto* l = g_divisor || !g_ctx || g_ctx->fetch_slots ? nullptr : g_layouts.get(g_ctx->layout);
    if (!l || count > 65536 || u64(first) + count > 1u << 20) return false;  // more than this is worth: every step is 1 then
    bool any = false;
    for (auto& e : l->elements) {
        u32 at = l->binding(e.slot);
        auto& v = g_ctx->vertex[e.slot & 31];
        Buffer* q = g_buffers.get(v.buffer);
        if (!e.per_instance || e.step == 1 || count < 2 || !q || !v.stride || at >= 33 || g_stepped[at].buffer) continue;
        std::vector<VkBufferCopy> r;
        for (u32 i = 0; i < count; ++i) {
            u64 from = u64(v.offset) + u64(first + (e.step ? i / e.step : 0)) * v.stride;
            if (from < q->size) r.push_back({q->at.offset + from, u64(first + i) * v.stride, std::min<u64>(v.stride, q->size - from)});
        }
        if (r.empty()) continue;
        if (!any) outside();
        any = true;
        VkBuffer b = scratch(u64(first + count) * v.stride, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT).first;
        vkCmdCopyBuffer(g_cmd, q->vk(), b, u32(r.size()), r.data());
        g_stepped[at].buffer = b;
    }
    if (any) g_dirty = g_rec.vertices = true;
    return any;
}

void split_queries();

template <typename F>
void replay_streams(F& issue) {
    auto& x = *g_ctx;
    const auto saved = x.streams;
    const auto boundary = [&] {
        if (x.queries.empty()) return;
        end_rendering();
        split_queries();
    };
    for (auto& pass : *x.passes) {
        boundary();
        x.replay = &pass;
        x.streams = {};
        for (u32 i = 0; i < pass.slot_count; ++i) {
            const u32 slot = pass.slots[i];
            x.streams.buffer[i] = saved.buffer[slot];
            x.streams.offset[i] = saved.offset[slot];
            x.streams.counter[i] = saved.counter[slot];
        }
        g_rec.pipeline_dirty = true;
        issue();
    }
    boundary();
    x.streams = saved;
    x.replay = nullptr;
    g_rec.pipeline_dirty = true;
}

// The 916 driver can lose the device if a shader with distance
// built-ins also runs with Xfb. The SO declaration still needs the
// original register values before clipping. Only on devices without
// pre-raster storage writes, capture them once with rasterization off,
// then use the normal clipping pipeline with no transform feedback.
template <typename F>
bool separate_feedback(F& issue, const Drawing& input) {
    auto& x = *g_ctx;
    auto* gs = g_shaders.get(x.stage[2].shader);
    const bool geometry = gs && gs->stage == dxbc::Stage::Geometry;
    const bool tess = x.stage[3].shader && x.stage[4].shader && x.topology >= 33;
    const u32 last = geometry ? 2 : tess ? 4 : 1;
    const StreamLayout* stream = x.replay ? static_cast<const StreamLayout*>(x.replay) : gs;
    const bool so = stream && !stream->so.empty();
    const bool distances = (x.distance_stages & (1u << last)) && (x.instrument || so);
    const u32 selected = x.replay ? x.replay->stream : 0;
    const u32 queried = (1u << selected) | (geometry ? kGeometryQuery : 0);
    const bool overlap = (x.separate_queries & queried) && so && stream->raster_stream != kNoRaster;
    if (!distances && !overlap) return true;
    // A preceding ordinary draw can still own the active occlusion
    // slot. Keep its samples and open a fresh slot on the raster pass.
    if (g_counting[OcclusionPool]) {
        end_rendering();
        close_slot(g_counting[OcclusionPool]);
        g_restart = true;
    }
    g_first_pass = false;
    g_feedback = FeedbackPass::Feedback;
    g_rec.pipeline_dirty = true;
    if (before_draw(input)) {
        issue();
        after_draw();
    }
    g_rec.pipeline_dirty = true;
    if (stream && stream->raster_stream == kNoRaster) {
        g_feedback = FeedbackPass::Combined;
        return false;
    }
    g_feedback = FeedbackPass::Raster;
    return true;
}

// The UMD wakes us while it is still filling the ring. On a long frame
// the GPU can start a completed pass while both CPUs encode later ones.
// Use the previous frame as a size estimate. An offscreen-only renderer,
// a new context or a light frame never pays for a private queue submit.
struct PassBatch {
    using Clock = std::chrono::steady_clock;
    Clock::time_point began{};
    u32 frames = 0, previous = 0, draws = 0;
    bool eligible = false;

    void draw() {
        if (!draws++ && eligible) began = Clock::now();
    }

    void presented() {
        if (frames < 8) ++frames;
        previous = draws;
        draws = 0;
        eligible = !g_probe && g_props.vendorID == 0x19E5 && frames == 8 && previous >= 32;
    }
} g_batch;

// Everything around a draw, whose commands f gives.
template <typename F>
void draw(F f, u32 first = 0, u32 count = 0, bool list = false, const Drawing& input = {}) {
    if (!g_ctx) return;
    g_batch.draw();
    if (g_split_lists != list) {
        g_split_lists = list;
        g_rec.pipeline_dirty = true;
    }
    bool stepped = step_instances(first, count);
    auto issue = [&] {
        if ((g_ctx->distance_stages | g_ctx->separate_queries) && !separate_feedback(f, input)) return;
        g_passes = two_passes() ? 2 : 1;
        for (u32 i = 0; i < g_passes; ++i) {
            g_first_pass = g_passes == 2 && i == 0;
            if (g_passes == 2) g_rec.pipeline_dirty = true;
            if (!before_draw(input)) break;
            f();
            after_draw();
        }
        if (g_passes == 2) g_rec.pipeline_dirty = true;
        g_passes = 1;
        if (g_feedback == FeedbackPass::Raster) {
            g_feedback = FeedbackPass::Combined;
            g_rec.pipeline_dirty = true;
        }
    };
    if (g_ctx->passes) replay_streams(issue);
    else issue();
    if (stepped) {
        std::fill_n(g_stepped, 33, Stepped{});
        g_rec.vertices = true;
    }
}

// A single primitive cannot cover a sample twice. A list may overlap
// itself, so a whole-draw destination pass followed by a source pass would
// blend against the wrong color. Keep the subpass and pipeline bound.
void draw_direct(const DrawCmd& k, bool indexed) {
    if (!g_ctx) return;
    const u32 topology = g_ctx->topology;
    const u32 step = topology == 1 ? 1 : topology == 2 ? 2 : topology == 4 ? 3 : 0;
    const bool list = step && g_old && !g_can.dualSrcBlend && !g_tile_blend && !g_ctx->stage[2].shader;
    auto issue = [&](u32 n, u32 instances, u32 start, u32 instance) {
        if (indexed) vkCmdDrawIndexed(g_cmd, n, instances, start, k.base, instance);
        else vkCmdDraw(g_cmd, n, instances, start, instance);
    };
    draw([&] {
        if (!g_pipe->input) return issue(k.count, k.instances, k.start, k.first_instance);
        const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT};
        for (u32 i = 0; i < k.instances; ++i) {
            for (u32 p = 0; p < k.count / step; ++p) {
                vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     VK_DEPENDENCY_BY_REGION_BIT, 1, &barrier, 0, nullptr, 0, nullptr);
                const u32 ids[]{p, indexed ? 0 : p * step, i};
                vkCmdPushConstants(g_cmd, g_pipe->layout, kBlendStages, 16, sizeof ids, ids);
                issue(step, 1, k.start + p * step, k.first_instance + i);
            }
        }
    }, k.first_instance, k.instances, list, {k.count, k.instances, k.start, indexed});
}

bool before_dispatch(const DispatchCmd* groups, VkBuffer indirect = {}, u64 offset = 0) {
    if (!g_ctx) return false;
    auto& s = g_ctx->stage[5];
    Shader* sh = g_shaders.get(s.shader);
    if (!sh) return false;
    dxbc::Key key;
    key.texels = s.texels;
    key.borders = s.borders;
    Variant* v = variant(*sh, key, s.textures, s.samplers, s.visible);
    if (!v) return false;
    auto& p = compute_pipeline(v);
    if (!p.pipeline) return false;
    outside();
    start_queries(true);
    if (auto* m = current_statistics()) {
        const auto* dims = v->info.group;
        const u32 threads = dims[0] * dims[1] * dims[2];
        if (groups) m->totals[10] += u64(threads) * groups->x * groups->y * groups->z;
        else {
            auto& dispatch = m->draws.emplace_back();
            dispatch.indirect = statistic_input(indirect, offset, 12);
            dispatch.dispatch = true;
            dispatch.count = threads;
        }
    }
    vkCmdBindPipeline(g_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    s.bound = false;
    bind_stage(s, v, p.layout, 0, VK_PIPELINE_BIND_POINT_COMPUTE, g_ctx->compute.uav, g_ctx->compute.start, g_ctx->compute.count);
    return true;
}

// ---- queries ----

void split_queries() {
    g_restart = true;
    for (auto& s : g_counting) close_slot(s);
}

u32 g_flushed = 0;  // the serial of the last submission

// Only consecutive guest Flush commands (ignoring ring padding) qualify.
// A draw-free batch may still have transfers, queries or deferred deletes.
// The first Flush is real, including the renderer's initial commands.
bool fold_empty_flush(u32 serial) {
    std::lock_guard lk(g_mu);
    if (g_running.empty()) {
        publish_serial(serial);
    } else {
        // The completion thread reads this field under the same lock,
        // after the fence and all its CPU side effects. A renderer-only
        // partial submit must never signal a guest serial.
        auto* last = g_running.back();
        if (!last->signal_guest) return false;
        last->serial = serial;
    }
    g_flushed = serial;
    return true;
}

void flush(u32 serial, bool signal_guest = true) {
    if (g_batch.draws) g_batch.eligible = false;  // at most one early submission per frame
    g_flushed = serial;
    flush_clears();
    end_rendering();
    split_queries();
    barrier();
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    g_dirty = false;
    VK(vkEndCommandBuffer(g_cmd));
    g_now->serial = serial;
    g_now->signal_guest = signal_guest;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g_cmd;
    g_now->before.sync();
    if (VkResult r = vkQueueSubmit(g_queue, 1, &si, g_now->fence)) die("vkQueueSubmit", r);
    {
        std::lock_guard lk(g_mu);
        g_running.push_back(g_now);
        g_cv.notify_all();
    }
    start_submission();
    touch_all();
    g_restart = true;
}

// Called only where a render pass has to end anyway. Do not cut an open
// query, stream capture, host readback or deferred clear. Avoid the tail of
// a frame and leave room for the regular submission without waiting.
void submit_completed_pass() {
    const auto& b = g_batch;
    if (!b.eligible || !g_rec.rendering ||
        b.draws < std::clamp(b.previous / 5, 12u, 48u) || b.draws > b.previous * 4 / 5 ||
        __atomic_load_n(&g_header->submitted, __ATOMIC_ACQUIRE) != g_flushed ||
        PassBatch::Clock::now() - b.began < std::chrono::microseconds(400)) return;

    if (!g_ctx->queries.empty() || !g_now->queries.empty() || !g_now->segments.empty() ||
        !g_clears.empty() || !g_snorm_targets.empty() || g_ctx->targets.uav_count ||
        g_ctx->passes || g_ctx->replay || !g_now->after.spans.empty() ||
        !g_now->read_at.empty() || !g_now->depth_stencil_reads.empty()) return;
    for (const auto id : g_ctx->streams.buffer) if (id) return;
    {
        std::lock_guard lk(g_mu);
        if (g_running.size() >= 2) return;
    }
    // The normal flush path keeps descriptor generations, barriers,
    // cache maintenance and deferred destruction tied to a real fence.
    // Only the guest's own final flush can release its serial.
    flush(g_flushed, false);
}

// For what the processor must see before it can go on. The program is told of nothing new.
void flush_and_wait() {
    Submission* s = g_now;
    flush(g_flushed);
    std::unique_lock lk(g_mu);
    g_cv.wait(lk, [&] { return std::find(g_running.begin(), g_running.end(), s) == g_running.end(); });
}

// ---- transfers ----

VkBufferImageCopy region(const TransferCmd& c, const Image& im) {
    u32 block = im.format.block;
    VkBufferImageCopy r{};
    r.bufferOffset = c.at.offset;
    r.bufferRowLength = c.row_pitch / im.format.bytes * block;
    r.bufferImageHeight = c.slice_pitch && c.row_pitch ? c.slice_pitch / c.row_pitch * block : 0;
    r.imageSubresource = {im.aspects(), c.mip, c.layer, 1};
    r.imageOffset = {int(c.x), int(c.y), int(c.z)};
    r.imageExtent = {c.w, c.h, c.d};
    return r;
}

// Vulkan transfers each depth/stencil aspect separately. The guest stores D24 in the
// low 24 bits with stencil in the high byte, or float depth followed by stencil and padding.
template<bool upload>
void repack_depth_stencil(const DepthStencilTransfer& t) {
    constexpr u32 depth24 = 0xffffff;
    const auto& k = t.command;
    const u32 guest_stride = t.guest_float ? 8 : 4;
    u8* guest = g_arenas[k.at.arena].map + k.at.offset;
    u8* stencil_plane = t.planes + t.depth_bytes;
    for (u32 z = 0; z < k.d; ++z) {
        for (u32 y = 0; y < k.h; ++y) {
            const u64 first = (u64(z) * k.h + y) * k.w;
            u8* packed = guest + u64(z) * k.slice_pitch + u64(y) * k.row_pitch;
            u8* depth = t.planes + first * sizeof(u32);
            u8* stencil = stencil_plane + first;
            for (u32 x = 0; x < k.w; ++x, packed += guest_stride, depth += sizeof(u32), ++stencil) {
                u32 word;
                if constexpr (upload) {
                    memcpy(&word, packed, sizeof(word));
                    *stencil = packed[t.guest_float ? 4 : 3];
                    if (!t.guest_float) {
                        word &= depth24;
                        if (t.host_float) word = std::bit_cast<u32>(static_cast<float>(double(word) / depth24));
                    }
                    memcpy(depth, &word, sizeof(word));
                } else {
                    memcpy(&word, depth, sizeof(word));
                    if (t.guest_float) {
                        memcpy(packed, &word, sizeof(word));
                        u32 stencil_word = *stencil;
                        memcpy(packed + 4, &stencil_word, sizeof(stencil_word));
                    } else {
                        if (t.host_float) {
                            const float value = std::bit_cast<float>(word);
                            const double clamped = value > 0 ? std::min(1.0, double(value)) : 0.0;
                            word = static_cast<u32>(clamped * depth24 + 0.5);
                        }
                        word = (word & depth24) | (u32(*stencil) << 24);
                        memcpy(packed, &word, sizeof(word));
                    }
                }
            }
        }
    }
}

bool transfer_depth_stencil(const TransferCmd& k, const Image& im, bool upload) {
    if (k.mip >= im.is.mips || k.layer >= im.is.layers || !k.w || !k.h || !k.d ||
        u64(k.x) + k.w > im.width(k.mip) || u64(k.y) + k.h > im.height(k.mip) || u64(k.z) + k.d > im.depth(k.mip) ||
        k.at.arena >= std::size(g_arenas)) return false;
    const u64 row_bytes = u64(k.w) * im.format.bytes;
    const u64 span = u64(k.d - 1) * k.slice_pitch + u64(k.h - 1) * k.row_pitch + row_bytes;
    const auto& arena = g_arenas[k.at.arena];
    if (k.row_pitch < row_bytes || (k.d > 1 && k.slice_pitch < u64(k.h) * k.row_pitch) || !arena.map ||
        k.at.offset > arena.size || span > arena.size - k.at.offset) return false;

    const u64 pixels = u64(k.w) * k.h * k.d;
    auto [buffer, map] = scratch(pixels * 5, upload ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    DepthStencilTransfer t{k, static_cast<u8*>(map), pixels * sizeof(u32), im.format.bytes == 8,
                            im.vk() == VK_FORMAT_D32_SFLOAT_S8_UINT};
    VkBufferImageCopy planes[2]{};
    planes[0].imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, k.mip, k.layer, 1};
    planes[0].imageOffset = {int(k.x), int(k.y), int(k.z)};
    planes[0].imageExtent = {k.w, k.h, k.d};
    planes[1] = planes[0];
    planes[1].bufferOffset = t.depth_bytes;
    planes[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    if (upload) {
        repack_depth_stencil<true>(t);
        vkCmdCopyBufferToImage(g_cmd, buffer, im.image, VK_IMAGE_LAYOUT_GENERAL, 2, planes);
    } else {
        vkCmdCopyImageToBuffer(g_cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 2, planes);
        g_now->depth_stencil_reads.push_back(t);
    }
    return true;
}

struct BlockRows {
    u8* first;
    u64 row, slice;
    u8* at(u32 y, u32 z) const { return first + u64(z) * slice + u64(y) * row; }
    explicit operator bool() const { return first != nullptr; }
};

// Coordinates are in pixels in D3D commands and blocks in the retained data.
// A mip tail smaller than 4x4 still occupies one whole block.
BlockRows encoded_rows(Image& im, u32 mip, u32 layer, u32 x, u32 y, u32 z, u32 w, u32 h, u32 d) {
    if (mip >= im.is.mips || layer >= im.is.layers || !w || !h || !d || (x | y) % 4 ||
        x >= im.width(mip) || y >= im.height(mip) || u64(z) + d > im.depth(mip)) return {};
    const u64 cols = (u64(im.width(mip)) + 3) / 4, rows = (u64(im.height(mip)) + 3) / 4;
    if (u64(x) + w > cols * 4 || u64(y) + h > rows * 4) return {};
    const u64 row = cols * im.format.bytes, slice = row * rows;
    if (im.blocks.empty()) im.blocks.resize(size_t(im.is.layers) * im.is.mips);
    auto& data = im.blocks[size_t(layer) * im.is.mips + mip];
    if (!data) data = std::make_unique<u8[]>(slice * im.depth(mip));
    return {data.get() + z * slice + y / 4 * row + x / 4 * im.format.bytes, row, slice};
}

void copy_blocks(BlockRows dst, BlockRows src, u32 bytes, u32 rows, u32 slices) {
    for (u32 z = 0; z < slices; ++z) {
        if (dst.row == bytes && src.row == bytes)
            memmove(dst.at(0, z), src.at(0, z), u64(rows) * bytes);
        else for (u32 y = 0; y < rows; ++y)
            memmove(dst.at(y, z), src.at(y, z), bytes);
    }
}

bool transfer_decoded(const TransferCmd& k, Image& im, bool upload) {
    if (k.at.arena >= std::size(g_arenas)) return false;
    auto stored = encoded_rows(im, k.mip, k.layer, k.x, k.y, k.z, k.w, k.h, k.d);
    if (!stored) return false;
    const u32 bytes = (k.w + 3) / 4 * im.format.bytes, rows = (k.h + 3) / 4;
    const u64 span = u64(k.d - 1) * k.slice_pitch + u64(rows - 1) * k.row_pitch + bytes;
    auto& arena = g_arenas[k.at.arena];
    if (!arena.map || k.row_pitch < bytes || (k.d > 1 && k.slice_pitch < u64(rows) * k.row_pitch) ||
        k.at.offset > arena.size || span > arena.size - k.at.offset) return false;
    BlockRows guest{arena.map + k.at.offset, k.row_pitch, k.slice_pitch};
    if (!upload) {
        // Both sides are CPU mappings. A subsequent upload in this batch can
        // consume these bytes directly without a GPU wait or cache invalidation.
        copy_blocks(guest, stored, bytes, rows, k.d);
        return true;
    }
    static constexpr u32 kTexel[8] = {0, 4, 4, 4, 1, 2, 8, 4};
    u32 which = im.format.decode, texel = kTexel[which], block = im.format.bytes, bw = (k.w + 3) / 4, bh = (k.h + 3) / 4, row = bw * 4 * texel;
    auto [buffer, p] = scratch(u64(row) * bh * 4 * k.d);
    auto* to = static_cast<u8*>(p);
    // Read each shared row only once. The retained blocks take the place
    // of the temporary row buffer used by the decoder.
    copy_blocks(stored, guest, bytes, rows, k.d);
    for (u32 z = 0; z < k.d; ++z)
        for (u32 y = 0; y < bh; ++y) {
            const u8* line = stored.at(y, z);
            for (u32 x = 0; x < bw; ++x) {
                u8 a[16][4];
                u16 h[16][4];
                const u8* from = &line[x * block];
                bool is_signed = im.is.format == 81 || im.is.format == 84 || im.is.format == 96;
                switch (which) {
                case 4: bptc::decode_bc4(from, is_signed, a[0], 1); break;
                case 5:
                    bptc::decode_bc4(from, is_signed, a[0], 2);
                    bptc::decode_bc4(from + 8, is_signed, a[0] + 1, 2);
                    break;
                case 6: bptc::decode_bc6h(from, is_signed, h); break;
                case 7: bptc::decode_bc7(from, a); break;
                default: bptc::decode_bc123(from, int(which), a);
                }
                const u8* texels = which == 6 ? reinterpret_cast<u8*>(h) : a[0];
                for (u32 i = 0; i < 4; ++i)
                    memcpy(to + (u64(z) * bh * 4 + y * 4 + i) * row + x * 4 * texel, texels + i * 4 * texel, 4 * texel);
            }
        }
    VkBufferImageCopy r{};
    r.bufferRowLength = bw * 4;
    r.bufferImageHeight = bh * 4;
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, k.mip, k.layer, 1};
    r.imageOffset = {int(k.x), int(k.y), int(k.z)};
    r.imageExtent = {std::min(k.w, im.width(k.mip) - k.x), std::min(k.h, im.height(k.mip) - k.y), k.d};  // whole blocks may reach over the edge
    vkCmdCopyBufferToImage(g_cmd, buffer, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    return true;
}

std::shared_ptr<Image> allocate_image(const ImageCmd& c) {
    auto im = std::make_shared<Image>();
    im->is = c;
    const bool signed_view = g_signed_target && (c.format == 31 || c.format == 27) &&
                             ((c.bind & 0x20) || c.samples > 1);
    im->format = format_of(signed_view ? 28 : c.format);
    im->deep = (c.bind & 0x40) && im->format.depth;  // D3D11_BIND_DEPTH_STENCIL
    if (!im->vk()) im->deep = im->format.depth != VK_FORMAT_UNDEFINED;
    if (!im->vk()) {
        log("[gpu] an image of format %u", c.format);
        return {};
    }
    VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    // Adreno's driver 512.615 spoils an image that a pass goes on drawing on, all but its first tile, if views may have other formats: often
    // if the height is no multiple of 4, now and then with others (Word's page). It is right if it hears which formats, but not for BGRA:
    // there each of the two formats has an image of its own, on the same memory. The scene `again` shows it. Images that shaders write to
    // stay as they are: they may be written to as R32 too, and with that in the list the driver spoils them again.
    const bool spoiled = g_list_formats && !im->deep && (c.bind & 0xA0) == 0x20;
    const bool pair = spoiled && (im->vk() == VK_FORMAT_B8G8R8A8_UNORM || im->vk() == VK_FORMAT_B8G8R8A8_SRGB);
    // A pair has no VK_IMAGE_CREATE_ALIAS_BIT, which Vulkan wants here: with it the driver spoils them again.
    i.flags = pair ? 0 : image_flags(im->format, im->deep);
    if (c.misc & 4) i.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;  // D3D11_RESOURCE_MISC_TEXTURECUBE
    if (c.dimension == 3 && (c.bind & 0x20)) i.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    std::vector<VkFormat> formats;
    if (spoiled && !pair) formats = formats_of_views(c.format);
    const VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, u32(formats.size()), formats.data()};
    if (!formats.empty()) i.pNext = &list;
    i.imageType = c.dimension == 1 ? VK_IMAGE_TYPE_1D : c.dimension == 3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    i.format = im->vk();
    i.extent = {c.width, std::max(1u, c.height), std::max(1u, c.depth)};
    i.mipLevels = c.mips;
    i.arrayLayers = c.dimension == 3 ? 1 : c.layers;
    i.samples = samples_of(c.samples);
    i.usage = image_usage(c.bind, im->deep);
    if (signed_view) i.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImageCompressionControlEXT plain{VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT, i.pNext, VK_IMAGE_COMPRESSION_DISABLED_EXT};
    if (g_uncompressed) {
        if (g_compression_control) i.pNext = &plain;
        // What shaders write to at any place is not compressed either, and every driver knows that.
        VkImageFormatProperties p;
        if (!im->deep && i.samples == VK_SAMPLE_COUNT_1_BIT && im->format.block == 1 &&
            !vkGetPhysicalDeviceImageFormatProperties(g_physical, i.format, i.imageType, i.tiling, i.usage | VK_IMAGE_USAGE_STORAGE_BIT, i.flags, &p) &&
            i.extent.width <= p.maxExtent.width && i.extent.height <= p.maxExtent.height && i.mipLevels <= p.maxMipLevels && i.arrayLayers <= p.maxArrayLayers)
            i.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (VkResult r = vkCreateImage(g_dev, &i, nullptr, &im->image)) {
        log("[gpu] an image of format %u, %ux%u, bind %x cannot be made (%d)", c.format, c.width, c.height, c.bind, r);
        return {};
    }
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(g_dev, im->image, &r);
    if (pair) {
        i.format = i.format == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_B8G8R8A8_SRGB;
        VK(vkCreateImage(g_dev, &i, nullptr, &im->other));
        VkMemoryRequirements o;
        vkGetImageMemoryRequirements(g_dev, im->other, &o);
        r = {std::max(r.size, o.size), std::max(r.alignment, o.alignment), r.memoryTypeBits & o.memoryTypeBits};
    }
    im->memory = take_memory(r, g_uncompressed && r.size >= 256 << 10);
    for (VkImage x : {im->image, im->other})
        if (x) VK(vkBindImageMemory(g_dev, x, g_blocks[im->memory.block].memory, im->memory.offset));
    end_rendering();
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                           VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->image, {im->aspects(), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    for (VkImage x : {im->image, im->other})
        if (b.image = x; x) vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    // Windows hands out memory that is zero, and programs count on it. Here it can be what an image before left, or, with the
    // compression of Mali, what is no picture at all. Blocks cannot be cleared.
    if (im->format.block == 1 || im->format.decode) {
        barrier();
        const VkImageSubresourceRange all{im->aspects(), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        VkClearColorValue none{};
        if (lacks("zero")) none = {{1, 0, 1, 1}};
        const VkClearDepthStencilValue near{};
        if (im->aspects() & VK_IMAGE_ASPECT_COLOR_BIT) vkCmdClearColorImage(g_cmd, im->image, VK_IMAGE_LAYOUT_GENERAL, &none, 1, &all);
        else vkCmdClearDepthStencilImage(g_cmd, im->image, VK_IMAGE_LAYOUT_GENERAL, &near, 1, &all);
        barrier();
        g_dirty = true;
    }
    return im;
}

void create_image(const ImageCmd& c) {
    if (auto image = allocate_image(c)) g_images[c.id] = std::move(image);
}

std::shared_ptr<Image> temporary_image(const ImageCmd& c) {
    auto image = allocate_image(c);
    if (!image) return {};
    later([image] {
        vkDestroyImage(g_dev, image->image, nullptr);
        give_memory(image->memory);
    });
    return image;
}

VkImage temporary_color_image(u32 format, u32 width, u32 height, u32 samples) {
    ImageCmd c{};
    c.format = format;
    c.dimension = 2;
    c.width = width;
    c.height = height;
    c.mips = c.layers = 1;
    c.samples = samples;
    c.bind = 0x20;
    auto image = temporary_image(c);
    return image ? image->image : VK_NULL_HANDLE;
}

// A Vulkan device can support R8G8B8A8_SNORM as a sampled format without
// supporting it as a color attachment. Keep the resource in the original
// four-byte format so staging, UAVs, SRVs and typeless copies all agree.
// Fixed-function blends use a temporary attachment only when needed.
using hondows::graphics::SnormPass;

struct SnormPipeline {
    VkDescriptorSetLayout set = {};
    VkPipelineLayout layout = {};
    VkRenderPass pass = {};
    VkPipeline pipeline = {};
};

const SnormPipeline& snorm_pipeline(SnormPass op, u32 samples) {
    static std::unordered_map<u32, SnormPipeline> cache;
    auto& p = cache[u32(op) * 128 + samples];
    if (p.pipeline) return p;

    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo desc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
    VK(vkCreateDescriptorSetLayout(g_dev, &desc, nullptr, &p.set));
    p.layout = pipeline_layout(&p.set, 1);
    PassKey key{};
    key.color[0] = op == SnormPass::Load ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    key.samples = op == SnormPass::Resolve ? 1 : samples;
    p.pass = render_pass(key);
    auto module = [](const std::vector<u32>& spirv) {
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, spirv.size() * 4, spirv.data()};
        VkShaderModule result;
        VK(vkCreateShaderModule(g_dev, &info, nullptr, &result));
        return result;
    };
    const VkPipelineShaderStageCreateInfo stages[] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
         module(hondows::graphics::snorm_vertex()), "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
         module(hondows::graphics::snorm_fragment(op, samples)), "main", nullptr},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.lineWidth = 1.f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = samples_of(key.samples);
    ms.sampleShadingEnable = key.samples > 1;
    ms.minSampleShading = 1.f;
    VkPipelineColorBlendAttachmentState color{};
    color.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &color;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2, dynamic};
    VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.stageCount = 2;
    gi.pStages = stages;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pColorBlendState = &blend;
    gi.pDynamicState = &dy;
    gi.layout = p.layout;
    gi.renderPass = p.pass;
    VK(vkCreateGraphicsPipelines(g_dev, g_cache, 1, &gi, nullptr, &p.pipeline));
    for (const auto& stage : stages) vkDestroyShaderModule(g_dev, stage.module, nullptr);
    return p;
}

void snorm_transfer(SnormPass op, Image& raw, u32 mip, u32 layer, Image& work, u32 slice) {
    const auto& p = snorm_pipeline(op, op == SnormPass::Resolve ? raw.is.samples : work.is.samples);
    auto view = [](Image& image, u32 mip, u32 layer, u32 format, ViewKind kind) {
        ViewCmd c{};
        c.kind = kind;
        c.format = format;
        c.mip = mip;
        c.first = layer;
        c.mips = c.count = 1;
        return make_view(c, image, image.is.samples > 1 ? dxbc::Tex2DMS : dxbc::Tex2D, nullptr);
    };
    const bool store = op == SnormPass::Store;
    const auto bytes = view(raw, mip, layer, 28, store ? ViewKind::Target : ViewKind::Texture);
    const auto pixels = view(work, 0, slice, op == SnormPass::Resolve ? 28 : 10, store ? ViewKind::Texture : ViewKind::Target);
    if (!bytes || !pixels) {
        if (bytes) vkDestroyImageView(g_dev, bytes, nullptr);
        if (pixels) vkDestroyImageView(g_dev, pixels, nullptr);
        return;
    }
    const VkImageView target = store ? bytes : pixels;
    const VkExtent2D size{raw.width(mip), raw.height(mip)};
    const VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, p.pass, 1, &target,
                                     size.width, size.height, 1};
    VkFramebuffer fb;
    VK(vkCreateFramebuffer(g_dev, &fi, nullptr, &fb));
    later([fb, bytes, pixels] {
        vkDestroyFramebuffer(g_dev, fb, nullptr);
        vkDestroyImageView(g_dev, pixels, nullptr);
        vkDestroyImageView(g_dev, bytes, nullptr);
    });
    const VkDescriptorSet set = take_set(p.set);
    const VkDescriptorImageInfo src{VK_NULL_HANDLE, store ? pixels : bytes, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1,
                                     VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &src};
    vkUpdateDescriptorSets(g_dev, 1, &write, 0, nullptr);
    const VkRect2D area{{0, 0}, size};
    const VkViewport viewport{0, 0, float(size.width), float(size.height), 0, 1};
    const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, p.pass, fb, area, 0, nullptr};
    // Conversion triangles must not contribute to application queries.
    const bool active = std::any_of(std::begin(g_counting), std::end(g_counting), [](auto& s) { return bool(s); });
    if (active) split_queries();
    barrier();
    vkCmdBeginRenderPass(g_cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(g_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipeline);
    vkCmdBindDescriptorSets(g_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &set, 0, nullptr);
    vkCmdSetViewport(g_cmd, 0, 1, &viewport);
    vkCmdSetScissor(g_cmd, 0, 1, &area);
    vkCmdDraw(g_cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(g_cmd);
    barrier();
    touch_all();
    if (active && op == SnormPass::Load) start_queries();
}

void sync_snorm(View& v, bool store) {
    auto& image = *v.image;
    const SnormPass op = store ? SnormPass::Store : SnormPass::Load;
    if (image.is.dimension == 2) {
        for (u32 i = 0; i < v.snorm->is.layers; ++i)
            snorm_transfer(op, image, v.is.mip, v.is.first + i, *v.snorm, i);
        return;
    }
    // The conversion shader samples a 2D image. A 1D array layer or a
    // depth slice cannot be bound as that view on all Vulkan devices.
    ImageCmd plane = v.snorm->is;
    plane.format = 28;
    plane.layers = 1;
    auto bytes = allocate_image(plane);
    if (!bytes) return;
    const auto buffer = scratch(u64(v.width) * v.height * 4,
                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT).first;
    VkBufferImageCopy flat{};
    flat.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    flat.imageExtent = {v.width, v.height, 1};
    for (u32 i = 0; i < v.snorm->is.layers; ++i) {
        VkBufferImageCopy part = flat;
        part.imageSubresource.mipLevel = v.is.mip;
        if (image.is.dimension == 3) part.imageOffset.z = int(v.is.first + i);
        else part.imageSubresource.baseArrayLayer = v.is.first + i;
        if (store) snorm_transfer(op, *bytes, 0, 0, *v.snorm, i);
        barrier();
        vkCmdCopyImageToBuffer(g_cmd, store ? bytes->image : image.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, store ? &flat : &part);
        barrier();
        vkCmdCopyBufferToImage(g_cmd, buffer, store ? image.image : bytes->image, VK_IMAGE_LAYOUT_GENERAL, 1, store ? &part : &flat);
        if (!store) snorm_transfer(op, *bytes, 0, 0, *v.snorm, i);
    }
    barrier();
    later([bytes] {
        vkDestroyImage(g_dev, bytes->image, nullptr);
        give_memory(bytes->memory);
    });
}

void resolve_snorm(Image& from, Image& to, const CopyImageCmd& k, VkExtent3D extent) {
    ImageCmd image{};
    image.format = 28;
    image.dimension = 2;
    image.width = extent.width;
    image.height = extent.height;
    image.mips = image.layers = image.samples = 1;
    image.bind = 0x20;
    auto scratch = allocate_image(image);
    if (!scratch) return;
    snorm_transfer(SnormPass::Resolve, from, k.from_mip, k.from_layer, *scratch, 0);
    const VkImageCopy copy{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {VK_IMAGE_ASPECT_COLOR_BIT, k.to_mip, k.to_layer, 1}, {}, extent};
    vkCmdCopyImage(g_cmd, scratch->image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    later([scratch] {
        vkDestroyImage(g_dev, scratch->image, nullptr);
        give_memory(scratch->memory);
    });
    g_dirty = true;
}

void resolve_image(const CopyImageCmd& k) {
    Image *to = g_images.get(k.to), *from = g_images.get(k.from);
    if (!to || !from || to->deep || from->deep) return;
    const u32 format = k.format ? k.format : to->is.format;
    const VkFormat vk = format_of(format).color;
    if (vk == VK_FORMAT_UNDEFINED) return;

    outside();
    const VkExtent3D extent{to->width(k.to_mip), to->height(k.to_mip), 1};
    const VkImageSubresourceLayers source{VK_IMAGE_ASPECT_COLOR_BIT, k.from_mip, k.from_layer, 1};
    const VkImageSubresourceLayers destination{VK_IMAGE_ASPECT_COLOR_BIT, k.to_mip, k.to_layer, 1};
    const VkImageSubresourceLayers temporary{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    if (g_signed_target && format == 31) return resolve_snorm(*from, *to, k, extent);
    const bool cast_source = from->vk() != vk, cast_destination = to->vk() != vk;
    // Vulkan resolves use identical image formats, while DXGI can specify a typed resolve of a typeless image.
    const VkImage src = cast_source ? temporary_color_image(format, extent.width, extent.height, from->is.samples) : from->image;
    const VkImage dst = cast_destination ? temporary_color_image(format, extent.width, extent.height, 1) : to->image;
    if (!src || !dst) return;
    if (cast_source) {
        const VkImageCopy copy{source, {}, temporary, {}, extent};
        vkCmdCopyImage(g_cmd, from->image, VK_IMAGE_LAYOUT_GENERAL, src, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        barrier();
    }
    const VkImageResolve region{cast_source ? temporary : source, {}, cast_destination ? temporary : destination, {}, extent};
    vkCmdResolveImage(g_cmd, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    if (cast_destination) {
        barrier();
        const VkImageCopy copy{temporary, {}, destination, {}, extent};
        vkCmdCopyImage(g_cmd, dst, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    }
    g_dirty = true;
}

void blit_mips(const Image& im, u32 base, u32 mips, u32 first, u32 layers) {
    for (u32 m = base + 1; m < base + mips; ++m) {
        VkImageBlit b{};
        b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, first, layers};
        b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, first, layers};
        b.srcOffsets[1] = {int(im.width(m - 1)), int(im.height(m - 1)), int(im.depth(m - 1))};
        b.dstOffsets[1] = {int(im.width(m)), int(im.height(m)), int(im.depth(m))};
        vkCmdBlitImage(g_cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
        barrier();
    }
}

void drop_image(const std::shared_ptr<Image>& im) {
    later([im] {
        for (const auto& spare : im->spare_views) vkDestroyImageView(g_dev, spare.second, nullptr);
        vkDestroyImage(g_dev, im->image, nullptr);
        vkDestroyImage(g_dev, im->other, nullptr);
        give_memory(im->memory);
    });
}

void copy_mip(const Image& src, u32 src_mip, u32 src_layer, const Image& dst, u32 dst_mip, u32 dst_layer) {
    const VkImageCopy copy{{VK_IMAGE_ASPECT_COLOR_BIT, src_mip, src_layer, 1}, {},
                           {VK_IMAGE_ASPECT_COLOR_BIT, dst_mip, dst_layer, 1}, {}, src.extent(src_mip)};
    vkCmdCopyImage(g_cmd, src.image, VK_IMAGE_LAYOUT_GENERAL, dst.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}

void generate_mips(const View& v) {
    if (!v.image || !v.view || v.is.mips < 2) return;
    const Image& im = *v.image;
    if (im.deep || im.is.samples > 1) return;
    const u32 base = v.is.mip, mips = v.is.mips;
    const u32 first = im.is.dimension == 3 ? 0 : v.is.first;
    const u32 layers = im.is.dimension == 3 ? 1 : std::max(1u, v.is.count);
    outside();
    if (im.vk() == v.format) {
        blit_mips(im, base, mips, first, layers);
        return;
    }

    // The blit filters in the image format. For a reinterpreted view, copy raw
    // texels to an image of the view format and filter there. Reuse one layer.
    const Format format = format_of(v.is.format);
    constexpr VkFormatFeatureFlags blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    VkFormatProperties properties;
    vkGetPhysicalDeviceFormatProperties(g_physical, v.format, &properties);
    if (im.format.block != 1 || format.block != 1 || im.format.bytes != format.bytes ||
        (properties.optimalTilingFeatures & blit_features) != blit_features) {
        log("[gpu] cannot generate mipmaps for view format %u of image format %u", v.is.format, im.is.format);
        return;
    }
    ImageCmd command{};
    command.format = v.is.format;
    command.dimension = im.is.dimension;
    command.width = im.width(base);
    command.height = im.height(base);
    command.depth = im.depth(base);
    command.mips = mips;
    command.layers = command.samples = 1;
    const auto typed = temporary_image(command);
    if (!typed) return;

    for (u32 layer = first; layer < first + layers; ++layer) {
        copy_mip(im, base, layer, *typed, 0, 0);
        barrier();
        blit_mips(*typed, 0, mips, 0, 1);
        for (u32 mip = 1; mip < mips; ++mip)
            copy_mip(*typed, mip, 0, im, base + mip, layer);
        barrier();
    }
}

static std::shared_ptr<Image> g_resolve_image;

static Image* resolve_target(const Image& im) {
    if (!g_resolve_image || g_resolve_image->is.format != im.is.format ||
        g_resolve_image->is.width != im.is.width || g_resolve_image->is.height != im.is.height) {
        if (g_resolve_image) drop_image(g_resolve_image);
        ImageCmd r = im.is;
        r.samples = 1, r.mips = r.layers = 1, r.bind = 0x28;
        g_resolve_image = allocate_image(r);
    }
    return g_resolve_image.get();
}

void present(const PresentCmd& c) {
    if (!c.width || !c.height) return;
    Image* im = g_images.get(c.image);
    if (!im) return;
    outside();
    VkImage from = im->image;
    const bool msaa = im->is.samples > 1;
    if (msaa) {
        Image* flat = resolve_target(*im);
        if (!flat) return;
        VkImageResolve q{{VK_IMAGE_ASPECT_COLOR_BIT, 0, c.layer, 1}, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {c.width, c.height, 1}};
        vkCmdResolveImage(g_cmd, from, VK_IMAGE_LAYOUT_GENERAL, flat->image, VK_IMAGE_LAYOUT_GENERAL, 1, &q);
        barrier();
        from = flat->image;
    }
    VkBufferImageCopy r{};
    r.bufferOffset = c.to.offset;
    r.bufferRowLength = c.pitch / im->format.bytes;
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, msaa ? 0 : c.layer, 1};
    r.imageExtent = {c.width, c.height, 1};
    u64 bytes = u64(c.pitch) * c.height;
    track(c.to, u64(c.pitch) * (c.height - 1) + u64(c.width) * im->format.bytes, true);
    sync_range(c.to, bytes, true);
    vkCmdCopyImageToBuffer(g_cmd, from, VK_IMAGE_LAYOUT_GENERAL, g_arenas[c.to.arena].buffer, 1, &r);
    if (msaa) barrier();  // ensure copy completes before the next present reuses g_resolve_image
    g_dirty = true;
    g_now->read_at.push_back(c.to);
    g_now->read_size.push_back(bytes);
    g_batch.presented();
}

// ClearUnorderedAccessViewUint writes the low bits of each channel.
u32 uint_clear_format(u32 dxgi, VkClearColorValue& value) {
    auto& v = value.uint32;
    u32 format = 0, mask = ~0u;
    switch (multisample_family(dxgi)) {
    case 1: return 3;   // RGBA32
    case 5: return 7;   // RGB32
    case 9: format = 12; mask = 0xffff; break;  // RGBA16
    case 15: return 17;  // RG32
    case 23:  // RGB10A2
        v[3] &= 3;
        format = 25;
        mask = 0x3ff;
        break;
    case 26:  // R11G11B10
        v[0] = (v[0] & 0x7ff) | ((v[1] & 0x7ff) << 11) | ((v[2] & 0x3ff) << 22);
        return 42;  // Pack the channels into R32_UINT.
    case 27: format = 30; mask = 0xff; break;  // RGBA8
    case 33: format = 36; mask = 0xffff; break;  // RG16
    case 39: return 42;  // R32
    case 48: format = 50; mask = 0xff; break;  // RG8
    case 53: format = 57; mask = 0xffff; break;  // R16
    case 65: v[0] = v[3]; [[fallthrough]];  // A8
    case 60: format = 62; mask = 0xff; break;  // R8
    case 85:  // B5G6R5
        v[0] = ((v[0] & 31) << 11) | ((v[1] & 63) << 5) | (v[2] & 31);
        return 57;
    case 86:  // B5G5R5A1
        v[0] = ((v[3] & 1) << 15) | ((v[0] & 31) << 10) | ((v[1] & 31) << 5) | (v[2] & 31);
        return 57;
    case 90: case 92:  // BGRA8 and BGRX8
        v[0] = ((v[3] & 255) << 24) | ((v[0] & 255) << 16) | ((v[1] & 255) << 8) | (v[2] & 255);
        return 42;
    case 115:  // B4G4R4A4
        v[0] = ((v[3] & 15) << 12) | ((v[0] & 15) << 8) | ((v[1] & 15) << 4) | (v[2] & 15);
        return 57;
    default: return 0;
    }
    for (u32& component : v) component &= mask;
    return format;
}

u32 uav_clear_color(u32 format, const ClearCmd& command, VkClearColorValue& value) {
    if (command.flags & 1) {
        std::memcpy(value.uint32, command.u, sizeof(value.uint32));
        return uint_clear_format(format, value);
    }
    std::memcpy(value.float32, command.f, sizeof(value.float32));
    if (g_alpha_in_red && format == 65) value.float32[0] = command.f[3];
    return format;
}

void clear_image_uav(const View& view, const ClearCmd& command) {
    const Image& image = *view.image;
    const u32 mip = view.is.mip, first = view.is.first;
    if (image.deep || image.format.block != 1 || image.is.samples > 1 || mip >= image.is.mips) return;
    const bool volume = image.is.dimension == 3;
    const u32 layers = volume ? image.depth(mip) : image.is.layers;
    if (first >= layers) return;
    const u32 count = std::min(std::max(1u, view.is.count), layers - first);

    VkClearColorValue value{};
    const u32 format = uav_clear_color(view.is.format, command, value);
    const auto typed_format = format_of(format);
    if (!typed_format.color || typed_format.bytes != image.format.bytes || typed_format.block != 1) {
        log("[gpu] cannot clear UAV format %u of image format %u", view.is.format, image.is.format);
        return;
    }

    const bool whole_depth = first == 0 && count == layers;
    if (image.vk() == typed_format.color && (!volume || whole_depth)) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, volume ? 0 : first, volume ? 1 : count};
        vkCmdClearColorImage(g_cmd, image.image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
        return;
    }

    // Clear in the view's encoding and copy the bits into each selected slice.
    // Vulkan's direct image clear cannot address individual slices of a 3D mip.
    ImageCmd scratch{};
    scratch.format = format;
    scratch.dimension = image.is.dimension;
    scratch.width = image.width(mip);
    scratch.height = image.height(mip);
    scratch.depth = scratch.mips = scratch.layers = scratch.samples = 1;
    const auto typed = temporary_image(scratch);
    if (!typed) return;

    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(g_cmd, typed->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    barrier();
    std::vector<VkImageCopy> copies(count);
    for (u32 i = 0; i < count; ++i) {
        const u32 slice = first + i;
        auto& copy = copies[i];
        copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, volume ? 0 : slice, 1};
        copy.dstOffset.z = volume ? int32_t(slice) : 0;
        copy.extent = {scratch.width, scratch.height, 1};
    }
    vkCmdCopyImage(g_cmd, typed->image, VK_IMAGE_LAYOUT_GENERAL, image.image, VK_IMAGE_LAYOUT_GENERAL,
                   count, copies.data());
}

void clear_uav(const ClearCmd& c) {
    View* v = g_views.get(c.view);
    if (!v) return;
    outside();
    g_dirty = true;
    if (v->image) return clear_image_uav(*v, c);

    Buffer* b = use_buffer(v->is.resource, true);
    if (!b) return;
    const auto& view = v->is;
    const auto f = format_of(view.format);
    const bool raw = view.flags & 1, structured = !raw && !view.format;
    const u32 unit = raw ? 4 : structured ? b->stride : f.bytes;
    const u64 first = u64(view.first) * unit, size = u64(view.count) * unit;
    if (!size || first > b->size || size > b->size - first) return;
    const VkBuffer dst = b->vk();
    const u64 offset = b->at.offset + first;
    const bool aligned = !((offset | size) & 3);
    // Raw and structured clears repeat the first DWORD, even across a
    // structure with several fields. Typed clears use *each* channel.
    if (raw || structured || multisample_family(view.format) == 39 ||
        (aligned && !(c.u[0] | c.u[1] | c.u[2] | c.u[3]))) {
        if (aligned) vkCmdFillBuffer(g_cmd, dst, offset, size, c.u[0]);
        return;
    }

    VkClearColorValue value{};
    const u32 format = uav_clear_color(view.format, c, value);
    const auto typed = format_of(format);
    if (!typed.color || typed.block != 1 || typed.bytes != unit) return;

    // Preserve the fill fast path for packed integers and copy 32-bit
    // channels bit for bit, including floating point NaNs and signed zero.
    u32 texel[4]{};
    bool packed = aligned;
    if (c.flags & 1) {
        const auto& u = value.uint32;
        switch (format) {
        case 3: case 7: case 17: case 42: std::memcpy(texel, u, unit); break;
        case 12: texel[0] = u[0] | (u[1] << 16); texel[1] = u[2] | (u[3] << 16); break;
        case 25: texel[0] = u[0] | (u[1] << 10) | (u[2] << 20) | (u[3] << 30); break;
        case 30: texel[0] = u[0] | (u[1] << 8) | (u[2] << 16) | (u[3] << 24); break;
        case 36: texel[0] = u[0] | (u[1] << 16); break;
        case 50: texel[0] = (u[0] | (u[1] << 8)) * 0x10001u; break;
        case 57: texel[0] = u[0] * 0x10001u; break;
        case 62: texel[0] = u[0] * 0x1010101u; break;
        default: packed = false; break;
        }
    } else {
        const u32 family = multisample_family(format);
        if (family == 1 || family == 5 || family == 15) std::memcpy(texel, value.float32, unit);
        else packed = false;
    }
    if (packed) {
        if (unit <= 4 || std::all_of(texel + 1, texel + unit / 4, [&](u32 u) { return u == texel[0]; })) {
            vkCmdFillBuffer(g_cmd, dst, offset, size, texel[0]);
            return;
        }
        std::vector<u8> chunk(std::min<u64>(size, 65536 / unit * unit));
        for (size_t i = 0; i < chunk.size(); i += unit) std::memcpy(chunk.data() + i, texel, unit);
        for (u64 at = 0; at < size; at += chunk.size())
            vkCmdUpdateBuffer(g_cmd, dst, offset + at, std::min<u64>(chunk.size(), size - at), chunk.data());
        return;
    }

    // Vulkan can encode half, normalized and packed floats in a typed clear.
    // Image-to-buffer copies also address exact R8/R16 texel ranges on the
    // graphics queue. Rounding either end to a DWORD would touch adjacent data.
    ImageCmd row{};
    row.format = format;
    row.dimension = 2;
    row.width = std::min(view.count, 4096u);
    row.height = row.depth = row.mips = row.layers = row.samples = 1;
    const auto source = temporary_image(row);
    if (!source) return;
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(g_cmd, source->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    barrier();
    VkBufferImageCopy copies[32]{};
    for (u32 at = 0; at < view.count;) {
        u32 n = 0;
        while (at < view.count && n < std::size(copies)) {
            auto& copy = copies[n++];
            copy.bufferOffset = offset + u64(at) * unit;
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {std::min(row.width, view.count - at), 1, 1};
            at += copy.imageExtent.width;
        }
        vkCmdCopyImageToBuffer(g_cmd, source->image, VK_IMAGE_LAYOUT_GENERAL, dst, n, copies);
    }
}

VkSampler make_sampler(const SamplerCmd& c, SamplerState* state = nullptr) {
    VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    // D3D11_FILTER: mip 0x1, magnification 0x4, minification 0x10, anisotropic 0x40, comparison 0x80
    bool aniso = c.filter & 0x40;
    i.minFilter = (c.filter & 0x10) || aniso ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    i.magFilter = (c.filter & 0x4) || aniso ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    i.mipmapMode = (c.filter & 0x1) || aniso ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    i.anisotropyEnable = aniso;
    i.maxAnisotropy = std::clamp(float(c.anisotropy), 1.f, g_props.limits.maxSamplerAnisotropy);
    static constexpr VkSamplerAddressMode kModes[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
                                                      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE};
    i.addressModeU = kModes[c.address[0] % 6];
    i.addressModeV = kModes[c.address[1] % 6];
    i.addressModeW = kModes[c.address[2] % 6];
    i.mipLodBias = c.lod_bias;
    i.compareEnable = (c.filter & 0x80) != 0;
    i.compareOp = c.func ? VkCompareOp(c.func - 1) : VK_COMPARE_OP_NEVER;
    i.minLod = std::max(0.f, c.min_lod);
    i.maxLod = std::max(i.minLod, c.max_lod);
    if (state && i.compareEnable) {
        auto& p = state->comparison;
        p.func = c.func;
        p.filter = c.filter;
        p.address[0] = c.address[0], p.address[1] = c.address[1];
        if (c.address[0] == 4 || c.address[1] == 4) memcpy(&p.border, c.border, sizeof p.border);
        p.min_lod = i.minLod;
    }
    i.borderColor = c.border[0] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : c.border[3] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    VkSamplerCustomBorderColorCreateInfoEXT own{VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    bool rgb = c.border[0] == c.border[1] && c.border[1] == c.border[2], plain = rgb && ((c.border[0] == 0 && (c.border[3] == 0 || c.border[3] == 1)) || (c.border[0] == 1 && c.border[3] == 1));
    if (!plain && (c.address[0] == 4 || c.address[1] == 4 || c.address[2] == 4)) {
        if (g_custom_border) {
            memcpy(own.customBorderColor.float32, c.border, 16);
            i.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
            i.pNext = &own;
        } else if (state && !(c.filter & 0x100) &&
                   (!i.compareEnable || (c.func >= 2 && c.func <= 7 && c.border[0] != 0 && c.border[0] != 1))) {
            // Keep the comparison operation in both native samplers. A
            // comparison border is a depth, not a filtered output color.
            if (i.compareEnable) state->border.compare = c.func;
            memcpy(state->border.bits.data(), c.border, sizeof c.border);
            i.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
            VK(vkCreateSampler(g_dev, &i, nullptr, &state->white));
            i.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        }
    }
    VkSampler s;
    VK(vkCreateSampler(g_dev, &i, nullptr, &s));
    return s;
}

template <typename T>
void destroy_later(Table<T>& t, u32 id) {
    if (id < t.at.size() && t.at[id]) {
        later([o = std::move(t.at[id])] {});
        t.at[id] = nullptr;
    }
}

// DXGI has already presented buffer 0. Move its GPU contents to the
// last slot and advance the others without any GPU copies or readbacks.
// Views stay bound to their logical slot, including SRVs used by draws
// immediately after Present. Only swap-chain views participate.
void rotate_images(const RotateImagesCmd& cmd) {
    Image* chain[16]{};
    if (cmd.count < 2 || cmd.count > 16) return;
    for (u32 i = 0; i < cmd.count; ++i) {
        auto* im = g_images.get(cmd.images[i]);
        if (!im || im->deep || im->format.decode) return;
        for (u32 j = 0; j < i; ++j) if (chain[j] == im) return;
        chain[i] = im;
        const auto& a = chain[0]->is;
        const auto& b = im->is;
        if (a.format != b.format || a.width != b.width || a.height != b.height || a.depth != b.depth ||
            a.layers != b.layers || a.mips != b.mips || a.samples != b.samples) return;
    }
    outside();
    for (u32 i = 0; i < cmd.count; ++i) {
        auto& im = *chain[i];
        for (u32 id : im.views) {
            auto& v = *g_views.get(id);
            if (v.view) im.spare_views.emplace_back(v.is, v.view);
            v.view = {};
            if (!v.other.empty()) {
                later([extra = std::move(v.other)] {
                    for (const auto& x : extra) vkDestroyImageView(g_dev, x.second, nullptr);
                });
                v.other.clear();
            }
        }
        if (!i) continue;
        auto& prev = *chain[i - 1];
        std::swap(prev.image, im.image);
        std::swap(prev.memory, im.memory);
        std::swap(prev.other, im.other);
        prev.spare_views.swap(im.spare_views);
    }
    for (u32 i = 0; i < cmd.count; ++i) {
        auto& im = *chain[i];
        for (u32 id : im.views) {
            auto& v = *g_views.get(id);
            auto c = v.is;
            auto found = std::find_if(im.spare_views.begin(), im.spare_views.end(), [&](const auto& spare) {
                const auto& x = spare.first;
                return x.kind == c.kind && x.format == c.format && x.dimension == c.dimension &&
                    x.first == c.first && x.count == c.count && x.mip == c.mip && x.mips == c.mips && x.flags == c.flags;
            });
            if (found != im.spare_views.end()) {
                v.view = found->second;
                im.spare_views.erase(found);
            } else {
                if (v.signed8) c.format = 28;
                v.view = make_view(c, im, c.dimension, &v.format);
            }
        }
        // A resize or application which continually changes view types
        // should not leave old handles behind for the chain's lifetime.
        while (im.spare_views.size() > 16) {
            later([v = im.spare_views.back().second] { vkDestroyImageView(g_dev, v, nullptr); });
            im.spare_views.pop_back();
        }
    }
    touch_all();
}

// ---- the commands ----

template <typename T>
const T& as(const Command* c) { return *static_cast<const T*>(c); }


void run(const Command* c) {
    // Keep query scratch bounded even if the guest leaves a query open
    // indefinitely. Break only between commands, using the previous serial
    // so this internal submission cannot signal a guest fence early.
    if (g_now->statistics_bytes >= 8u << 20 && c->op != Op::Flush) flush(g_flushed);
    static bool previous_flush = false;
    if (c->op != Op::Pad && c->op != Op::Flush) previous_flush = false;
    auto& x = *g_ctx;
    switch (c->op) {
    case Op::Pad: break;
    case Op::Flush: {
        const auto serial = as<FlushCmd>(c).serial;
        if (!previous_flush || !fold_empty_flush(serial)) flush(serial);
        previous_flush = true;
        break;
    }
    case Op::Context: {
        g_batch = {};
        auto& k = as<ContextCmd>(c);
        flush_clears();
        end_rendering();
        split_queries();
        if (k.end) {
            g_contexts.erase(k.id);
            g_ctx = nullptr;
            if (g_contexts.empty()) g_contexts[0] = std::make_unique<Context>();
            g_ctx = g_contexts.begin()->second.get();
        } else {
            auto& p = g_contexts[k.id];
            if (!p) p = std::make_unique<Context>();
            g_ctx = p.get();
        }
        touch_all();
        break;
    }
    case Op::Present: present(as<PresentCmd>(c)); break;
    case Op::RotateImages: rotate_images(as<RotateImagesCmd>(c)); break;

    case Op::CreateImage: create_image(as<ImageCmd>(c)); break;
    case Op::DestroyImage: {
        u32 id = as<ObjectCmd>(c).id;
        flush_clears();
        if (auto im = g_images[id]) {
            g_images[id] = nullptr;
            drop_image(im);
        }
        break;
    }
    case Op::CreateBuffer: {
        auto& k = as<BufferCmd>(c);
        auto b = std::make_shared<Buffer>();
        *b = {k.at, k.size_bytes, k.bind & ~kLocalBuffer, k.stride, {}};
        if (k.bind & kLocalBuffer) {
            b->local = make_local_buffer(k.size_bytes, b->bind, k.at);
            b->at = {};  // local storage starts at byte zero and has no CPU cache range
        }
        g_buffers[k.id] = b;
        break;
    }
    case Op::MoveBuffer: {
        auto& k = as<BufferCmd>(c);
        if (Buffer* b = g_buffers.get(k.id)) {
            b->at = k.at;
            if (b->bind & 3) g_rec.vertices = true;  // vertices or indices; constants are looked up for every draw
            // WRITE_DISCARD can rename a bound stream without another IASetVertexBuffers.
            if ((b->bind & 1) && x.fetch_slots) {
                for (u32 mask = x.fetch_slots; mask; mask &= mask - 1) {
                    if (x.vertex[__builtin_ctz(mask)].buffer == k.id)
                        x.stage[1].dirty = g_rec.pipeline_dirty = true;
                }
            }
            if (b->bind & 0x88)
                for (auto& s : x.stage) s.dirty = true;
        }
        break;
    }
    case Op::DestroyBuffer: destroy_later(g_buffers, as<ObjectCmd>(c).id); break;
    case Op::CreateView: create_view(as<ViewCmd>(c)); break;
    case Op::DestroyView: {
        u32 id = as<ObjectCmd>(c).id;
        flush_clears();
        if (auto v = g_views[id]) {
            if (v->signed8) end_rendering();
            if (v->image) std::erase(v->image->views, id);
            g_views[id] = nullptr;
            if (v->counter) g_local_counters.erase({v->is.counter.arena, v->is.counter.offset});
            later([v] {
                if (v->view) vkDestroyImageView(g_dev, v->view, nullptr);
                if (v->snorm_view) vkDestroyImageView(g_dev, v->snorm_view, nullptr);
                if (v->snorm) {
                    vkDestroyImage(g_dev, v->snorm->image, nullptr);
                    give_memory(v->snorm->memory);
                }
                for (VkBufferView x : v->texels) vkDestroyBufferView(g_dev, x, nullptr);
                for (auto& [d, o] : v->other) vkDestroyImageView(g_dev, o, nullptr);
            });
        }
        break;
    }
    case Op::CreateShader: {
        auto& k = as<ShaderCmd>(c);
        auto s = std::make_shared<Shader>();
        auto* code = reinterpret_cast<const u32*>(&k + 1);
        s->code.assign(code, code + k.words);
        auto* so = reinterpret_cast<const StreamEntry*>(code + k.words);
        for (u32 i = 0; i < k.so_count; ++i) s->add_output({so[i].stream, so[i].reg, so[i].first, so[i].count, so[i].slot, so[i].offset});
        memcpy(s->so_stride, k.so_stride, sizeof k.so_stride);
        s->raster_stream = k.raster_stream;
        s->stage = dxbc::Stage(s->code[0] >> 16);
        if (s->stage == dxbc::Stage::Vertex || s->stage == dxbc::Stage::Geometry || s->stage == dxbc::Stage::Domain)
            s->distances = !g_can.vertexPipelineStoresAndAtomics && !g_can.pipelineStatisticsQuery &&
                dxbc::writes_distances(s->code.data(), u32(s->code.size()));
        s->split_streams();
        g_shaders[k.id] = s;
        break;
    }
    case Op::DestroyShader: {  // its pipelines stay in the table: they are few, and their keys must not come back
        u32 id = as<ObjectCmd>(c).id;
        static std::vector<std::shared_ptr<Shader>> kept;
        if (g_shaders.get(id)) kept.push_back(g_shaders[id]);
        g_shaders[id] = nullptr;
        break;
    }
    case Op::CreateLayout: {
        auto& k = as<LayoutCmd>(c);
        auto l = std::make_shared<InputLayout>();
        auto* e = reinterpret_cast<const LayoutElement*>(&k + 1);
        l->elements.assign(e, e + k.count);
        u32 declared = 0;
        const auto& limits = g_props.limits;
        for (auto& x : l->elements) {
            if (l->binding(x.slot) == l->slots.size()) l->slots.push_back(x.slot);
#ifdef __OHOS__
            if (x.slot >= 32 || x.reg >= 32) continue;
            declared |= 1u << x.reg;
            // D3D11 accepts 32 attributes and bindings. Keep those the
            // host can fetch natively, even if they share a buffer with
            // an attribute above the last supported location.
            if (x.reg >= limits.maxVertexInputAttributes || l->binding(x.slot) >= limits.maxVertexInputBindings ||
                x.offset > limits.maxVertexInputAttributeOffset ||
                (x.per_instance && (x.step > g_divisor_limit || (!x.step && !g_zero_divisor)))) {
                l->fetch_slots |= 1u << x.slot;
                l->fetch_regs |= 1u << x.reg;
            }
#endif
        }
#ifdef __OHOS__
        if (l->slots.size() >= limits.maxVertexInputBindings) l->zero_inputs = ~declared;
        else if (limits.maxVertexInputAttributes < 32)
            l->zero_inputs = ~declared & (~0u << limits.maxVertexInputAttributes);
#endif
        g_layouts[k.id] = l;
        break;
    }
    case Op::DestroyLayout: break;  // the driver does not give the number out again: pipelines are kept by it
    case Op::CreateBlend: g_blends[as<BlendCmd>(c).id] = std::make_shared<State<BlendCmd>>(State<BlendCmd>{as<BlendCmd>(c)}); break;
    case Op::DestroyBlend: g_blends[as<ObjectCmd>(c).id] = nullptr; break;
    case Op::CreateDepth: g_depths[as<DepthCmd>(c).id] = std::make_shared<State<DepthCmd>>(State<DepthCmd>{as<DepthCmd>(c)}); break;
    case Op::DestroyDepth: g_depths[as<ObjectCmd>(c).id] = nullptr; break;
    case Op::CreateRaster: g_rasters[as<RasterCmd>(c).id] = std::make_shared<State<RasterCmd>>(State<RasterCmd>{as<RasterCmd>(c)}); break;
    case Op::DestroyRaster: g_rasters[as<ObjectCmd>(c).id] = nullptr; break;
    case Op::CreateSampler: {
        auto s = std::make_shared<SamplerState>();
        s->sampler = make_sampler(as<SamplerCmd>(c), s.get());
        g_samplers[as<SamplerCmd>(c).id] = s;
        break;
    }
    case Op::DestroySampler: {
        u32 id = as<ObjectCmd>(c).id;
        if (auto s = g_samplers[id]) later([s] {
            if (s->white) vkDestroySampler(g_dev, s->white, nullptr);
            vkDestroySampler(g_dev, s->sampler, nullptr);
        });
        g_samplers[id] = nullptr;
        break;
    }

    case Op::ImageUpload:
    case Op::ImageReadback: {
        auto& k = as<TransferCmd>(c);
        Image* im = g_images.get(k.image);
        if (!im) break;
        bool up = c->op == Op::ImageUpload;
        outside();
        if (im->format.decode) {
            if (!transfer_decoded(k, *im, up)) log("[gpu] invalid BC transfer for format %u", im->is.format);
            else if (up) g_dirty = true;
            break;
        }
        if (im->aspects() & VK_IMAGE_ASPECT_STENCIL_BIT) {
            if (transfer_depth_stencil(k, *im, up)) g_dirty = true;
            else log("[gpu] invalid packed depth-stencil transfer");
            break;
        }
        auto r = region(k, *im);
        if (g_arenas[k.at.arena].sync_cache && k.w && k.h && k.d) {
            // A subrectangle may start part way into a row. Stop at the last block copied.
            const u32 block = im->format.block;
            const u64 rows = (u64(k.h) + block - 1) / block;
            const u64 row = (u64(k.w) + block - 1) / block * im->format.bytes;
            const u64 pitch = k.row_pitch ? k.row_pitch : row;
            const u64 slice = k.slice_pitch ? k.slice_pitch : pitch * rows;
            track(k.at, slice * (k.d - 1) + pitch * (rows - 1) + row, !up);
        }
        u64 bytes = u64(k.slice_pitch ? k.slice_pitch : k.row_pitch) * k.d;
        sync_range(k.at, bytes, true);
        VkBuffer b = g_arenas[k.at.arena].buffer;
        if (up) vkCmdCopyBufferToImage(g_cmd, b, im->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        else {
            vkCmdCopyImageToBuffer(g_cmd, im->image, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r);
            g_now->read_at.push_back(k.at);
            g_now->read_size.push_back(bytes);
        }
        g_dirty = true;
        break;
    }
    case Op::CopyBuffer: {
        auto& k = as<CopyBufferCmd>(c);
        Buffer *to = g_buffers.get(k.to), *from = g_buffers.get(k.from);
        if (!to || !k.bytes) break;
        outside();
        Place src = from ? Place{from->at.arena, from->at.offset + k.from_offset} : k.place, dst{to->at.arena, to->at.offset + k.to_offset};
        track(src, k.bytes);
        track(dst, k.bytes, true);
        sync_range(src, k.bytes, true);
        sync_range(dst, k.bytes, true);
        VkBufferCopy r{src.offset, dst.offset, k.bytes};
        vkCmdCopyBuffer(g_cmd, from ? from->vk() : g_arenas[src.arena].buffer, to->vk(), 1, &r);
        if (g_arenas[dst.arena].cached) g_now->read_at.push_back(dst), g_now->read_size.push_back(k.bytes);
        g_dirty = true;
        break;
    }
    case Op::CopyImage: {
        auto& k = as<CopyImageCmd>(c);
        Image *to = g_images.get(k.to), *from = g_images.get(k.from);
        if (!to || !from) break;
        outside();
        VkImageCopy r{{from->aspects(), k.from_mip, k.from_layer, 1}, {int(k.fx), int(k.fy), int(k.fz)}, {to->aspects(), k.to_mip, k.to_layer, 1}, {int(k.x), int(k.y), int(k.z)}, {k.w, k.h, k.d}};
        if (to->format.decode || from->format.decode) {
            if (to->format.decode != from->format.decode) {
                log("[gpu] incompatible BC copy from %u to %u", from->is.format, to->is.format);
                break;
            }
            auto src = encoded_rows(*from, k.from_mip, k.from_layer, k.fx, k.fy, k.fz, k.w, k.h, k.d);
            auto dst = encoded_rows(*to, k.to_mip, k.to_layer, k.x, k.y, k.z, k.w, k.h, k.d);
            if (!src || !dst) break;
            copy_blocks(dst, src, (k.w + 3) / 4 * to->format.bytes, (k.h + 3) / 4, k.d);
            r.extent.width = std::min({k.w, from->width(k.from_mip) - k.fx, to->width(k.to_mip) - k.x});
            r.extent.height = std::min({k.h, from->height(k.from_mip) - k.fy, to->height(k.to_mip) - k.y});
        }
        if (to->deep != from->deep) {
            // D3D permits bitwise copies between colour and depth members
            // of one typeless family. Vulkan image copies cannot change
            // aspects. Keep the intermediate bytes on the GPU, including
            // when the destination will be sampled in this submission.
            const auto& depth = from->deep ? *from : *to;
            const auto& color = from->deep ? *to : *from;
            const u32 fmt = color.is.format;
            const bool r16 = depth.vk() == VK_FORMAT_D16_UNORM && fmt >= 53 && fmt <= 59;
            const bool r32 = depth.vk() == VK_FORMAT_D32_SFLOAT && fmt >= 39 && fmt <= 43;
            auto full = [&](const Image& im, VkImageSubresourceLayers sub, VkOffset3D off) {
                return im.is.samples <= 1 && sub.mipLevel < im.is.mips && sub.baseArrayLayer < im.is.layers
                    && !off.x && !off.y && !off.z && k.w == im.width(sub.mipLevel)
                    && k.h == im.height(sub.mipLevel) && k.d == im.depth(sub.mipLevel);
            };
            if ((!r16 && !r32) || !full(*from, r.srcSubresource, r.srcOffset)
                || !full(*to, r.dstSubresource, r.dstOffset)) break;
            const u64 bytes = u64(k.w) * k.h * k.d * depth.format.bytes;
            if (!bytes || bytes > 0xffffffffu) break;
            auto temp = make_local_buffer(u32(bytes), 0, {}, false);
            const VkBufferImageCopy src{0, 0, 0, r.srcSubresource, r.srcOffset, r.extent};
            const VkBufferImageCopy dst{0, 0, 0, r.dstSubresource, r.dstOffset, r.extent};
            vkCmdCopyImageToBuffer(g_cmd, from->image, VK_IMAGE_LAYOUT_GENERAL, temp->buffer, 1, &src);
            const VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, temp->buffer, 0, bytes};
            vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 1, &barrier, 0, nullptr);
            vkCmdCopyBufferToImage(g_cmd, temp->buffer, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &dst);
            later([temp] {});
        } else {
            vkCmdCopyImage(g_cmd, from->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        }
        g_dirty = true;
        break;
    }
    case Op::Resolve: resolve_image(as<CopyImageCmd>(c)); break;
    case Op::GenerateMips:
        if (View* v = g_views.get(as<ObjectCmd>(c).id)) generate_mips(*v);
        break;

    case Op::VertexBuffers: {
        auto& k = as<VertexBuffersCmd>(c);
        memcpy(x.vertex + k.start, &k + 1, k.count * sizeof(VertexBuffer));
        if (x.fetch_slots) {
            for (u32 i = 0; i < k.count; ++i)
                if (x.fetch_slots & (1u << (k.start + i)))
                    x.stage[1].dirty = g_rec.pipeline_dirty = true;
        }
        g_rec.vertices = true;
        break;
    }
    case Op::IndexBuffer: {
        auto& k = as<IndexBufferCmd>(c);
        x.index = k.buffer, x.index_format = k.format, x.index_offset = k.offset;
        g_rec.vertices = true;
        break;
    }
    case Op::Topology: x.topology = as<ObjectCmd>(c).id; g_rec.pipeline_dirty = true; break;
    case Op::Layout: {
        x.layout = as<ObjectCmd>(c).id;
        const auto* layout = g_layouts.get(x.layout);
        x.fetch_slots = layout ? layout->fetch_slots : 0;
        if (x.fetch_slots) x.stage[1].dirty = true;
        g_rec.pipeline_dirty = g_rec.vertices = true;
        break;
    }
    case Op::Shader: {
        auto& k = as<ObjectCmd>(c);
        x.stage[k.value].shader = k.id;
        if (k.value == 1 || k.value == 2 || k.value == 4) {
            const auto* s = g_shaders.get(k.id);
            const auto bit = 1u << k.value;
            if (s && s->distances) x.distance_stages |= bit;
            else x.distance_stages &= ~bit;
        }
        if (k.value == 2) {
            const Shader* gs = g_shaders.get(k.id);
            x.passes = gs && !gs->passes.empty() ? &gs->passes : nullptr;
        }
        g_rec.pipeline_dirty = true;
        break;
    }
    case Op::Constants: {
        auto& k = as<BindCmd>(c);
        auto* ids = reinterpret_cast<const u32*>(&k + 1);
        // D3D11.3 section 5.3.4.3.2 permits a window past either end
        // of a buffer. Out-of-window constants must read as zero.
        auto& s = x.stage[k.stage];
        for (u32 i = 0; i < k.count && k.start + i < 16; ++i) {
            const u32 slot = k.start + i;
            const u32 first = k.parts ? ids[k.count + i] : 0;
            const u32 count = k.parts >= 2 ? ids[2 * k.count + i] : 4096;
            const auto* b = g_buffers.get(ids[i]);
            const u32 length = b && first < b->size ? std::min(count, (b->size - first) / 16) : 0;
            s.constants[slot] = length ? ids[i] : 0;
            s.constants_at[slot] = length ? first : 0;
            if (s.visible[slot] == length) continue;
            const u32 declared = s.set_for ? s.set_for->info.constants[slot] : 0;
            const bool was = short_window(s.visible[slot], declared), now = short_window(length, declared);
            if (was != now && k.stage != 5) g_rec.pipeline_dirty = true;
            if (was || now) s.dirty = true;
            s.visible[slot] = length;
            s.constant_limits = {};
        }
        break;
    }
    case Op::Textures: {
        auto& k = as<BindCmd>(c);
        auto& s = x.stage[k.stage];
        memcpy(s.textures + k.start, &k + 1, k.count * 4);
        for (u32 i = k.start; i < k.start + k.count; ++i) {
            // A stage may receive all the same textures as another one
            // while its own descriptor set names none of these slots.
            // Keep the binding for future variants. Switching variants
            // already rebuilds the set in bind_stage.
            if (!s.set_for || s.set_for->reads_texture[i]) s.dirty = true;
            if (s.set_for)
                for (u32 pair : s.set_for->info.comparisons)
                    if ((pair >> 4) == i) g_rec.pipeline_dirty = true;
            if (s.set_for)
                for (u32 slot : s.set_for->info.cube_slots)
                    if (slot == i) g_rec.pipeline_dirty = true;
            View* v = g_views.get(s.textures[i]);
            const dxbc::Texels in = v ? v->in : dxbc::Texels{};
            if (in != dxbc::Texels{}) {
                auto& old = s.texels[i];
                if (old != in) g_rec.pipeline_dirty = true;
                old = in;
            } else if (s.texels.erase(i)) g_rec.pipeline_dirty = true;
        }
        break;
    }
    case Op::Samplers: {
        auto& k = as<BindCmd>(c);
        auto& stage = x.stage[k.stage];
        memcpy(stage.samplers + k.start, &k + 1, k.count * 4);
        for (u32 i = k.start; i < k.start + k.count; ++i) {
            if (!stage.set_for || stage.set_for->reads_sampler[i]) stage.dirty = true;
            if (stage.set_for)
                for (u32 pair : stage.set_for->info.comparisons)
                    if ((pair & 15) == i) g_rec.pipeline_dirty = true;
            if (!g_custom_border) {
                const auto* s = g_samplers.get(stage.samplers[i]);
                if (s && s->white) {
                    auto& old = stage.borders[i];
                    if (old != s->border) g_rec.pipeline_dirty = true;
                    old = s->border;
                } else if (stage.borders.erase(i)) g_rec.pipeline_dirty = true;
            }
        }
        break;
    }
    case Op::Targets: {
        auto& k = as<TargetsCmd>(c);
        bool same = !memcmp(k.target, x.targets.target, sizeof k.target) && k.depth == x.targets.depth;
        if (!same) {
            if (!k.uav_count) submit_completed_pass();
            end_rendering();
            if (g_old && !g_can.dualSrcBlend) x.stage[0].dirty = true;
        }
        if (k.uav_count || x.targets.uav_count) {
            end_rendering();
            g_dirty = true;
            for (int i = 0; i < 5; ++i) x.stage[i].dirty = true;
        }
        x.targets = k;
        for (u32 i = 0; i < k.uav_count; ++i)
            if (View* v = g_views.get(k.uav[i]); v && v->is.counter.arena && k.counts[i] != ~0u)
                set_counter(*v, k.counts[i]);
        g_rec.pipeline_dirty = g_rec.state = true;
        break;
    }
    case Op::ComputeUavs: {
        auto& k = as<UavsCmd>(c);
        x.compute = k;
        x.stage[5].dirty = true;
        for (u32 i = 0; i < k.count; ++i)
            if (View* v = g_views.get(k.uav[i]); v && v->is.counter.arena && k.counts[i] != ~0u)
                set_counter(*v, k.counts[i]);
        break;
    }
    case Op::Viewports: x.viewports = as<ViewportsCmd>(c); g_rec.state = true; break;
    case Op::Scissors: x.scissors = as<ScissorsCmd>(c); g_rec.state = true; break;
    case Op::Blend: {
        auto& k = as<BlendStateCmd>(c);
        x.blend = k.id, x.blend_mask = k.mask;
        memcpy(x.factor, k.factor, sizeof k.factor);
        g_rec.pipeline_dirty = g_rec.state = true;
        break;
    }
    case Op::DepthState: x.depth = as<ObjectCmd>(c).id, x.stencil_ref = as<ObjectCmd>(c).value; g_rec.state = true; break;
    case Op::Raster: x.raster = as<ObjectCmd>(c).id; g_rec.pipeline_dirty = g_rec.state = true; break;
    case Op::GlProvokingVertex:
        x.provoking_last = (g_header->buffer_caps & kGlRasterControl) && as<ObjectCmd>(c).id != 0;
        g_rec.pipeline_dirty = g_rec.state = true;
        break;
    case Op::StreamTargets: {
        auto& k = as<StreamTargetsCmd>(c);
        x.streams = k;
        for (u32 i = 0; i < 4; ++i)
            if (k.buffer[i] && k.offset[i] != ~0u) {
                outside();
                track(k.counter[i], 4, true);
                vkCmdUpdateBuffer(g_cmd, g_arenas[k.counter[i].arena].buffer, k.counter[i].offset, 4, &k.offset[i]);
                g_dirty = true;
            }
        break;
    }

    case Op::ClearTarget:
    case Op::ClearDepth: {
        auto& k = as<ClearCmd>(c);
        auto v = g_views[k.view];
        if (!v || !v->view) break;
        bool deep = c->op == Op::ClearDepth;
        if (g_rec.rendering) {  // a target of the rendering that is on can be cleared there
            VkClearAttachment a{};
            bool here = deep && x.targets.depth == k.view;
            for (u32 i = 0; i < 8 && !deep; ++i)
                if (x.targets.target[i] == k.view) here = true, a.colorAttachment = i;
            if (here) {
                a.aspectMask = deep ? ((k.flags & 1 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (k.flags & 2 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)) & v->image->aspects() : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT);
                a.clearValue = clear_value(k, *v);
                VkClearRect r{{{0, 0}, {v->width, v->height}}, 0, std::max(1u, v->is.count)};
                if (a.aspectMask) vkCmdClearAttachments(g_cmd, 1, &a, 1, &r);
                break;
            }
            submit_completed_pass();
            end_rendering();
        }
        // A clear of all replaces those before it.
        std::erase_if(g_clears, [&](auto& o) { return o.view == v && (!deep || !(o.is.flags & ~k.flags)); });
        g_clears.push_back({v, k});
        break;
    }
    case Op::ClearUav: clear_uav(as<ClearCmd>(c)); break;
    case Op::ClearRects: {
        auto& k = as<ClearRectsCmd>(c);
        auto v = g_views[k.all.view];
        if (!v || !v->view) break;
        VkClearAttachment a{VK_IMAGE_ASPECT_COLOR_BIT, 0, clear_value(k.all, *v)};
        bool here = false;
        for (u32 i = 0; i < 8 && g_rec.rendering; ++i)
            if (x.targets.target[i] == k.all.view) here = true, a.colorAttachment = i;
        if (!here) {
            // One that waits, through another view of the image, would come after this.
            if (std::any_of(g_clears.begin(), g_clears.end(), [&](auto& o) { return o.view != v && o.view->image == v->image; })) flush_clears();
            end_rendering();
            render_to(&v, 1, nullptr, {});
        }
        auto* r = reinterpret_cast<const int32_t(*)[4]>(&k + 1);
        for (u32 i = 0; i < k.count; ++i) {
            int32_t l = std::max(0, r[i][0]), t = std::max(0, r[i][1]), w = std::min(int32_t(v->width), r[i][2]) - l, h = std::min(int32_t(v->height), r[i][3]) - t;
            if (w <= 0 || h <= 0) continue;
            VkClearRect one{{{l, t}, {u32(w), u32(h)}}, 0, std::max(1u, v->is.count)};
            vkCmdClearAttachments(g_cmd, 1, &a, 1, &one);
        }
        if (!here) end_rendering();
        break;
    }

    case Op::Draw: {
        auto& k = as<DrawCmd>(c);
        draw_direct(k, false);
        break;
    }
    case Op::DrawIndexed: {
        auto& k = as<DrawCmd>(c);
        if (x.index) draw_direct(k, true);
        break;
    }
    case Op::DrawIndirect: {
        auto& k = as<IndirectCmd>(c);
        Buffer* b = use_buffer(k.buffer);
        if (g_dirty) end_rendering();
        if (!b) break;
        VkBuffer q = b->vk();
#ifdef __OHOS__
        // On Maleoon, BaseInstance/BaseVertex of an indirect packet
        // can retain an earlier draw's values. Read the actual packet
        // in the vertex shader. GPU writes stay on the GPU, including
        // argument buffers filled by CopyStructureCount and dispatch.
        const u32 bytes = k.indexed ? 20 : 16;
        if (u64(k.offset) + bytes > b->size || (k.offset & 3)) break;
        if (g_props.vendorID == 0x19E5 || x.fetch_slots) {
            g_indirect = {b, k.offset, bytes};
            x.stage[1].dirty = true;
            g_rec.pipeline_dirty = true;
        }
#endif
        draw([&] {
            if (k.indexed) vkCmdDrawIndexedIndirect(g_cmd, q, b->at.offset + k.offset, 1, 20);
            else vkCmdDrawIndirect(g_cmd, q, b->at.offset + k.offset, 1, 16);
        }, 0, 0, false, {0, 0, 0, bool(k.indexed), q, u64(b->at.offset) + k.offset});
        if (g_indirect.args) {
            g_indirect = {};
            g_rec.pipeline_dirty = true;
        }
        break;
    }
    case Op::DrawAuto: {
        auto& k = as<CopyCountCmd>(c);  // the counter, the vertices' stride, and where they start
        end_rendering();
        if (!p_draw_xfb) {  // Mali: the processor reads how much was written, once it is
            if (!k.counter.arena) break;
            flush_and_wait();
            sync_range(k.counter, 4, false);
            u32 end;
            memcpy(&end, g_arenas[k.counter.arena].map + k.counter.offset, 4);
            const u32 count = end > k.to ? (end - k.to) / std::max(1u, k.offset) : 0;
            if (count) draw([&] { vkCmdDraw(g_cmd, count, 1, 0, 0); }, 0, 1, false, {count, 1});
            break;
        }
        track(k.counter, 4);
        const auto counter = g_arenas[k.counter.arena].buffer;
        draw([&] { p_draw_xfb(g_cmd, 1, 0, counter, k.counter.offset, k.to, std::max(1u, k.offset)); },
             0, 1, false, {0, 0, 0, false, counter, k.counter.offset, k.to, std::max(1u, k.offset)});
        break;
    }
    case Op::Dispatch: {
        g_batch.eligible = false;
        auto& k = as<DispatchCmd>(c);
        if (before_dispatch(&k)) vkCmdDispatch(g_cmd, k.x, k.y, k.z), g_dirty = true;
        break;
    }
    case Op::DispatchIndirect: {
        g_batch.eligible = false;
        auto& k = as<IndirectCmd>(c);
        Buffer* b = use_buffer(k.buffer);
        if (b && before_dispatch(nullptr, b->vk(), u64(b->at.offset) + k.offset)) {
            vkCmdDispatchIndirect(g_cmd, b->vk(), b->at.offset + k.offset);
            g_dirty = true;
        }
        break;
    }
    case Op::CopyCount: {
        auto& k = as<CopyCountCmd>(c);
        Buffer* b = g_buffers.get(k.to);
        if (!b || !k.counter.arena) break;
        outside();
        if (!b->local) track({b->at.arena, b->at.offset + k.offset}, 4, true);
        const auto local = g_local_counters.find({k.counter.arena, k.counter.offset});
        VkBufferCopy r{0, b->at.offset + k.offset, 4};
        if (local != g_local_counters.end()) vkCmdCopyBuffer(g_cmd, local->second, b->vk(), 1, &r);
        else {
            track(k.counter, 4);
            r.srcOffset = k.counter.offset;
            vkCmdCopyBuffer(g_cmd, g_arenas[k.counter.arena].buffer, b->vk(), 1, &r);
        }
        g_dirty = true;
        break;
    }

    case Op::BeginQuery: {
        auto& k = as<QueryCmd>(c);
        flush_clears();
        end_rendering();
        split_queries();
        std::erase_if(g_ctx->queries, [&](auto& q) { return q.id == k.id; });
        g_ctx->queries.push_back({k.id, QueryType(k.type), {}});
        update_statistics();
        g_restart = true;
        break;
    }
    case Op::EndQuery: {
        auto& k = as<QueryCmd>(c);
        Finished f{QueryType(k.type), k.result, {}};
        if (f.type == QueryType::Timestamp) {
            if (g_counts[TimestampPool]) {
                if (!g_host_query_reset) end_rendering();
                f.slots.push_back(std::make_shared<QuerySlot>(TimestampPool, g_cmd));
                vkCmdWriteTimestamp(g_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.slots[0]->in, f.slots[0]->at);
            }
        } else {
            flush_clears();
            end_rendering();
            split_queries();
            for (auto& q : g_ctx->queries)
                if (q.id == k.id) f.slots = q.slots;
            std::erase_if(g_ctx->queries, [&](auto& q) { return q.id == k.id; });
            update_statistics();
            g_restart = true;
        }
        g_now->queries.push_back(f);
        break;
    }
    case Op::DestroyQuery:  // it may have begun and never ended, and would take a slot of every submission from then on
        if (std::erase_if(g_ctx->queries, [&](auto& q) { return q.id == as<ObjectCmd>(c).id; })) {
            end_rendering();
            split_queries();
            update_statistics();
        }
        break;
    case Op::Predicate: case Op::CreateQuery: break;
    }
}

[[noreturn]] void ring_loop() {
    u32 tail = g_header->tail;
    for (;;) {
        u32 head = __atomic_load_n(&g_header->head, __ATOMIC_ACQUIRE);
        if (head == tail) {
            // A little patience first: waking takes longer than most waits.
            for (int i = 0; i < 2000 && head == tail; ++i) {
                asm volatile("yield");
                head = __atomic_load_n(&g_header->head, __ATOMIC_ACQUIRE);
            }
            while (head == tail) {
                if (g_cache_new >= 8) save_pipeline_cache();
                g_header->sleeping = 1;
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                head = __atomic_load_n(&g_header->head, __ATOMIC_ACQUIRE);
                if (head != tail) break;
                syscall(SYS_futex, &g_header->sleeping, FUTEX_WAIT, 1, nullptr, nullptr, 0);
                head = __atomic_load_n(&g_header->head, __ATOMIC_ACQUIRE);
            }
            g_header->sleeping = 0;
        }
        while (tail != head) {
            auto* c = reinterpret_cast<const Command*>(g_ring + (tail & (kRingSize - 1)));
            if (c->size < sizeof(Command) || c->size > kRingSize || (c->size & 7)) die("a broken command", int(c->op));
            if (g_verbose) log("[gpu] command %u, %u bytes", u32(c->op), c->size);
            run(c);
            tail += c->size;
            __atomic_store_n(&g_header->tail, tail, __ATOMIC_RELEASE);
        }
    }
}

// What the commands need before the first of them.
void begin() {
    VkDescriptorSetLayoutCreateInfo el{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VK(vkCreateDescriptorSetLayout(g_dev, &el, nullptr, &g_empty_set));
    for (int kind = 0; kind < kPools; ++kind) {
        if (kind == StreamPool && !g_stream_queries) continue;
        g_counts[kind] = true;
        if (kind != StatisticsPool) add_query_pool(PoolKind(kind));
    }
    SamplerCmd plain{};
    plain.filter = 0x15;
    for (u32& a : plain.address) a = 3;
    plain.max_lod = 1000;
    g_plain_sampler = make_sampler(plain);
    g_contexts[0] = std::make_unique<Context>();
    g_ctx = g_contexts[0].get();
    start_submission();
    make_nothing();
    {
        VkBufferCreateInfo zi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 65536, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
        VK(vkCreateBuffer(g_dev, &zi, nullptr, &g_zeros));
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(g_dev, g_zeros, &r);
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
        VkDeviceMemory m;
        void* p;
        VK(vkAllocateMemory(g_dev, &ma, nullptr, &m));
        VK(vkBindBufferMemory(g_dev, g_zeros, m, 0));
        VK(vkMapMemory(g_dev, m, 0, VK_WHOLE_SIZE, 0, &p));
        memset(p, 0, 65536);
    }
    std::thread(completion_thread).detach();
}

// Has the commands themselves draw: two rectangles with a texture, whose vertices come from two buffers each, with other strides for the
// second one. Drivers have had faults in just that, and draw nothing then. Compiled from
//   cbuffer K { float4 scale; }; Texture2D t; SamplerState s; struct V { float4 p : SV_Position; float2 t : T; float4 c : C; };
//   V vs(float2 p : P, float2 q : T, float4 c : C) { V o; o.p = float4(p * scale.xy + scale.zw, 0.5, 1); o.t = q; o.c = c; return o; }
//   float4 ps(V i) : SV_Target { return t.Sample(s, i.t) * i.c; }
bool draws_right() {
    static constexpr u32 kVertex[] = {
        0x10050, 0x38, 0x100086A, 0x4000059, 0x208E46, 0x0, 0x1, 0x300005F, 0x101032, 0x0, 0x300005F, 0x101032,
        0x1, 0x300005F, 0x1010F2, 0x2, 0x4000067, 0x1020F2, 0x0, 0x1, 0x3000065, 0x102032, 0x1, 0x3000065,
        0x1020F2, 0x2, 0xB000032, 0x102032, 0x0, 0x101046, 0x0, 0x208046, 0x0, 0x0, 0x208AE6, 0x0,
        0x0, 0x8000036, 0x1020C2, 0x0, 0x4002, 0x0, 0x0, 0x3F000000, 0x3F800000, 0x5000036, 0x102032, 0x1,
        0x101046, 0x1, 0x5000036, 0x1020F2, 0x2, 0x101E46, 0x2, 0x100003E};
    static constexpr u32 kPixel[] = {
        0x50, 0x28, 0x100086A, 0x300005A, 0x106000, 0x0, 0x4001858, 0x107000, 0x0, 0x5555, 0x3001062, 0x101032,
        0x1, 0x3001062, 0x1010F2, 0x2, 0x3000065, 0x1020F2, 0x0, 0x2000068, 0x1, 0x8B000045, 0x800000C2, 0x155543,
        0x1000F2, 0x0, 0x101046, 0x1, 0x107E46, 0x0, 0x106000, 0x0, 0x7000038, 0x1020F2, 0x0, 0x100E46,
        0x0, 0x101E46, 0x2, 0x100003E};
    constexpr u32 kSide = 64, kTop = 8, kBgra = 87, kFloat2 = 16, kRgba = 28;
    u32 arena[2];
    for (u32 kind : {u32(Upload), u32(Readback)}) {
        int fd = make_arena({kind, 0, 4 * kArenaTail});
        if (fd < 0) return false;
        close(fd);
        arena[kind] = g_arena_count;
    }
    u8* in = g_arenas[arena[Upload]].map;
    auto send = [](auto c, Op op, const void* more = nullptr, u32 bytes = 0) {
        alignas(8) u8 room[1024] = {};
        c.op = op, c.size = (u32(sizeof c) + bytes + 7) & ~7u;
        memcpy(room, &c, sizeof c);
        if (more) memcpy(room + sizeof c, more, bytes);
        run(reinterpret_cast<const Command*>(room));
    };
    auto object = [&](Op op, u32 id, u32 value = 0) {
        ObjectCmd c{};
        c.id = id, c.value = value;
        send(c, op);
    };
    auto image = [&](u32 id, u32 side, u32 bind, ViewKind kind) {
        ImageCmd c{};
        c.id = id, c.format = kBgra, c.dimension = 2, c.width = c.height = side, c.depth = c.mips = c.layers = c.samples = 1, c.bind = bind;
        send(c, Op::CreateImage);
        ViewCmd v{};
        v.id = v.resource = id, v.kind = kind, v.format = kBgra, v.dimension = dxbc::Tex2D, v.count = v.mips = 1;
        send(v, Op::CreateView);
    };
    auto buffer = [&](u32 id, u32 at, const void* data, u32 bytes, u32 bind) {
        memcpy(in + at, data, bytes);
        BufferCmd c{};
        c.id = id, c.size_bytes = bytes, c.at = {arena[Upload], at}, c.bind = bind;
        send(c, Op::CreateBuffer);
    };
    image(1, kSide, 0x28, ViewKind::Target);
    image(2, 2, 0x8, ViewKind::Texture);
    static constexpr u32 kTexels[4] = {0xFFFF0000, 0xFF00FF00, 0xFFFFFFFF, 0xFF808080};
    memcpy(in, kTexels, sizeof kTexels);
    TransferCmd t{};
    t.image = 2, t.w = t.h = 2, t.d = 1, t.at = {arena[Upload], 0}, t.row_pitch = 8, t.slice_pitch = 16;
    send(t, Op::ImageUpload);
    const float scale[4] = {2.f / kSide, -2.f / kSide, -1, 1};
    buffer(1, 1024, scale, sizeof scale, 4);

    for (u32 i = 0; i < 2; ++i) {
        ShaderCmd c{};
        c.id = i + 1, c.words = i ? std::size(kPixel) : std::size(kVertex);
        send(c, Op::CreateShader, i ? kPixel : kVertex, c.words * 4);
        object(Op::Shader, c.id, i ? 0 : 1);
    }
    const LayoutElement elements[] = {{0, 0, kFloat2, 0, 0, 0}, {1, 0, kFloat2, 0, 0, 1}, {1, 8, kRgba, 0, 0, 2}};
    LayoutCmd l{};
    l.id = 1, l.count = 3;
    send(l, Op::CreateLayout, elements, sizeof elements);
    object(Op::Layout, 1);
    object(Op::Topology, 5);
    SamplerCmd s{};
    s.id = 1, s.max_lod = 100;
    for (u32& a : s.address) a = 3;
    send(s, Op::CreateSampler);
    const u32 texture = 2, first = 1;
    BindCmd b{};
    b.count = 1;
    send(b, Op::Textures, &texture, 4);
    send(b, Op::Samplers, &first, 4);
    b.stage = 1;
    send(b, Op::Constants, &first, 4);
    TargetsCmd to{};
    to.target[0] = 1;
    send(to, Op::Targets);
    ViewportsCmd v{};
    v.count = 1, v.v[0][2] = v.v[0][3] = kSide, v.v[0][5] = 1;
    send(v, Op::Viewports);
    ClearCmd clear{};
    clear.view = 1, clear.f[2] = clear.f[3] = 1;
    send(clear, Op::ClearTarget);
    for (u32 half = 0; half < 2; ++half) {
        const u32 strides[2] = {half ? 24u : 16u, half ? 12u : 20u}, tint = half ? 0xFF00FFFF : 0xFFFFFFFF;  // A, B, G, R
        u8 where[96], what[80];
        memset(where, 0x42, sizeof where), memset(what, 0x42, sizeof what);  // what is read from the wrong place is somewhere else
        for (u32 i = 0; i < 4; ++i) {
            const float p[2] = {(half + float(i & 1)) * kSide / 2, float(i & 2 ? kSide : kTop)}, q[2] = {float(i & 1), float(i >> 1)};
            memcpy(where + i * strides[0], p, 8);
            memcpy(what + i * strides[1], q, 8), memcpy(what + i * strides[1] + 8, &tint, 4);
        }
        buffer(2 + half * 2, 2048 + half * 1024, where, sizeof where, 1);
        buffer(3 + half * 2, 2560 + half * 1024, what, sizeof what, 1);
        const VertexBuffer from[2] = {{2 + half * 2, strides[0], 0}, {3 + half * 2, strides[1], 0}};
        VertexBuffersCmd vb{};
        vb.count = 2;
        send(vb, Op::VertexBuffers, from, sizeof from);
        DrawCmd d{};
        d.count = 4, d.instances = 1;
        send(d, Op::Draw);
    }
    PresentCmd out{};
    out.image = 1, out.to = {arena[Readback], 0}, out.pitch = kSide * 4, out.width = out.height = kSide;
    send(out, Op::Present);
    FlushCmd f{};
    f.serial = 1;
    send(f, Op::Flush);
    for (int i = 0; g_header->completed != 1; ++i) {
        if (i == 5000) return false;
        usleep(1000);
    }
    __sync_synchronize();
    const u32* got = reinterpret_cast<const u32*>(g_arenas[arena[Readback]].map);
    for (u32 y = 0; y < kSide; ++y)
        for (u32 x = 0; x < kSide; ++x) {
            const u32 half = x / (kSide / 2), row = y >= (kSide + kTop) / 2;
            const u32 want = y < kTop ? 0xFF0000FF : kTexels[row * 2 + (x % (kSide / 2) >= kSide / 4)] & (half ? 0xFFFFFF00 : 0xFFFFFFFF);
            for (u32 i = 0; i < 32; i += 8)
                if (std::abs(int(got[y * kSide + x] >> i & 255) - int(want >> i & 255)) > 2) {
                    log("[gpu] drawn wrong at %u, %u: %08x and not %08x", x, y, got[y * kSide + x], want);
                    return false;
                }
        }
    return true;
}

static bool has_device_extension(VkPhysicalDevice physical, const char* name) {
    u32 count = 0;
    if (vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) != VK_SUCCESS) return false;
    std::vector<VkExtensionProperties> list(count);
    if (vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()) != VK_SUCCESS) return false;
    for (const auto& e : list)
        if (!strcmp(e.extensionName, name)) return true;
    return false;
}

static void copy_name(char* to, size_t cap, const char* from) {
    if (!cap) return;
    snprintf(to, cap, "%s", from ? from : "");
}

// What Windows programs ask about the phone's GPU. Only the instance and the physical device
// are used: this runs before any device is made, and never creates resources on the GPU.
static DeviceInfo query_device_info() {
    DeviceInfo out;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ic.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&ic, nullptr, &instance) != VK_SUCCESS || !instance) return out;

    u32 count = 0;
    if (vkEnumeratePhysicalDevices(instance, &count, nullptr) != VK_SUCCESS || !count) {
        vkDestroyInstance(instance, nullptr);
        return out;
    }
    std::vector<VkPhysicalDevice> devices(count);
    if (vkEnumeratePhysicalDevices(instance, &count, devices.data()) != VK_SUCCESS || !count) {
        vkDestroyInstance(instance, nullptr);
        return out;
    }
    VkPhysicalDevice physical = devices[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);

    out.valid = 1;
    copy_name(out.deviceName, sizeof out.deviceName, props.deviceName);
    out.vendorId = props.vendorID;
    out.deviceId = props.deviceID;
    out.deviceType = props.deviceType;
    out.apiVersion = props.apiVersion;
    out.driverVersion = props.driverVersion;
    out.maxImageDimension2D = props.limits.maxImageDimension2D;
    out.maxComputeWorkGroupInvocations = props.limits.maxComputeWorkGroupInvocations;
    out.maxVertexInputBindings = props.limits.maxVertexInputBindings;

    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(physical, &features);
    const VkBool32 bits[] = {
        features.geometryShader, features.tessellationShader, features.sampleRateShading,
        features.dualSrcBlend, features.logicOp, features.multiDrawIndirect,
        features.drawIndirectFirstInstance, features.depthClamp, features.depthBiasClamp,
        features.fillModeNonSolid, features.samplerAnisotropy, features.textureCompressionETC2,
        features.textureCompressionASTC_LDR, features.textureCompressionBC, features.occlusionQueryPrecise,
        features.pipelineStatisticsQuery, features.vertexPipelineStoresAndAtomics, features.fragmentStoresAndAtomics,
        features.shaderTessellationAndGeometryPointSize, features.shaderImageGatherExtended,
        features.shaderStorageImageExtendedFormats, features.shaderStorageImageMultisample,
        features.shaderUniformBufferArrayDynamicIndexing, features.shaderSampledImageArrayDynamicIndexing,
        features.shaderStorageBufferArrayDynamicIndexing, features.shaderStorageImageArrayDynamicIndexing,
        features.shaderClipDistance, features.shaderCullDistance, features.shaderFloat64,
        features.shaderInt64, features.shaderInt16, features.shaderResourceResidency,
    };
    for (u32 i = 0; i < sizeof bits / sizeof bits[0]; ++i)
        if (bits[i]) out.featureFlags |= 1u << i;

    if (props.apiVersion >= VK_API_VERSION_1_1) {
        const bool drivers = props.apiVersion >= VK_API_VERSION_1_2 || has_device_extension(physical, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
        VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceIDProperties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &ids;
        if (drivers) {
            ids.pNext = &driver;
            vkGetPhysicalDeviceProperties2(physical, &p2);
            out.driverId = driver.driverID;
            copy_name(out.driverName, sizeof out.driverName, driver.driverName);
            copy_name(out.driverInfo, sizeof out.driverInfo, driver.driverInfo);
        } else {
            vkGetPhysicalDeviceProperties2(physical, &p2);
        }
        memcpy(out.deviceUuid, ids.deviceUUID, 16);
        memcpy(out.driverUuid, ids.driverUUID, 16);

        const bool budget = has_device_extension(physical, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        VkPhysicalDeviceMemoryBudgetPropertiesEXT mb{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 mp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        if (budget) mp.pNext = &mb;
        vkGetPhysicalDeviceMemoryProperties2(physical, &mp);
        const VkPhysicalDeviceMemoryProperties& mem = mp.memoryProperties;
        out.heapCount = std::min<u32>(mem.memoryHeapCount, DeviceInfo::kMaxHeaps);
        for (u32 i = 0; i < out.heapCount; ++i) {
            auto& heap = out.heaps[i];
            heap.size = mem.memoryHeaps[i].size;
            heap.flags = mem.memoryHeaps[i].flags;
            for (u32 t = 0; t < mem.memoryTypeCount; ++t)
                if (mem.memoryTypes[t].heapIndex == i && (mem.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
                    heap.flags |= DeviceInfo::kHeapHostVisible;
            if (budget) {
                heap.budget = mb.heapBudget[i];
                heap.usage = mb.heapUsage[i];
            }
        }
        out.hasMemoryBudget = budget ? 1 : 0;
    } else {
        VkPhysicalDeviceMemoryProperties mem{};
        vkGetPhysicalDeviceMemoryProperties(physical, &mem);
        out.heapCount = std::min<u32>(mem.memoryHeapCount, DeviceInfo::kMaxHeaps);
        for (u32 i = 0; i < out.heapCount; ++i) {
            out.heaps[i].size = mem.memoryHeaps[i].size;
            out.heaps[i].flags = mem.memoryHeaps[i].flags;
            for (u32 t = 0; t < mem.memoryTypeCount; ++t)
                if (mem.memoryTypes[t].heapIndex == i && (mem.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
                    out.heaps[i].flags |= DeviceInfo::kHeapHostVisible;
        }
    }
    vkDestroyInstance(instance, nullptr);
    return out;
}

// Fills a picture with a colour and reads it back through memory that another process could share: this takes the
// device, a queue, rendering, and the export of memory, all of which every program needs. Then draws as programs do.
void probe() {
    constexpr u32 kSide = 64, kColor = 0xFF8040C0;  // A, B, G, R
    static Header own;  // nobody else looks at it
    g_header = &own;
    init_device();
    constexpr u32 kBytes = kSide * kSide * 4;
    u32* shared[3] = {};  // as the program sees the arenas; number 0 is none
    for (u32 kind : {u32(Readback), u32(Upload)}) {
        int fd = make_arena({kind, 0, kBytes});
        if (fd < 0) die("memory cannot be shared");
        void* m = mmap(nullptr, kBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) die("shared memory cannot be mapped", errno);
        shared[g_arena_count] = static_cast<u32*>(m);
    }

    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D;
    ic.format = VK_FORMAT_R8G8B8A8_UNORM;
    ic.extent = {kSide, kSide, 1};
    ic.mipLevels = ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT;
    ic.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image;
    VK(vkCreateImage(g_dev, &ic, nullptr, &image));
    VkMemoryRequirements need;
    vkGetImageMemoryRequirements(g_dev, image, &need);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VkDeviceMemory memory;
    VK(vkAllocateMemory(g_dev, &ma, nullptr, &memory));
    VK(vkBindImageMemory(g_dev, image, memory, 0));
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = image;
    vc.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vc.format = ic.format;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view;
    VK(vkCreateImageView(g_dev, &vc, nullptr, &view));

    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.queueFamilyIndex = g_queue_family;
    VkCommandPool pool;
    VK(vkCreateCommandPool(g_dev, &pc, nullptr, &pool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    VK(vkAllocateCommandBuffers(g_dev, &ca, &cb));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK(vkBeginCommandBuffer(cb, &bi));
    auto turn = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags before, VkAccessFlags after, VkPipelineStageFlags a, VkPipelineStageFlags b) {
        VkImageMemoryBarrier m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, before, after, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, vc.subresourceRange};
        vkCmdPipelineBarrier(cb, a, b, 0, 0, nullptr, 0, nullptr, 1, &m);
    };
    const VkImageLayout drawn = g_old ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    turn(VK_IMAGE_LAYOUT_UNDEFINED, drawn, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VkRenderingAttachmentInfo at{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    at.imageView = view;
    at.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    for (int i = 0; i < 4; ++i) at.clearValue.color.float32[i] = float(kColor >> i * 8 & 255) / 255;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent = {kSide, kSide};
    ri.layerCount = ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &at;
    if (g_old) {
        PassKey k{};
        k.color[0] = ic.format;
        k.samples = k.clears = 1;
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, render_pass(k), 1, &view, kSide, kSide, 1};
        VkFramebuffer f;
        VK(vkCreateFramebuffer(g_dev, &fi, nullptr, &f));
        VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, fi.renderPass, f, ri.renderArea, 1, &at.clearValue};
        vkCmdBeginRenderPass(cb, &b, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(cb);
    } else {
        vkCmdBeginRendering(cb, &ri);
        vkCmdEndRendering(cb);
    }
    turn(drawn, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = ic.extent;
    vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_arenas[1].buffer, 1, &copy);
    VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, nullptr, 0, nullptr);
    VK(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    VK(vkCreateFence(g_dev, &fc, nullptr, &fence));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    auto submit_probe = [&](bool upload) {
        CacheRanges ranges;
        ranges.add({1, 0}, kBytes);
        if (upload) ranges.add({2, 0}, kBytes);
        ranges.sync();
        VK(vkQueueSubmit(g_queue, 1, &si, fence));
        VK(vkWaitForFences(g_dev, 1, &fence, VK_TRUE, 5000000000ull));
        ranges.add({1, 0}, kBytes);
        ranges.sync();
    };
    submit_probe(false);
    auto seen = [&](auto&& what, const char* wrong) {
        if (g_arenas[1].cached) {
            VkMappedMemoryRange all{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, g_arenas[1].memory, 0, VK_WHOLE_SIZE};
            VK(vkInvalidateMappedMemoryRanges(g_dev, 1, &all));
        }
        const u32* here = reinterpret_cast<const u32*>(g_arenas[1].map);
        for (u32 i = 0; i < kSide * kSide; ++i)
            if (here[i] != what(i) || shared[1][i] != what(i)) die(wrong, int(i));
    };
    seen([](u32) { return kColor; }, "the picture is wrong");
    // What a program writes has to reach the GPU, and what the GPU writes the program, also where the processor's
    // cache has something older.
    for (u32 round = 1; round < 4; ++round) {
        auto value = [round](u32 i) { return i * 0x01000193u ^ round * 0x9E3779B9u; };
        for (u32 i = 0; i < kSide * kSide; ++i) shared[2][i] = value(i);
        __sync_synchronize();
        VK(vkResetCommandPool(g_dev, pool, 0));
        VK(vkBeginCommandBuffer(cb, &bi));
        VkBufferCopy all{0, 0, kBytes};
        vkCmdCopyBuffer(cb, g_arenas[2].buffer, g_arenas[1].buffer, 1, &all);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, nullptr, 0, nullptr);
        VK(vkEndCommandBuffer(cb));
        VK(vkResetFences(g_dev, 1, &fence));
        submit_probe(true);
        seen(value, "shared memory is not the same on both sides");
    }
    begin();
    if (!draws_right()) {
#ifdef __OHOS__
        die("nothing is drawn right");
#else
        if (g_old) die("nothing is drawn right");
        // Once more without the newer ways to draw. The app has Windows' programs do the same when it reads this.
        setenv("POCKETNT_GPU_OLD", "1", 1);
        execl("/proc/self/exe", "pntgpu", "--probe", nullptr);
        die("cannot try again", errno);
#endif
    }
    if (getenv("POCKETNT_GPU_OLD")) printf("[gpu] draws the older way\n");
    printf("ok\n");
    fflush(stdout);
}

}  // namespace

#ifdef __OHOS__
int pocketnt_gpu_info(int fd) {
    const DeviceInfo info = query_device_info();
    ssize_t n;
    do n = send(fd, &info, sizeof info, MSG_NOSIGNAL);
    while (n < 0 && errno == EINTR);
    return n == sizeof info ? 0 : 1;
}
#endif

int pocketnt_gpu_run(int argc, char** argv, int socket_fd, int ring_fd) {
    prctl(PR_SET_NAME, "pntgpu");
    g_verbose = getenv("POCKETNT_GPU_LOG") != nullptr;
    if (argc > 1 && !strcmp(argv[1], "--probe")) {
        g_probe = true;
        try {
            probe();
            return 0;
        } catch (const ProbeFailure&) {
            return 1;
        }
    }
    if (argc > 1 && !strcmp(argv[1], "--info")) {
        DeviceInfo info = query_device_info();
        const u8* p = reinterpret_cast<const u8*>(&info);
        size_t left = sizeof info;
        while (left) {
            ssize_t n = write(1, p, left);
            if (n <= 0) break;
            p += n;
            left -= static_cast<size_t>(n);
        }
        _exit(0);
    }
    signal(SIGPIPE, SIG_IGN);
    void* m = mmap(nullptr, kHeader + kRingSize, PROT_READ | PROT_WRITE, MAP_SHARED, ring_fd, 0);
    if (m == MAP_FAILED) return 1;
    g_header = static_cast<Header*>(m);
    g_ring = static_cast<u8*>(m) + kHeader;
    init_device();
    init_pipeline_cache();
    begin();
    std::thread(socket_thread, socket_fd).detach();
    g_header->ready = 1;
    wake(&g_header->ready);
    ring_loop();
}

int main(int argc, char** argv) {
    return pocketnt_gpu_run(argc, argv, kSocketFd, kRingFd);
}
