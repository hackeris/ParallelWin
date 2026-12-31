// Direct3D 10 and 11 shader bytecode (shader models 4 and 5) to SPIR-V.
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace dxbc {

using u8 = uint8_t;
using u32 = uint32_t;

enum class Stage : u8 { Pixel = 0, Vertex = 1, Geometry = 2, Hull = 3, Domain = 4, Compute = 5 };
enum class Kind : u8 { Constants, Sampler, Texture, TypedBuffer, RawBuffer, Image, ImageBuffer, RwBuffer, Counter, InputAttachment, Statistics, Arguments, Instance, Viewports, ConstantLimits };
// As the bytecode numbers them (D3D10_SB_RESOURCE_DIMENSION).
enum Dim : u8 { Unknown, Buffer, Tex1D, Tex2D, Tex2DMS, Tex3D, Cube, Tex1DArray, Tex2DArray, Tex2DMSArray, CubeArray };

// A typed buffer as a GPU can take it. `prefix` texels come before the first, for Vulkan's alignment. A GPU may see no more
// than 65536 texels in one view, where Direct3D has no such limit: a larger buffer comes as an array of `parts` views.
struct Texels {
    u32 prefix = 0, parts = 1;
    bool operator==(const Texels&) const = default;
};
constexpr u32 kMostParts = 32;

// Where a slot is in its stage's descriptor set.
constexpr u32 kConstants = 0, kSamplers = 16, kResources = 32, kUavs = 160, kCounters = 224, kAttachment = 288, kBorder = 289, kStatistics = kBorder + 16;

constexpr u32 kShadowCubes = kStatistics + 1;
constexpr u32 kArguments = kShadowCubes + 128, kInstances = kArguments + 1;
constexpr u32 kViewports = kInstances + 32;
constexpr u32 kConstantLimits = kViewports + 1;
constexpr u32 kCubeFaces = ~0u;  // use a single view of the individual faces

struct Slot {
    Kind kind;
    Dim dim;
    u8 slot;     // the Direct3D slot
    u32 binding;  // the Vulkan binding
    u32 count = 1;  // of descriptors
};

struct StreamOut {
    u8 stream, reg, first, count, slot;  // reg 0xFF: a gap
    u32 offset;
    bool operator==(const StreamOut&) const = default;
};

struct TileBlend {
    u8 src, dst, op, src_alpha, dst_alpha, op_alpha;
    bool subpass = false;
    bool enabled() const { return src != 0; }
    bool operator==(const TileBlend&) const = default;
};

// What a translation depends on besides the bytecode.
struct BorderColor {
    std::array<u32, 4> bits{};  // direct float bits
    u32 compare = 0;            // D3D11_COMPARISON_FUNC, or zero for ordinary filtering
    bool operator==(const BorderColor&) const = default;
};
using BorderColors = std::map<u32, BorderColor>;
// A color view may legally be used for D3D depth comparisons even when
// the Vulkan format cannot be sampled with a Dref instruction.
struct ColorComparison {
    u32 func = 0, filter = 0, address[2]{}, border = 0;
    float min_lod = 0;
    bool unorm = false, single_level = false;
    bool operator==(const ColorComparison&) const = default;
};
struct SteppedInput {
    u32 slot, format, stride, step, offset, bytes, padding;
    bool per_vertex = false;
    bool operator==(const SteppedInput&) const = default;
};
struct Key {
    bool limit_constants = false;  // a declared constant buffer exceeds the bound window
    u32 first_instance = 0;  // word within the aligned argument view, zero for a direct draw
    u32 opaque_inputs = 0;   // B8G8R8X8 vertex inputs with implicit alpha
    u32 zero_inputs = 0;     // missing attributes without a spare native binding
    std::map<u32, SteppedInput> stepped;
    std::map<u32, ColorComparison> color_comparisons;  // (resource << 4) | sampler
    std::map<u32, u32> shadow_cubes;  // SRV slot -> cube count or kCubeFaces
    BorderColors borders;
    u32 raster_samples = 1;     // pixel shader: sample count of the bound attachments
    u32 sampler_limit = 0;  // physical device limit, constant across shader variants
    u8 in[32] = {};             // vertex shader: the type of each input register: 0 float, 1 unsigned, 2 signed
    u8 out[8] = {};             // pixel shader: the same for each render target
    bool count_pixels = false, capture_position = false;
    bool single_coverage = false;  // convert SV_Target0.a to a one-bit sample mask
    bool feedback_only = false;  // preserve the distance registers but omit raster built-ins
    bool gs_xfb_block = false;  // use a per-vertex Position block on geometry output
    // Raster stage: clip budget for viewport remapping, zero for native.
    u8 viewport_planes = 0;
    // Pixel stage: native, implicit zero, or a flat link from the producer.
    u8 viewport_input = 0;
    bool viewport_depth_clip = true;
    u8 gs_stream = 0xff;         // lower only this output stream to stream zero
    bool gs_point_size = false;
    bool link_all = false;      // the next stage is not the rasterizer: it reads system values as plain registers
    u32 alpha_in_red = 0;      // R8 attachments holding D3D alpha-only targets
    u32 second_rgb = 0, second_alpha = 0; // source factors folded into o0
    bool second_unorm = false;
    bool dual_source = false;   // pixel shader: o1 is the second source of target 0's blending
    bool second_first = false;  // pixel shader: o1 goes where o0 does, for GPUs without dual source blending
    bool list_offsets = false;  // keep SV_VertexID and SV_InstanceID relative to the original draw
    u32 snorm8 = 0;            // color outputs packed as signed RGBA bytes into UNORM attachments
    TileBlend tile_blend{};     // pixel shader: blend against the current color attachment
    bool rotate_unit_quad = false;
    u8 patch = 0;               // hull shader: control points that come in
    u8 clip[32] = {};           // pixel shader: the clip distances in each register, for GPUs that do not clip with them
    u32 pass = 0;               // hull shader: the registers that come in, for one that only passes its control points on
    std::map<u32, Texels> texels;  // by SRV slot, where it is not the usual
    std::vector<StreamOut> so;
    u32 so_stride[4] = {};
    bool operator==(const Key& o) const {
        if (limit_constants != o.limit_constants) return false;
        if (opaque_inputs != o.opaque_inputs || zero_inputs != o.zero_inputs) return false;
        if (first_instance != o.first_instance || stepped != o.stepped) return false;
        if (shadow_cubes != o.shadow_cubes || alpha_in_red != o.alpha_in_red) return false;
        if (texels != o.texels || borders != o.borders || color_comparisons != o.color_comparisons) return false;
        if (feedback_only != o.feedback_only || gs_xfb_block != o.gs_xfb_block) return false;
        if (viewport_planes != o.viewport_planes || viewport_input != o.viewport_input ||
            viewport_depth_clip != o.viewport_depth_clip) return false;
        if (gs_stream != o.gs_stream || gs_point_size != o.gs_point_size) return false;
        if (single_coverage != o.single_coverage) return false;
        if (count_pixels != o.count_pixels || capture_position != o.capture_position) return false;
        if (second_rgb != o.second_rgb || second_alpha != o.second_alpha || second_unorm != o.second_unorm) return false;
        if (link_all != o.link_all || dual_source != o.dual_source || second_first != o.second_first || patch != o.patch || pass != o.pass) return false;
        if (so != o.so) return false;
        if (!so.empty())
            for (int i = 0; i < 4; ++i) if (so_stride[i] != o.so_stride[i]) return false;
        if (rotate_unit_quad != o.rotate_unit_quad) return false;
        if (list_offsets != o.list_offsets || tile_blend != o.tile_blend || snorm8 != o.snorm8) return false;
        for (int i = 0; i < 32; ++i) if (in[i] != o.in[i] || clip[i] != o.clip[i]) return false;
        for (int i = 0; i < 8; ++i) if (out[i] != o.out[i]) return false;
        return raster_samples == o.raster_samples;
    }
};

struct Info {
    Stage stage = Stage::Pixel;
    bool remaps_viewport = false;
    bool reads_raster_samples = false;
    u32 constants[16] = {};  // number of 16-byte constants declared at each register
    std::vector<Slot> slots;
    std::vector<u32> cube_slots;  // array resources used for shadow comparisons
    std::vector<u32> comparisons;  // resource/sampler pairs actually used by comparison instructions
    u32 inputs = 0, outputs = 0;  // registers, one bit each
    u8 clip[32] = {};             // the components of each output register that are clip distances
    u32 gs_input = 0;             // vertices of an input primitive
    bool unit_quad_possible = false;  // hull shader can produce a quad of two triangles
    u32 control_points = 0;       // hull shader: output control points
    bool writes_depth = false, writes_coverage = false, has_discard = false;
    u32 gs_instances = 0, output_arity = 0, max_vertices = 0;
    u32 group[3] = {};
};

// The bytecode starts with the version token. On failure returns false and says why.
bool translate(const u32* code, u32 words, const Key& key, u32 set, std::vector<u32>& out, Info& info, std::string& error);

// SPIR-V 1.4 instead of 1.5, for Vulkan 1.1 with VK_KHR_spirv_1_4.
void write_older();
// Past the end of a typed buffer some GPUs read an alpha of one: shaders look for themselves then.
void check_buffers();
void pack_cube_reference();
void block_distances();
bool writes_distances(const u32* code, u32 words);
// How many texels fit in one view of a typed buffer: 2 to the power of this.
void texels_in_view(u32 log2);
// For a GPU where a pixel cannot be dropped and go on for its neighbours' sake: it ends there.
void kill_pixels();
// For a GPU without clip distances: they go to the pixel shader, which drops what is outside. Without cull distances nothing is culled.
void clip_in_pixels(bool clip, bool cull);
// For a GPU that gets inputs wrong which a pixel shader only passes on (server.cpp): they are calculated with.
void work_on_inputs();

// Finds the bytecode in a DXBC container, for tests.
const u32* find_code(const void* container, size_t size, u32& words);

}  // namespace dxbc
