// Bound each group of uncompressed color formats by its final VkFormat.
inline u32 texel_bytes(VkFormat format) {
    if (format <= VK_FORMAT_UNDEFINED) return 0;
    if (format <= VK_FORMAT_R4G4_UNORM_PACK8) return 1;
    if (format <= VK_FORMAT_A1R5G5B5_UNORM_PACK16) return 2;
    if (format <= VK_FORMAT_R8_SRGB) return 1;
    if (format <= VK_FORMAT_R8G8_SRGB) return 2;
    if (format <= VK_FORMAT_B8G8R8_SRGB) return 3;
    if (format <= VK_FORMAT_A2B10G10R10_SINT_PACK32) return 4;
    if (format <= VK_FORMAT_R16_SFLOAT) return 2;
    if (format <= VK_FORMAT_R16G16_SFLOAT) return 4;
    if (format <= VK_FORMAT_R16G16B16_SFLOAT) return 6;
    if (format <= VK_FORMAT_R16G16B16A16_SFLOAT) return 8;
    if (format <= VK_FORMAT_R32_SFLOAT) return 4;
    if (format <= VK_FORMAT_R32G32_SFLOAT) return 8;
    if (format <= VK_FORMAT_R32G32B32_SFLOAT) return 12;
    if (format <= VK_FORMAT_R32G32B32A32_SFLOAT) return 16;
    if (format <= VK_FORMAT_R64_SFLOAT) return 8;
    if (format <= VK_FORMAT_R64G64_SFLOAT) return 16;
    if (format <= VK_FORMAT_R64G64B64_SFLOAT) return 24;
    if (format <= VK_FORMAT_R64G64B64A64_SFLOAT) return 32;
    if (format <= VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return 4;
    return 0;
}

// A depth/stencil buffer-image copy packs exactly one aspect. For
// example, D32_SFLOAT_S8_UINT has 4-byte depth and 1-byte stencil copies.
inline u32 copy_texel_bytes(VkFormat format, VkImageAspectFlags aspect) {
    if (format < VK_FORMAT_D16_UNORM) return texel_bytes(format);
    if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT)
        return format >= VK_FORMAT_S8_UINT && format <= VK_FORMAT_D32_SFLOAT_S8_UINT ? 1 : 0;
    if (aspect != VK_IMAGE_ASPECT_DEPTH_BIT) return 0;
    switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D16_UNORM_S8_UINT: return 2;
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return 4;
    default: return 0;
    }
}

// Vulkan 1.0 assigns consecutive format pairs (UNORM/SRGB, UNORM/SNORM,
// or UFLOAT/SFLOAT) the same compressed texel block footprint.
struct TexelBlock { u32 width, height, bytes; };

inline TexelBlock compressed_block(VkFormat format) {
    constexpr u32 first = VK_FORMAT_BC1_RGB_UNORM_BLOCK, last = VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
    constexpr TexelBlock pairs[] = {
        // BC1 RGB, BC1 RGBA, BC2, BC3, BC4, BC5, BC6H, BC7
        {4,4,8}, {4,4,8}, {4,4,16}, {4,4,16}, {4,4,8}, {4,4,16}, {4,4,16}, {4,4,16},
        // ETC2 RGB, RGB+A1, RGBA, EAC R, RG
        {4,4,8}, {4,4,8}, {4,4,16}, {4,4,8}, {4,4,16},
        // ASTC LDR
        {4,4,16}, {5,4,16}, {5,5,16}, {6,5,16}, {6,6,16}, {8,5,16}, {8,6,16}, {8,8,16},
        {10,5,16}, {10,6,16}, {10,8,16}, {10,10,16}, {12,10,16}, {12,12,16},
    };
    static_assert(std::size(pairs) * 2 == last - first + 1);
    if (u32(format) < first || u32(format) > last) return {};
    return pairs[(u32(format) - first) / 2];
}

// Buffer-image pitches and offsets are shared by mapped memory tracking
// and native copies. Validate the last touched byte before multiplying.
struct ImageFootprint {
    u64 row_bytes, row_count, row_stride, slice_count, slice_stride;

    bool decode(const VkBufferImageCopy& copy, VkFormat format, u64 bytes) {
        u64 width = copy.imageExtent.width, rows = copy.imageExtent.height;
        const u64 slices = u64(copy.imageExtent.depth) * copy.imageSubresource.layerCount;
        u64 stride = copy.bufferRowLength, height = copy.bufferImageHeight;
        u64 unit;
        if (format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK) {
            // Row length and image height are in texels, even when compressed.
            // Partial edge blocks and the smallest mips still occupy a full block.
            const auto block = compressed_block(format);
            if (!block.bytes || copy.imageSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
                copy.bufferOffset % block.bytes || stride % block.width || height % block.height) return false;
            width = (width + block.width - 1) / block.width;
            rows = (rows + block.height - 1) / block.height;
            stride /= block.width;
            height /= block.height;
            unit = block.bytes;
        } else {
            unit = copy_texel_bytes(format, copy.imageSubresource.aspectMask);
        }
        if (!stride) stride = width;
        if (!height) height = rows;
        if (!unit || !width || !rows || !slices || stride < width || height < rows) return false;
        if (copy.bufferOffset > bytes) return false;
        const u64 room = (bytes - copy.bufferOffset) / unit;
        if (width > room || rows - 1 > (room - width) / stride ||
            slices - 1 > ((room - width) / stride - (rows - 1)) / height) return false;
        row_count = rows;
        row_bytes = width * unit;
        row_stride = stride * unit;
        slice_count = slices;
        slice_stride = slices > 1 ? height * row_stride : 0;
        return true;
    }
};

struct AccessRanges {
    std::vector<MemorySlice> spans;

    void add(MemorySlice value) {
        if (!value.memory || value.begin >= value.end) return;
        if (!spans.empty()) {
            auto& tail = spans.back();
            if (tail.memory == value.memory && value.begin <= tail.end && value.end >= tail.begin) {
                tail.begin = std::min(tail.begin, value.begin);
                tail.end = std::max(tail.end, value.end);
                return;
            }
        }
        spans.push_back(value);
    }

    // A command can specify a padded image height or row pitch. In a
    // readback the padding belongs to the app, not to the transfer.
    bool image_copy(MemorySlice buffer, const VkBufferImageCopy& copy, VkFormat format) {
        if (!buffer.memory) return true;
        ImageFootprint p{};
        if (!p.decode(copy, format, buffer.end - buffer.begin)) return false;
        if (p.row_bytes == p.row_stride) {
            const u64 size = p.row_bytes * p.row_count;
            if (p.slice_count == 1 || size == p.slice_stride) {
                add(buffer.sub(copy.bufferOffset, size * p.slice_count));
            } else {
                for (u64 z = 0; z < p.slice_count; ++z)
                    add(buffer.sub(copy.bufferOffset + z * p.slice_stride, size));
            }
            return true;
        }
        for (u64 z = 0; z < p.slice_count; ++z)
            for (u64 y = 0; y < p.row_count; ++y)
                add(buffer.sub(copy.bufferOffset + z * p.slice_stride + y * p.row_stride, p.row_bytes));
        return true;
    }

    void merge() {
        if (spans.size() < 2) return;
        std::sort(spans.begin(), spans.end(), [](const auto& a, const auto& b) {
            return a.memory == b.memory ? a.begin < b.begin : a.memory < b.memory;
        });
        size_t merged = 0;
        for (size_t i = 1; i < spans.size(); ++i) {
            auto& a = spans[merged];
            const auto& b = spans[i];
            if (a.memory == b.memory && b.begin <= a.end) a.end = std::max(a.end, b.end);
            else spans[++merged] = b;
        }
        spans.resize(merged + 1);
    }
};

struct VertexAccess {
    u32 binding, stride;
    bool per_instance;
    u64 start, end;
};

// For event commands, submission order determines whether there is a
// preceding signal. A zero stage mask denotes a reset.
struct EventUse {
    u64 handle;
    u32 stages;
    bool wait;
};

struct CommandUsage {
    struct IndirectArgs { MemorySlice bytes; u32 unit, stride; };
    std::vector<IndirectArgs> indirect_args;
    std::vector<EventUse> events;
    AccessRanges reads, writes;
    std::vector<VertexAccess> attributes;
    std::unordered_map<u32, MemorySlice> vertices;
    MemorySlice indices;
    u32 index_size = 0;
    struct DescriptorAccess { AccessRanges reads, writes; };
    std::vector<DescriptorAccess> descriptors[2];

    void reset() {
        events.clear();
        indirect_args.clear();
        reads.spans.clear();
        writes.spans.clear();
        discard_bindings();
    }

    void include(const CommandUsage& other) {
        for (auto span : other.reads.spans) reads.add(span);
        for (auto span : other.writes.spans) writes.add(span);
        events.insert(events.end(), other.events.begin(), other.events.end());
        indirect_args.insert(indirect_args.end(), other.indirect_args.begin(), other.indirect_args.end());
    }

    void discard_bindings() {
        attributes.clear();
        vertices.clear();
        indices = {};
        index_size = 0;
        for (auto& bindings : descriptors) bindings.clear();
    }

    void use_descriptors(VkPipelineBindPoint point) {
        // Only newly bound ranges need to be included again.
        for (auto& set : descriptors[point]) {
            for (const auto& slice : set.reads.spans) reads.add(slice);
            for (const auto& slice : set.writes.spans) writes.add(slice);
            set.reads.spans.clear();
            set.writes.spans.clear();
        }
    }

    void draw(bool indexed, bool indirect, u32 first = 0, u32 count = 0, u32 instance = 0, u32 instances = 0) {
        if (!indirect && (!count || !instances)) return;
        use_descriptors(VK_PIPELINE_BIND_POINT_GRAPHICS);
        if (indexed && index_size)
            reads.add(indirect ? indices : indices.sub(u64(first) * index_size, u64(count) * index_size));
        for (const auto& a : attributes) {
            auto it = vertices.find(a.binding);
            if (it == vertices.end()) continue;
            const auto& slice = it->second;
            // GPU-generated indices and indirect arguments cannot be read
            // early. Restrict the conservative range to the bound slice.
            if ((indirect || (indexed && !a.per_instance)) && a.stride) {
                reads.add(slice);
                continue;
            }
            const u64 start = a.per_instance ? instance : first;
            const u64 n = a.stride ? (a.per_instance ? instances : count) : 1;
            reads.add(slice.sub(start * a.stride + a.start, (n - 1) * a.stride + a.end - a.start));
        }
    }

    void finish() {
        reads.merge();
        writes.merge();
    }

    void upload(HandleTable<MemoryState>& memories) const {
        for (const auto& s : reads.spans)
            if (auto mem = memories.get(s.memory)) mem->upload(s.begin, s.end);
        for (const auto& args : indirect_args) {
            const auto& s = args.bytes;
            if (auto mem = memories.get(s.memory)) mem->upload_strided(s.begin, s.end, args.unit, args.stride);
        }
    }

    void submitted(HandleTable<MemoryState>& memories, SubmissionState& queue) const {
        for (const auto& s : writes.spans) {
            if (auto mem = memories.get(s.memory)) {
                mem->submitted(s.begin, s.end, queue.serial);
                queue.pending.insert(s.memory);
            }
        }
    }
};
