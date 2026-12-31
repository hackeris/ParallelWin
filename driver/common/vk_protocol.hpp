// How a future Windows Vulkan ICD (vulkan-1.dll / pntvk.dll) talks to the Android Vulkan daemon
// (pntvk / pntgpu) over a shared memfd ring and SOCK_SEQPACKET socket, matching driver/common/protocol.hpp.
//
// Phase 1 covers loader/ICD discovery, physical device queries, instance/device lifecycle, memory
// and resource creation, and swapchain presentation framing. Every command header is 8-byte aligned.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pntvk {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;

constexpr u32 kProtocolVersion = 37;
constexpr u32 kHeaderBytes = 4096;
constexpr int kSocketFd = 3, kRingFd = 4;  // what the Vulkan process gets from the kernel; 0 to 2 are the usual ones
constexpr u32 kRingSize = 16u << 20;  // power of two; follows the header page
constexpr u32 kMaxCommandBytes = 4u << 20;
constexpr u32 kMaxQueryBytes = 64u << 10;
constexpr u64 kMaxMemoryMapBytes = 4ull << 30;
constexpr u32 kEscapeMagic = 0x4B564E50;  // "PNVK"

static_assert((kRingSize & (kRingSize - 1)) == 0, "kRingSize must be a power of two");
static_assert(kHeaderBytes >= 64, "kHeaderBytes must cover Header");

// Shared-memory control page at offset 0 of the memfd mapping.
struct Header {
    volatile u32 head;       // bytes written by guest ICD (monotonically wrapping u32)
    volatile u32 tail;       // bytes consumed by host daemon
    volatile u32 completed;  // last completed submission serial
    volatile u32 sleeping;   // host is waiting on futex(&sleeping)
    volatile u32 waiting;    // guest waiters active on futex(&completed)
    volatile u32 lost;       // 1 if host daemon failed or disconnected
    volatile u32 ready;      // 1 once host daemon initialized the Vulkan device
    u32 version;             // kProtocolVersion
    u32 api_version;         // VK_MAKE_API_VERSION reported by host device
    u32 max_physical_devices;
    u64 timestamp_frequency;
    u32 has_device_ids;       // All physical devices support ID queries.
    u32 reserved;
};

// D3DKMTEscape / kernel transport request for Vulkan daemon lifecycle.
struct Escape {
    static constexpr u32 kMagic = kEscapeMagic;
    enum : u32 {
        Connect = 1,
        MapMemoryFd = 2,
        Wake = 3,
        Wait = 4,
        QueryInfo = 5,
        Disconnect = 6,
        Query = 7,
        SurfaceExtent = 8,  // p = HWND, a/b = pixel extent, zero while minimized
    };
    u32 magic = kMagic;
    u32 op = 0;
    u32 a = 0;
    u32 b = 0;
    u64 p = 0;
};
static_assert(sizeof(Escape) == 24);

// Guest buffer descriptor pointed to by Escape::p when Escape::op == Escape::Query.
struct QueryBuffer {
    u64 in_ptr;
    u64 out_ptr;
    u32 in_size;
    u32 out_size;
    u32 bytes_written;
    u32 op;
};
static_assert(sizeof(QueryBuffer) == 32);

// Control-socket message header sent over SOCK_SEQPACKET between kernel and pntvk daemon.
enum class ControlKind : u32 {
    MapMemoryFd = 1,
    Query = 2,
};

struct ControlHeader {
    ControlKind kind;
    u32 op;
    u32 size;      // payload bytes following this header
    u32 flags;
    u64 arg;       // MapMemoryFd: requested byte size; Query: reserved / handle
};
static_assert(sizeof(ControlHeader) == 24);

// Reply header returned by pntvk daemon for ControlKind::Query.
struct ControlReply {
    i32 status;    // 0 = OK, negative = error
    u32 size;      // payload bytes following this header
};
static_assert(sizeof(ControlReply) == 8);

// Wire opcodes for the command ring.
enum class Op : u32 {
    Pad = 0,
    Ping = 1,
    GetInstanceVersion = 2,
    EnumerateInstanceExtensions = 3,
    EnumeratePhysicalDevices = 4,
    GetPhysicalDeviceProperties = 5,
    GetPhysicalDeviceQueueFamilies = 6,
    GetPhysicalDeviceMemoryProperties = 7,
    GetPhysicalDeviceFeatures = 8,
    CreateInstance = 9,
    DestroyInstance = 10,
    CreateDevice = 11,
    DestroyDevice = 12,
    AllocateMemory = 13,
    FreeMemory = 14,
    CreateBuffer = 15,
    DestroyBuffer = 16,
    CreateImage = 17,
    DestroyImage = 18,
    Present = 19,
    // Phase 2: SPIR-V shaders, command recording, synchronization, and Win32 swapchain presentation.
    CreateShaderModule = 20,
    DestroyShaderModule = 21,
    CreateCommandPool = 22,
    DestroyCommandPool = 23,
    AllocateCommandBuffers = 24,
    BeginCommandBuffer = 25,
    EndCommandBuffer = 26,
    QueueSubmit = 27,
    CreateWin32Surface = 28,
    DestroySurface = 29,
    CreateSwapchain = 30,
    DestroySwapchain = 31,
    AcquireNextImage = 32,
    QueuePresent = 33,
    CreateSemaphore = 34,
    DestroySemaphore = 35,
    CreateFence = 36,
    DestroyFence = 37,
    WaitForFences = 38,
    ResetFences = 39,
    RunTriangleTest = 40,
    GetBufferMemoryRequirements = 41,
    BindBufferMemory = 42,
    GetImageMemoryRequirements = 43,
    BindImageMemory = 44,
    CreateImageView = 45,
    DestroyImageView = 46,
    GetFenceStatus = 47,
    ResetCommandPool = 48,
    DeviceWaitIdle = 49,
    QueueWaitIdle = 50,
    CreateRenderPass = 51,
    DestroyRenderPass = 52,
    CreateFramebuffer = 53,
    DestroyFramebuffer = 54,
    CreatePipelineLayout = 55,
    DestroyPipelineLayout = 56,
    CreateGraphicsPipeline = 57,
    DestroyPipeline = 58,
    FreeCommandBuffers = 59,
    CmdBeginRenderPass = 60,
    CmdEndRenderPass = 61,
    CmdBindPipeline = 62,
    CmdDraw = 63,
    CmdDrawIndexed = 64,
    CmdCopyImageToBuffer = 65,
    ReadMemory = 66,
    WriteMemory = 67,
    CmdBindVertexBuffers = 68,
    CmdBindIndexBuffer = 69,
    CmdCopyBuffer = 70,
    CmdSetViewport = 71,
    CmdSetScissor = 72,
    CmdPresentCopy = 74,
    PresentFrame = 75,
    ReleaseFrame = 76,
    GetFormatProperties = 77,
    GetImageFormatProperties = 78,
    RecordBatch = 79,
    ResetCommandBuffer = 80,
    GetRenderAreaGranularity = 81,
    Descriptors = 82,
    MapAllocation = 83,
    UnmapAllocation = 84,
    SyncMapped = 85,
    SubresourceLayout = 86,
    SubmitBatch = 87,
    FenceArray = 88,
    PipelineObjects = 89,
    CreateComputePipeline = 90,
    QueryPool = 91,
    Event = 92,
    GetDeviceMemoryCommitment = 93,
    CreatePresentBuffer = 94,
    TrimCommandPool = 95,  // same wire layout as ResetCommandPoolReq
};

// Queue submissions remain atomic at the native API boundary, including
// batches which exceed one control packet. Handles are always 64-bit IDs.
struct SubmitChunk {
    u64 device;
    u32 offset, total;
};
constexpr u32 kSubmitChunk = kMaxQueryBytes - sizeof(SubmitChunk);
struct SubmitHeader {
    u64 device, fence;
    u32 count, waits, commands, signals;
};
struct SubmitRecord {
    u32 waits, commands, signals, reserved;
};
struct SubmitWait {
    u64 semaphore;
    u32 stages, reserved;
};
struct FenceArrayReq {
    u64 device, timeout;
    u32 count, mode;
};
enum : u32 { kWaitAny = 0, kWaitAll = 1, kResetFences = 2 };
static_assert(sizeof(SubmitChunk) == 16 && sizeof(SubmitHeader) == 32);
static_assert(sizeof(SubmitRecord) == 16 && sizeof(SubmitWait) == 16 && sizeof(FenceArrayReq) == 24);
inline constexpr u64 submission_size(u64 count, u64 waits, u64 commands, u64 signals) {
    return sizeof(SubmitHeader) + count * sizeof(SubmitRecord) + waits * sizeof(SubmitWait) +
           (commands + signals) * sizeof(u64);
}

// The ICD maps the daemon's shadow fd through the existing MapMemoryFd escape.
// Keep the guest alignment independent from native pointer width and GPU atom size.
constexpr u32 kMapAlignment = 4096;
constexpr u32 kMappedAllocation = 0x80000000u, kMappedLowAddress = 0x40000000u;
struct MapAllocationReq {
    u64 device, memory, offset, size;
};
struct MapAllocationReply {
    i32 result;
    u32 token;
    u64 view_size;
};
struct SyncMappedReq {
    u64 device;
    u32 count, flush;
};
struct MappedRange {
    u64 memory, offset, size;
};
struct SubresourceReq {
    u64 device, image;
    u32 aspect, level, layer, reserved;
};
struct SubresourceLayout {
    u64 offset, size, row_pitch, array_pitch, depth_pitch;
};
static_assert(sizeof(MapAllocationReq) == 32 && sizeof(MapAllocationReply) == 16);
static_assert(sizeof(SyncMappedReq) == 16 && sizeof(MappedRange) == 24);
static_assert(sizeof(SubresourceReq) == 32 && sizeof(SubresourceLayout) == 40);

// Small shader/cache inputs are inline. A larger transfer uses one temporary
// mapping, leaving the reliable control-channel packet size unchanged.
constexpr u32 kStagedBlob = 0x20000000u;
enum class PipelineOp : u32 {
    Stage, Cancel, CreateShader, CreateCache, DestroyCache, CacheSize, CacheData, MergeCaches,
};
struct PipelineReq {
    u64 device, object, size;
    PipelineOp op;
    u32 token;
};
struct PipelineReply {
    i32 result;
    u32 token;
    u64 value;
};
static_assert(sizeof(PipelineReq) == 32 && sizeof(PipelineReply) == 16);
constexpr u32 kInlineInput = kMaxQueryBytes - sizeof(PipelineReq);
constexpr u32 kInlineOutput = kMaxQueryBytes - sizeof(PipelineReply);
inline constexpr u64 blob_size(u64 bytes) {
    return bytes && bytes <= kMaxMemoryMapBytes ? (bytes + kMapAlignment - 1) & ~u64(kMapAlignment - 1) : 0;
}

// Specialization sizes and offsets must not depend on guest size_t.
struct StageParameters {
    u32 name_bytes, entries, data_bytes, reserved;
};
struct SpecializationEntry {
    u32 id, offset;
    u64 size;
};
struct ComputePipelineReq {
    u64 device, cache, module, layout, base;
    u32 flags, reserved;
};
struct ComputeReply {
    i32 result;
    u32 reserved;
    u64 pipeline;
};
struct DispatchReq { u32 x, y, z, reserved; };
struct DispatchBaseReq { u32 base[3], count[3]; };
static_assert(sizeof(DispatchBaseReq) == 24);
struct DispatchIndirectReq { u64 buffer, offset; };
struct ComputeLimits {
    u32 shared_memory, invocations, counts[3], sizes[3];
    u32 storage_images_per_stage, storage_images_per_set;
};
static_assert(sizeof(StageParameters) == 16 && sizeof(SpecializationEntry) == 16);
static_assert(sizeof(ComputePipelineReq) == 48 && sizeof(ComputeReply) == 16);
static_assert(sizeof(DispatchReq) == 16 && sizeof(DispatchIndirectReq) == 16 && sizeof(ComputeLimits) == 40);

// Vulkan 1.0 descriptor resources travel through the reliable control path.
// A descriptor set must fit a single update so a large list can be split
// between writes, without splitting one write across consecutive bindings.
constexpr u32 kMaxBoundSets = 32;
constexpr u32 kMaxSlotsPerSet = 2048;
// Guaranteed by the command buffer's private descriptor arena. Never
// expose the native limit when guest descriptors may require extra slots.
constexpr u32 kMaxPushDescriptors = 32;
enum class DescriptorOp : u32 {
    CreateSampler, DestroySampler, CreateBufferView, DestroyBufferView,
    CreateLayout, DestroyLayout, CreatePool, DestroyPool, ResetPool, Allocate, Free, Update, QueryLayout,
};
struct DescriptorReq {
    u64 device, object;
    DescriptorOp op;
    u32 count, flags, extra;  // pool sizes / writes, creation flags, maxSets / copies
};
struct DescriptorReply {
    i32 result;
    u32 reserved;  // followed by zero or more u64 handles
};
struct SamplerWire {
    u32 mag, min, mip, u, v, w;
    float bias;
    u32 compare, compare_op;
    float min_lod, max_lod;
    u32 border, unnormalized, anisotropy;
    float max_anisotropy;
};
struct BufferViewWire {
    u64 offset, range;
    u32 format, reserved;
};
struct LayoutBindingWire {
    u32 binding, type, count, stages, immutable;
};
struct DescriptorWrite {
    u64 set;
    u32 binding, element, type, count;
};
struct DescriptorValue {
    u64 object, argument, range;  // sampler/view/layout, buffer/offset/range, or texel view
};
struct DescriptorCopy {
    u64 source, target;
    u32 src_binding, src_element, dst_binding, dst_element, count, reserved;
};
struct DescriptorPush {
    u64 layout;
    u32 set, bind_point, count, reserved;  // followed by inline writes
};
static_assert(sizeof(DescriptorPush) == 24);
struct DescriptorBind {
    u64 layout;
    u32 first, count, offsets, bind_point;
};
static_assert(sizeof(DescriptorReq) == 32 && sizeof(DescriptorReply) == 8);
static_assert(sizeof(SamplerWire) == 60 && sizeof(BufferViewWire) == 24 && sizeof(LayoutBindingWire) == 20);
// Every slot may have its own binding and immutable sampler. A guaranteed
// layout must fit in one request even in that worst case.
static_assert(sizeof(DescriptorReq) + kMaxSlotsPerSet * (sizeof(LayoutBindingWire) + sizeof(u64)) <= kMaxQueryBytes);
static_assert(sizeof(DescriptorWrite) == 24 && sizeof(DescriptorValue) == 24 && sizeof(DescriptorCopy) == 40);
static_assert(sizeof(DescriptorBind) == 24);
static_assert(sizeof(DescriptorReq) + sizeof(DescriptorWrite) + kMaxSlotsPerSet * sizeof(DescriptorValue) <= kMaxQueryBytes);

inline constexpr bool supported_descriptor(u32 type) {
    return type <= 10;  // Vulkan 1.0 through VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT
}

// A command buffer is externally synchronized by Vulkan. Each packet belongs
// to one recording. Small commands share a query and large ones are reassembled
// before replay, so an array of barriers remains one vkCmdPipelineBarrier.
struct RecordBatchReq {
    u64 device, cmd;
    u32 offset, total;
};
static_assert(sizeof(RecordBatchReq) == 24);
constexpr u32 kRecordChunk = kMaxQueryBytes - sizeof(RecordBatchReq);
static_assert(kRecordChunk % 8 == 0 && kRecordChunk <= kMaxCommandBytes);

enum class RecordOp : u32 {
    BeginPass, NextSubpass, EndPass, ExecuteCommands, BindPipeline, Draw, DrawIndexed, BindVertex, BindIndex, SetViewport, SetScissor,
    Dispatch, DispatchIndirect, BindDescriptors, PushConstants, SetLineWidth, SetDepthBias, SetDepthBounds, SetBlendConstants, ClearAttachment, DrawIndirect, DrawIndexedIndirect,
    SetEvent, ResetEvent, WaitEvents,
    BeginQuery, EndQuery, ResetQueryPool, CopyQueryPoolResults, WriteTimestamp,
    SetStencilCompareMask, SetStencilWriteMask, SetStencilReference, ClearDepthStencil,
    PipelineBarrier, CopyBuffer, CopyBufferToImage, CopyImageToBuffer, CopyImage, BlitImage, ResolveImage, ClearColor, FillBuffer, UpdateBuffer, PushDescriptors,
    DrawIndirectCount, DrawIndexedIndirectCount, DispatchBase, SetDeviceMask,
};

enum class QueryAction : u32 { Create, Destroy, Read };
struct QueryPoolReq {
    u64 device, pool;
    QueryAction action;
    u32 type, first, count, flags, reserved;
};
struct QueryPoolReply {
    u64 pool;
    i32 result;
    u32 reserved;
};
// Native values and availability are returned together. Only the ICD
// touches the application's buffer, retaining its stride and untouched bytes.
struct QuerySample {
    u64 value, available;
};
struct QueryRecord {
    u64 pool;
    u32 first, argument;  // begin flags, reset count or timestamp stage
};
struct QueryCopy {
    u64 pool, dst, offset, stride;
    u32 first, count, flags, reserved;
};
static_assert(sizeof(QueryPoolReq) == 40 && sizeof(QueryPoolReply) == 16);
static_assert(sizeof(QuerySample) == 16 && sizeof(QueryRecord) == 16 && sizeof(QueryCopy) == 48);
constexpr u32 kMaxQueryResults = (kMaxQueryBytes - sizeof(QueryPoolReply)) / sizeof(QuerySample);

enum class EventAction : u32 { Create, Destroy, Status, Set, Reset };
struct EventReq {
    u64 device, event;
    EventAction action;
    u32 reserved;
};
struct EventReply {
    u64 handle;
    i32 result;
    u32 reserved;
};
struct EventRecord {
    u64 event;
    u32 stages, reserved;
};
static_assert(sizeof(EventReq) == 24 && sizeof(EventReply) == 16 && sizeof(EventRecord) == 16);

struct Record {
    RecordOp op;
    u32 size;  // unpadded payload bytes after this header, next record on an eight-byte boundary
};
static_assert(sizeof(Record) == 8);
constexpr u32 record_size(u32 size) {
    return size <= kMaxCommandBytes - sizeof(Record) ? sizeof(Record) + ((size + 7u) & ~7u) : 0;
}

// Inline arrays never contain host addresses or guest pNext pointers.
struct PipelineBarrierReq {
    u32 src_stage, dst_stage, flags;
    u32 memory_count, buffer_count, image_count;
};
struct WaitEventsReq {
    PipelineBarrierReq dependency;
    u32 count, reserved;  // then event handles and the usual barrier arrays
};
static_assert(sizeof(WaitEventsReq) == 32);
struct MemoryBarrierWire {
    u32 src_access, dst_access;
};
struct BufferBarrierWire {
    u64 buffer, offset, size;
    u32 src_access, dst_access, src_family, dst_family;
};
struct ImageBarrierWire {
    u64 image;
    u32 src_access, dst_access, old_layout, new_layout;
    u32 src_family, dst_family, aspect, mip, levels, layer, layers, reserved;
};
static_assert(sizeof(PipelineBarrierReq) == 24 && sizeof(MemoryBarrierWire) == 8);
static_assert(sizeof(BufferBarrierWire) == 40 && sizeof(ImageBarrierWire) == 56);

struct TransferReq {
    u64 src, dst;
    u32 src_layout, dst_layout, count, filter;
};
struct ClearImageReq {
    u64 image;
    u32 layout, count;
    u32 color[4];  // bitwise color (including integers) or depth + stencil
};
struct WriteBufferReq {
    u64 buffer, offset, size;
    u32 value, reserved;
};
static_assert(sizeof(TransferReq) == 32 && sizeof(ClearImageReq) == 32 && sizeof(WriteBufferReq) == 32);

// These Vulkan 1.0 structures contain only fixed-width scalars. Both ends
// verify their layouts before using their packed arrays on the wire.
constexpr u32 kBufferCopyBytes = 24, kBufferImageCopyBytes = 56;
constexpr u32 kImageCopyBytes = 68, kImageResolveBytes = 68, kImageBlitBytes = 80, kImageRangeBytes = 20;

struct FormatQuery {
    u64 physical_device;
    u32 format, type, tiling, usage, flags, reserved;
};
static_assert(sizeof(FormatQuery) == 32);

// VkImageFormatListCreateInfo is a set of allowed views. Compress the
// exposed VkFormat range into six words, independent of duplicate entries
// and pointer size. Only packets with an explicit list carry this suffix.
constexpr u32 kLastImageFormat = 184;  // VK_FORMAT_ASTC_12x12_SRGB_BLOCK
struct ViewFormats {
    u32 words[6];
    bool add(u32 format) {
        if (!format || format > kLastImageFormat) return false;
        words[(format - 1) / 32] |= 1u << ((format - 1) % 32);
        return true;
    }
    bool has(u32 format) const {
        return format && format <= kLastImageFormat && (words[(format - 1) / 32] & (1u << ((format - 1) % 32)));
    }
    bool any() const {
        for (u32 word : words) if (word) return true;
        return false;
    }
};
struct ImageFormatQuery {
    FormatQuery base;
    ViewFormats views;
};
static_assert(sizeof(ViewFormats) == 24 && sizeof(ImageFormatQuery) == 56);

// Both properties structures match the fixed Vulkan 1.0 ABI on all guest ISAs.
struct FormatProperties {
    u32 linear_features, optimal_features, buffer_features;
};
static_assert(sizeof(FormatProperties) == 12);

struct ImageFormatProperties {
    u32 max_width, max_height, max_depth, max_mips, max_layers, sample_counts;
    u64 max_resource_size;
};
static_assert(sizeof(ImageFormatProperties) == 32);

struct ImageFormatReply {
    ImageFormatProperties properties;
    i32 result;
    u32 reserved;
};
static_assert(sizeof(ImageFormatReply) == 40);

// Vulkan wire values for BGRA8 and RGBA8, UNORM and sRGB respectively.
// The display accepts tightly packed four-byte pixels in either byte order.
constexpr u32 kPresentFormats[] = {44, 50, 37, 43};
constexpr u32 kPresentLimit = 8192;
constexpr i32 kSurfaceLost = -1000000000, kOutOfDate = -1000001004;

struct PresentSupport {
    u32 formats;  // bit i if kPresentFormats[i] supports rendering and transfer
    u32 max_width, max_height, usage;
};
static_assert(sizeof(PresentSupport) == 16);

// Immutable per physical device. Discover these alongside the handle so
// WSI and extension queries do not have to round-trip for every call.
constexpr u32 kShaderDrawParameters = 1u << 0;
constexpr u32 kSwapchain = 1u << 1;  // CreateDeviceReq only
constexpr u32 kMaintenance1 = 1u << 2;
constexpr u32 kStorageBufferStorageClass = 1u << 3;
constexpr u32 kMemoryRequirements2 = 1u << 4;
constexpr u32 kDedicatedAllocation = 1u << 5;
constexpr u32 kBindMemory2 = 1u << 6;
constexpr u32 kMaintenance2 = 1u << 7;
constexpr u32 kImageFormatList = 1u << 8;
constexpr u32 kMutableSwapchain = 1u << 9;
constexpr u32 kMaintenance3 = 1u << 10;
constexpr u32 kStorage16 = 1u << 11;
constexpr u32 kStorage8 = 1u << 12;
constexpr u32 kFloat16Int8 = 1u << 13;
constexpr u32 kPushDescriptor = 1u << 14;
constexpr u32 kMultiview = 1u << 15;
constexpr u32 kDrawIndirectCount = 1u << 16;
constexpr u32 kDeviceGroup = 1u << 17;
constexpr u32 kRelaxedLayout = 1u << 18, kVariablePointers = 1u << 19;
constexpr u32 kDispatchBase = 0x10, kViewFromDevice = 0x08;  // VkPipelineCreateFlagBits
// Commands or data models with no separate feature flag. Do not
// implicitly enable shaderDrawParameters or any individual storage type.
constexpr u32 kCore11 = kMaintenance1 | kMaintenance2 | kMaintenance3 | kStorageBufferStorageClass |
    kMemoryRequirements2 | kDedicatedAllocation | kBindMemory2 | kDeviceGroup | kRelaxedLayout | kMultiview;
constexpr u32 kProperties2Dependencies =
    kMaintenance3 | kStorage16 | kStorage8 | kFloat16Int8 | kPushDescriptor | kMultiview | kVariablePointers;

// These independent feature bits follow each extension structure's
// VkBool32 field order. No application pNext pointers cross the wire.
namespace shader_types {
constexpr u32 buffer16 = 1u << 0, uniform16 = 1u << 1, push16 = 1u << 2, io16 = 1u << 3;
constexpr u32 buffer8 = 1u << 4, uniform8 = 1u << 5, push8 = 1u << 6;
constexpr u32 float16 = 1u << 7, int8 = 1u << 8;
constexpr u32 storage16 = buffer16 | uniform16 | push16 | io16;
constexpr u32 storage8 = buffer8 | uniform8 | push8;
constexpr u32 arithmetic = float16 | int8;
constexpr u32 storage_pointer = 1u << 9, variable_pointer = 1u << 10;
constexpr u32 pointers = storage_pointer | variable_pointer;

inline constexpr bool valid_features(u32 features) {
    // VariablePointers also requires VariablePointersStorageBuffer.
    return !(features & variable_pointer) || (features & storage_pointer);
}
inline constexpr bool valid_extensions(u32 extensions) {
    return !(extensions & (kStorage16 | kStorage8 | kVariablePointers)) || (extensions & kStorageBufferStorageClass);
}
inline constexpr u32 enabled_groups(u32 extensions) {
    return ((extensions & kStorage16) ? storage16 : 0) |
           ((extensions & kStorage8) ? storage8 : 0) |
           ((extensions & kFloat16Int8) ? arithmetic : 0) |
           ((extensions & kVariablePointers) ? pointers : 0);
}
}  // namespace shader_types
constexpr u32 kMutableDependencies = kSwapchain | kMaintenance2 | kImageFormatList;
constexpr u32 kImageCreateMutableFormat = 0x08;
constexpr u32 kImageCreateBlockTexelViewCompatible = 0x80;
constexpr u32 kImageCreateExtendedUsage = 0x100;
constexpr u32 kImageCreateAlias = 0x400;
constexpr u32 kImageCreate2DArrayCompatible = 0x20;
struct Maintenance3Limits {
    u64 max_allocation;
    u32 guaranteed_slots, reserved;
};
static_assert(sizeof(Maintenance3Limits) == 16);
struct MultiviewLimits {
    u32 views, instance_index;
};
struct DeviceIds {
    u8 device[16], driver[16];
};
// Core subgroup support does not imply EXT ballot or vote extensions,
// which have no way to report a restricted stage set.
struct SubgroupLimits {
    u32 size, stages, operations, quad_all_stages;
};
static_assert(sizeof(SubgroupLimits) == 16);
struct PhysicalDeviceInfo {
    u64 handle;
    u32 extensions, point_clipping;
    PresentSupport present;
    Maintenance3Limits maintenance3;
    u32 shader_features, max_framebuffer_layers;
    MultiviewLimits multiview;
    DeviceIds ids;
    SubgroupLimits subgroups;
    u32 guest_api_version, reserved;
};
static_assert(sizeof(PhysicalDeviceInfo) == 120);

// The kernel, never the application, requests this one-shot descriptor
// after CreatePresentBuffer. ControlHeader::arg carries the full buffer ID.
// Match flags exactly: ordinary staged-blob tokens also set kMappedAllocation.
constexpr u32 kPresentBufferFd = 0x20000000u;
struct CreatePresentBufferReq {
    u64 device;
    u32 width, height;
};
struct CreatePresentBufferReply {
    u64 buffer;
    u32 mapped, reserved;  // mapped is set by win32k after successful mmap
};
static_assert(sizeof(CreatePresentBufferReq) == 16 && sizeof(CreatePresentBufferReply) == 16);

struct PresentFrameReq {
    u64 device, cmd, memory, hwnd;
    u32 width, height, format, wait_count;
    u64 native_buffer = 0;  // replaces memory when nonzero, then wait_count semaphore handles

    u32 packet_size() const {
        if (wait_count > (kMaxQueryBytes - sizeof(*this)) / sizeof(u64)) return 0;
        return sizeof(*this) + wait_count * sizeof(u64);
    }

    u32 bytes() const {
        if (!width || width > kPresentLimit || !height || height > kPresentLimit) return 0;
        for (u32 f : kPresentFormats)
            if (f == format) return width * height * 4;
        return 0;
    }
};
static_assert(sizeof(PresentFrameReq) == 56);

// Common header for every ring command; `size` includes this header and must be a multiple of 8.
struct Command {
    Op op;
    u32 size;
};
static_assert(sizeof(Command) == 8);

struct SerialCmd : Command {
    u32 serial;
    u32 reserved;
};
static_assert(sizeof(SerialCmd) == 16);

struct HandleCmd : Command {
    u64 handle;
};
static_assert(sizeof(HandleCmd) == 16);

struct AllocateMemoryCmd : Command {
    u64 device;
    u64 size;
    u32 memory_type_index;
    u32 flags;
    u64 guest_handle;
};
static_assert(sizeof(AllocateMemoryCmd) == 40);

struct CreateBufferCmd : Command {
    u64 device;
    u64 size;
    u32 usage;
    u32 sharing_mode;
    u64 guest_handle;
};
static_assert(sizeof(CreateBufferCmd) == 40);

struct CreateImageCmd : Command {
    u64 device;
    u32 image_type;
    u32 format;
    u32 width;
    u32 height;
    u32 depth;
    u32 mip_levels;
    u32 array_layers;
    u32 samples;
    u32 tiling;
    u32 usage;
    u64 guest_handle;
};
static_assert(sizeof(CreateImageCmd) == 64);

struct PresentCmd : Command {
    u64 device;
    u64 image;
    u32 width;
    u32 height;
    u32 pitch;
    u32 format;
    u64 dst_offset;
};
static_assert(sizeof(PresentCmd) == 48);

// Phase 2 command structs (all 8-byte aligned).
struct CreateShaderModuleCmd : Command {
    u64 device;
    u64 guest_handle;
    u32 code_size;  // byte size of SPIR-V payload immediately following this struct
    u32 reserved;
};
static_assert(sizeof(CreateShaderModuleCmd) == 32);

struct CreateCommandPoolCmd : Command {
    u64 device;
    u64 guest_handle;
    u32 queue_family_index;
    u32 flags;
};
static_assert(sizeof(CreateCommandPoolCmd) == 32);

struct QueueSubmitCmd : Command {
    u64 device;
    u64 queue;
    u64 command_buffer;
    u64 fence;
    u32 serial;
    u32 flags;
};
static_assert(sizeof(QueueSubmitCmd) == 48);

struct CreateWin32SurfaceCmd : Command {
    u64 instance;
    u64 hwnd;
    u64 guest_handle;
};
static_assert(sizeof(CreateWin32SurfaceCmd) == 32);

struct CreateSwapchainCmd : Command {
    u64 device;
    u64 surface;
    u64 guest_handle;
    u32 width;
    u32 height;
    u32 format;
    u32 image_count;
    u32 present_mode;
    u32 reserved;
};
static_assert(sizeof(CreateSwapchainCmd) == 56);

struct QueuePresentCmd : Command {
    u64 device;
    u64 swapchain;
    u32 image_index;
    u32 serial;
};
static_assert(sizeof(QueuePresentCmd) == 32);

// Reply payload for Op::RunTriangleTest (end-to-end guest -> pntvk.dll -> kernel -> daemon GPU test).
struct TriangleTestPayload {
    u8 center_rgba[4];
    u8 corner_rgba[4];
    u32 ok;        // 1 if center is red and corner is black
    i32 vk_result; // last VkResult (0 = VK_SUCCESS)
};
static_assert(sizeof(TriangleTestPayload) == 16);

// Synchronous query request/reply payloads for Vulkan resource lifecycle calls.
struct CreateShaderModuleReq {
    u64 device;
    u32 code_size;  // byte size of SPIR-V payload immediately following this struct
    u32 reserved;
};
static_assert(sizeof(CreateShaderModuleReq) == 16);

struct CreateBufferReq {
    u64 device;
    u64 size;
    u32 usage;
    u32 sharing_mode;
};
static_assert(sizeof(CreateBufferReq) == 24);

// Only generation-checked handles cross the socket. A zero pair is
// ordinary suballocatable memory, even with an empty dedicated node.
struct AllocateMemoryReq {
    u64 device;
    u64 size;
    u32 memory_type_index;
    u32 reserved;
    u64 dedicated_buffer;
    u64 dedicated_image;
};
static_assert(sizeof(AllocateMemoryReq) == 40);

struct AllocateMemoryReply {
    i32 result;
    u32 reserved;
    u64 memory;
};
static_assert(sizeof(AllocateMemoryReply) == 16);

// Both bind opcodes take a nonempty array of records for one device.
// A single record uses the same path, including the native VkResult reply.
struct BindMemoryReq {
    u64 device, resource, memory, offset;
};
static_assert(sizeof(BindMemoryReq) == 32);
constexpr u32 kMaxBindings = kMaxQueryBytes / sizeof(BindMemoryReq);

struct DestroyResourceReq {
    u64 device;
    u64 handle;
};
static_assert(sizeof(DestroyResourceReq) == 16);

constexpr u32 kPrefersDedicated = 1u << 0;
constexpr u32 kRequiresDedicated = 1u << 1;
struct MemoryRequirementsPayload {
    u64 size;
    u64 alignment;
    u32 memory_type_bits;
    u32 dedicated;
};
static_assert(sizeof(MemoryRequirementsPayload) == 24);

struct CreateImageReq {
    u64 device;
    u32 image_type;
    u32 format;
    u32 width;
    u32 height;
    u32 depth;
    u32 mip_levels;
    u32 array_layers;
    u32 samples;
    u32 tiling;
    u32 usage;
    u32 sharing_mode;
    u32 initial_layout;
    u32 flags, presentable;  // Win32 presentation uses an internal transfer-source layout
};
static_assert(sizeof(CreateImageReq) == 64);
struct ImageWithFormatsReq {
    CreateImageReq base;
    ViewFormats views;
};
static_assert(sizeof(ImageWithFormatsReq) == 88);

struct CreateImageViewReq {
    u64 device;
    u64 image;
    u32 view_type;
    u32 format;
    u32 aspect_mask;
    u32 base_mip_level;
    u32 level_count;
    u32 base_array_layer;
    u32 layer_count;
    u32 usage;  // zero inherits the original image's usage
    u32 components[4];
};
static_assert(sizeof(CreateImageViewReq) == 64);

struct CreateFenceReq {
    u64 device;
    u32 flags;  // bit 0 = VK_FENCE_CREATE_SIGNALED_BIT
    u32 reserved;
};
static_assert(sizeof(CreateFenceReq) == 16);

struct WaitFenceReq {
    u64 device;
    u64 fence;
    u64 timeout_ns;
};
static_assert(sizeof(WaitFenceReq) == 24);

struct ResetCommandPoolReq {
    u64 device;
    u64 pool;
    u32 flags;
    u32 reserved;
};
static_assert(sizeof(ResetCommandPoolReq) == 24);

struct CreateCommandPoolReq {
    u64 device;
    u32 queue_family_index;
    u32 flags;
};
static_assert(sizeof(CreateCommandPoolReq) == 16);

// Fixed-width Vulkan 1.0 arrays follow the headers, without guest addresses.
constexpr u32 kDependencyBytes = 28, kPushRangeBytes = 12, kVertexBindingBytes = 12, kVertexAttributeBytes = 16;
constexpr u32 kClearRectBytes = 24, kClearAttachmentBytes = 24;
constexpr u32 kAttachmentBytes = 36, kAttachmentRefBytes = 8, kClearValueBytes = 16;
constexpr u32 kMaxColorAttachments = 8;
constexpr u32 kMaxPassAttachments = kMaxQueryBytes / kAttachmentBytes;
constexpr bool sample_bit(u32 value) {
    return value && value <= 64 && !(value & (value - 1));
}

struct PipelineLayoutReq {
    u64 device;
    u32 set_count, push_count;
};
struct PushConstantsReq {
    u64 layout;
    u32 stages, offset, size, reserved;
};
struct ClearAttachmentReq {
    u32 count, rect_count;
};
struct StencilValueReq {
    u32 faces, value;
};
struct IndirectReq {
    u64 buffer, offset;
    u32 count, stride;
};
// The count is produced on the GPU. Never read it back while recording.
struct CountedIndirectReq {
    IndirectReq draws;
    u64 count_buffer, count_offset;
};
static_assert(sizeof(CountedIndirectReq) == 40);
struct DynamicValues {
    float values[4];
};
static_assert(sizeof(PipelineLayoutReq) == 16 && sizeof(PushConstantsReq) == 24);
static_assert(sizeof(ClearAttachmentReq) == 8 && sizeof(StencilValueReq) == 8);
static_assert(sizeof(IndirectReq) == 24 && sizeof(DynamicValues) == 16);

struct StencilState {
    u32 fail_op, pass_op, depth_fail_op, compare_op;
    u32 compare_mask, write_mask, reference;
};
struct DepthStencilState {
    u32 depth_test, depth_write, depth_op, stencil_test;
    StencilState front, back;
    u32 bounds_test;
    float min_bounds, max_bounds;
};
static_assert(sizeof(StencilState) == 28 && sizeof(DepthStencilState) == 84);
constexpr u32 kDynamicStates = 0x1ff;  // Vulkan 1.0 dynamic states 0..8

struct BlendAttachment {
    u32 blend, src_color, dst_color, color_op, src_alpha, dst_alpha, alpha_op, write_mask;
};
static_assert(sizeof(BlendAttachment) == 32);

struct GraphicsState {
    u32 flags, dynamic_mask;
    u32 binding_count, attribute_count;
    u32 primitive_restart, depth_bias, depth_clamp, polygon_mode;
    float bias_constant, bias_clamp, bias_slope;
    u32 samples, sample_mask[2], alpha_to_coverage, alpha_to_one, sample_shading;
    float min_sample_shading;
    float blend_constants[4];
    DepthStencilState depth_stencil;
};
static_assert(sizeof(GraphicsState) == 172);

// VkAttachmentDescription[], then each subpass and its arrays, followed
// by VkSubpassDependency[], VkInputAttachmentAspectReference[], and
// optional i32 view offsets per dependency and u32 correlation masks.
// All references are indices, never pointers.
constexpr u32 kInputAspectBytes = 12;
struct CreateRenderPassReq {
    u64 device;
    u32 attachment_count, dependency_count, subpass_count, aspect_count;
    u32 offset_count, correlation_count;
};
struct AttachmentWire {
    u32 flags, format, samples, load, store, stencil_load, stencil_store, initial, final;
};
static_assert(sizeof(AttachmentWire) == kAttachmentBytes);
struct SubpassReq {
    // VkAttachmentReference[] for inputs, colors, resolves and depth, then
    // u32[] for attachments preserved across this subpass.
    u32 input_count, color_count, has_resolve, has_depth, preserve_count, view_mask;
};
struct NextSubpassReq {
    u32 contents, reserved;
};
static_assert(sizeof(CreateRenderPassReq) == 32 && sizeof(SubpassReq) == 24 && sizeof(NextSubpassReq) == 8);

struct CreateFramebufferReq {
    u64 device, render_pass;
    u32 width, height, layers, attachment_count;  // then image view handles
};
static_assert(sizeof(CreateFramebufferReq) == 32);

// Followed by BlendAttachment[] for the selected subpass, vertex bindings,
// attributes, then the stage parameters. Omit disabled attachment groups.
struct CreateGraphicsPipelineReq {
    u64 device;
    u64 render_pass;
    u64 layout;
    u64 vert_shader;
    u64 frag_shader;
    float viewport[6];  // x, y, width, height, depths
    i32 scissor_x, scissor_y;
    u32 scissor_width, scissor_height;
    u32 topology;
    u32 cull_mode;
    u32 front_face;
    float line_width;
    u32 subpass;
    GraphicsState state;
    u64 cache;
};
static_assert(sizeof(CreateGraphicsPipelineReq) == 280);

struct AllocateCmdBufReq {
    u64 device;
    u64 command_pool;
    u32 level;
    u32 reserved;
};
static_assert(sizeof(AllocateCmdBufReq) == 24);

struct BeginCmdBufReq {
    u64 device;
    u64 cmd;
    u32 flags;
    u32 secondary;  // followed by CommandInheritance for secondary recordings
};
struct CommandInheritance {
    u64 render_pass, framebuffer;
    u32 subpass, reserved;
};
struct ExecuteReq {
    u32 count, reserved;  // followed by command buffer IDs
};
static_assert(sizeof(BeginCmdBufReq) == 24 && sizeof(CommandInheritance) == 24 && sizeof(ExecuteReq) == 8);

struct CmdBeginRenderPassReq {
    u64 device;
    u64 cmd;
    u64 render_pass;
    u64 framebuffer;
    i32 x;
    i32 y;
    u32 width;
    u32 height;
    u32 clear_count, contents;  // then clear_count VkClearValue entries
};
static_assert(sizeof(CmdBeginRenderPassReq) == 56);

struct CmdBindPipelineReq {
    u64 device;
    u64 cmd;
    u64 pipeline;
    u32 bind_point;
    u32 reserved;
};
static_assert(sizeof(CmdBindPipelineReq) == 32);

struct CmdDrawReq {
    u64 device;
    u64 cmd;
    u32 vertex_count;
    u32 instance_count;
    u32 first_vertex;
    u32 first_instance;
};
static_assert(sizeof(CmdDrawReq) == 32);

struct CmdDrawIndexedReq {
    u64 device;
    u64 cmd;
    u32 index_count;
    u32 instance_count;
    u32 first_index;
    i32 vertex_offset;
    u32 first_instance;
    u32 reserved;
};
static_assert(sizeof(CmdDrawIndexedReq) == 40);

struct SubmitCmdReq {
    u64 device;
    u64 cmd;
    u64 fence;
    u64 wait_semaphore;
    u64 signal_semaphore;
    u32 wait_stage;
    u32 reserved;
};
static_assert(sizeof(SubmitCmdReq) == 48);

struct CmdCopyImageToBufferReq {
    u64 device;
    u64 cmd;
    u64 src_image;
    u64 dst_buffer;
    u64 buffer_offset;
    u32 row_length;
    u32 image_height;
    u32 src_layout;
    u32 aspect_mask;
    u32 mip_level;
    u32 base_layer;
    u32 layer_count;
    i32 x, y, z;
    u32 width;
    u32 height;
    u32 depth;
    u32 reserved;
};
static_assert(sizeof(CmdCopyImageToBufferReq) == 96);

struct MemoryIoReq {
    u64 device;
    u64 memory;
    u64 offset;
    u32 size;
    u32 reserved;
};
static_assert(sizeof(MemoryIoReq) == 32);

struct CmdBindVertexBufferReq {
    u64 device;
    u64 cmd;
    u64 buffer;
    u64 offset;
    u32 binding;
    u32 reserved;
};
static_assert(sizeof(CmdBindVertexBufferReq) == 40);

struct CmdBindIndexBufferReq {
    u64 device;
    u64 cmd;
    u64 buffer;
    u64 offset;
    u32 index_type;
    u32 reserved;
};
static_assert(sizeof(CmdBindIndexBufferReq) == 40);

struct CmdCopyBufferReq {
    u64 device;
    u64 cmd;
    u64 src_buffer;
    u64 dst_buffer;
    u64 src_offset;
    u64 dst_offset;
    u64 size;
};
static_assert(sizeof(CmdCopyBufferReq) == 56);

struct CmdSetViewportReq {
    u64 device;
    u64 cmd;
    float x;
    float y;
    float width;
    float height;
    float min_depth;
    float max_depth;
};
static_assert(sizeof(CmdSetViewportReq) == 40);

struct CmdSetScissorReq {
    u64 device;
    u64 cmd;
    i32 x;
    i32 y;
    u32 width;
    u32 height;
};
static_assert(sizeof(CmdSetScissorReq) == 32);

struct SyncObjCmd : Command {
    u64 device;
    u64 guest_handle;
    u32 flags;
    u32 reserved;
};
static_assert(sizeof(SyncObjCmd) == 32);

// Minimum valid byte size for each opcode; returns 0 for unknown opcodes.
inline constexpr u32 min_command_size(Op op) {
    switch (op) {
    case Op::CmdPresentCopy:
    case Op::PresentFrame:
    case Op::ReleaseFrame:
    case Op::GetFormatProperties:
    case Op::GetImageFormatProperties:
    case Op::RecordBatch:
    case Op::ResetCommandBuffer:
    case Op::GetRenderAreaGranularity:
    case Op::MapAllocation:
    case Op::UnmapAllocation:
    case Op::SyncMapped:
    case Op::SubresourceLayout:
    case Op::SubmitBatch:
    case Op::FenceArray:
    case Op::PipelineObjects:
    case Op::CreateComputePipeline:
    case Op::QueryPool:
    case Op::Event:
    case Op::CreatePresentBuffer:
    case Op::GetDeviceMemoryCommitment:
    case Op::Descriptors: return 0;  // control-channel queries only
    case Op::Pad: return sizeof(Command);
    case Op::Ping:
    case Op::GetInstanceVersion:
    case Op::EnumerateInstanceExtensions:
    case Op::EnumeratePhysicalDevices: return sizeof(SerialCmd);
    case Op::GetPhysicalDeviceProperties:
    case Op::GetPhysicalDeviceQueueFamilies:
    case Op::GetPhysicalDeviceMemoryProperties:
    case Op::GetPhysicalDeviceFeatures:
    case Op::CreateInstance:
    case Op::DestroyInstance:
    case Op::CreateDevice:
    case Op::DestroyDevice:
    case Op::FreeMemory:
    case Op::DestroyBuffer:
    case Op::DestroyImage:
    case Op::DestroyShaderModule:
    case Op::DestroyCommandPool:
    case Op::AllocateCommandBuffers:
    case Op::BeginCommandBuffer:
    case Op::EndCommandBuffer:
    case Op::DestroySurface:
    case Op::DestroySwapchain:
    case Op::AcquireNextImage:
    case Op::DestroySemaphore:
    case Op::DestroyFence:
    case Op::WaitForFences:
    case Op::ResetFences:
    case Op::RunTriangleTest:
    case Op::GetBufferMemoryRequirements:
    case Op::BindBufferMemory:
    case Op::GetImageMemoryRequirements:
    case Op::BindImageMemory:
    case Op::CreateImageView:
    case Op::DestroyImageView:
    case Op::GetFenceStatus:
    case Op::TrimCommandPool:
    case Op::ResetCommandPool:
    case Op::DeviceWaitIdle:
    case Op::QueueWaitIdle:
    case Op::CreateRenderPass:
    case Op::DestroyRenderPass:
    case Op::CreateFramebuffer:
    case Op::DestroyFramebuffer:
    case Op::CreatePipelineLayout:
    case Op::DestroyPipelineLayout:
    case Op::CreateGraphicsPipeline:
    case Op::DestroyPipeline:
    case Op::FreeCommandBuffers:
    case Op::CmdBeginRenderPass:
    case Op::CmdEndRenderPass:
    case Op::CmdBindPipeline:
    case Op::CmdDraw:
    case Op::CmdDrawIndexed:
    case Op::CmdCopyImageToBuffer:
    case Op::ReadMemory:
    case Op::WriteMemory:
    case Op::CmdBindVertexBuffers:
    case Op::CmdBindIndexBuffer:
    case Op::CmdCopyBuffer:
    case Op::CmdSetViewport:
    case Op::CmdSetScissor: return sizeof(HandleCmd);
    case Op::AllocateMemory: return sizeof(AllocateMemoryCmd);
    case Op::CreateBuffer: return sizeof(CreateBufferCmd);
    case Op::CreateImage: return sizeof(CreateImageCmd);
    case Op::Present: return sizeof(PresentCmd);
    case Op::CreateShaderModule: return sizeof(CreateShaderModuleCmd);
    case Op::CreateCommandPool: return sizeof(CreateCommandPoolCmd);
    case Op::QueueSubmit: return sizeof(QueueSubmitCmd);
    case Op::CreateWin32Surface: return sizeof(CreateWin32SurfaceCmd);
    case Op::CreateSwapchain: return sizeof(CreateSwapchainCmd);
    case Op::QueuePresent: return sizeof(QueuePresentCmd);
    case Op::CreateSemaphore:
    case Op::CreateFence: return sizeof(SyncObjCmd);
    }
    return 0;
}

inline constexpr bool is_valid_command_header(const Command& cmd) {
    if ((cmd.size & 7u) != 0) return false;
    if (cmd.size < sizeof(Command) || cmd.size > kMaxCommandBytes) return false;
    const u32 min_sz = min_command_size(cmd.op);
    return min_sz != 0 && cmd.size >= min_sz;
}

// Phase 1 query response payloads returned over the daemon's reply socket (no Vulkan headers needed).
constexpr u32 kMaxNameBytes = 256;
constexpr u32 kMaxMemoryTypes = 32;
constexpr u32 kMaxMemoryHeaps = 16;

struct ExtensionPropertyPayload {
    char name[kMaxNameBytes];
    u32 spec_version;
    u32 reserved;
};
static_assert(sizeof(ExtensionPropertyPayload) == 264);

struct GraphicsLimitsPayload {
    u32 max_image_dimension1d;
    u32 max_image_dimension3d;
    u32 max_image_array_layers;
    u32 max_memory_allocation_count;
    u32 max_vertex_input_attributes;
    u32 max_vertex_input_bindings;
    u32 max_vertex_input_attribute_offset;
    u32 max_vertex_input_binding_stride;
    u32 max_vertex_output_components;
    u32 max_fragment_input_components;
    u32 sub_pixel_precision_bits;
    u32 sub_texel_precision_bits;
    u32 mipmap_precision_bits;
    u32 max_draw_indexed_index_value, max_draw_indirect_count;
    u32 max_viewport_dimensions[2];
    float viewport_bounds_range[2];
    u32 viewport_sub_pixel_bits;
    u32 max_framebuffer_width;
    u32 max_framebuffer_height;
    u32 framebuffer_color_samples, framebuffer_depth_samples, framebuffer_stencil_samples, framebuffer_empty_samples;
    u32 sampled_color_samples, sampled_integer_samples, sampled_depth_samples, sampled_stencil_samples;
    u32 max_sample_mask_words, timestamp_all_stages;
    float timestamp_period;
    u32 max_color_attachments;
    u32 max_fragment_output_attachments;
    u32 max_fragment_combined_output_resources;
    u32 discrete_queue_priorities;
    float min_interpolation_offset, max_interpolation_offset;
    u32 sub_pixel_interpolation_offset_bits, reserved;
    u32 strict_lines;
    u32 standard_sample_locations, max_clip_distances;
    u64 buffer_image_granularity;
    u64 optimal_buffer_copy_offset_alignment;
    u64 optimal_buffer_copy_row_pitch_alignment;
    u64 non_coherent_atom_size;
};
static_assert(sizeof(GraphicsLimitsPayload) == 208);

struct DescriptorLimitsPayload {
    u32 max_image_dimension_cube;
    u32 max_texel_buffer_elements;
    u32 max_uniform_buffer_range;
    u32 max_storage_buffer_range;
    u32 max_sampler_allocation_count;
    u32 max_per_stage_descriptor_samplers;
    u32 max_per_stage_descriptor_uniform_buffers;
    u32 max_per_stage_descriptor_storage_buffers;
    u32 max_per_stage_descriptor_sampled_images;
    u32 max_per_stage_resources;
    u32 max_descriptor_set_samplers;
    u32 max_descriptor_set_uniform_buffers;
    u32 max_descriptor_set_uniform_buffers_dynamic;
    u32 max_descriptor_set_storage_buffers;
    u32 max_descriptor_set_storage_buffers_dynamic;
    u32 max_descriptor_set_sampled_images;
    u32 max_per_stage_input_attachments;
    u32 max_descriptor_set_input_attachments;
    float max_sampler_lod_bias;
    i32 min_texel_offset;
    u32 max_texel_offset;
    i32 min_texel_gather_offset;
    u32 max_texel_gather_offset;
    float max_sampler_anisotropy;
    u64 min_texel_buffer_offset_alignment;
};
static_assert(sizeof(DescriptorLimitsPayload) == 104);

struct PhysicalDevicePropsPayload {
    u32 api_version;
    u32 driver_version;
    u32 vendor_id;
    u32 device_id;
    u32 device_type;
    u32 max_image_dimension_2d;
    u32 max_bound_descriptor_sets;
    u32 max_push_constants_size;
    u64 min_uniform_buffer_offset_alignment;
    u64 min_storage_buffer_offset_alignment;
    char device_name[kMaxNameBytes];
    u8 pipeline_cache_uuid[16];
    GraphicsLimitsPayload graphics;
    DescriptorLimitsPayload descriptors;
    ComputeLimits compute;
};
static_assert(sizeof(PhysicalDevicePropsPayload) == 672);

struct QueueFamilyPropsPayload {
    u32 queue_flags;
    u32 queue_count;
    u32 timestamp_valid_bits;
    u32 min_image_transfer_granularity[3];
};
static_assert(sizeof(QueueFamilyPropsPayload) == 24);

struct MemoryTypePayload {
    u32 property_flags;
    u32 heap_index;
};
static_assert(sizeof(MemoryTypePayload) == 8);

struct MemoryHeapPayload {
    u64 size;
    u32 flags;
    u32 reserved;
};
static_assert(sizeof(MemoryHeapPayload) == 16);

struct MemoryPropertiesPayload {
    u32 memory_type_count;
    u32 memory_heap_count;
    MemoryTypePayload memory_types[kMaxMemoryTypes];
    MemoryHeapPayload memory_heaps[kMaxMemoryHeaps];
};
static_assert(sizeof(MemoryPropertiesPayload) == 520);

// The Vulkan 1.0 feature block contains 55 consecutive VkBool32 fields.
// Keep the full ABI here, including zeroes for every unsupported feature.
struct PhysicalDeviceFeaturesPayload {
    u32 fields[55];
};
struct CreateDeviceReq {
    u64 physical;
    PhysicalDeviceFeaturesPayload features;
    u32 extensions, shader_features, multiview;
};
struct CreateDeviceReply {
    i32 result;
    u32 reserved;
    u64 device;
};
static_assert(sizeof(PhysicalDeviceFeaturesPayload) == 220);
static_assert(sizeof(CreateDeviceReq) == 240 && sizeof(CreateDeviceReply) == 16);

}  // namespace pntvk
