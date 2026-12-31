// Windows Vulkan ICD (pntvk.dll / pntvk64.dll) for PocketNT.
// Exports the standard Vulkan loader ICD entry points and forwards Phase 1 discovery calls over
// D3DKMTEscape ("PNVK") -> kernel/src/win32k/vulkan.cpp -> Android pntvk daemon.
//
// Clean-room self-contained ABI definitions: no external Vulkan SDK headers required.
#include <windows.h>

#ifndef VKAPI_CALL
#define VKAPI_CALL WINAPI
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <mutex>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "../common/protocol.hpp"
#include "../common/vk_protocol.hpp"
#include "handle_table.hpp"
#include "icd_client.hpp"

namespace {

// Minimal standard Vulkan C ABI constants & types (Phase 1 discovery surface).
using VkResult = int32_t;
using VkFlags = uint32_t;
using VkBool32 = uint32_t;
using VkDeviceSize = uint64_t;
using VkInstance = void*;
using VkPhysicalDevice = void*;
using PFN_vkVoidFunction = void (*)();

constexpr VkResult VK_SUCCESS = 0;
constexpr VkResult VK_NOT_READY = 1;
constexpr VkResult VK_TIMEOUT = 2;
constexpr VkResult VK_INCOMPLETE = 5;
constexpr VkResult VK_ERROR_OUT_OF_HOST_MEMORY = -1;
constexpr VkResult VK_ERROR_INITIALIZATION_FAILED = -3;
constexpr VkResult VK_ERROR_DEVICE_LOST = -4;
constexpr VkResult VK_ERROR_MEMORY_MAP_FAILED = -5;
constexpr VkResult VK_ERROR_LAYER_NOT_PRESENT = -6;
constexpr VkResult VK_ERROR_EXTENSION_NOT_PRESENT = -7;
constexpr VkResult VK_ERROR_FEATURE_NOT_PRESENT = -8;
constexpr VkResult VK_ERROR_FORMAT_NOT_SUPPORTED = -11;

constexpr uint32_t kIcdMagic = 0x01CDC0DEu;
constexpr uint32_t kSupportedIcdVersion = 5;

struct KmtEscape {  // D3DKMT_ESCAPE
    UINT adapter, device, type, flags;
    void* data;
    UINT size, context;
};

using D3DKMTEscapeFn = LONG(WINAPI*)(const KmtEscape*);

struct DeviceObject;
struct DispatchableObject {
    uintptr_t loader_magic = kIcdMagic;
    uint64_t remote_handle = 0;
    uint64_t owner_device = 0;  // owning logical device handle (for command buffers)
    VkInstance instance = nullptr;
    DeviceObject* queue_owner = nullptr;
    DispatchableObject* queue = nullptr;  // of a device, once it is asked for
};

#include "icd_recording.hpp"

struct VkPhysicalDeviceFeatures {
    VkBool32 robustBufferAccess;
    VkBool32 fullDrawIndexUint32;
    VkBool32 imageCubeArray;
    VkBool32 independentBlend;
    VkBool32 geometryShader;
    VkBool32 tessellationShader;
    VkBool32 sampleRateShading;
    VkBool32 dualSrcBlend;
    VkBool32 logicOp;
    VkBool32 multiDrawIndirect;
    VkBool32 drawIndirectFirstInstance;
    VkBool32 depthClamp;
    VkBool32 depthBiasClamp;
    VkBool32 fillModeNonSolid;
    VkBool32 depthBounds;
    VkBool32 wideLines;
    VkBool32 largePoints;
    VkBool32 alphaToOne;
    VkBool32 multiViewport;
    VkBool32 samplerAnisotropy;
    VkBool32 textureCompressionETC2;
    VkBool32 textureCompressionASTC_LDR;
    VkBool32 textureCompressionBC;
    VkBool32 occlusionQueryPrecise;
    VkBool32 pipelineStatisticsQuery;
    VkBool32 vertexPipelineStoresAndAtomics;
    VkBool32 fragmentStoresAndAtomics;
    VkBool32 shaderTessellationAndGeometryPointSize;
    VkBool32 shaderImageGatherExtended;
    VkBool32 shaderStorageImageExtendedFormats;
    VkBool32 shaderStorageImageMultisample;
    VkBool32 shaderStorageImageReadWithoutFormat;
    VkBool32 shaderStorageImageWriteWithoutFormat;
    VkBool32 shaderUniformBufferArrayDynamicIndexing;
    VkBool32 shaderSampledImageArrayDynamicIndexing;
    VkBool32 shaderStorageBufferArrayDynamicIndexing;
    VkBool32 shaderStorageImageArrayDynamicIndexing;
    VkBool32 shaderClipDistance;
    VkBool32 shaderCullDistance;
    VkBool32 shaderFloat64;
    VkBool32 shaderInt64;
    VkBool32 shaderInt16;
    VkBool32 shaderResourceResidency;
    VkBool32 shaderResourceMinLod;
    VkBool32 sparseBinding;
    VkBool32 sparseResidencyBuffer;
    VkBool32 sparseResidencyImage2D;
    VkBool32 sparseResidencyImage3D;
    VkBool32 sparseResidency2Samples;
    VkBool32 sparseResidency4Samples;
    VkBool32 sparseResidency8Samples;
    VkBool32 sparseResidency16Samples;
    VkBool32 sparseResidencyAliased;
    VkBool32 variableMultisampleRate;
    VkBool32 inheritedQueries;
};
static_assert(sizeof(VkPhysicalDeviceFeatures) == sizeof(pntvk::PhysicalDeviceFeaturesPayload));

#include "icd_descriptor_pool.hpp"

struct DescriptorTemplate;
struct DeviceObject : DispatchableObject {
    // Track only images explicitly created to alias a swapchain. Ordinary
    // images need no registry lookup until the first such image is alive.
    struct SwapAliases {
        std::mutex mu;
        std::unordered_map<uint64_t, uint64_t> chain;
        std::atomic<bool> any{false};

        void add(uint64_t image, uint64_t swapchain) {
            std::lock_guard lk(mu);
            chain.emplace(image, swapchain);
            any.store(true, std::memory_order_release);
        }
        void erase(uint64_t image) {
            if (!any.load(std::memory_order_acquire)) return;
            std::lock_guard lk(mu);
            if (chain.erase(image) && chain.empty()) any.store(false, std::memory_order_release);
        }
        uint64_t get(uint64_t image) {
            if (!any.load(std::memory_order_acquire)) return 0;
            std::lock_guard lk(mu);
            auto it = chain.find(image);
            return it == chain.end() ? 0 : it->second;
        }
    };
    std::unique_ptr<SwapAliases> aliases;
    bool can_present = false;
    pntvk::HandleTable<DescriptorTemplate> templates;
    DescriptorPools descriptors;
    uint32_t max_views = 0;
    // extensions includes core functionality. Only explicitly enabled
    // extension names can make their suffixed commands visible via GDPA.
    uint32_t extensions = 0, enabled_names = 0;
    bool core11 = false;
    VkPhysicalDeviceFeatures enabled{};
    // A pipeline can ignore state pointers for attachments not used by its
    // subpass. Keep the minimal metadata here, off the draw/record path.
    struct PassUse { uint32_t colors; bool depth; };
    std::mutex passes_mu;
    std::unordered_map<uint64_t, std::vector<PassUse>> passes;
    std::shared_ptr<std::atomic<bool>> update_failed = std::make_shared<std::atomic<bool>>(false);
    std::mutex views_mu;
    std::unordered_map<uint64_t, void*> views;

    bool close_view(uint64_t memory) {
        std::lock_guard lk(views_mu);
        auto it = views.find(memory);
        if (it == views.end()) return false;
        UnmapViewOfFile(it->second);
        views.erase(it);
        return true;
    }

    ~DeviceObject() {
        for (auto& view : views) UnmapViewOfFile(view.second);
    }
    uint64_t physical = 0;
    pntvk::PresentSupport support{};  // nonempty only when VK_KHR_swapchain is enabled
};

struct PhysicalObject : DispatchableObject {
    pntvk::DeviceIds ids{};
    pntvk::SubgroupLimits subgroups{};
    uint32_t api_version = 0;
    uint32_t max_framebuffer_layers = 0;
    uint32_t point_clipping = 0;
    pntvk::Maintenance3Limits maintenance3{};
    pntvk::MultiviewLimits multiview{};
    uint32_t shader_features = 0;
    uint32_t extensions = 0;
    pntvk::PresentSupport support{};
};

struct InstanceObject : DispatchableObject {
    bool surface = false, win32 = false, properties2 = false, group_creation = false;
    uint32_t external_caps = 0, enabled_names = 0;
    bool core11 = false;
    uint32_t available_device_extensions = 0;
    bool group_swapchain = false;
    std::mutex probe;
    std::atomic<bool> probed{false};
    std::vector<std::unique_ptr<PhysicalObject>> physicals;
};

struct VkExtensionProperties {
    char extensionName[256];
    uint32_t specVersion;
};

struct VkExtent3D {
    uint32_t width, height, depth;
};

struct VkQueueFamilyProperties {
    VkFlags queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    VkExtent3D minImageTransferGranularity;
};

struct VkMemoryType {
    VkFlags propertyFlags;
    uint32_t heapIndex;
};

struct VkMemoryHeap {
    VkDeviceSize size;
    VkFlags flags;
};

struct VkPhysicalDeviceMemoryProperties {
    uint32_t memoryTypeCount;
    VkMemoryType memoryTypes[32];
    uint32_t memoryHeapCount;
    VkMemoryHeap memoryHeaps[16];
};
static_assert(sizeof(VkPhysicalDeviceMemoryProperties) == 520);

// Vulkan 1.0 uses size_t for minMemoryMapAlignment. On Win32 this moves
// all later members back eight bytes, including the end of the caller's
// VkPhysicalDeviceProperties. Keep the guest ABI independent of the host.
struct VkPhysicalDeviceLimits {
    uint32_t maxImageDimension1D;                 // +0
    uint32_t maxImageDimension2D;                 // +4
    uint32_t maxImageDimension3D;                 // +8
    uint32_t maxImageDimensionCube;               // +12
    uint32_t maxImageArrayLayers;                 // +16
    uint32_t maxTexelBufferElements;              // +20
    uint32_t maxUniformBufferRange;               // +24
    uint32_t maxStorageBufferRange;               // +28
    uint32_t maxPushConstantsSize;                // +32
    uint32_t maxMemoryAllocationCount;            // +36
    uint32_t maxSamplerAllocationCount;           // +40
    uint32_t pad_pre_granularity;                 // +44 (align 8)
    VkDeviceSize bufferImageGranularity;          // +48
    VkDeviceSize sparseAddressSpaceSize;          // +56
    uint32_t maxBoundDescriptorSets;              // +64
    uint32_t maxPerStageDescriptorSamplers;
    uint32_t maxPerStageDescriptorUniformBuffers;
    uint32_t maxPerStageDescriptorStorageBuffers;
    uint32_t maxPerStageDescriptorSampledImages;
    uint32_t maxPerStageDescriptorStorageImages;
    uint32_t maxPerStageDescriptorInputAttachments;
    uint32_t maxPerStageResources;
    uint32_t maxDescriptorSetSamplers;
    uint32_t maxDescriptorSetUniformBuffers;
    uint32_t maxDescriptorSetUniformBuffersDynamic;
    uint32_t maxDescriptorSetStorageBuffers;
    uint32_t maxDescriptorSetStorageBuffersDynamic;
    uint32_t maxDescriptorSetSampledImages;
    uint32_t maxDescriptorSetStorageImages;
    uint32_t maxDescriptorSetInputAttachments;
    uint32_t maxVertexInputAttributes;
    uint32_t maxVertexInputBindings;
    uint32_t maxVertexInputAttributeOffset;
    uint32_t maxVertexInputBindingStride;
    uint32_t maxVertexOutputComponents;
    uint32_t maxTessellationGenerationLevel;
    uint32_t maxTessellationPatchSize;
    uint32_t maxTessellationControlPerVertexInputComponents;
    uint32_t maxTessellationControlPerVertexOutputComponents;
    uint32_t maxTessellationControlPerPatchOutputComponents;
    uint32_t maxTessellationControlTotalOutputComponents;
    uint32_t maxTessellationEvaluationInputComponents;
    uint32_t maxTessellationEvaluationOutputComponents;
    uint32_t maxGeometryShaderInvocations;
    uint32_t maxGeometryInputComponents;
    uint32_t maxGeometryOutputComponents;
    uint32_t maxGeometryOutputVertices;
    uint32_t maxGeometryTotalOutputComponents;
    uint32_t maxFragmentInputComponents;
    uint32_t maxFragmentOutputAttachments;
    uint32_t maxFragmentDualSrcAttachments;
    uint32_t maxFragmentCombinedOutputResources;
    uint32_t maxComputeSharedMemorySize;
    uint32_t maxComputeWorkGroupCount[3];
    uint32_t maxComputeWorkGroupInvocations;
    uint32_t maxComputeWorkGroupSize[3];
    uint32_t subPixelPrecisionBits;
    uint32_t subTexelPrecisionBits;
    uint32_t mipmapPrecisionBits;
    uint32_t maxDrawIndexedIndexValue;
    uint32_t maxDrawIndirectCount;
    float maxSamplerLodBias;
    float maxSamplerAnisotropy;
    uint32_t maxViewports;
    uint32_t maxViewportDimensions[2];
    float viewportBoundsRange[2];
    uint32_t viewportSubPixelBits;
    size_t minMemoryMapAlignment;
    VkDeviceSize minTexelBufferOffsetAlignment;
    VkDeviceSize minUniformBufferOffsetAlignment;
    VkDeviceSize minStorageBufferOffsetAlignment;
    int32_t minTexelOffset;
    uint32_t maxTexelOffset;
    int32_t minTexelGatherOffset;
    uint32_t maxTexelGatherOffset;
    float minInterpolationOffset;
    float maxInterpolationOffset;
    uint32_t subPixelInterpolationOffsetBits;
    uint32_t maxFramebufferWidth;
    uint32_t maxFramebufferHeight;
    uint32_t maxFramebufferLayers;
    uint32_t framebufferColorSampleCounts;
    uint32_t framebufferDepthSampleCounts;
    uint32_t framebufferStencilSampleCounts;
    uint32_t framebufferNoAttachmentsSampleCounts;
    uint32_t maxColorAttachments;
    uint32_t sampledImageColorSampleCounts;
    uint32_t sampledImageIntegerSampleCounts;
    uint32_t sampledImageDepthSampleCounts;
    uint32_t sampledImageStencilSampleCounts;
    uint32_t storageImageSampleCounts;
    uint32_t maxSampleMaskWords;
    uint32_t timestampComputeAndGraphics;
    float timestampPeriod;
    uint32_t maxClipDistances;
    uint32_t maxCullDistances;
    uint32_t maxCombinedClipAndCullDistances;
    uint32_t discreteQueuePriorities;
    float pointSizeRange[2];
    float lineWidthRange[2];
    float pointSizeGranularity;
    float lineWidthGranularity;
    uint32_t strictLines;
    uint32_t standardSampleLocations;
    VkDeviceSize optimalBufferCopyOffsetAlignment;
    VkDeviceSize optimalBufferCopyRowPitchAlignment;
    VkDeviceSize nonCoherentAtomSize;
};
static_assert(sizeof(VkPhysicalDeviceLimits) == (sizeof(size_t) == 4 ? 496 : 504));
static_assert(offsetof(VkPhysicalDeviceLimits, maxImageDimension2D) == 4);
static_assert(offsetof(VkPhysicalDeviceLimits, maxPushConstantsSize) == 32);
static_assert(offsetof(VkPhysicalDeviceLimits, maxBoundDescriptorSets) == 64);
static_assert(offsetof(VkPhysicalDeviceLimits, minMemoryMapAlignment) == (sizeof(size_t) == 4 ? 300 : 304));
static_assert(offsetof(VkPhysicalDeviceLimits, minTexelBufferOffsetAlignment) == (sizeof(size_t) == 4 ? 304 : 312));
static_assert(offsetof(VkPhysicalDeviceLimits, minUniformBufferOffsetAlignment) == (sizeof(size_t) == 4 ? 312 : 320));
static_assert(offsetof(VkPhysicalDeviceLimits, minStorageBufferOffsetAlignment) == (sizeof(size_t) == 4 ? 320 : 328));

struct VkPhysicalDeviceProperties {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    VkPhysicalDeviceLimits limits;
    uint8_t sparseProperties[20];
};
static_assert(sizeof(VkPhysicalDeviceProperties) == (sizeof(size_t) == 4 ? 816 : 824));
static_assert(offsetof(VkPhysicalDeviceProperties, sparseProperties) == (sizeof(size_t) == 4 ? 792 : 800));
static_assert(offsetof(VkPhysicalDeviceProperties, deviceName) == 20);
static_assert(offsetof(VkPhysicalDeviceProperties, limits) == 296);

D3DKMTEscapeFn g_escape_fn = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;
pntvk::IcdClient* g_client = nullptr;

pntvk::i32 invoke_escape(pntvk::Escape& e) {
    if (!g_escape_fn) return -1;
    KmtEscape k{gpu::kGpuAdapter, 0, 0, 0, &e, sizeof(e), 0};
    return static_cast<pntvk::i32>(g_escape_fn(&k));
}

pntvk::IcdClient* get_client() {
    AcquireSRWLockExclusive(&g_lock);
    if (!g_client) {
        if (!g_escape_fn) {
            HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
            if (!gdi) gdi = LoadLibraryW(L"gdi32.dll");
            if (gdi) g_escape_fn = reinterpret_cast<D3DKMTEscapeFn>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTEscape")));
        }
        if (g_escape_fn) {
            auto* c = new pntvk::IcdClient(invoke_escape);
            if (c->connect()) g_client = c;
            else delete c;
        }
    }
    pntvk::IcdClient* out = g_client;
    ReleaseSRWLockExclusive(&g_lock);
    return out;
}

uint64_t handle_of(VkPhysicalDevice pd) {
    return pd ? reinterpret_cast<DispatchableObject*>(pd)->remote_handle : 0;
}

// Instance-level commands are available independently of each physical
// device's API version. A 1.0 client may still opt into KHR extensions.
constexpr uint32_t kInstanceApiVersion = (1u << 22) | (1u << 12);
struct VkApplicationInfoAbi {
    uint32_t sType;
    const void* pNext;
    const char* pApplicationName;
    uint32_t applicationVersion;
    const char* pEngineName;
    uint32_t engineVersion, apiVersion;
};

bool core11_enabled(const PhysicalObject* pd) {
    return pd && pd->api_version >= kInstanceApiVersion && pd->instance &&
        static_cast<const InstanceObject*>(pd->instance)->core11;
}

struct VkInstanceCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    const VkApplicationInfoAbi* pApplicationInfo;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

struct VkDeviceQueueCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t queueFamilyIndex, queueCount;
    const float* pQueuePriorities;
};

struct VkDeviceCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t queueCreateInfoCount;
    const VkDeviceQueueCreateInfoAbi* pQueueCreateInfos;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
    const VkPhysicalDeviceFeatures* pEnabledFeatures;
};

#include "icd_query.hpp"
#include "icd_descriptors.hpp"
#include "icd_descriptor_template.hpp"

// All added fields are expressible by the Vulkan 1.0 render pass with
// these two extensions. Only this guest needs to know about the API alias.
constexpr uint32_t kRenderPass2Extension = 1u << 30;
constexpr uint32_t kRenderPass2Dependencies = pntvk::kMaintenance2 | pntvk::kMultiview;

// A device extension with an unmet instance dependency must not be
// enumerated. Use the same filtered mask for GIPA and device creation.
uint32_t supported_device_extensions(const InstanceObject& instance, const pntvk::PhysicalDeviceInfo& gpu) {
    uint32_t bits = gpu.extensions;
    if (!instance.properties2) bits &= ~pntvk::kProperties2Dependencies;
    if (!instance.group_creation) bits &= ~pntvk::kDeviceGroup;
    if (instance.surface && gpu.present.formats) bits |= pntvk::kSwapchain;
    else bits &= ~(pntvk::kSwapchain | pntvk::kMutableSwapchain);
    if ((bits & kRenderPass2Dependencies) == kRenderPass2Dependencies) bits |= kRenderPass2Extension;
    return bits | kTemplateExtension;
}

// The daemon fixes its physical handle table and device info at startup.
// Publish one snapshot per instance. GIPA and both enumeration commands
// must use identical handles and must not issue new IPC on each count query.
bool probe_devices(InstanceObject& instance) {
    if (instance.probed.load(std::memory_order_acquire)) return true;
    std::lock_guard lk(instance.probe);
    if (instance.probed.load(std::memory_order_relaxed)) return true;
    auto* client = get_client();
    std::vector<pntvk::PhysicalDeviceInfo> devices;
    if (!client || !client->enumerate_physical_devices(devices)) return false;
    instance.physicals.reserve(devices.size());
    for (const auto& gpu : devices) {
        auto physical = std::make_unique<PhysicalObject>();
        physical->instance = &instance;
        physical->remote_handle = gpu.handle;
        physical->ids = gpu.ids;
        physical->subgroups = gpu.subgroups;
        physical->api_version = gpu.guest_api_version;
        physical->max_framebuffer_layers = gpu.max_framebuffer_layers;
        physical->extensions = supported_device_extensions(instance, gpu);
        physical->maintenance3 = gpu.maintenance3;
        physical->multiview = gpu.multiview;
        physical->shader_features = gpu.shader_features;
        physical->point_clipping = gpu.point_clipping;
        physical->support = gpu.present;
        instance.available_device_extensions |= physical->extensions;
        constexpr auto both = pntvk::kDeviceGroup | pntvk::kSwapchain;
        if ((physical->extensions & both) == both) instance.group_swapchain = true;
        instance.physicals.push_back(std::move(physical));
    }
    instance.probed.store(true, std::memory_order_release);
    return true;
}

// GIPA considers all physical devices. GDPA checks the logical device.
bool extension_available(InstanceObject& instance, uint32_t bit) {
    return probe_devices(instance) && (instance.available_device_extensions & bit);
}

namespace feature_chain {
struct Header {
    uint32_t sType;
    void* pNext;
};
}  // namespace feature_chain

template<class T>
const T* find_input(const void* chain, uint32_t type) {
    using feature_chain::Header;
    for (auto* node = static_cast<const Header*>(chain); node; node = static_cast<const Header*>(node->pNext))
        if (node->sType == type) return reinterpret_cast<const T*>(node);
    return nullptr;
}

struct VkImageFormatListCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t viewFormatCount;
    const uint32_t* pViewFormats;
};

bool collect_view_formats(const void* chain, uint32_t extensions, bool mutable_format, pntvk::ViewFormats& out) {
    if (!(extensions & pntvk::kImageFormatList)) return true;
    const auto* list = find_input<VkImageFormatListCreateInfoAbi>(chain, 1000147000);
    if (!list || !list->viewFormatCount) return true;
    if (!list->pViewFormats || (!mutable_format && list->viewFormatCount > 1)) return false;
    for (uint32_t i = 0; i < list->viewFormatCount; ++i)
        if (!out.add(list->pViewFormats[i])) return false;
    return true;
}

#include "icd_device_group.hpp"
#include "icd_wsi.hpp"

// Name, version and bit stay together for discovery and instance creation.
namespace instance_ext {
constexpr uint32_t surface = 1, win32 = 2, properties2 = 4, group_creation = 8;
constexpr uint32_t memory = 16, semaphore = 32, fence = 64;
constexpr uint32_t external = memory | semaphore | fence;
struct Entry {
    uint32_t bit;
    VkExtensionProperties properties;
};
constexpr Entry table[] = {
    {surface, {"VK_KHR_surface", 25}},
    {win32, {"VK_KHR_win32_surface", 6}},
    {properties2, {"VK_KHR_get_physical_device_properties2", 2}},
    {group_creation, {"VK_KHR_device_group_creation", 1}},
    {memory, {"VK_KHR_external_memory_capabilities", 1}},
    {semaphore, {"VK_KHR_external_semaphore_capabilities", 1}},
    {fence, {"VK_KHR_external_fence_capabilities", 1}},
};
}  // namespace instance_ext

VkResult VKAPI_CALL pnt_vkEnumerateInstanceVersion(uint32_t* pApiVersion) {
    if (!pApiVersion) return VK_ERROR_INITIALIZATION_FAILED;
    *pApiVersion = kInstanceApiVersion;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkEnumerateInstanceLayerProperties(uint32_t* count, void*) {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    *count = 0;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkEnumerateDeviceLayerProperties(VkPhysicalDevice pd, uint32_t* count, void* out) {
    if (!pd) return VK_ERROR_INITIALIZATION_FAILED;
    // Device layers are a loader concern. The ICD supplies none of its own.
    return pnt_vkEnumerateInstanceLayerProperties(count, out);
}

VkResult VKAPI_CALL pnt_vkEnumerateInstanceExtensionProperties(const char* layer, uint32_t* count, VkExtensionProperties* out) {
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    auto* client = get_client();
    const bool ids = client && client->has_device_ids();
    VkExtensionProperties exts[std::size(instance_ext::table)];
    uint32_t n = 0;
    for (const auto& ext : instance_ext::table)
        if (ids || !(ext.bit & instance_ext::external)) exts[n++] = ext.properties;
    return wsi::enumerate(count, out, exts, n);
}

// Use the same names, versions and availability bits for enumeration
// and device creation. WSI also requires instance-level surface support.
struct DeviceExtension {
    uint32_t bit;
    VkExtensionProperties properties;
};
constexpr DeviceExtension device_exts[] = {
    {pntvk::kSwapchain, wsi::device_ext},
    {pntvk::kShaderDrawParameters, {"VK_KHR_shader_draw_parameters", 1}},
    {pntvk::kMaintenance1, {"VK_KHR_maintenance1", 2}},
    {pntvk::kStorageBufferStorageClass, {"VK_KHR_storage_buffer_storage_class", 1}},
    {pntvk::kMemoryRequirements2, {"VK_KHR_get_memory_requirements2", 1}},
    {pntvk::kDedicatedAllocation, {"VK_KHR_dedicated_allocation", 3}},
    {pntvk::kBindMemory2, {"VK_KHR_bind_memory2", 1}},
    {pntvk::kMaintenance2, {"VK_KHR_maintenance2", 1}},
    {pntvk::kImageFormatList, {"VK_KHR_image_format_list", 1}},
    {pntvk::kMutableSwapchain, {"VK_KHR_swapchain_mutable_format", 1}},
    {pntvk::kMaintenance3, {"VK_KHR_maintenance3", 1}},
    {pntvk::kStorage16, {"VK_KHR_16bit_storage", 1}},
    {pntvk::kStorage8, {"VK_KHR_8bit_storage", 1}},
    {pntvk::kFloat16Int8, {"VK_KHR_shader_float16_int8", 1}},
    {kTemplateExtension, {"VK_KHR_descriptor_update_template", 1}},
    {pntvk::kPushDescriptor, {"VK_KHR_push_descriptor", 2}},
    {pntvk::kMultiview, {"VK_KHR_multiview", 1}},
    {kRenderPass2Extension, {"VK_KHR_create_renderpass2", 1}},
    {pntvk::kDrawIndirectCount, {"VK_KHR_draw_indirect_count", 1}},
    {pntvk::kDeviceGroup, {"VK_KHR_device_group", 4}},
    {pntvk::kRelaxedLayout, {"VK_KHR_relaxed_block_layout", 1}},
    {pntvk::kVariablePointers, {"VK_KHR_variable_pointers", 1}},
};

VkResult VKAPI_CALL pnt_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice pd, const char* layer, uint32_t* count,
                                                           VkExtensionProperties* out) {
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    if (!pd) return VK_ERROR_DEVICE_LOST;
    const auto* gpu = static_cast<const PhysicalObject*>(pd);
    VkExtensionProperties extensions[std::size(device_exts)];
    const uint32_t supported = gpu->extensions;
    uint32_t n = 0;
    for (const auto& ext : device_exts)
        if (supported & ext.bit) extensions[n++] = ext.properties;
    return wsi::enumerate(count, out, extensions, n);
}

VkResult VKAPI_CALL pnt_vkCreateInstance(const VkInstanceCreateInfoAbi* ci, const void*, VkInstance* pInstance) {
    if (!pInstance) return VK_ERROR_INITIALIZATION_FAILED;
    *pInstance = nullptr;
    // PocketNT's direct ICD probes request default creation with null create info.
    if (ci && ci->enabledLayerCount) return VK_ERROR_LAYER_NOT_PRESENT;
    uint32_t enabled = 0;
    for (uint32_t i = 0; ci && i < ci->enabledExtensionCount; ++i) {
        const char* name = ci->ppEnabledExtensionNames ? ci->ppEnabledExtensionNames[i] : nullptr;
        uint32_t bit = 0;
        for (const auto& ext : instance_ext::table)
            if (name && !std::strcmp(name, ext.properties.extensionName)) { bit = ext.bit; break; }
        if (!bit) return VK_ERROR_EXTENSION_NOT_PRESENT;
        enabled |= bit;
    }
    if ((enabled & instance_ext::win32) && !(enabled & instance_ext::surface)) return VK_ERROR_EXTENSION_NOT_PRESENT;
    auto* client = get_client();
    if (!client) return VK_ERROR_INITIALIZATION_FAILED;
    if ((enabled & instance_ext::external) && !client->has_device_ids()) return VK_ERROR_EXTENSION_NOT_PRESENT;
    auto* inst = new InstanceObject{};
    inst->remote_handle = 1;
    inst->surface = enabled & instance_ext::surface;
    inst->win32 = enabled & instance_ext::win32;
    inst->enabled_names = enabled;
    inst->core11 = ci && ci->pApplicationInfo && ci->pApplicationInfo->apiVersion >= kInstanceApiVersion;
    inst->properties2 = inst->core11 || (enabled & instance_ext::properties2);
    inst->group_creation = inst->core11 || (enabled & instance_ext::group_creation);
    inst->external_caps = enabled & instance_ext::external;
    *pInstance = inst;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyInstance(VkInstance instance, const void*) {
    delete static_cast<InstanceObject*>(instance);
}

struct VkPhysicalDeviceGroupPropertiesAbi {
    uint32_t sType;
    void* pNext;
    uint32_t physicalDeviceCount;
    VkPhysicalDevice physicalDevices[32];  // VK_MAX_DEVICE_GROUP_SIZE
    VkBool32 subsetAllocation;
};

template<class T, class Write>
VkResult enumerate_physicals(VkInstance instance, uint32_t* count, T* out, Write write) {
    if (!instance || !count) return VK_ERROR_INITIALIZATION_FAILED;
    auto& inst = *static_cast<InstanceObject*>(instance);
    if (!probe_devices(inst)) return VK_ERROR_DEVICE_LOST;
    const auto total = static_cast<uint32_t>(inst.physicals.size());
    if (!out) {
        *count = total;
        return VK_SUCCESS;
    }
    *count = std::min(*count, total);
    for (uint32_t i = 0; i < *count; ++i) write(out[i], inst.physicals[i].get());
    return *count < total ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkEnumeratePhysicalDevices(VkInstance instance, uint32_t* count, VkPhysicalDevice* out) {
    return enumerate_physicals(instance, count, out, [](VkPhysicalDevice& slot, PhysicalObject* pd) { slot = pd; });
}

// Each guest logical device owns a single host device. Group discovery does
// not imply linked GPUs, peer transfers or the VK_KHR_device_group extension.
VkResult VKAPI_CALL pnt_vkEnumeratePhysicalDeviceGroupsKHR(VkInstance instance, uint32_t* count,
                                                         VkPhysicalDeviceGroupPropertiesAbi* out) {
    if (!instance || !static_cast<InstanceObject*>(instance)->group_creation) return VK_ERROR_EXTENSION_NOT_PRESENT;
    return enumerate_physicals(instance, count, out, [](auto& group, PhysicalObject* pd) {
        group.physicalDeviceCount = 1;
        std::memset(group.physicalDevices, 0, sizeof(group.physicalDevices));
        group.physicalDevices[0] = pd;
        group.subsetAllocation = 0;
    });
}

// The Vulkan loader requires all three format queries even when the ICD
// supports no sparse images. Report only formats the bridge can actually use.
void VKAPI_CALL pnt_vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice pd, uint32_t format, pntvk::FormatProperties* out) {
    if (!out) return;
    *out = {};
    auto* c = get_client();
    if (!c || !pd || !format) return;
    const pntvk::FormatQuery query{handle_of(pd), format, 0, 0, 0, 0, 0};
    pntvk::FormatProperties props{};
    uint32_t written = 0;
    if (c->query(pntvk::Op::GetFormatProperties, &query, sizeof(query), &props, sizeof(props), &written) &&
        written == sizeof(props)) *out = props;
}

VkResult image_format_query(VkPhysicalDevice pd, uint32_t format, uint32_t type, uint32_t tiling,
                            VkFlags usage, VkFlags flags, const void* chain, pntvk::ImageFormatProperties* out) {
    if (!out) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    *out = {};
    auto* c = get_client();
    if (!c || !pd || !format) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    pntvk::ImageFormatQuery query{{handle_of(pd), format, type, tiling, usage, flags, 0}, {}};
    if (!collect_view_formats(chain, static_cast<const PhysicalObject*>(pd)->extensions,
                              flags & pntvk::kImageCreateMutableFormat, query.views)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    const uint32_t size = query.views.any() ? sizeof(query) : sizeof(query.base);
    pntvk::ImageFormatReply reply{};
    uint32_t written = 0;
    if (!c->query(pntvk::Op::GetImageFormatProperties, &query, size, &reply, sizeof(reply), &written) ||
        written != sizeof(reply)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (reply.result == VK_SUCCESS) *out = reply.properties;
    return reply.result;
}

VkResult VKAPI_CALL pnt_vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice pd, uint32_t format, uint32_t type,
                                                                uint32_t tiling, VkFlags usage, VkFlags flags,
                                                                pntvk::ImageFormatProperties* out) {
    return image_format_query(pd, format, type, tiling, usage, flags, nullptr, out);
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceSparseImageFormatProperties(VkPhysicalDevice, uint32_t, uint32_t, uint32_t,
                                                                 VkFlags, uint32_t, uint32_t* count, void*) {
    if (count) *count = 0;  // no sparse binding features, queues or allocations
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceProperties(VkPhysicalDevice pd, VkPhysicalDeviceProperties* pProps) {
    if (!pProps) return;
    std::memset(pProps, 0, sizeof(*pProps));
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    pntvk::PhysicalDevicePropsPayload p{};
    if (!c->get_physical_device_properties(handle_of(pd), p)) return;
    pProps->apiVersion = static_cast<const PhysicalObject*>(pd)->api_version;
    pProps->driverVersion = p.driver_version;
    pProps->vendorID = p.vendor_id;
    pProps->deviceID = p.device_id;
    pProps->deviceType = p.device_type;
    std::strncpy(pProps->deviceName, p.device_name, sizeof(pProps->deviceName) - 1);
    std::memcpy(pProps->pipelineCacheUUID, p.pipeline_cache_uuid, sizeof(pProps->pipelineCacheUUID));
    pProps->limits.maxImageDimension2D = p.max_image_dimension_2d;
    pProps->limits.maxBoundDescriptorSets = p.max_bound_descriptor_sets;
    pProps->limits.maxPushConstantsSize = p.max_push_constants_size;
    pProps->limits.minUniformBufferOffsetAlignment = p.min_uniform_buffer_offset_alignment;
    pProps->limits.minStorageBufferOffsetAlignment = p.min_storage_buffer_offset_alignment;
    auto& l = pProps->limits;
    l.maxComputeSharedMemorySize = p.compute.shared_memory;
    l.maxComputeWorkGroupInvocations = p.compute.invocations;
    for (unsigned i = 0; i < 3; ++i) {
        l.maxComputeWorkGroupCount[i] = p.compute.counts[i];
        l.maxComputeWorkGroupSize[i] = p.compute.sizes[i];
    }
    l.maxPerStageDescriptorStorageImages = p.compute.storage_images_per_stage;
    l.maxDescriptorSetStorageImages = p.compute.storage_images_per_set;
    if (p.compute.storage_images_per_set) l.storageImageSampleCounts = 1;
    l.minMemoryMapAlignment = pntvk::kMapAlignment;
    l.maxImageDimensionCube = p.descriptors.max_image_dimension_cube;
    l.maxTexelBufferElements = p.descriptors.max_texel_buffer_elements;
    l.maxUniformBufferRange = p.descriptors.max_uniform_buffer_range;
    l.maxStorageBufferRange = p.descriptors.max_storage_buffer_range;
    l.maxSamplerAllocationCount = p.descriptors.max_sampler_allocation_count;
    l.maxPerStageDescriptorSamplers = p.descriptors.max_per_stage_descriptor_samplers;
    l.maxPerStageDescriptorUniformBuffers = p.descriptors.max_per_stage_descriptor_uniform_buffers;
    l.maxPerStageDescriptorStorageBuffers = p.descriptors.max_per_stage_descriptor_storage_buffers;
    l.maxPerStageDescriptorSampledImages = p.descriptors.max_per_stage_descriptor_sampled_images;
    l.maxPerStageResources = p.descriptors.max_per_stage_resources;
    l.maxDescriptorSetSamplers = p.descriptors.max_descriptor_set_samplers;
    l.maxDescriptorSetUniformBuffers = p.descriptors.max_descriptor_set_uniform_buffers;
    l.maxDescriptorSetUniformBuffersDynamic = p.descriptors.max_descriptor_set_uniform_buffers_dynamic;
    l.maxDescriptorSetStorageBuffers = p.descriptors.max_descriptor_set_storage_buffers;
    l.maxDescriptorSetStorageBuffersDynamic = p.descriptors.max_descriptor_set_storage_buffers_dynamic;
    l.maxDescriptorSetSampledImages = p.descriptors.max_descriptor_set_sampled_images;
    l.maxPerStageDescriptorInputAttachments = p.descriptors.max_per_stage_input_attachments;
    l.maxDescriptorSetInputAttachments = p.descriptors.max_descriptor_set_input_attachments;
    l.maxSamplerLodBias = p.descriptors.max_sampler_lod_bias;
    l.minTexelOffset = p.descriptors.min_texel_offset;
    l.maxTexelOffset = p.descriptors.max_texel_offset;
    l.minTexelGatherOffset = p.descriptors.min_texel_gather_offset;
    l.maxTexelGatherOffset = p.descriptors.max_texel_gather_offset;
    l.minTexelBufferOffsetAlignment = p.descriptors.min_texel_buffer_offset_alignment;
    l.sampledImageColorSampleCounts = p.graphics.sampled_color_samples;
    l.sampledImageIntegerSampleCounts = p.graphics.sampled_integer_samples;
    l.sampledImageDepthSampleCounts = p.graphics.sampled_depth_samples;
    l.sampledImageStencilSampleCounts = p.graphics.sampled_stencil_samples;
    l.maxSamplerAnisotropy = p.descriptors.max_sampler_anisotropy;
    l.maxImageDimension1D = p.graphics.max_image_dimension1d;
    l.maxImageDimension3D = p.graphics.max_image_dimension3d;
    l.maxImageArrayLayers = p.graphics.max_image_array_layers;
    l.maxMemoryAllocationCount = p.graphics.max_memory_allocation_count;
    l.maxVertexInputAttributes = p.graphics.max_vertex_input_attributes;
    l.maxVertexInputBindings = p.graphics.max_vertex_input_bindings;
    l.maxVertexInputAttributeOffset = p.graphics.max_vertex_input_attribute_offset;
    l.maxVertexInputBindingStride = p.graphics.max_vertex_input_binding_stride;
    l.maxVertexOutputComponents = p.graphics.max_vertex_output_components;
    // CullDistance is not exposed. All available slots are for clipping.
    l.maxClipDistances = l.maxCombinedClipAndCullDistances = p.graphics.max_clip_distances;
    l.maxFragmentInputComponents = p.graphics.max_fragment_input_components;
    l.subPixelPrecisionBits = p.graphics.sub_pixel_precision_bits;
    l.subTexelPrecisionBits = p.graphics.sub_texel_precision_bits;
    l.mipmapPrecisionBits = p.graphics.mipmap_precision_bits;
    l.maxDrawIndexedIndexValue = p.graphics.max_draw_indexed_index_value;
    l.maxViewportDimensions[0] = p.graphics.max_viewport_dimensions[0];
    l.maxViewportDimensions[1] = p.graphics.max_viewport_dimensions[1];
    l.viewportBoundsRange[0] = p.graphics.viewport_bounds_range[0];
    l.viewportBoundsRange[1] = p.graphics.viewport_bounds_range[1];
    l.viewportSubPixelBits = p.graphics.viewport_sub_pixel_bits;
    l.maxFramebufferWidth = p.graphics.max_framebuffer_width;
    l.maxFramebufferHeight = p.graphics.max_framebuffer_height;
    l.discreteQueuePriorities = p.graphics.discrete_queue_priorities;
    // largePoints and wideLines are disabled. Both granularities stay zero.
    l.minInterpolationOffset = p.graphics.min_interpolation_offset;
    l.maxInterpolationOffset = p.graphics.max_interpolation_offset;
    l.subPixelInterpolationOffsetBits = p.graphics.sub_pixel_interpolation_offset_bits;
    l.strictLines = p.graphics.strict_lines;
    l.standardSampleLocations = p.graphics.standard_sample_locations;
    l.bufferImageGranularity = p.graphics.buffer_image_granularity;
    l.optimalBufferCopyOffsetAlignment = p.graphics.optimal_buffer_copy_offset_alignment;
    l.optimalBufferCopyRowPitchAlignment = p.graphics.optimal_buffer_copy_row_pitch_alignment;
    l.nonCoherentAtomSize = p.graphics.non_coherent_atom_size;
    l.maxFragmentOutputAttachments = p.graphics.max_fragment_output_attachments;
    l.maxFragmentCombinedOutputResources = p.graphics.max_fragment_combined_output_resources;
    l.maxDrawIndirectCount = p.graphics.max_draw_indirect_count;
    l.maxViewports = 1;
    l.maxFramebufferLayers = static_cast<const PhysicalObject*>(pd)->max_framebuffer_layers;
    l.framebufferColorSampleCounts = p.graphics.framebuffer_color_samples;
    l.framebufferDepthSampleCounts = p.graphics.framebuffer_depth_samples;
    l.framebufferStencilSampleCounts = p.graphics.framebuffer_stencil_samples;
    l.framebufferNoAttachmentsSampleCounts = p.graphics.framebuffer_empty_samples;
    l.maxColorAttachments = p.graphics.max_color_attachments;
    l.maxSampleMaskWords = p.graphics.max_sample_mask_words;
    l.timestampComputeAndGraphics = p.graphics.timestamp_all_stages;
    l.timestampPeriod = p.graphics.timestamp_period;
    l.lineWidthRange[0] = l.lineWidthRange[1] = 1.0f;
    l.pointSizeRange[0] = l.pointSizeRange[1] = 1.0f;
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceFeatures(VkPhysicalDevice pd, VkPhysicalDeviceFeatures* features) {
    if (!features) return;
    *features = {};
    pntvk::PhysicalDeviceFeaturesPayload reply{};
    auto* c = get_client();
    if (c && pd && c->get_physical_device_features(handle_of(pd), reply))
        std::memcpy(features, &reply, sizeof(reply));
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties* pMem) {
    if (!pMem) return;
    std::memset(pMem, 0, sizeof(*pMem));
    pntvk::IcdClient* c = get_client();
    if (!c) return;
    pntvk::MemoryPropertiesPayload p{};
    if (!c->get_physical_device_memory_properties(handle_of(pd), p)) return;
    pMem->memoryTypeCount = std::min<uint32_t>(p.memory_type_count, 32u);
    pMem->memoryHeapCount = std::min<uint32_t>(p.memory_heap_count, 16u);
    for (uint32_t i = 0; i < pMem->memoryTypeCount; ++i) {
        pMem->memoryTypes[i].propertyFlags = p.memory_types[i].property_flags;
        pMem->memoryTypes[i].heapIndex = p.memory_types[i].heap_index;
    }
    for (uint32_t i = 0; i < pMem->memoryHeapCount; ++i) {
        pMem->memoryHeaps[i].size = p.memory_heaps[i].size;
        pMem->memoryHeaps[i].flags = p.memory_heaps[i].flags;
    }
}

void VKAPI_CALL pnt_vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice pd, uint32_t* pCount,
                                                             VkQueueFamilyProperties* pProps) {
    if (!pCount) return;
    pntvk::IcdClient* c = get_client();
    if (!c) {
        *pCount = 0;
        return;
    }
    std::vector<pntvk::QueueFamilyPropsPayload> qf;
    if (!c->get_physical_device_queue_families(handle_of(pd), qf)) {
        *pCount = 0;
        return;
    }
    if (!pProps) {
        *pCount = static_cast<uint32_t>(qf.size());
        return;
    }
    const uint32_t copy = std::min<uint32_t>(*pCount, static_cast<uint32_t>(qf.size()));
    for (uint32_t i = 0; i < copy; ++i) {
        pProps[i].queueFlags = qf[i].queue_flags;
        pProps[i].queueCount = qf[i].queue_count;
        pProps[i].timestampValidBits = qf[i].timestamp_valid_bits;
        pProps[i].minImageTransferGranularity = {
            qf[i].min_image_transfer_granularity[0],
            qf[i].min_image_transfer_granularity[1],
            qf[i].min_image_transfer_granularity[2],
        };
    }
    *pCount = copy;
}

#include "icd_external.hpp"
#include "icd_properties.hpp"

VkResult VKAPI_CALL pnt_vkCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfoAbi* ci, const void*, VkInstance* pDevice) {
    if (!pd || !pDevice) return VK_ERROR_INITIALIZATION_FAILED;
    *pDevice = nullptr;
    const auto* gpu = static_cast<const PhysicalObject*>(pd);
    auto* instance = static_cast<InstanceObject*>(gpu->instance);
    pntvk::CreateDeviceReq req{};
    req.physical = gpu->remote_handle;
    const bool core11 = core11_enabled(gpu);
    uint32_t names = 0;
    pntvk::PresentSupport caps{};
    if (ci) {
        for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) {
            const char* name = ci->ppEnabledExtensionNames ? ci->ppEnabledExtensionNames[i] : nullptr;
            if (!name) return VK_ERROR_EXTENSION_NOT_PRESENT;
            uint32_t bit = 0;
            for (const auto& ext : device_exts) {
                if (!std::strcmp(name, ext.properties.extensionName)) {
                    bit = ext.bit;
                    break;
                }
            }
            if (!(gpu->extensions & bit)) return VK_ERROR_EXTENSION_NOT_PRESENT;
            if (bit == pntvk::kSwapchain) {
                if (!instance || !instance->surface) return VK_ERROR_EXTENSION_NOT_PRESENT;
                caps = gpu->support;
            }
            names |= bit;
        }
        req.extensions = names;
        if (core11) {
            req.extensions |= pntvk::kCore11 | kTemplateExtension;
            req.extensions |= gpu->extensions & (pntvk::kStorage16 | pntvk::kVariablePointers);
        }
        if ((req.extensions & pntvk::kMutableSwapchain) &&
            (req.extensions & pntvk::kMutableDependencies) != pntvk::kMutableDependencies)
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        if ((req.extensions & kRenderPass2Extension) &&
            (req.extensions & kRenderPass2Dependencies) != kRenderPass2Dependencies)
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        if (!pntvk::shader_types::valid_extensions(req.extensions)) return VK_ERROR_EXTENSION_NOT_PRESENT;
        if ((req.extensions & pntvk::kDedicatedAllocation) && !(req.extensions & pntvk::kMemoryRequirements2))
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        if (ci->queueCreateInfoCount != 1 || !ci->pQueueCreateInfos) return VK_ERROR_INITIALIZATION_FAILED;
        const auto& q = ci->pQueueCreateInfos[0];
        if (q.flags || q.queueFamilyIndex || q.queueCount != 1) return VK_ERROR_INITIALIZATION_FAILED;
    }
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    if (ci && !feature_chain::requested(*ci, instance, pd, req)) return VK_ERROR_FEATURE_NOT_PRESENT;
    // Templates and render pass 2 translate to existing protocol messages.
    // Never send a guest-only capability bit to the native device.
    const uint32_t enabled = req.extensions;
    req.extensions &= ~(kTemplateExtension | kRenderPass2Extension);
    pntvk::CreateDeviceReply reply{};
    pntvk::u32 written = 0;
    if (!c->query(pntvk::Op::CreateDevice, &req, sizeof(req), &reply, sizeof(reply), &written) ||
        written != sizeof(reply)) return VK_ERROR_INITIALIZATION_FAILED;
    if (reply.result != VK_SUCCESS) return reply.result;
    if (!reply.device) return VK_ERROR_INITIALIZATION_FAILED;
    auto* dev = new DeviceObject{};
    dev->remote_handle = reply.device;
    dev->extensions = enabled;
    dev->enabled_names = names;
    dev->core11 = core11;
    if (req.multiview) dev->max_views = gpu->multiview.views;
    dev->physical = req.physical;
    std::memcpy(&dev->enabled, &req.features, sizeof(req.features));
    dev->instance = instance;
    dev->support = caps;
    dev->can_present = instance && instance->surface && gpu->support.formats;
    if ((enabled & pntvk::kDeviceGroup) && caps.formats)
        dev->aliases = std::make_unique<DeviceObject::SwapAliases>();
    *pDevice = dev;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyDevice(VkInstance device, const void*) {
    if (!device) return;
    auto* obj = static_cast<DeviceObject*>(device);
    if (pntvk::IcdClient* c = get_client()) {
        pntvk::u64 dh = obj->remote_handle;
        (void)c->query(pntvk::Op::DestroyDevice, &dh, sizeof(dh), nullptr, 0, nullptr);
    }
    g_commands.destroy(obj->remote_handle);
    delete obj->queue;
    delete obj;
}

struct VkShaderModuleCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    size_t codeSize;
    const uint32_t* pCode;
};

struct VkBufferCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkDeviceSize size;
    VkFlags usage;
    uint32_t sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
};

struct VkMemoryAllocateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkDeviceSize allocationSize;
    uint32_t memoryTypeIndex;
};

struct VkMemoryRequirementsAbi {
    VkDeviceSize size;
    VkDeviceSize alignment;
    uint32_t memoryTypeBits;
};

#include "icd_pipeline_cache.hpp"

void VKAPI_CALL pnt_vkDestroyShaderModule(VkInstance device, uint64_t shaderModule, const void*) {
    if (!device || !shaderModule) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_shader_module(dev->remote_handle, shaderModule);
    }
}

VkResult VKAPI_CALL pnt_vkCreateBuffer(VkInstance device, const VkBufferCreateInfoAbi* pCreateInfo,
                                       const void*, uint64_t* pBuffer) {
    if (!device || !pCreateInfo || !pBuffer) return VK_ERROR_INITIALIZATION_FAILED;
    *pBuffer = 0;
    if (pCreateInfo->flags || pCreateInfo->sharingMode) return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_buffer(dev->remote_handle, pCreateInfo->size, pCreateInfo->usage, pCreateInfo->sharingMode, handle)) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *pBuffer = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyBuffer(VkInstance device, uint64_t buffer, const void*) {
    if (!device || !buffer) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_buffer(dev->remote_handle, buffer);
    }
}

#include "icd_memory.hpp"

void VKAPI_CALL pnt_vkFreeMemory(VkInstance device, uint64_t memory, const void*) {
    if (!device || !memory) return;
    static_cast<DeviceObject*>(device)->close_view(memory);
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->free_memory(dev->remote_handle, memory);
    }
}

#include "icd_bind_memory.hpp"

struct VkExtent3DAbi { uint32_t width, height, depth; };
struct VkImageCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t imageType;
    uint32_t format;
    VkExtent3DAbi extent;
    uint32_t mipLevels;
    uint32_t arrayLayers;
    uint32_t samples;
    uint32_t tiling;
    VkFlags usage;
    uint32_t sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
    uint32_t initialLayout;
};

struct VkComponentMappingAbi { uint32_t r, g, b, a; };
struct VkImageSubresourceRangeAbi {
    VkFlags aspectMask;
    uint32_t baseMipLevel;
    uint32_t levelCount;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
};
struct VkImageViewUsageCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags usage;
};
struct VkImageViewCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint64_t image;
    uint32_t viewType;
    uint32_t format;
    VkComponentMappingAbi components;
    VkImageSubresourceRangeAbi subresourceRange;
};

struct VkFenceCreateInfoAbi { uint32_t sType; const void* pNext; VkFlags flags; };
struct VkCommandPoolCreateInfoAbi { uint32_t sType; const void* pNext; VkFlags flags; uint32_t queueFamilyIndex; };

VkResult VKAPI_CALL pnt_vkCreateImage(VkInstance device, const VkImageCreateInfoAbi* ci, const void*, uint64_t* pImage) {
    if (!device || !ci || !pImage) return VK_ERROR_INITIALIZATION_FAILED;
    *pImage = 0;
    // No sparse images or shaderStorageImageMultisample. Multisampled
    // images are 2D, optimal tiled, non-cube, with one mip level.
    auto* dev = static_cast<DeviceObject*>(device);
    const bool slices = (dev->extensions & pntvk::kMaintenance1) && ci->imageType == 2 && ci->arrayLayers == 1;
    const uint32_t extended = (dev->extensions & pntvk::kMaintenance2) ?
        pntvk::kImageCreateBlockTexelViewCompatible | pntvk::kImageCreateExtendedUsage : 0u;
    const uint32_t flags = extended | pntvk::kImageCreateMutableFormat | (ci->imageType == 1 ? 0x10u : 0u) |
                           (slices ? pntvk::kImageCreate2DArrayCompatible : 0u) |
                           ((dev->extensions & pntvk::kBindMemory2) ? pntvk::kImageCreateAlias : 0u);
    if ((ci->flags & ~flags) || !pntvk::sample_bit(ci->samples) || ci->sharingMode || (ci->usage & ~0xffu))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (ci->samples != 1 && (ci->imageType != 1 || ci->tiling || ci->mipLevels != 1 ||
                             (ci->flags & 0x10u) || (ci->usage & 8u))) return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    pntvk::CreateImageReq req{dev->remote_handle, ci->imageType, ci->format, ci->extent.width, ci->extent.height,
                             ci->extent.depth, ci->mipLevels, ci->arrayLayers, ci->samples, ci->tiling, ci->usage,
                             ci->sharingMode, ci->initialLayout, ci->flags, 0};
    pntvk::u64 handle = 0;
    pntvk::ViewFormats views{};
    if (!collect_view_formats(ci->pNext, dev->extensions, ci->flags & pntvk::kImageCreateMutableFormat, views))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (const auto* alias = find_input<VkImageSwapchainCreateInfoKHRAbi>(ci->pNext, single_device::kSwapImage))
        if (alias->swapchain) return wsi::create_alias(*dev, *c, alias->swapchain, req, views, pImage);
    if (!c->create_image(req, views, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pImage = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyImage(VkInstance device, uint64_t image, const void*) {
    if (!device || !image) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = static_cast<DeviceObject*>(device);
        if (dev->aliases) dev->aliases->erase(image);
        (void)c->destroy_image(dev->remote_handle, image);
    }
}

void VKAPI_CALL pnt_vkGetDeviceMemoryCommitment(VkInstance device, uint64_t memory, VkDeviceSize* bytes) {
    if (!bytes) return;
    *bytes = 0;
    if (!device || !memory) return;
    ObjectQuery query;
    query.append(pntvk::DestroyResourceReq{handle_of(device), memory});
    VkDeviceSize committed{};
    if (query.send(pntvk::Op::GetDeviceMemoryCommitment, &committed, sizeof(committed)) == VK_SUCCESS)
        *bytes = committed;
}

void VKAPI_CALL pnt_vkGetImageSparseMemoryRequirements(VkInstance, uint64_t, uint32_t* count, void*) {
    // No image is created with VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT.
    // Vulkan specifies zero entries and no array writes.
    if (count) *count = 0;
}

VkResult VKAPI_CALL pnt_vkCreateImageView(VkInstance device, const VkImageViewCreateInfoAbi* ci, const void*, uint64_t* pView) {
    if (!device || !ci || !pView) return VK_ERROR_INITIALIZATION_FAILED;
    *pView = 0;
    auto* dev = static_cast<DeviceObject*>(device);
    if (ci->flags || ci->viewType > 6 || (ci->viewType == 6 && !dev->enabled.imageCubeArray))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    pntvk::CreateImageViewReq req{dev->remote_handle, ci->image, ci->viewType, ci->format,
                                 ci->subresourceRange.aspectMask, ci->subresourceRange.baseMipLevel,
                                 ci->subresourceRange.levelCount, ci->subresourceRange.baseArrayLayer,
                                 ci->subresourceRange.layerCount, 0,
                                 {ci->components.r, ci->components.g, ci->components.b, ci->components.a}};
    pntvk::u64 handle = 0;
    if (dev->extensions & pntvk::kMaintenance2) {
        const auto* usage = find_input<VkImageViewUsageCreateInfoAbi>(ci->pNext, kViewUsage);
        if (usage) {
            if (!usage->usage) return VK_ERROR_INITIALIZATION_FAILED;
            req.usage = usage->usage;
        }
    }
    if (!c->create_image_view(req, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pView = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyImageView(VkInstance device, uint64_t view, const void*) {
    if (!device || !view) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_image_view(dev->remote_handle, view);
    }
}

VkResult VKAPI_CALL pnt_vkCreateFence(VkInstance device, const VkFenceCreateInfoAbi* ci, const void*, uint64_t* pFence) {
    if (!device || !ci || !pFence) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_fence(dev->remote_handle, ci->flags, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pFence = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyFence(VkInstance device, uint64_t fence, const void*) {
    if (!device || !fence) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_fence(dev->remote_handle, fence);
    }
}

VkResult VKAPI_CALL pnt_vkGetFenceStatus(VkInstance device, uint64_t fence) {
    if (!device || !fence) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::i32 res = VK_ERROR_DEVICE_LOST;
    return c->get_fence_status(dev->remote_handle, fence, res) ? res : VK_ERROR_DEVICE_LOST;
}

#include "icd_fences.hpp"
#include "icd_queries.hpp"
#include "icd_events.hpp"

VkResult VKAPI_CALL pnt_vkCreateSemaphore(VkInstance device, const void*, const void*, uint64_t* pSemaphore) {
    if (!device || !pSemaphore) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_semaphore(dev->remote_handle, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pSemaphore = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroySemaphore(VkInstance device, uint64_t semaphore, const void*) {
    if (!device || !semaphore) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_semaphore(dev->remote_handle, semaphore);
    }
}

VkResult VKAPI_CALL pnt_vkCreateCommandPool(VkInstance device, const VkCommandPoolCreateInfoAbi* ci, const void*, uint64_t* pPool) {
    if (!device || !ci || !pPool || ci->queueFamilyIndex) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    pntvk::u64 handle = 0;
    if (!c->create_command_pool(dev->remote_handle, ci->queueFamilyIndex, ci->flags, handle)) return VK_ERROR_INITIALIZATION_FAILED;
    *pPool = handle;
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkDestroyCommandPool(VkInstance device, uint64_t pool, const void*) {
    if (!device || !pool) return;
    auto* dev = static_cast<DeviceObject*>(device);
    if (auto* c = get_client()) (void)c->destroy_command_pool(dev->remote_handle, pool);
    g_commands.destroy(dev->remote_handle, pool);
}

VkResult VKAPI_CALL pnt_vkResetCommandPool(VkInstance device, uint64_t pool, VkFlags flags) {
    if (!device || !pool) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = static_cast<DeviceObject*>(device);
    if (!c->reset_command_pool(dev->remote_handle, pool, flags)) return VK_ERROR_INITIALIZATION_FAILED;
    g_commands.reset(dev->remote_handle, pool, flags & 1u);  // RELEASE_RESOURCES
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkTrimCommandPoolKHR(VkInstance device, uint64_t pool, VkFlags flags) {
    auto* dev = static_cast<DeviceObject*>(device);
    if (!dev || !(dev->extensions & pntvk::kMaintenance1) || !pool || flags) return;
    g_commands.trim(dev->remote_handle, pool);
    const pntvk::ResetCommandPoolReq req{dev->remote_handle, pool, 0, 0};
    auto* c = get_client();
    if (!c || !c->query(pntvk::Op::TrimCommandPool, &req, sizeof(req), nullptr, 0))
        dev->update_failed->store(true);
}

VkResult VKAPI_CALL pnt_vkDeviceWaitIdle(VkInstance device) {
    if (!device) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    return c->device_wait_idle(dev->remote_handle) && !static_cast<DeviceObject*>(device)->update_failed->load()
               ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

// A device has one queue here, which goes by the device's handle.
void VKAPI_CALL pnt_vkGetDeviceQueue(VkInstance device, uint32_t family, uint32_t index, VkInstance* pQueue) {
    if (!pQueue) return;
    *pQueue = nullptr;
    if (!device || family || index) return;
    static std::mutex mu;
    std::lock_guard lk(mu);
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    if (!dev->queue) {
        dev->queue = new DispatchableObject{};
        dev->queue->remote_handle = dev->remote_handle;
        dev->queue->queue_owner = static_cast<DeviceObject*>(device);
    }
    *pQueue = dev->queue;
}

VkResult VKAPI_CALL pnt_vkQueueBindSparse(VkInstance queue, uint32_t, const void*, uint64_t) {
    if (!queue) return VK_ERROR_INITIALIZATION_FAILED;
    auto* q = static_cast<DispatchableObject*>(queue);
    auto* c = get_client();
    if (!c || c->is_lost() || !q->queue_owner || q->queue_owner->update_failed->load()) return VK_ERROR_DEVICE_LOST;
    // vkQueueBindSparse requires VK_QUEUE_SPARSE_BINDING_BIT even for
    // semaphore-only batches. No bridge queue exposes that capability.
    // Reject before consuming waits, signaling a fence or reading bindings.
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

VkResult VKAPI_CALL pnt_vkQueueWaitIdle(VkInstance device) {
    if (!device) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = reinterpret_cast<DispatchableObject*>(device);
    return c->queue_wait_idle(dev->remote_handle) && !dev->queue_owner->update_failed->load()
               ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

struct VkAttachmentDescriptionAbi {
    VkFlags flags;
    uint32_t format;
    uint32_t samples;
    uint32_t loadOp;
    uint32_t storeOp;
    uint32_t stencilLoadOp;
    uint32_t stencilStoreOp;
    uint32_t initialLayout;
    uint32_t finalLayout;
};
struct VkAttachmentReferenceAbi { uint32_t attachment, layout; };
struct VkSubpassDescriptionAbi {
    VkFlags flags;
    uint32_t pipelineBindPoint;
    uint32_t inputAttachmentCount;
    const VkAttachmentReferenceAbi* pInputAttachments;
    uint32_t colorAttachmentCount;
    const VkAttachmentReferenceAbi* pColorAttachments;
    const VkAttachmentReferenceAbi* pResolveAttachments;
    const VkAttachmentReferenceAbi* pDepthStencilAttachment;
    uint32_t preserveAttachmentCount;
    const uint32_t* pPreserveAttachments;
};
struct VkRenderPassCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t attachmentCount;
    const VkAttachmentDescriptionAbi* pAttachments;
    uint32_t subpassCount;
    const VkSubpassDescriptionAbi* pSubpasses;
    uint32_t dependencyCount;
    const void* pDependencies;
};
struct VkPipelineLayoutCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t setLayoutCount;
    const uint64_t* pSetLayouts;
    uint32_t pushConstantRangeCount;
    const void* pPushConstantRanges;
};
struct VkPipelineShaderStageCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t stage;
    uint64_t module;
    const char* pName;
    const void* pSpecializationInfo;
};
struct VkPipelineVertexInputStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t vertexBindingDescriptionCount;
    const void* pVertexBindingDescriptions;
    uint32_t vertexAttributeDescriptionCount;
    const void* pVertexAttributeDescriptions;
};
struct VkPipelineInputAssemblyStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t topology;
    VkBool32 primitiveRestartEnable;
};
struct VkViewportAbi { float x, y, width, height, minDepth, maxDepth; };
struct VkPipelineViewportStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t viewportCount;
    const VkViewportAbi* pViewports;
    uint32_t scissorCount;
    const VkRect2DAbi* pScissors;
};
struct VkPipelineRasterizationStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkBool32 depthClampEnable;
    VkBool32 rasterizerDiscardEnable;
    uint32_t polygonMode;
    VkFlags cullMode;
    uint32_t frontFace;
    VkBool32 depthBiasEnable;
    float depthBiasConstantFactor;
    float depthBiasClamp;
    float depthBiasSlopeFactor;
    float lineWidth;
};
struct VkPipelineMultisampleStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t rasterizationSamples;
    VkBool32 sampleShadingEnable;
    float minSampleShading;
    const uint32_t* pSampleMask;
    VkBool32 alphaToCoverageEnable, alphaToOneEnable;
};
struct VkPipelineColorBlendAttachmentStateAbi { VkBool32 blendEnable; uint32_t factors[6]; VkFlags colorWriteMask; };
struct VkPipelineColorBlendStateCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    VkBool32 logicOpEnable;
    uint32_t logicOp;
    uint32_t attachmentCount;
    const VkPipelineColorBlendAttachmentStateAbi* pAttachments;
    float blendConstants[4];
};
struct VkGraphicsPipelineCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint32_t stageCount;
    const VkPipelineShaderStageCreateInfoAbi* pStages;
    const VkPipelineVertexInputStateCreateInfoAbi* pVertexInputState;
    const VkPipelineInputAssemblyStateCreateInfoAbi* pInputAssemblyState;
    const void* pTessellationState;
    const VkPipelineViewportStateCreateInfoAbi* pViewportState;
    const VkPipelineRasterizationStateCreateInfoAbi* pRasterizationState;
    const VkPipelineMultisampleStateCreateInfoAbi* pMultisampleState;
    const void* pDepthStencilState;
    const VkPipelineColorBlendStateCreateInfoAbi* pColorBlendState;
    const void* pDynamicState;
    uint64_t layout;
    uint64_t renderPass;
    uint32_t subpass;
    uint64_t basePipelineHandle;
    int32_t basePipelineIndex;
};
struct VkCommandBufferAllocateInfoAbi { uint32_t sType; const void* pNext; uint64_t commandPool; uint32_t level; uint32_t commandBufferCount; };
struct VkCommandBufferInheritanceInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t renderPass;
    uint32_t subpass;
    uint64_t framebuffer;
    VkBool32 occlusionQueryEnable;
    VkFlags queryFlags, pipelineStatistics;
};
struct VkCommandBufferBeginInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    const VkCommandBufferInheritanceInfoAbi* pInheritanceInfo;
};
struct VkClearValueAbi { float color[4]; };
struct VkRenderPassBeginInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint64_t renderPass;
    uint64_t framebuffer;
    VkRect2DAbi renderArea;
    uint32_t clearValueCount;
    const VkClearValueAbi* pClearValues;
};
struct VkFramebufferCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    uint64_t renderPass;
    uint32_t attachmentCount;
    const uint64_t* pAttachments;
    uint32_t width;
    uint32_t height;
    uint32_t layers;
};
struct VkSubmitInfoAbi {
    uint32_t sType;
    const void* pNext;
    uint32_t waitSemaphoreCount;
    const uint64_t* pWaitSemaphores;
    const VkFlags* pWaitDstStageMask;
    uint32_t commandBufferCount;
    VkInstance const* pCommandBuffers;
    uint32_t signalSemaphoreCount;
    const uint64_t* pSignalSemaphores;
};

#include "icd_compute.hpp"
#include "icd_attachments.hpp"
#include "icd_graphics.hpp"

void VKAPI_CALL pnt_vkDestroyFramebuffer(VkInstance device, uint64_t fb, const void*) {
    if (!device || !fb) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_framebuffer(dev->remote_handle, fb);
    }
}

VkResult VKAPI_CALL pnt_vkCreatePipelineLayout(VkInstance device, const VkPipelineLayoutCreateInfoAbi* ci, const void*, uint64_t* pLayout) {
    if (!device || !ci || !pLayout) return VK_ERROR_INITIALIZATION_FAILED;
    *pLayout = 0;
    if (ci->flags || ci->setLayoutCount > pntvk::kMaxBoundSets) return VK_ERROR_FEATURE_NOT_PRESENT;
    ObjectQuery query;
    query.append(pntvk::PipelineLayoutReq{handle_of(device), ci->setLayoutCount, ci->pushConstantRangeCount});
    query.append_bytes(ci->pSetLayouts, uint64_t(ci->setLayoutCount) * sizeof(uint64_t));
    query.append_bytes(ci->pPushConstantRanges, uint64_t(ci->pushConstantRangeCount) * pntvk::kPushRangeBytes);
    auto* dev = static_cast<DeviceObject*>(device);
    std::shared_ptr<PushLayoutInfo> push;
    if (dev->extensions & pntvk::kPushDescriptor) {
        if (ci->setLayoutCount && !ci->pSetLayouts) return VK_ERROR_INITIALIZATION_FAILED;
        auto& cache = dev->descriptors;
        std::lock_guard lock(cache.mutex);
        for (uint32_t i = 0; i < ci->setLayoutCount; ++i) {
            auto it = cache.layouts.find(ci->pSetLayouts[i]);
            if (it == cache.layouts.end()) return VK_ERROR_INITIALIZATION_FAILED;
            if (!it->second.push) continue;
            if (push) return VK_ERROR_FEATURE_NOT_PRESENT;
            push = std::make_shared<PushLayoutInfo>();
            push->index = i;
            push->immutable = it->second.immutable;
        }
    }
    const auto rc = query.create(pntvk::Op::CreatePipelineLayout, pLayout);
    if (rc == VK_SUCCESS && push) {
        auto& cache = dev->descriptors;
        std::lock_guard lock(cache.mutex);
        cache.pushes.emplace(*pLayout, std::move(push));
    }
    return rc;
}

void VKAPI_CALL pnt_vkDestroyPipelineLayout(VkInstance device, uint64_t layout, const void*) {
    if (!device || !layout) return;
    auto* dev = static_cast<DeviceObject*>(device);
    if (dev->extensions & pntvk::kPushDescriptor) {
        auto& cache = dev->descriptors;
        std::lock_guard lock(cache.mutex);
        cache.pushes.erase(layout);
    }
    if (auto* c = get_client()) (void)c->destroy_pipeline_layout(dev->remote_handle, layout);
}

void VKAPI_CALL pnt_vkDestroyPipeline(VkInstance device, uint64_t pipeline, const void*) {
    if (!device || !pipeline) return;
    if (pntvk::IcdClient* c = get_client()) {
        auto* dev = reinterpret_cast<DispatchableObject*>(device);
        (void)c->destroy_pipeline(dev->remote_handle, pipeline);
    }
}

VkResult VKAPI_CALL pnt_vkAllocateCommandBuffers(VkInstance device, const VkCommandBufferAllocateInfoAbi* ai, VkInstance* pCmds) {
    if (!device || !ai || !pCmds || !ai->commandBufferCount) return VK_ERROR_INITIALIZATION_FAILED;
    std::fill_n(pCmds, ai->commandBufferCount, nullptr);
    if (ai->level > 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    auto* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* dev = static_cast<DeviceObject*>(device);
    for (uint32_t i = 0; i < ai->commandBufferCount; ++i) {
        auto obj = std::make_shared<CommandObject>();
        obj->client = c;
        obj->owner_device = dev->remote_handle;
        obj->device = dev;
        obj->pool = ai->commandPool;
        obj->depth_bias_clamp = dev->enabled.depthBiasClamp;
        obj->precise = dev->enabled.occlusionQueryPrecise;
        obj->multi_draw = dev->enabled.multiDrawIndirect;
        obj->secondary = ai->level == 1;
        if (!c->allocate_command_buffer(dev->remote_handle, ai->commandPool, ai->level, obj->remote_handle)) {
            for (uint32_t j = 0; j < i; ++j) {
                if (auto old = g_commands.remove(pCmds[j], dev->remote_handle, ai->commandPool))
                    c->free_command_buffer(dev->remote_handle, old->remote_handle);
                pCmds[j] = nullptr;
            }
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        g_commands.add(obj);
        pCmds[i] = obj.get();
    }
    return VK_SUCCESS;
}

void VKAPI_CALL pnt_vkFreeCommandBuffers(VkInstance device, uint64_t pool, uint32_t count, const VkInstance* pCmds) {
    if (!device || !count || !pCmds) return;
    auto* dev = static_cast<DeviceObject*>(device);
    for (uint32_t i = 0; i < count; ++i)
        if (auto obj = g_commands.remove(pCmds[i], dev->remote_handle, pool))
            obj->client->free_command_buffer(dev->remote_handle, obj->remote_handle);
}

VkResult VKAPI_CALL pnt_vkResetCommandBuffer(VkInstance cmd, VkFlags flags) {
    if (!cmd) return VK_ERROR_INITIALIZATION_FAILED;
    auto obj = g_commands.get(cmd);
    if (!obj) return VK_ERROR_INITIALIZATION_FAILED;
    const pntvk::BeginCmdBufReq req{obj->owner_device, obj->remote_handle, flags, 0};
    if (!obj->client->query(pntvk::Op::ResetCommandBuffer, &req, sizeof(req), nullptr, 0))
        return VK_ERROR_INITIALIZATION_FAILED;
    obj->reset(flags & 1u);
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkBeginCommandBuffer(VkInstance cmd, const VkCommandBufferBeginInfoAbi* bi) {
    if (!cmd || !bi) return VK_ERROR_INITIALIZATION_FAILED;
    auto obj = g_commands.get(cmd);
    if (!obj) return VK_ERROR_INITIALIZATION_FAILED;
    if (bi->flags & ~7u) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (const auto* group = find_input<VkDeviceGroupCommandBufferBeginInfoAbi>(bi->pNext, single_device::kCommand))
        if (!single_device::enabled(obj->device) || group->deviceMask != 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (obj->secondary) {
        const auto* info = bi->pInheritanceInfo;
        if (!info) return VK_ERROR_INITIALIZATION_FAILED;
        if (info->pNext || info->occlusionQueryEnable) return VK_ERROR_FEATURE_NOT_PRESENT;
        pntvk::CommandInheritance inheritance{};
        if (bi->flags & 2u) {  // RENDER_PASS_CONTINUE
            inheritance.render_pass = info->renderPass;
            inheritance.framebuffer = info->framebuffer;  // may be null for a compatible framebuffer
            inheritance.subpass = info->subpass;
        }
        ObjectQuery query;
        query.append(pntvk::BeginCmdBufReq{obj->owner_device, obj->remote_handle, bi->flags, 1});
        query.append(inheritance);
        const auto rc = query.send(pntvk::Op::BeginCommandBuffer, nullptr, 0);
        if (rc != VK_SUCCESS) return rc;
    } else if (!obj->client->begin_command_buffer(obj->owner_device, obj->remote_handle, bi->flags)) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    obj->reset(false);
    obj->recording = true;
    return VK_SUCCESS;
}

VkResult VKAPI_CALL pnt_vkEndCommandBuffer(VkInstance cmd) {
    if (!cmd) return VK_ERROR_INITIALIZATION_FAILED;
    auto obj = g_commands.get(cmd);
    if (!obj) return VK_ERROR_INITIALIZATION_FAILED;
    if (!obj->recording) return VK_ERROR_INITIALIZATION_FAILED;
    obj->flush();
    obj->recording = false;
    if (obj->status != VK_SUCCESS) return obj->status;
    obj->executable = obj->client->end_command_buffer(obj->owner_device, obj->remote_handle);
    return obj->executable ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

void VKAPI_CALL pnt_vkCmdExecuteCommands(VkInstance cmd, uint32_t count, VkInstance const* secondary) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    if (obj->secondary || !count || !secondary) return obj->fail(VK_ERROR_INITIALIZATION_FAILED);
    auto* out = obj->append(pntvk::RecordOp::ExecuteCommands, pntvk::ExecuteReq{count, 0},
                            uint64_t(count) * sizeof(uint64_t));
    if (out && !g_commands.encode(obj->owner_device, secondary, count, out, true))
        obj->fail(VK_ERROR_INITIALIZATION_FAILED);
}

void VKAPI_CALL pnt_vkCmdEndRenderPass(VkInstance cmd) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    obj->append(pntvk::RecordOp::EndPass, pntvk::DestroyResourceReq{obj->owner_device, obj->remote_handle});
}

#include "icd_render_pass2.hpp"

void VKAPI_CALL pnt_vkCmdBindPipeline(VkInstance cmd, uint32_t bindPoint, uint64_t pipeline) {
    if (!cmd || !pipeline) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    const pntvk::CmdBindPipelineReq req{obj->owner_device, obj->remote_handle, pipeline, bindPoint, 0};
    obj->append(pntvk::RecordOp::BindPipeline, req);
}

void VKAPI_CALL pnt_vkCmdDraw(VkInstance cmd, uint32_t vtxCount, uint32_t instCount, uint32_t firstVtx, uint32_t firstInst) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    pntvk::CmdDrawReq req{obj->owner_device, obj->remote_handle, vtxCount, instCount, firstVtx, firstInst};
    obj->append(pntvk::RecordOp::Draw, req);
}

void VKAPI_CALL pnt_vkCmdDrawIndexed(VkInstance cmd, uint32_t idxCount, uint32_t instCount, uint32_t firstIdx,
                                     int32_t vtxOff, uint32_t firstInst) {
    if (!cmd) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    pntvk::CmdDrawIndexedReq req{obj->owner_device, obj->remote_handle, idxCount, instCount, firstIdx, vtxOff, firstInst, 0};
    obj->append(pntvk::RecordOp::DrawIndexed, req);
}

struct VkImageSubresourceLayersAbi { uint32_t aspectMask, mipLevel, baseArrayLayer, layerCount; };
struct VkOffset3DAbi { int32_t x, y, z; };
struct VkBufferImageCopyAbi {
    VkDeviceSize bufferOffset;
    uint32_t bufferRowLength;
    uint32_t bufferImageHeight;
    VkImageSubresourceLayersAbi imageSubresource;
    VkOffset3DAbi imageOffset;
    VkExtent3DAbi imageExtent;
};

struct VkBufferCopyAbi { VkDeviceSize srcOffset, dstOffset, size; };

void VKAPI_CALL pnt_vkCmdBindVertexBuffers(VkInstance cmd, uint32_t firstBinding, uint32_t bindingCount,
                                           const uint64_t* pBuffers, const VkDeviceSize* pOffsets) {
    if (!cmd || !bindingCount || !pBuffers || !pOffsets) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    for (uint32_t i = 0; i < bindingCount; ++i) {
        pntvk::CmdBindVertexBufferReq req{obj->owner_device, obj->remote_handle, pBuffers[i], pOffsets[i], firstBinding + i, 0};
        obj->append(pntvk::RecordOp::BindVertex, req);
    }
}

void VKAPI_CALL pnt_vkCmdBindIndexBuffer(VkInstance cmd, uint64_t buffer, VkDeviceSize offset, uint32_t indexType) {
    if (!cmd || !buffer) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    pntvk::CmdBindIndexBufferReq req{obj->owner_device, obj->remote_handle, buffer, offset, indexType, 0};
    obj->append(pntvk::RecordOp::BindIndex, req);
}

#include "icd_transfer.hpp"

void VKAPI_CALL pnt_vkCmdSetViewport(VkInstance cmd, uint32_t firstViewport, uint32_t viewportCount, const VkViewportAbi* pViewports) {
    if (!cmd || firstViewport != 0 || viewportCount != 1 || !pViewports) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    const auto& v = pViewports[0];
    pntvk::CmdSetViewportReq req{obj->owner_device, obj->remote_handle, v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
    obj->append(pntvk::RecordOp::SetViewport, req);
}

void VKAPI_CALL pnt_vkCmdSetScissor(VkInstance cmd, uint32_t firstScissor, uint32_t scissorCount, const VkRect2DAbi* pScissors) {
    if (!cmd || firstScissor != 0 || scissorCount != 1 || !pScissors) return;
    auto* obj = static_cast<CommandObject*>(cmd);
    const auto& s = pScissors[0];
    pntvk::CmdSetScissorReq req{obj->owner_device, obj->remote_handle, s.offset.x, s.offset.y, s.extent.width, s.extent.height};
    obj->append(pntvk::RecordOp::SetScissor, req);
}

#include "icd_maps.hpp"

#include "icd_submit.hpp"

VkResult VKAPI_CALL pnt_vkRunTriangleTest(VkPhysicalDevice physicalDevice, pntvk::TriangleTestPayload* pOut) {
    if (!physicalDevice || !pOut) return VK_ERROR_INITIALIZATION_FAILED;
    pntvk::IcdClient* c = get_client();
    if (!c) return VK_ERROR_DEVICE_LOST;
    auto* obj = reinterpret_cast<DispatchableObject*>(physicalDevice);
    if (!c->run_triangle_test(obj->remote_handle, *pOut)) return VK_ERROR_DEVICE_LOST;
    return pOut->ok ? VK_SUCCESS : (pOut->vk_result ? pOut->vk_result : VK_ERROR_INITIALIZATION_FAILED);
}

#include "icd_core11.hpp"

PFN_vkVoidFunction lookup_physical(InstanceObject* instance, const char* name) {
    if (!name) return nullptr;
    if (instance)
        if (auto fn = core11::physical_proc(name)) return fn;
    if (instance && instance->external_caps) {
        if ((instance->external_caps & instance_ext::memory) &&
            !std::strcmp(name, "vkGetPhysicalDeviceExternalBufferPropertiesKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceExternalBufferPropertiesKHR);
        if ((instance->external_caps & instance_ext::semaphore) &&
            !std::strcmp(name, "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR);
        if ((instance->external_caps & instance_ext::fence) &&
            !std::strcmp(name, "vkGetPhysicalDeviceExternalFencePropertiesKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceExternalFencePropertiesKHR);
    }
    if (instance && (instance->enabled_names & instance_ext::properties2)) {
        if (std::strcmp(name, "vkGetPhysicalDeviceFeatures2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFeatures2KHR);
        if (std::strcmp(name, "vkGetPhysicalDeviceProperties2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceProperties2KHR);
        if (std::strcmp(name, "vkGetPhysicalDeviceFormatProperties2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFormatProperties2KHR);
        if (std::strcmp(name, "vkGetPhysicalDeviceImageFormatProperties2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceImageFormatProperties2KHR);
        if (std::strcmp(name, "vkGetPhysicalDeviceQueueFamilyProperties2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceQueueFamilyProperties2KHR);
        if (std::strcmp(name, "vkGetPhysicalDeviceMemoryProperties2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceMemoryProperties2KHR);
        if (std::strcmp(name, "vkGetPhysicalDeviceSparseImageFormatProperties2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSparseImageFormatProperties2KHR);
    }
    if (std::strcmp(name, "vkCreateDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDevice);
    if (std::strcmp(name, "vkEnumerateDeviceLayerProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateDeviceLayerProperties);
    if (std::strcmp(name, "vkEnumerateDeviceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateDeviceExtensionProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceFormatProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFormatProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceImageFormatProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceImageFormatProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceSparseImageFormatProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceSparseImageFormatProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceFeatures") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceFeatures);
    if (std::strcmp(name, "vkGetPhysicalDeviceMemoryProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceMemoryProperties);
    if (std::strcmp(name, "vkGetPhysicalDeviceQueueFamilyProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPhysicalDeviceQueueFamilyProperties);
    if (std::strcmp(name, "vk_pntRunTriangleTest") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkRunTriangleTest);
    return wsi::physical_proc(instance, name);
}

PFN_vkVoidFunction VKAPI_CALL pnt_vkGetDeviceProcAddr(VkInstance device, const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDevice);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceProcAddr);
    if (std::strcmp(name, "vkCreateEvent") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateEvent);
    if (std::strcmp(name, "vkDestroyEvent") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyEvent);
    if (std::strcmp(name, "vkGetEventStatus") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetEventStatus);
    if (std::strcmp(name, "vkSetEvent") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkSetEvent);
    if (std::strcmp(name, "vkResetEvent") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetEvent);
    if (std::strcmp(name, "vkCmdSetEvent") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetEvent);
    if (std::strcmp(name, "vkCmdResetEvent") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdResetEvent);
    if (std::strcmp(name, "vkCmdWaitEvents") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdWaitEvents);
    if (std::strcmp(name, "vkCreateQueryPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateQueryPool);
    if (std::strcmp(name, "vkDestroyQueryPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyQueryPool);
    if (std::strcmp(name, "vkGetQueryPoolResults") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetQueryPoolResults);
    if (std::strcmp(name, "vkCmdBeginQuery") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBeginQuery);
    if (std::strcmp(name, "vkCmdEndQuery") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdEndQuery);
    if (std::strcmp(name, "vkCmdResetQueryPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdResetQueryPool);
    if (std::strcmp(name, "vkCmdCopyQueryPoolResults") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyQueryPoolResults);
    if (std::strcmp(name, "vkCmdWriteTimestamp") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdWriteTimestamp);
    if (std::strcmp(name, "vkCreatePipelineCache") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreatePipelineCache);
    if (std::strcmp(name, "vkDestroyPipelineCache") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyPipelineCache);
    if (std::strcmp(name, "vkGetPipelineCacheData") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetPipelineCacheData);
    if (std::strcmp(name, "vkMergePipelineCaches") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkMergePipelineCaches);
    if (std::strcmp(name, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateShaderModule);
    if (std::strcmp(name, "vkDestroyShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyShaderModule);
    if (std::strcmp(name, "vkCreateBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateBuffer);
    if (std::strcmp(name, "vkDestroyBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyBuffer);
    if (std::strcmp(name, "vkGetDeviceMemoryCommitment") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceMemoryCommitment);
    if (std::strcmp(name, "vkGetBufferMemoryRequirements") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetBufferMemoryRequirements);
    if (std::strcmp(name, "vkAllocateMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkAllocateMemory);
    if (std::strcmp(name, "vkFreeMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkFreeMemory);
    if (std::strcmp(name, "vkBindBufferMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindBufferMemory);
    if (std::strcmp(name, "vkCreateImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateImage);
    if (std::strcmp(name, "vkDestroyImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyImage);
    if (std::strcmp(name, "vkGetImageSparseMemoryRequirements") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageSparseMemoryRequirements);
    if (std::strcmp(name, "vkGetImageMemoryRequirements") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageMemoryRequirements);
    if (std::strcmp(name, "vkBindImageMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBindImageMemory);
    if (std::strcmp(name, "vkCreateImageView") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateImageView);
    if (std::strcmp(name, "vkDestroyImageView") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyImageView);
    if (std::strcmp(name, "vkCreateFence") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateFence);
    if (std::strcmp(name, "vkDestroyFence") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyFence);
    if (std::strcmp(name, "vkGetFenceStatus") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetFenceStatus);
    if (std::strcmp(name, "vkWaitForFences") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkWaitForFences);
    if (std::strcmp(name, "vkResetFences") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetFences);
    if (std::strcmp(name, "vkCreateSemaphore") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateSemaphore);
    if (std::strcmp(name, "vkDestroySemaphore") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroySemaphore);
    if (std::strcmp(name, "vkCreateCommandPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateCommandPool);
    if (std::strcmp(name, "vkDestroyCommandPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyCommandPool);
    if (std::strcmp(name, "vkResetCommandPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetCommandPool);
    if (std::strcmp(name, "vkDeviceWaitIdle") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDeviceWaitIdle);
    if (std::strcmp(name, "vkGetDeviceQueue") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDeviceQueue);
    if (std::strcmp(name, "vkQueueBindSparse") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkQueueBindSparse);
    if (std::strcmp(name, "vkQueueWaitIdle") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkQueueWaitIdle);
    if (std::strcmp(name, "vkCreateRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateRenderPass);
    if (std::strcmp(name, "vkDestroyRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyRenderPass);
    if (std::strcmp(name, "vkCreateFramebuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateFramebuffer);
    if (std::strcmp(name, "vkDestroyFramebuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyFramebuffer);
    if (std::strcmp(name, "vkCreatePipelineLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreatePipelineLayout);
    if (std::strcmp(name, "vkDestroyPipelineLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyPipelineLayout);
    if (std::strcmp(name, "vkCreateComputePipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateComputePipelines);
    if (std::strcmp(name, "vkCmdDispatch") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDispatch);
    if (std::strcmp(name, "vkCmdDispatchIndirect") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDispatchIndirect);
    if (std::strcmp(name, "vkCreateGraphicsPipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateGraphicsPipelines);
    if (std::strcmp(name, "vkDestroyPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyPipeline);
    if (std::strcmp(name, "vkAllocateCommandBuffers") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkAllocateCommandBuffers);
    if (std::strcmp(name, "vkFreeCommandBuffers") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkFreeCommandBuffers);
    if (std::strcmp(name, "vkCreateSampler") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateSampler);
    if (std::strcmp(name, "vkCreateBufferView") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateBufferView);
    if (std::strcmp(name, "vkCreateDescriptorSetLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDescriptorSetLayout);
    if (std::strcmp(name, "vkCreateDescriptorPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateDescriptorPool);
    if (std::strcmp(name, "vkAllocateDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkAllocateDescriptorSets);
    if (std::strcmp(name, "vkFreeDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkFreeDescriptorSets);
    if (std::strcmp(name, "vkResetDescriptorPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetDescriptorPool);
    if (std::strcmp(name, "vkDestroySampler") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroySampler);
    if (std::strcmp(name, "vkDestroyBufferView") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyBufferView);
    if (std::strcmp(name, "vkDestroyDescriptorSetLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDescriptorSetLayout);
    if (std::strcmp(name, "vkDestroyDescriptorPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyDescriptorPool);
    if (std::strcmp(name, "vkUpdateDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkUpdateDescriptorSets);
    if (std::strcmp(name, "vkCmdBindDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindDescriptorSets);
    if (std::strcmp(name, "vkGetRenderAreaGranularity") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetRenderAreaGranularity);
    if (std::strcmp(name, "vkCmdPushConstants") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdPushConstants);
    if (std::strcmp(name, "vkCmdSetLineWidth") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetLineWidth);
    if (std::strcmp(name, "vkCmdSetDepthBounds") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetDepthBounds);
    if (std::strcmp(name, "vkCmdSetDepthBias") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetDepthBias);
    if (std::strcmp(name, "vkCmdSetBlendConstants") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetBlendConstants);
    if (std::strcmp(name, "vkCmdSetStencilCompareMask") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetStencilCompareMask);
    if (std::strcmp(name, "vkCmdSetStencilWriteMask") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetStencilWriteMask);
    if (std::strcmp(name, "vkCmdSetStencilReference") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetStencilReference);
    if (std::strcmp(name, "vkCmdClearAttachments") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdClearAttachments);
    if (std::strcmp(name, "vkCmdDrawIndirect") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndirect);
    if (std::strcmp(name, "vkCmdDrawIndexedIndirect") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndexedIndirect);
    if (std::strcmp(name, "vkResetCommandBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkResetCommandBuffer);
    if (std::strcmp(name, "vkCmdPipelineBarrier") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdPipelineBarrier);
    if (std::strcmp(name, "vkCmdCopyBufferToImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyBufferToImage);
    if (std::strcmp(name, "vkCmdCopyImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyImage);
    if (std::strcmp(name, "vkCmdResolveImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdResolveImage);
    if (std::strcmp(name, "vkCmdBlitImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBlitImage);
    if (std::strcmp(name, "vkCmdClearDepthStencilImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdClearDepthStencilImage);
    if (std::strcmp(name, "vkCmdClearColorImage") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdClearColorImage);
    if (std::strcmp(name, "vkCmdFillBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdFillBuffer);
    if (std::strcmp(name, "vkCmdUpdateBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdUpdateBuffer);
    if (std::strcmp(name, "vkBeginCommandBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkBeginCommandBuffer);
    if (std::strcmp(name, "vkEndCommandBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEndCommandBuffer);
    if (std::strcmp(name, "vkCmdBeginRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBeginRenderPass);
    if (std::strcmp(name, "vkCmdExecuteCommands") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdExecuteCommands);
    if (std::strcmp(name, "vkCmdNextSubpass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdNextSubpass);
    if (std::strcmp(name, "vkCmdEndRenderPass") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdEndRenderPass);
    if (std::strcmp(name, "vkCmdBindPipeline") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindPipeline);
    if (std::strcmp(name, "vkCmdDraw") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDraw);
    if (std::strcmp(name, "vkCmdDrawIndexed") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdDrawIndexed);
    if (std::strcmp(name, "vkQueueSubmit") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkQueueSubmit);
    if (std::strcmp(name, "vkCmdCopyImageToBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyImageToBuffer);
    if (std::strcmp(name, "vkGetImageSubresourceLayout") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetImageSubresourceLayout);
    if (std::strcmp(name, "vkFlushMappedMemoryRanges") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkFlushMappedMemoryRanges);
    if (std::strcmp(name, "vkInvalidateMappedMemoryRanges") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkInvalidateMappedMemoryRanges);
    if (std::strcmp(name, "vkMapMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkMapMemory);
    if (std::strcmp(name, "vkUnmapMemory") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkUnmapMemory);
    if (std::strcmp(name, "vkCmdBindVertexBuffers") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindVertexBuffers);
    if (std::strcmp(name, "vkCmdBindIndexBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdBindIndexBuffer);
    if (std::strcmp(name, "vkCmdCopyBuffer") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdCopyBuffer);
    if (std::strcmp(name, "vkCmdSetViewport") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetViewport);
    if (std::strcmp(name, "vkCmdSetScissor") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCmdSetScissor);
    auto* dev = static_cast<DeviceObject*>(device);
    // GIPA (no device here) resolves core commands. GDPA limits them to
    // the application's version and the selected physical device.
    if (!dev || dev->core11)
        if (auto fn = core11::device_proc(name)) return fn;
    if (!dev) return nullptr;
    if (!std::strcmp(name, "vkGetDescriptorSetLayoutSupportKHR") && (dev->enabled_names & pntvk::kMaintenance3))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDescriptorSetLayoutSupportKHR);
    if (!std::strcmp(name, "vkTrimCommandPoolKHR") && (dev->enabled_names & pntvk::kMaintenance1))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkTrimCommandPoolKHR);
    if (dev->enabled_names & pntvk::kMemoryRequirements2)
        if (auto fn = memory_requirements_proc(name)) return fn;
    if (dev->enabled_names & pntvk::kBindMemory2)
        if (auto fn = memory_binding_proc(name)) return fn;
    if (dev->enabled_names & pntvk::kPushDescriptor)
        if (auto fn = push_proc(name, (dev->extensions & kTemplateExtension) != 0)) return fn;
    if (dev->enabled_names & kTemplateExtension)
        if (auto fn = template_proc(name)) return fn;
    if (dev->enabled_names & kRenderPass2Extension)
        if (auto fn = render_pass2_proc(name)) return fn;
    if (dev->enabled_names & pntvk::kDrawIndirectCount)
        if (auto fn = draw_count_proc(name)) return fn;
    if (dev->enabled_names & pntvk::kDeviceGroup)
        if (auto fn = single_device::device_proc(name)) return fn;
    // Promoted device groups add WSI commands to KHR_swapchain.
    if (single_device::enabled(dev) && static_cast<InstanceObject*>(dev->instance)->surface &&
        ((dev->enabled_names & pntvk::kDeviceGroup) || dev->support.formats))
        if (auto fn = wsi::group_device_proc(name, dev->support.formats != 0)) return fn;
    return dev->support.formats ? wsi::device_proc(name) : nullptr;
}

PFN_vkVoidFunction lookup_proc(InstanceObject* instance, const char* name);

PFN_vkVoidFunction VKAPI_CALL pnt_vkGetInstanceProcAddr(VkInstance instance, const char* name) {
    if (!name) return nullptr;
    // The standard entry point only resolves global commands without an
    // instance. Keep the existing private ICD lookup for PocketNT clients.
    if (!instance && std::strcmp(name, "vkGetInstanceProcAddr") && std::strcmp(name, "vkCreateInstance") &&
        std::strcmp(name, "vkEnumerateInstanceVersion") && std::strcmp(name, "vkEnumerateInstanceLayerProperties") &&
        std::strcmp(name, "vkEnumerateInstanceExtensionProperties")) return nullptr;
    return lookup_proc(static_cast<InstanceObject*>(instance), name);
}

PFN_vkVoidFunction lookup_proc(InstanceObject* instance, const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetInstanceProcAddr);
    if (std::strcmp(name, "vkEnumerateInstanceVersion") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateInstanceVersion);
    if (std::strcmp(name, "vkEnumerateInstanceLayerProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateInstanceLayerProperties);
    if (std::strcmp(name, "vkEnumerateInstanceExtensionProperties") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumerateInstanceExtensionProperties);
    if (std::strcmp(name, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkCreateInstance);
    if (std::strcmp(name, "vkDestroyInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkDestroyInstance);
    if (std::strcmp(name, "vkEnumeratePhysicalDevices") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumeratePhysicalDevices);
    if (instance && (!std::strcmp(name, "vkEnumeratePhysicalDeviceGroups") ||
        ((instance->enabled_names & instance_ext::group_creation) && !std::strcmp(name, "vkEnumeratePhysicalDeviceGroupsKHR"))))
        return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkEnumeratePhysicalDeviceGroupsKHR);
    if (auto fn = lookup_physical(instance, name)) return fn;
    if (instance && instance->surface) {
        if (instance->win32 && !std::strcmp(name, "vkCreateWin32SurfaceKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(wsi::create_surface);
        if (!std::strcmp(name, "vkDestroySurfaceKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(wsi::destroy_surface);
    }
    if (instance) {
        if (!std::strcmp(name, "vkGetDescriptorSetLayoutSupportKHR") && extension_available(*instance, pntvk::kMaintenance3))
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkGetDescriptorSetLayoutSupportKHR);
        if (!std::strcmp(name, "vkTrimCommandPoolKHR") && extension_available(*instance, pntvk::kMaintenance1))
            return reinterpret_cast<PFN_vkVoidFunction>(pnt_vkTrimCommandPoolKHR);
        if (auto fn = memory_requirements_proc(name))
            return extension_available(*instance, pntvk::kMemoryRequirements2) ? fn : nullptr;
        if (auto fn = memory_binding_proc(name))
            return extension_available(*instance, pntvk::kBindMemory2) ? fn : nullptr;
        if (auto fn = push_proc(name, true))
            return extension_available(*instance, pntvk::kPushDescriptor) ? fn : nullptr;
        if (auto fn = template_proc(name))
            return extension_available(*instance, kTemplateExtension) ? fn : nullptr;
        if (auto fn = render_pass2_proc(name))
            return extension_available(*instance, kRenderPass2Extension) ? fn : nullptr;
        if (auto fn = draw_count_proc(name))
            return extension_available(*instance, pntvk::kDrawIndirectCount) ? fn : nullptr;
        if (auto fn = single_device::device_proc(name))
            return extension_available(*instance, pntvk::kDeviceGroup) ? fn : nullptr;
        if (instance->surface && instance->group_creation)
            if (auto fn = wsi::group_device_proc(name, true))
                return extension_available(*instance, pntvk::kDeviceGroup) && wsi::group_device_proc(name, instance->group_swapchain) ?
                       fn : nullptr;
        if (auto fn = wsi::device_proc(name))
            return extension_available(*instance, pntvk::kSwapchain) ? fn : nullptr;
    }
    return pnt_vkGetDeviceProcAddr(nullptr, name);
}

}  // namespace

extern "C" {

VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t* pSupportedVersion) {
    if (!pSupportedVersion) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (*pSupportedVersion > kSupportedIcdVersion) *pSupportedVersion = kSupportedIcdVersion;
    return VK_SUCCESS;
}

PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char* pName) {
    return lookup_proc(static_cast<InstanceObject*>(instance), pName);
}

PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char* pName) {
    return lookup_physical(static_cast<InstanceObject*>(instance), pName);
}

}  // extern "C"
