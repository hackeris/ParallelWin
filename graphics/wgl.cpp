#define WIN32_LEAN_AND_MEAN
// Build the WGL and GL entry points, without dllimport declarations.
#define _GDI32_
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include "opengl_bridge.hpp"
#include "gl11_commands.hpp"
#include "gl11_values.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define EXPORT extern "C"

namespace {
using namespace pntgl;
constexpr const char* kCompatibilityExtensions[] = {
    "GL_EXT_framebuffer_object", "GL_ARB_shader_objects", "GL_ARB_shading_language_100",
    "GL_ARB_vertex_shader", "GL_ARB_fragment_shader",
};
struct Extension { uint32_t feature; const char* name; };
constexpr Extension kOptionalExtensions[] = {
    {kSamplerObjects, "GL_ARB_sampler_objects"},
    {kTimerQueries, "GL_ARB_timer_query"},
    {kAdvancedBlend, "GL_KHR_blend_equation_advanced"},
    {kAdvancedBlend, "GL_KHR_blend_equation_advanced_coherent"},
    {kDualBlend, "GL_ARB_blend_func_extended"},
    {kInstancing, "GL_ARB_draw_instanced"},
    {kInstancing, "GL_ARB_instanced_arrays"},
};
constexpr uint32_t kOptionalFeatures = kSamplerObjects | kTimerQueries | kAdvancedBlend | kDualBlend | kInstancing;

struct KmtEscape {
    UINT adapter, device, type, flags;
    void* data;
    UINT size, context;
};

bool send_raw(pntgl::Escape& packet)
{
    using EscapeFn = LONG(WINAPI*)(const KmtEscape*);
    static const auto escape = reinterpret_cast<EscapeFn>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTEscape"));
    const KmtEscape request{0, 0, 0, 0, &packet, sizeof(packet), 0};
    return escape && escape(&request) >= 0 && packet.reply.ok;
}

struct Context {
    struct ClientPointer {
        const void* pointer = nullptr;
        uint32_t components = 0, type = 0, stride = 0;
        bool enabled = false, buffer_backed = false;
    };

    DWORD owner = 0;
    uint32_t width = 0, height = 0;
    bool core = false;
    uint32_t features = 0;
    GLuint vertex_array = 0;
    std::array<ClientPointer, static_cast<size_t>(ClientArray::Count)> client_arrays{};
    std::vector<char> draw_data;
    bool immediate = false;
    std::vector<GL11Command> commands;
};
std::mutex context_lock;
std::unordered_map<uint32_t, Context> contexts;

struct Binding {
    uint32_t id = 0;
    HDC dc = nullptr;
    Context* state = nullptr;

    ~Binding()
    {
        if (id) {
            std::lock_guard lock(context_lock);
            if (const auto it = contexts.find(id); it != contexts.end()) it->second.owner = 0;
        }
    }
};
thread_local Binding current;
thread_local GLenum bridge_error = GL_NO_ERROR;

uint32_t id_of(HGLRC handle)
{
    const auto id = reinterpret_cast<uintptr_t>(handle);
    return id <= UINT32_MAX ? static_cast<uint32_t>(id) : 0;
}

HGLRC handle_of(uint32_t id) { return reinterpret_cast<HGLRC>(static_cast<uintptr_t>(id)); }

bool area(HDC dc, RECT& bounds)
{
    const auto window = WindowFromDC(dc);
    return window && GetClientRect(window, &bounds) && bounds.right > 0 && bounds.bottom > 0 &&
        bounds.right <= kMaxSide && bounds.bottom <= kMaxSide;
}

pntgl::Escape make_call(Op op, uint32_t context, std::initializer_list<uint32_t> args = {})
{
    pntgl::Escape packet{kMagic, 0, {op, context}};
    unsigned i = 0;
    for (const auto arg : args) packet.request.args[i++] = arg;
    return packet;
}

bool flush_commands()
{
    if (!current.state || current.state->commands.empty()) return true;
    auto& pending = current.state->commands;
    auto packet = make_call(Op::GL11Commands, current.id);
    packet.input = reinterpret_cast<uintptr_t>(pending.data());
    packet.request.input_size = static_cast<uint32_t>(pending.size() * sizeof(GL11Command));
    const bool ok = send_raw(packet);
    pending.clear();
    if (!ok) bridge_error = GL_INVALID_OPERATION;
    return ok;
}

// Queries, pointer transfers and WGL calls must observe all previous commands.
// The queue belongs to the GL context, including across thread hand-offs.
bool send(pntgl::Escape& packet)
{
    return flush_commands() && send_raw(packet);
}

uint32_t gl_call(Op op, std::initializer_list<uint32_t> args = {}, const void* input = nullptr,
                 uint32_t input_size = 0, void* output = nullptr, uint32_t output_capacity = 0,
                 uint32_t* result = nullptr)
{
    if (!current.id) return 0;
    auto packet = make_call(op, current.id, args);
    packet.input = reinterpret_cast<uintptr_t>(input);
    packet.request.input_size = input_size;
    packet.output = reinterpret_cast<uintptr_t>(output);
    packet.request.output_capacity = output_capacity;
    if (!send(packet)) {
        bridge_error = GL_INVALID_OPERATION;
        return 0;
    }
    if (result) *result = packet.reply.value;
    return output ? packet.reply.output_size : packet.reply.value;
}

template<typename... Args>
void submit(Scalar function, Args... args)
{
    if (!current.state) return;
    const auto command = GL11Command::pack(function, args...);
    if (!current.state->immediate) {
        gl_call(Op::GL11Commands, {}, &command, sizeof(command));
        return;
    }
    auto& pending = current.state->commands;
    pending.push_back(command);
    if (pending.size() == kMaxGL11Commands) flush_commands();
}

template<typename T, size_t... I>
void submit_vector(Scalar function, const T* values, std::index_sequence<I...>)
{
    if (!values) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    submit(function, values[I]...);
}

template<typename T>
void set_vector(Vector fn, GLenum target, GLenum name, const T* values, uint32_t count)
{
    if (!values) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(Op::GL11Vector, {static_cast<uint32_t>(fn), target, name}, values, sizeof(T) * count);
}

template<typename T>
void get_vector(Vector fn, GLenum target, GLenum name, GLint level, T* values, uint32_t count)
{
    if (!values) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(Op::GL11Vector, {static_cast<uint32_t>(fn), target, name, static_cast<uint32_t>(level)},
            nullptr, 0, values, sizeof(T) * count);
}

HGLRC create_context(HDC dc, HGLRC share, uint32_t major, uint32_t minor, bool core, uint32_t flags = 0)
{
    RECT bounds{};
    if (!area(dc, bounds)) {
        SetLastError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    std::lock_guard lock(context_lock);
    const auto parent = id_of(share);
    if (share && !contexts.contains(parent)) {
        SetLastError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    auto packet = make_call(Op::Create, parent, {major, minor, core, flags});
    if (!send(packet) || !packet.reply.value) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return nullptr;
    }
    contexts[packet.reply.value].core = core || (flags & kContextForwardCompatible);
    return handle_of(packet.reply.value);
}

HGLRC WINAPI create_context_attributes(HDC dc, HGLRC share, const int* attrs)
{
    static_assert(kContextDebug == WGL_CONTEXT_DEBUG_BIT_ARB);
    static_assert(kContextForwardCompatible == WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB);
    uint32_t major = 1, minor = 0;
    uint32_t flags = 0;
    int profile = WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
    for (unsigned i = 0; attrs && attrs[i]; i += 2) {
        if (i == 32) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        const int value = attrs[i + 1];
        switch (attrs[i]) {
        case WGL_CONTEXT_MAJOR_VERSION_ARB: major = value; break;
        case WGL_CONTEXT_MINOR_VERSION_ARB: minor = value; break;
        case WGL_CONTEXT_PROFILE_MASK_ARB: profile = value; break;
        case WGL_CONTEXT_FLAGS_ARB: flags = static_cast<uint32_t>(value); break;
        case WGL_CONTEXT_LAYER_PLANE_ARB:
            if (value == 0) break;
            [[fallthrough]];
        default:
            SetLastError(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
    }
    if (flags & ~(kContextDebug | kContextForwardCompatible)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    if (!major || major > 4 || minor > 9 || ((flags & kContextForwardCompatible) && major < 3)) {
        SetLastError(ERROR_INVALID_VERSION_ARB);
        return nullptr;
    }
    const bool has_profile = major > 3 || (major == 3 && minor >= 2);
    if (has_profile && profile != WGL_CONTEXT_CORE_PROFILE_BIT_ARB && profile != WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB) {
        SetLastError(ERROR_INVALID_PROFILE_ARB);
        return nullptr;
    }
    return create_context(dc, share, major, minor, has_profile && profile == WGL_CONTEXT_CORE_PROFILE_BIT_ARB, flags);
}

const char* WINAPI extension_string(HDC)
{
    return "WGL_ARB_extensions_string WGL_ARB_create_context WGL_ARB_create_context_profile";
}

constexpr wchar_t pixel_format_key[] = L"Hondows.OpenGL.PixelFormat";

PIXELFORMATDESCRIPTOR pixel_format()
{
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER | PFD_SWAP_COPY;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    format.cRedBits = format.cGreenBits = format.cBlueBits = format.cAlphaBits = 8;
    format.cRedShift = 16;
    format.cGreenShift = 8;
    format.cAlphaShift = 24;
    format.cDepthBits = 24;
    format.cStencilBits = 8;
    format.iLayerType = PFD_MAIN_PLANE;
    return format;
}

bool bind(Context& context, uint32_t id, const RECT& bounds)
{
    auto packet = make_call(Op::Bind, id, {static_cast<uint32_t>(bounds.right), static_cast<uint32_t>(bounds.bottom)});
    if (!send(packet)) return false;
    context.width = bounds.right;
    context.height = bounds.bottom;
    context.features = packet.reply.value;
    return true;
}

bool sync_drawable_size()
{
    if (!current.state) return true;
    RECT bounds{};
    auto& state = *current.state;
    if (area(current.dc, bounds) && (state.width != bounds.right || state.height != bounds.bottom) &&
        !bind(state, current.id, bounds)) {
        bridge_error = GL_INVALID_OPERATION;
        return false;
    }
    return true;
}

bool present_legacy(HDC dc, const Context& context)
{
    thread_local std::vector<uint32_t> frame;
    frame.resize(context.width * context.height);
    const uint32_t size = static_cast<uint32_t>(frame.size() * sizeof(uint32_t));
    if (gl_call(Op::Present, {}, nullptr, 0, frame.data(), size) != size) return false;
    RECT bounds{};
    if (!area(dc, bounds)) return false;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = context.width;
    bitmap.bmiHeader.biHeight = context.height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    return StretchDIBits(dc, 0, 0, bounds.right, bounds.bottom, 0, 0, context.width, context.height,
                         frame.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY) > 0;
}

void create_names(Op op, GLsizei count, GLuint* names)
{
    if (count < 0 || static_cast<uint32_t>(count) > kTransferBytes / sizeof(GLuint)) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(op, {static_cast<uint32_t>(count)}, nullptr, 0, names, count * sizeof(GLuint));
}

void delete_names(Op op, GLsizei count, const GLuint* names)
{
    if (count < 0 || static_cast<uint32_t>(count) > kTransferBytes / sizeof(GLuint)) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(op, {static_cast<uint32_t>(count)}, names, count * sizeof(GLuint));
}

GLuint APIENTRY create_shader(GLenum type) { return gl_call(Op::CreateShader, {type}); }

void APIENTRY shader_source(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths)
{
    if (count < 0) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    std::string source;
    for (GLsizei i = 0; i < count; ++i) {
        const size_t size = lengths && lengths[i] >= 0 ? static_cast<size_t>(lengths[i]) : std::strlen(strings[i]);
        if (size > kTransferBytes - source.size()) {
            bridge_error = GL_INVALID_VALUE;
            return;
        }
        source.append(strings[i], size);
    }
    gl_call(Op::ShaderSource, {shader}, source.data(), source.size());
}

void APIENTRY compile_shader(GLuint shader) { gl_call(Op::CompileShader, {shader}); }
void APIENTRY get_shader_iv(GLuint shader, GLenum name, GLint* value) { *value = gl_call(Op::GetShaderiv, {shader, name}); }
void APIENTRY delete_shader(GLuint shader) { gl_call(Op::DeleteShader, {shader}); }
GLuint APIENTRY create_program() { return gl_call(Op::CreateProgram); }
void APIENTRY attach_shader(GLuint program, GLuint shader) { gl_call(Op::AttachShader, {program, shader}); }
void APIENTRY detach_shader(GLuint program, GLuint shader) { gl_call(Op::DetachShader, {program, shader}); }
void APIENTRY link_program(GLuint program) { gl_call(Op::LinkProgram, {program}); }
void APIENTRY get_program_iv(GLuint program, GLenum name, GLint* value) { *value = gl_call(Op::GetProgramiv, {program, name}); }
void APIENTRY use_program(GLuint program) { gl_call(Op::UseProgram, {program}); }
GLboolean APIENTRY is_program(GLuint program) { return gl_call(Op::IsProgram, {program}); }
void APIENTRY delete_program(GLuint program) { gl_call(Op::DeleteProgram, {program}); }
void APIENTRY gen_vertex_arrays(GLsizei count, GLuint* names) { create_names(Op::GenVertexArrays, count, names); }
void APIENTRY bind_vertex_array(GLuint name)
{
    if (current.state) current.state->vertex_array = gl_call(Op::BindVertexArray, {name});
}
void APIENTRY delete_vertex_arrays(GLsizei count, const GLuint* names)
{
    delete_names(Op::DeleteVertexArrays, count, names);
    if (current.state && current.state->vertex_array) {
        GLint bound = 0;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &bound);
        current.state->vertex_array = bound;
    }
}
void APIENTRY gen_buffers(GLsizei count, GLuint* names) { create_names(Op::GenBuffers, count, names); }
void APIENTRY bind_buffer(GLenum target, GLuint name) { gl_call(Op::BindBuffer, {target, name}); }
void APIENTRY delete_buffers(GLsizei count, const GLuint* names) { delete_names(Op::DeleteBuffers, count, names); }

void APIENTRY buffer_data(GLenum target, GLsizeiptr size, const void* data, GLenum usage)
{
    if (size < 0 || size > kTransferBytes) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(Op::BufferData, {target, static_cast<uint32_t>(size), usage}, data, data ? size : 0);
}

void APIENTRY buffer_sub_data(GLenum target, GLintptr offset, GLsizeiptr size, const void* data)
{
    if (offset < 0 || size < 0 || size > kTransferBytes) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    const auto bytes = static_cast<uint64_t>(offset);
    gl_call(Op::BufferSubData, {target, static_cast<uint32_t>(bytes), static_cast<uint32_t>(bytes >> 32)},
            data, static_cast<uint32_t>(size));
}

void APIENTRY vertex_attrib_pointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer)
{
    const auto offset = reinterpret_cast<uintptr_t>(pointer);
    gl_call(Op::VertexAttribPointer, {index, static_cast<uint32_t>(size), type, normalized, static_cast<uint32_t>(stride),
                                    static_cast<uint32_t>(offset), static_cast<uint32_t>(uint64_t(offset) >> 32)});
}

void APIENTRY enable_vertex_attrib_array(GLuint index) { gl_call(Op::EnableVertexAttribArray, {index}); }
void APIENTRY disable_vertex_attrib_array(GLuint index) { gl_call(Op::DisableVertexAttribArray, {index}); }
void APIENTRY vertex_attrib_divisor(GLuint index, GLuint divisor) { gl_call(Op::VertexAttribDivisor, {index, divisor}); }

void APIENTRY vertex_attrib_4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    gl_call(Op::VertexAttrib4f, {index, std::bit_cast<uint32_t>(x), std::bit_cast<uint32_t>(y),
                               std::bit_cast<uint32_t>(z), std::bit_cast<uint32_t>(w)});
}

template<size_t count>
void APIENTRY vertex_attrib_fv(GLuint index, const GLfloat* values)
{
    if (!values) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    GLfloat components[4] = {0.f, 0.f, 0.f, 1.f};
    std::memcpy(components, values, count * sizeof(GLfloat));
    vertex_attrib_4f(index, components[0], components[1], components[2], components[3]);
}

template<VertexAttribValue type, class T>
void APIENTRY get_vertex_attrib(GLuint index, GLenum name, T* values)
{
    if (!values) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    const uint32_t bytes = (name == GL_CURRENT_VERTEX_ATTRIB ? 4 : 1) * sizeof(T);
    gl_call(Op::GetVertexAttrib, {index, name, static_cast<uint32_t>(type)}, nullptr, 0, values, bytes);
}

GLint location(Op op, GLuint program, const GLchar* name)
{
    const auto size = std::strlen(name) + 1;
    if (size > kTransferBytes) return -1;
    return gl_call(op, {program}, name, static_cast<uint32_t>(size));
}

GLint APIENTRY get_attrib_location(GLuint program, const GLchar* name) { return location(Op::GetAttribLocation, program, name); }
GLint APIENTRY get_uniform_location(GLuint program, const GLchar* name) { return location(Op::GetUniformLocation, program, name); }
GLint APIENTRY get_frag_data_location(GLuint program, const GLchar* name) { return location(Op::GetFragDataLocation, program, name); }
GLint APIENTRY get_frag_data_index(GLuint program, const GLchar* name) { return location(Op::GetFragDataIndex, program, name); }

void APIENTRY bind_attrib_location(GLuint program, GLuint index, const GLchar* name)
{
    const auto size = std::strlen(name) + 1;
    if (size <= kTransferBytes) gl_call(Op::BindAttribLocation, {program, index}, name, size);
}

void APIENTRY bind_frag_data_location_indexed(GLuint program, GLuint color, GLuint index, const GLchar* name)
{
    const auto size = std::strlen(name) + 1;
    if (size <= kTransferBytes) gl_call(Op::BindFragDataLocationIndexed, {program, color, index}, name, size);
}

void APIENTRY bind_frag_data_location(GLuint program, GLuint color, const GLchar* name)
{
    const auto size = std::strlen(name) + 1;
    if (size <= kTransferBytes) gl_call(Op::BindFragDataLocation, {program, color}, name, size);
}

void APIENTRY uniform_1i(GLint location, GLint value)
{
    gl_call(Op::Uniform1i, {static_cast<uint32_t>(location), static_cast<uint32_t>(value)});
}

template<Op op, uint32_t Components, class T>
void APIENTRY uniform_vector(GLint location, GLsizei count, const T* values)
{
    constexpr uint32_t vector_bytes = Components * sizeof(T);
    if (count < 0 || static_cast<uint32_t>(count) > kTransferBytes / vector_bytes) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    const uint32_t bytes = location == -1 ? 0 : static_cast<uint32_t>(count) * vector_bytes;
    if (bytes && !values) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(op, {static_cast<uint32_t>(location), Components}, values, bytes);
}

template<uint32_t Components>
void APIENTRY uniform_fv(GLint location, GLsizei count, const GLfloat* values)
{
    uniform_vector<Op::UniformFloats, Components>(location, count, values);
}

void APIENTRY uniform_1f(GLint location, GLfloat x) { uniform_fv<1>(location, 1, &x); }
void APIENTRY uniform_2f(GLint location, GLfloat x, GLfloat y)
{
    const GLfloat values[] = {x, y};
    uniform_fv<2>(location, 1, values);
}
void APIENTRY uniform_3f(GLint location, GLfloat x, GLfloat y, GLfloat z)
{
    const GLfloat values[] = {x, y, z};
    uniform_fv<3>(location, 1, values);
}
void APIENTRY uniform_4f(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    const GLfloat values[] = {x, y, z, w};
    uniform_fv<4>(location, 1, values);
}

void APIENTRY uniform_matrix_4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat* values)
{
    constexpr uint32_t matrix_bytes = 16 * sizeof(GLfloat);
    if (count < 0 || static_cast<uint32_t>(count) > kTransferBytes / matrix_bytes) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(Op::UniformMatrix4fv, {static_cast<uint32_t>(location), transpose}, values, count * matrix_bytes);
}

void info_log(Op op, GLuint name, GLsizei capacity, GLsizei* length, GLchar* log)
{
    if (capacity < 0 || static_cast<uint32_t>(capacity) > kTransferBytes) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    uint32_t characters = 0;
    gl_call(op, {name}, nullptr, 0, log, capacity, &characters);
    if (length) *length = static_cast<GLsizei>(characters);
}

void APIENTRY get_shader_info_log(GLuint name, GLsizei capacity, GLsizei* length, GLchar* log)
{
    info_log(Op::GetShaderInfoLog, name, capacity, length, log);
}

void APIENTRY get_program_info_log(GLuint name, GLsizei capacity, GLsizei* length, GLchar* log)
{
    info_log(Op::GetProgramInfoLog, name, capacity, length, log);
}

void APIENTRY active_texture(GLenum unit) { gl_call(Op::ActiveTexture, {unit}); }
void APIENTRY blend_equation_separate(GLenum rgb, GLenum alpha) { gl_call(Op::BlendEquationSeparate, {rgb, alpha}); }
void APIENTRY blend_equation(GLenum mode)
{
    if (current.state && (current.state->features & kAdvancedBlend))
        gl_call(Op::BlendEquation, {mode});
    else
        blend_equation_separate(mode, mode);
}
void APIENTRY blend_barrier() { gl_call(Op::BlendBarrier); }
void APIENTRY blend_color(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    gl_call(Op::BlendColor, {std::bit_cast<uint32_t>(r), std::bit_cast<uint32_t>(g),
                            std::bit_cast<uint32_t>(b), std::bit_cast<uint32_t>(a)});
}
void APIENTRY blend_func_separate(GLenum src_rgb, GLenum dst_rgb, GLenum src_alpha, GLenum dst_alpha)
{
    gl_call(Op::BlendFuncSeparate, {src_rgb, dst_rgb, src_alpha, dst_alpha});
}

void APIENTRY gen_framebuffers(GLsizei count, GLuint* names) { create_names(Op::GenFramebuffers, count, names); }
void APIENTRY bind_framebuffer(GLenum target, GLuint name) { gl_call(Op::BindFramebuffer, {target, name}); }
void APIENTRY delete_framebuffers(GLsizei count, const GLuint* names) { delete_names(Op::DeleteFramebuffers, count, names); }
GLboolean APIENTRY is_framebuffer(GLuint name) { return gl_call(Op::IsFramebuffer, {name}); }
GLenum APIENTRY check_framebuffer_status(GLenum target) { return gl_call(Op::CheckFramebufferStatus, {target}); }

void APIENTRY framebuffer_texture_2d(GLenum target, GLenum attachment, GLenum texture_target, GLuint texture, GLint level)
{
    gl_call(Op::FramebufferTexture2D, {target, attachment, texture_target, texture, static_cast<uint32_t>(level)});
}

void APIENTRY framebuffer_texture_1d(GLenum target, GLenum attachment, GLenum texture_target, GLuint texture, GLint level)
{
    gl_call(Op::FramebufferTexture1D, {target, attachment, texture_target, texture, static_cast<uint32_t>(level)});
}

void APIENTRY framebuffer_texture_3d(GLenum target, GLenum attachment, GLenum texture_target, GLuint texture,
                                     GLint level, GLint layer)
{
    gl_call(Op::FramebufferTexture3D, {target, attachment, texture_target, texture,
                                      static_cast<uint32_t>(level), static_cast<uint32_t>(layer)});
}

void APIENTRY framebuffer_renderbuffer(GLenum target, GLenum attachment, GLenum renderbuffer_target, GLuint renderbuffer)
{
    gl_call(Op::FramebufferRenderbuffer, {target, attachment, renderbuffer_target, renderbuffer});
}

void APIENTRY get_framebuffer_attachment(GLenum target, GLenum attachment, GLenum name, GLint* value)
{
    *value = gl_call(Op::GetFramebufferAttachmentParameteriv, {target, attachment, name});
}

void APIENTRY blit_framebuffer(GLint src_x0, GLint src_y0, GLint src_x1, GLint src_y1,
                              GLint dst_x0, GLint dst_y0, GLint dst_x1, GLint dst_y1, GLbitfield mask, GLenum filter)
{
    const BlitMode mode{mask, filter};
    gl_call(Op::BlitFramebuffer, {static_cast<uint32_t>(src_x0), static_cast<uint32_t>(src_y0),
        static_cast<uint32_t>(src_x1), static_cast<uint32_t>(src_y1), static_cast<uint32_t>(dst_x0),
        static_cast<uint32_t>(dst_y0), static_cast<uint32_t>(dst_x1), static_cast<uint32_t>(dst_y1)}, &mode, sizeof(mode));
}

void APIENTRY gen_renderbuffers(GLsizei count, GLuint* names) { create_names(Op::GenRenderbuffers, count, names); }
void APIENTRY bind_renderbuffer(GLenum target, GLuint name) { gl_call(Op::BindRenderbuffer, {target, name}); }
void APIENTRY delete_renderbuffers(GLsizei count, const GLuint* names) { delete_names(Op::DeleteRenderbuffers, count, names); }
GLboolean APIENTRY is_renderbuffer(GLuint name) { return gl_call(Op::IsRenderbuffer, {name}); }

void APIENTRY renderbuffer_storage(GLenum target, GLenum format, GLsizei width, GLsizei height)
{
    gl_call(Op::RenderbufferStorage, {target, format, static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

void APIENTRY renderbuffer_storage_multisample(GLenum target, GLsizei samples, GLenum format, GLsizei width, GLsizei height)
{
    gl_call(Op::RenderbufferStorageMultisample, {target, static_cast<uint32_t>(samples), format,
        static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

void APIENTRY get_renderbuffer_parameter(GLenum target, GLenum name, GLint* value)
{
    *value = gl_call(Op::GetRenderbufferParameteriv, {target, name});
}

void APIENTRY generate_mipmap(GLenum target) { gl_call(Op::GenerateMipmap, {target}); }

void APIENTRY tex_image_2d_multisample(GLenum target, GLsizei samples, GLenum format,
                                      GLsizei width, GLsizei height, GLboolean fixed_locations)
{
    gl_call(Op::TexImage2DMultisample, {target, static_cast<uint32_t>(samples), format,
        static_cast<uint32_t>(width), static_cast<uint32_t>(height), fixed_locations});
}

void APIENTRY sample_mask(GLuint index, GLbitfield mask) { gl_call(Op::SampleMaski, {index, mask}); }

void APIENTRY draw_buffers(GLsizei count, const GLenum* buffers)
{
    if (count < 0 || static_cast<uint32_t>(count) > kTransferBytes / sizeof(GLenum)) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(Op::DrawBuffers, {static_cast<uint32_t>(count)}, buffers, count * sizeof(GLenum));
}

void APIENTRY delete_shader_object(GLhandleARB object)
{
    if (gl_call(Op::IsProgram, {object})) delete_program(object);
    else delete_shader(object);
}

void APIENTRY get_shader_object_parameter(GLhandleARB object, GLenum name, GLint* value)
{
    const bool program = gl_call(Op::IsProgram, {object});
    if (name == GL_OBJECT_TYPE_ARB) {
        if (program) *value = GL_PROGRAM_OBJECT_ARB;
        else if (gl_call(Op::IsShader, {object})) *value = GL_SHADER_OBJECT_ARB;
        else bridge_error = GL_INVALID_VALUE;
    } else if (program) {
        get_program_iv(object, name, value);
    } else {
        get_shader_iv(object, name, value);
    }
}

void APIENTRY get_shader_object_parameter_f(GLhandleARB object, GLenum name, GLfloat* value)
{
    GLint integer = 0;
    get_shader_object_parameter(object, name, &integer);
    *value = static_cast<GLfloat>(integer);
}

void APIENTRY get_shader_object_log(GLhandleARB object, GLsizei capacity, GLsizei* written, GLcharARB* text)
{
    if (gl_call(Op::IsProgram, {object})) get_program_info_log(object, capacity, written, text);
    else get_shader_info_log(object, capacity, written, text);
}

GLhandleARB APIENTRY get_shader_object_handle(GLenum name)
{
    if (name == GL_PROGRAM_OBJECT_ARB) {
        GLint program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        return program;
    }
    bridge_error = GL_INVALID_ENUM;
    return 0;
}

size_t extension_count()
{
    if (!current.state) return 0;
    size_t count = current.state->core ? 0 : std::size(kCompatibilityExtensions);
    for (const auto& ext : kOptionalExtensions) count += (current.state->features & ext.feature) != 0;
    return count;
}

const GLubyte* APIENTRY get_string_i(GLenum name, GLuint index)
{
    if (name == GL_EXTENSIONS && index < extension_count()) {
        const auto base = current.state->core ? 0 : std::size(kCompatibilityExtensions);
        if (index < base) return reinterpret_cast<const GLubyte*>(kCompatibilityExtensions[index]);
        index -= base;
        for (const auto& ext : kOptionalExtensions)
            if ((current.state->features & ext.feature) && index-- == 0)
                return reinterpret_cast<const GLubyte*>(ext.name);
    }
    bridge_error = name == GL_EXTENSIONS ? GL_INVALID_VALUE : GL_INVALID_ENUM;
    return nullptr;
}

void APIENTRY gen_samplers(GLsizei count, GLuint* names) { create_names(Op::GenSamplers, count, names); }
void APIENTRY delete_samplers(GLsizei count, const GLuint* names) { delete_names(Op::DeleteSamplers, count, names); }
GLboolean APIENTRY is_sampler(GLuint sampler) { return gl_call(Op::IsSampler, {sampler}) != 0; }
void APIENTRY bind_sampler(GLuint unit, GLuint sampler) { gl_call(Op::BindSampler, {unit, sampler}); }

void APIENTRY gen_queries(GLsizei count, GLuint* names) { create_names(Op::GenQueries, count, names); }
void APIENTRY delete_queries(GLsizei count, const GLuint* names) { delete_names(Op::DeleteQueries, count, names); }
GLboolean APIENTRY is_query(GLuint id) { return gl_call(Op::IsQuery, {id}) != 0; }
void APIENTRY begin_query(GLenum target, GLuint id) { gl_call(Op::BeginQuery, {target, id}); }
void APIENTRY end_query(GLenum target) { gl_call(Op::EndQuery, {target}); }
void APIENTRY query_counter(GLuint id, GLenum target) { gl_call(Op::QueryCounter, {id, target}); }

void APIENTRY get_query(GLenum target, GLenum name, GLint* value)
{
    gl_call(Op::GetQuery, {target, name}, value, sizeof(*value), value, sizeof(*value));
}

template<QueryValue kind, typename T>
void APIENTRY get_query_object(GLuint id, GLenum name, T* value)
{
    gl_call(Op::GetQueryObject, {id, name, static_cast<uint32_t>(kind)}, value, sizeof(*value), value, sizeof(*value));
}

template<typename T>
void get_state(Op op, GLenum name, T* values)
{
    if (!current.state) return;
    if (!values || current.state->immediate) {
        bridge_error = values ? GL_INVALID_OPERATION : GL_INVALID_VALUE;
        return;
    }
    if (name == GL_NUM_EXTENSIONS) {
        const auto count = extension_count();
        if constexpr (std::is_same_v<T, GLboolean>) *values = count != 0;
        else *values = static_cast<T>(count);
        return;
    }
    if (const GLenum count_query = size_query(name)) {
        GLint count = 0;
        glGetIntegerv(count_query, &count);
        if (count > 0 && static_cast<uint32_t>(count) <= kTransferBytes / sizeof(T))
            gl_call(op, {name}, nullptr, 0, values, sizeof(T) * count);
        return;
    }
    // Up to a 4x4 matrix. Do not probe the caller for more than the
    // requested value, e.g. a scalar in the last word of a memory page.
    T result[16]{};
    const auto bytes = gl_call(op, {name}, nullptr, 0, result, sizeof(result));
    if (bytes && bytes <= sizeof(result)) std::memcpy(values, result, bytes);
}

void APIENTRY get_integer64(GLenum name, GLint64* values) { get_state(Op::GetInteger64v, name, values); }

template<SamplerValue kind, class T>
void APIENTRY set_sampler_parameter(GLuint sampler, GLenum name, const T* values)
{
    gl_call(Op::SetSamplerParameter, {sampler, name, static_cast<uint32_t>(kind)},
            values, sampler_parameter_bytes(name));
}

template<SamplerValue kind, class T>
void APIENTRY set_sampler_scalar(GLuint sampler, GLenum name, T value)
{
    if (name == GL_TEXTURE_BORDER_COLOR) {
        bridge_error = GL_INVALID_ENUM;
        return;
    }
    set_sampler_parameter<kind>(sampler, name, &value);
}

template<SamplerValue kind, class T>
void APIENTRY get_sampler_parameter(GLuint sampler, GLenum name, T* values)
{
    const auto bytes = sampler_parameter_bytes(name);
    // A GL query that raises an error must leave the caller's values intact.
    gl_call(Op::GetSamplerParameter, {sampler, name, static_cast<uint32_t>(kind)}, values, bytes, values, bytes);
}

bool texture_bytes(GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels, uint32_t& bytes)
{
    if (!pixels) return true;
    uint32_t channels = 0;
    switch (format) {
    case GL_RED:
    case GL_ALPHA:
    case GL_LUMINANCE: channels = 1; break;
    case GL_RG:
    case GL_LUMINANCE_ALPHA: channels = 2; break;
    case GL_RGB:
    case GL_BGR: channels = 3; break;
    case GL_RGBA:
    case GL_BGRA: channels = 4; break;
    }
    if (type != GL_UNSIGNED_BYTE || !channels) {
        bridge_error = GL_INVALID_ENUM;
        return false;
    }
    GLint row_length = 0, alignment = 4;
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    if (pixel_span(width, height, channels, row_length, alignment, bytes)) return true;
    bridge_error = GL_INVALID_VALUE;
    return false;
}

ClientArray client_array(GLenum name)
{
    switch (name) {
    case GL_VERTEX_ARRAY: case GL_VERTEX_ARRAY_POINTER: return ClientArray::Vertex;
    case GL_COLOR_ARRAY: case GL_COLOR_ARRAY_POINTER: return ClientArray::Color;
    case GL_NORMAL_ARRAY: case GL_NORMAL_ARRAY_POINTER: return ClientArray::Normal;
    case GL_TEXTURE_COORD_ARRAY: case GL_TEXTURE_COORD_ARRAY_POINTER: return ClientArray::TexCoord;
    default: return ClientArray::Count;
    }
}

void set_client_enabled(GLenum name, bool enabled)
{
    if (!current.state) return;
    const auto array = client_array(name);
    if (array == ClientArray::Count || name >= GL_VERTEX_ARRAY_POINTER) {
        bridge_error = GL_INVALID_ENUM;
        return;
    }
    if (gl_call(Op::EnableClientArray, {static_cast<uint32_t>(array), enabled}) && !current.state->vertex_array)
        current.state->client_arrays[static_cast<size_t>(array)].enabled = enabled;
}

void set_client_array(ClientArray array, GLint components, GLenum type, GLsizei stride, const void* pointer)
{
    if (!current.state) return;
    if (!client_element_bytes(array, components, type) || stride < 0) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    const auto address = reinterpret_cast<uintptr_t>(pointer);
    const auto mode = gl_call(Op::SetClientArray, {static_cast<uint32_t>(array), static_cast<uint32_t>(components), type,
        static_cast<uint32_t>(stride), static_cast<uint32_t>(address), static_cast<uint32_t>(uint64_t(address) >> 32)});
    if (!mode || current.state->vertex_array) return;
    auto& state = current.state->client_arrays[static_cast<size_t>(array)];
    state.pointer = pointer;
    state.components = components;
    state.type = type;
    state.stride = stride;
    state.buffer_backed = mode == 2;
}

using ClientStreams = std::array<ClientStream, static_cast<size_t>(ClientArray::Count)>;

uint32_t client_streams(const Context& context, ClientStreams& streams)
{
    uint32_t stream_count = 0;
    for (size_t index = 0; index < context.client_arrays.size(); ++index) {
        const auto& array = context.client_arrays[index];
        if (array.enabled && !array.buffer_backed)
            streams[stream_count++] = {ClientArray(index), array.components, array.type, 0};
    }
    return stream_count;
}

bool lay_out_client_streams(const Context& context, ClientStreams& streams, uint32_t stream_count,
                            uint64_t end, uint64_t& total)
{
    for (uint32_t index = 0; index < stream_count; ++index) {
        auto& stream = streams[index];
        const auto& array = context.client_arrays[static_cast<size_t>(stream.array)];
        const uint32_t item_bytes = client_element_bytes(stream.array, stream.components, stream.type);
        const uint32_t stride = array.stride ? array.stride : item_bytes;
        const uint64_t source_span = end ? (end - 1) * stride + item_bytes : 0;
        total = (total + 7) & ~uint64_t(7);
        stream.offset = static_cast<uint32_t>(total);
        total += end * item_bytes;
        if ((end && !array.pointer) || !item_bytes || total > kTransferBytes ||
            source_span > UINTPTR_MAX - reinterpret_cast<uintptr_t>(array.pointer)) {
            bridge_error = GL_INVALID_OPERATION;
            return false;
        }
    }
    return true;
}

bool draw_client_arrays(GLenum primitive, GLint first, GLsizei count, GLsizei instances = 0)
{
    if (!current.state || current.state->core || current.state->vertex_array || count == 0) return false;
    auto& state = *current.state;
    ClientStreams streams{};
    const uint32_t stream_count = client_streams(state, streams);
    if (!stream_count) return false;
    if (first < 0 || count < 0) {
        bridge_error = GL_INVALID_VALUE;
        return true;
    }
    uint64_t total = stream_count * sizeof(ClientStream);
    if (!lay_out_client_streams(state, streams, stream_count, uint64_t(first) + count, total)) return true;
    auto& block = state.draw_data;
    block.resize(total);
    std::memcpy(block.data(), streams.data(), stream_count * sizeof(ClientStream));
    for (uint32_t index = 0; index < stream_count; ++index) {
        const auto& stream = streams[index];
        const auto& array = state.client_arrays[static_cast<size_t>(stream.array)];
        const uint32_t item_bytes = client_element_bytes(stream.array, stream.components, stream.type);
        const uint32_t stride = array.stride ? array.stride : item_bytes;
        const auto* input = static_cast<const char*>(array.pointer) + uint64_t(first) * stride;
        auto* output = block.data() + stream.offset + uint64_t(first) * item_bytes;
        if (stride == item_bytes) {
            std::memcpy(output, input, uint64_t(count) * item_bytes);
        } else {
            for (GLsizei i = 0; i < count; ++i)
                std::memcpy(output + uint64_t(i) * item_bytes, input + uint64_t(i) * stride, item_bytes);
        }
    }
    gl_call(Op::DrawClientArrays,
            {primitive, static_cast<uint32_t>(first), static_cast<uint32_t>(count), stream_count,
             static_cast<uint32_t>(instances)}, block.data(), static_cast<uint32_t>(block.size()));
    return true;
}

bool draw_client_elements(Context& state, GLenum mode, GLsizei count, GLenum type, const void* indices,
                          GLint base_vertex, GLsizei instances = 0)
{
    const uint32_t index_bytes = client_index_bytes(type);
    if (!index_bytes || count < 0) {
        bridge_error = index_bytes ? GL_INVALID_VALUE : GL_INVALID_ENUM;
        return true;
    }

    ClientStreams streams{};
    const uint32_t stream_count = client_streams(state, streams);
    uint32_t buffer = 0;
    uint64_t restart = UINT64_MAX;
    if (gl_call(Op::ClientElementState, {stream_count, index_bytes}, nullptr, 0,
                &restart, sizeof(restart), &buffer) != sizeof(restart)) return true;
    if (buffer && !stream_count) return false;

    const auto address = reinterpret_cast<uintptr_t>(indices);
    const uint32_t header = stream_count * sizeof(ClientStream);
    const uint64_t index_size = uint64_t(count) * index_bytes;
    uint64_t total = header + index_size;
    if (total > kTransferBytes || (!buffer && index_size && (!indices || index_size > UINTPTR_MAX - address))) {
        bridge_error = GL_INVALID_OPERATION;
        return true;
    }
    auto& block = state.draw_data;
    block.resize(total);
    if (index_size) {
        auto* target = block.data() + header;
        if (buffer) {
            if (gl_call(Op::ReadElementIndices, {static_cast<uint32_t>(address), static_cast<uint32_t>(uint64_t(address) >> 32)},
                        nullptr, 0, target, static_cast<uint32_t>(index_size)) != index_size) return true;
        } else {
            std::memcpy(target, indices, index_size);
        }
    }

    if (stream_count) {
        uint64_t end = 0;
        if (!client_vertex_end(block.data() + header, count, index_bytes, base_vertex, restart, end)) {
            bridge_error = GL_INVALID_OPERATION;
            return true;
        }
        if (!lay_out_client_streams(state, streams, stream_count, end, total)) return true;
        block.resize(total);
        std::memcpy(block.data(), streams.data(), header);
        for (uint32_t i = 0; i < stream_count; ++i) {
            const auto& stream = streams[i];
            const auto& array = state.client_arrays[static_cast<size_t>(stream.array)];
            const uint32_t item_bytes = client_element_bytes(stream.array, stream.components, stream.type);
            const uint32_t stride = array.stride ? array.stride : item_bytes;
            const char* input = static_cast<const char*>(array.pointer);
            const char* index_data = block.data() + header;
            char* output = block.data() + stream.offset;
            for (GLsizei j = 0; j < count; ++j, index_data += index_bytes) {
                const uint32_t index = client_index(index_data, index_bytes);
                if (index == restart) continue;
                const uint64_t vertex = static_cast<uint32_t>(int64_t(index) + base_vertex);
                std::memcpy(output + vertex * item_bytes, input + vertex * stride, item_bytes);
            }
        }
    }
    gl_call(Op::DrawClientElements, {mode, static_cast<uint32_t>(count), type,
        static_cast<uint32_t>(base_vertex), stream_count, static_cast<uint32_t>(instances)},
        block.data(), static_cast<uint32_t>(block.size()));
    return true;
}

void APIENTRY draw_elements_base_vertex(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint base_vertex)
{
    if (auto* state = current.state; state && !state->core && !state->vertex_array &&
        draw_client_elements(*state, mode, count, type, indices, base_vertex)) return;

    const auto offset = reinterpret_cast<uintptr_t>(indices);
    gl_call(Op::DrawElementsBaseVertex, {mode, static_cast<uint32_t>(count), type,
        static_cast<uint32_t>(offset), static_cast<uint32_t>(uint64_t(offset) >> 32), static_cast<uint32_t>(base_vertex)});
}

void APIENTRY draw_arrays_instanced(GLenum mode, GLint first, GLsizei count, GLsizei instances)
{
    if (instances < 0) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    if (instances && draw_client_arrays(mode, first, count, instances)) return;
    gl_call(Op::DrawArraysInstanced, {mode, static_cast<uint32_t>(first), static_cast<uint32_t>(count),
                                    static_cast<uint32_t>(instances)});
}

void APIENTRY draw_elements_instanced_base_vertex(GLenum mode, GLsizei count, GLenum type, const void* indices,
                                                GLsizei instances, GLint base_vertex)
{
    if (instances < 0) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    if (auto* state = current.state; instances && state && !state->core && !state->vertex_array &&
        draw_client_elements(*state, mode, count, type, indices, base_vertex, instances)) return;
    const auto offset = reinterpret_cast<uintptr_t>(indices);
    gl_call(Op::DrawElementsInstancedBaseVertex, {mode, static_cast<uint32_t>(count), type,
        static_cast<uint32_t>(offset), static_cast<uint32_t>(uint64_t(offset) >> 32), static_cast<uint32_t>(base_vertex),
        static_cast<uint32_t>(instances)});
}

void APIENTRY draw_elements_instanced(GLenum mode, GLsizei count, GLenum type, const void* indices,
                                     GLsizei instances)
{
    draw_elements_instanced_base_vertex(mode, count, type, indices, instances, 0);
}
}

EXPORT int WINAPI wglChoosePixelFormat(HDC dc, const PIXELFORMATDESCRIPTOR* format)
{
    if (!WindowFromDC(dc) || !format || format->nSize < sizeof(*format) ||
        format->iPixelType != PFD_TYPE_RGBA || (format->dwFlags & PFD_DRAW_TO_BITMAP)) return 0;
    return 1;
}

EXPORT int WINAPI wglDescribePixelFormat(HDC dc, int index, UINT size, PIXELFORMATDESCRIPTOR* format)
{
    if (!WindowFromDC(dc)) return 0;
    if (format) {
        if (index != 1 || size < sizeof(*format)) return 0;
        *format = pixel_format();
    }
    return 1;
}

EXPORT int WINAPI wglGetPixelFormat(HDC dc)
{
    const auto window = WindowFromDC(dc);
    return window && GetPropW(window, pixel_format_key) ? 1 : 0;
}

EXPORT BOOL WINAPI wglSetPixelFormat(HDC dc, int index, const PIXELFORMATDESCRIPTOR*)
{
    const auto window = WindowFromDC(dc);
    return window && index == 1 && SetPropW(window, pixel_format_key, reinterpret_cast<HANDLE>(1));
}

EXPORT HGLRC WINAPI wglCreateContext(HDC dc) { return create_context(dc, nullptr, 0, 0, false); }

EXPORT BOOL WINAPI wglShareLists(HGLRC source, HGLRC destination)
{
    std::lock_guard lock(context_lock);
    const auto from = id_of(source), to = id_of(destination);
    const auto target = contexts.find(to);
    if (!contexts.contains(from) || target == contexts.end()) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (target->second.owner && target->second.owner != GetCurrentThreadId()) {
        SetLastError(ERROR_BUSY);
        return FALSE;
    }
    auto packet = make_call(Op::ShareLists, to, {from});
    if (!send(packet)) {
        SetLastError(ERROR_INVALID_OPERATION);
        return FALSE;
    }
    return TRUE;
}

EXPORT BOOL WINAPI wglMakeCurrent(HDC dc, HGLRC handle)
{
    if (!flush_commands()) return FALSE;
    std::lock_guard lock(context_lock);
    const auto id = id_of(handle);
    Context* state = nullptr;
    if (handle) {
        const auto it = contexts.find(id);
        if (it == contexts.end()) {
            SetLastError(ERROR_INVALID_HANDLE);
            return FALSE;
        }
        if (it->second.owner && it->second.owner != GetCurrentThreadId()) {
            SetLastError(ERROR_BUSY);
            return FALSE;
        }
        RECT bounds{};
        if (!area(dc, bounds) || !bind(it->second, id, bounds)) {
            SetLastError(ERROR_INVALID_HANDLE);
            return FALSE;
        }
        it->second.owner = GetCurrentThreadId();
        state = &it->second;
    }
    if (current.id && current.id != id) contexts.at(current.id).owner = 0;
    current.id = id;
    current.dc = id ? dc : nullptr;
    current.state = state;
    return TRUE;
}

EXPORT HGLRC WINAPI wglGetCurrentContext() { return handle_of(current.id); }
EXPORT HDC WINAPI wglGetCurrentDC() { return current.dc; }

EXPORT BOOL WINAPI wglDeleteContext(HGLRC handle)
{
    std::lock_guard lock(context_lock);
    const auto id = id_of(handle);
    const auto it = contexts.find(id);
    if (it == contexts.end() || (it->second.owner && current.id != id)) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    auto packet = make_call(Op::Destroy, id);
    if (!send(packet)) return FALSE;
    if (current.id == id) {
        current.id = 0;
        current.dc = nullptr;
        current.state = nullptr;
    }
    contexts.erase(it);
    return TRUE;
}

EXPORT BOOL WINAPI wglSwapBuffers(HDC dc)
{
    if (!current.id || dc != current.dc) return FALSE;
    std::lock_guard lock(context_lock);
    auto& context = contexts.at(current.id);
    const uint64_t hdc = reinterpret_cast<uintptr_t>(dc);
    auto packet = make_call(Op::PresentWindow, current.id, {static_cast<uint32_t>(hdc),
        static_cast<uint32_t>(hdc >> 32), context.width, context.height});
    if (!send(packet) && !present_legacy(dc, context)) return FALSE;
    RECT bounds{};
    if (!area(dc, bounds)) return FALSE;
    return (bounds.right == static_cast<LONG>(context.width) && bounds.bottom == static_cast<LONG>(context.height)) ||
           bind(context, current.id, bounds);
}

EXPORT PROC WINAPI wglGetProcAddress(LPCSTR name)
{
    if (!name || !current.id) return nullptr;
#define GL_FUNCTION(symbol, fn) {symbol, reinterpret_cast<PROC>(fn)}
    struct GlFunction { const char* name; PROC proc; };
    const GlFunction functions[] = {
        GL_FUNCTION("wglCreateContextAttribsARB", create_context_attributes),
        GL_FUNCTION("wglGetExtensionsStringARB", extension_string),
        GL_FUNCTION("glCreateShader", create_shader),
        GL_FUNCTION("glShaderSource", shader_source),
        GL_FUNCTION("glCompileShader", compile_shader),
        GL_FUNCTION("glGetShaderiv", get_shader_iv),
        GL_FUNCTION("glDeleteShader", delete_shader),
        GL_FUNCTION("glCreateProgram", create_program),
        GL_FUNCTION("glAttachShader", attach_shader),
        GL_FUNCTION("glDetachShader", detach_shader),
        GL_FUNCTION("glLinkProgram", link_program),
        GL_FUNCTION("glGetProgramiv", get_program_iv),
        GL_FUNCTION("glUseProgram", use_program),
        GL_FUNCTION("glIsProgram", is_program),
        GL_FUNCTION("glDeleteProgram", delete_program),
        GL_FUNCTION("glGenVertexArrays", gen_vertex_arrays),
        GL_FUNCTION("glBindVertexArray", bind_vertex_array),
        GL_FUNCTION("glDeleteVertexArrays", delete_vertex_arrays),
        GL_FUNCTION("glGenBuffers", gen_buffers),
        GL_FUNCTION("glBindBuffer", bind_buffer),
        GL_FUNCTION("glBufferData", buffer_data),
        GL_FUNCTION("glBufferSubData", buffer_sub_data),
        GL_FUNCTION("glDeleteBuffers", delete_buffers),
        GL_FUNCTION("glVertexAttribPointer", vertex_attrib_pointer),
        GL_FUNCTION("glEnableVertexAttribArray", enable_vertex_attrib_array),
        GL_FUNCTION("glDisableVertexAttribArray", disable_vertex_attrib_array),
        GL_FUNCTION("glVertexAttrib4f", vertex_attrib_4f),
        GL_FUNCTION("glVertexAttrib1fv", vertex_attrib_fv<1>),
        GL_FUNCTION("glVertexAttrib2fv", vertex_attrib_fv<2>),
        GL_FUNCTION("glVertexAttrib3fv", vertex_attrib_fv<3>),
        GL_FUNCTION("glVertexAttrib4fv", vertex_attrib_fv<4>),
        GL_FUNCTION("glGetAttribLocation", get_attrib_location),
        GL_FUNCTION("glBindAttribLocation", bind_attrib_location),
        GL_FUNCTION("glGetUniformLocation", get_uniform_location),
        GL_FUNCTION("glUniform1i", uniform_1i),
        GL_FUNCTION("glUniform1iv", (uniform_vector<Op::UniformInts, 1, GLint>)),
        GL_FUNCTION("glUniform2iv", (uniform_vector<Op::UniformInts, 2, GLint>)),
        GL_FUNCTION("glUniform3iv", (uniform_vector<Op::UniformInts, 3, GLint>)),
        GL_FUNCTION("glUniform4iv", (uniform_vector<Op::UniformInts, 4, GLint>)),
        GL_FUNCTION("glUniform1f", uniform_1f),
        GL_FUNCTION("glUniform2f", uniform_2f),
        GL_FUNCTION("glUniform3f", uniform_3f),
        GL_FUNCTION("glUniform4f", uniform_4f),
        GL_FUNCTION("glUniform1fv", uniform_fv<1>),
        GL_FUNCTION("glUniform2fv", uniform_fv<2>),
        GL_FUNCTION("glUniform3fv", uniform_fv<3>),
        GL_FUNCTION("glUniform4fv", uniform_fv<4>),
        GL_FUNCTION("glUniformMatrix4fv", uniform_matrix_4fv),
        GL_FUNCTION("glGetShaderInfoLog", get_shader_info_log),
        GL_FUNCTION("glGetProgramInfoLog", get_program_info_log),
        GL_FUNCTION("glCreateShaderObjectARB", create_shader),
        GL_FUNCTION("glCreateProgramObjectARB", create_program),
        GL_FUNCTION("glShaderSourceARB", shader_source),
        GL_FUNCTION("glCompileShaderARB", compile_shader),
        GL_FUNCTION("glAttachObjectARB", attach_shader),
        GL_FUNCTION("glDetachObjectARB", detach_shader),
        GL_FUNCTION("glLinkProgramARB", link_program),
        GL_FUNCTION("glUseProgramObjectARB", use_program),
        GL_FUNCTION("glDeleteObjectARB", delete_shader_object),
        GL_FUNCTION("glGetObjectParameterivARB", get_shader_object_parameter),
        GL_FUNCTION("glGetObjectParameterfvARB", get_shader_object_parameter_f),
        GL_FUNCTION("glGetInfoLogARB", get_shader_object_log),
        GL_FUNCTION("glGetHandleARB", get_shader_object_handle),
        GL_FUNCTION("glGetUniformLocationARB", get_uniform_location),
        GL_FUNCTION("glUniform1iARB", uniform_1i),
        GL_FUNCTION("glUniform1fARB", uniform_1f),
        GL_FUNCTION("glUniform2fARB", uniform_2f),
        GL_FUNCTION("glUniform3fARB", uniform_3f),
        GL_FUNCTION("glUniform4fARB", uniform_4f),
        GL_FUNCTION("glUniform1fvARB", uniform_fv<1>),
        GL_FUNCTION("glUniform2fvARB", uniform_fv<2>),
        GL_FUNCTION("glUniform3fvARB", uniform_fv<3>),
        GL_FUNCTION("glUniform4fvARB", uniform_fv<4>),
        GL_FUNCTION("glUniformMatrix4fvARB", uniform_matrix_4fv),
        GL_FUNCTION("glDrawElementsBaseVertex", draw_elements_base_vertex),
        GL_FUNCTION("glActiveTexture", active_texture),
        GL_FUNCTION("glBlendEquation", blend_equation),
        GL_FUNCTION("glBlendEquationSeparate", blend_equation_separate),
        GL_FUNCTION("glBlendFuncSeparate", blend_func_separate),
        GL_FUNCTION("glGetStringi", get_string_i),
        GL_FUNCTION("glGenFramebuffers", gen_framebuffers),
        GL_FUNCTION("glGenFramebuffersEXT", gen_framebuffers),
        GL_FUNCTION("glBindFramebuffer", bind_framebuffer),
        GL_FUNCTION("glBindFramebufferEXT", bind_framebuffer),
        GL_FUNCTION("glDeleteFramebuffers", delete_framebuffers),
        GL_FUNCTION("glDeleteFramebuffersEXT", delete_framebuffers),
        GL_FUNCTION("glIsFramebuffer", is_framebuffer),
        GL_FUNCTION("glIsFramebufferEXT", is_framebuffer),
        GL_FUNCTION("glCheckFramebufferStatus", check_framebuffer_status),
        GL_FUNCTION("glCheckFramebufferStatusEXT", check_framebuffer_status),
        GL_FUNCTION("glFramebufferTexture2D", framebuffer_texture_2d),
        GL_FUNCTION("glFramebufferTexture1DEXT", framebuffer_texture_1d),
        GL_FUNCTION("glFramebufferTexture2DEXT", framebuffer_texture_2d),
        GL_FUNCTION("glFramebufferTexture3DEXT", framebuffer_texture_3d),
        GL_FUNCTION("glFramebufferRenderbuffer", framebuffer_renderbuffer),
        GL_FUNCTION("glFramebufferRenderbufferEXT", framebuffer_renderbuffer),
        GL_FUNCTION("glGetFramebufferAttachmentParameteriv", get_framebuffer_attachment),
        GL_FUNCTION("glGetFramebufferAttachmentParameterivEXT", get_framebuffer_attachment),
        GL_FUNCTION("glBlitFramebuffer", blit_framebuffer),
        GL_FUNCTION("glGenRenderbuffers", gen_renderbuffers),
        GL_FUNCTION("glGenRenderbuffersEXT", gen_renderbuffers),
        GL_FUNCTION("glBindRenderbuffer", bind_renderbuffer),
        GL_FUNCTION("glBindRenderbufferEXT", bind_renderbuffer),
        GL_FUNCTION("glDeleteRenderbuffers", delete_renderbuffers),
        GL_FUNCTION("glDeleteRenderbuffersEXT", delete_renderbuffers),
        GL_FUNCTION("glIsRenderbuffer", is_renderbuffer),
        GL_FUNCTION("glIsRenderbufferEXT", is_renderbuffer),
        GL_FUNCTION("glRenderbufferStorage", renderbuffer_storage),
        GL_FUNCTION("glRenderbufferStorageEXT", renderbuffer_storage),
        GL_FUNCTION("glRenderbufferStorageMultisample", renderbuffer_storage_multisample),
        GL_FUNCTION("glGetRenderbufferParameteriv", get_renderbuffer_parameter),
        GL_FUNCTION("glGetRenderbufferParameterivEXT", get_renderbuffer_parameter),
        GL_FUNCTION("glGenerateMipmap", generate_mipmap),
        GL_FUNCTION("glGenerateMipmapEXT", generate_mipmap),
        GL_FUNCTION("glDrawBuffers", draw_buffers),
        GL_FUNCTION("glTexImage2DMultisample", tex_image_2d_multisample),
        GL_FUNCTION("glSampleMaski", sample_mask),
    };
    for (const auto& fn : functions) {
        if (std::strcmp(name, fn.name) == 0) return fn.proc;
    }
    if (current.state->features & kInstancing) {
        const GlFunction instanced_functions[] = {
            GL_FUNCTION("glDrawArraysInstanced", draw_arrays_instanced),
            GL_FUNCTION("glDrawArraysInstancedARB", draw_arrays_instanced),
            GL_FUNCTION("glDrawElementsInstanced", draw_elements_instanced),
            GL_FUNCTION("glDrawElementsInstancedARB", draw_elements_instanced),
            GL_FUNCTION("glDrawElementsInstancedBaseVertex", draw_elements_instanced_base_vertex),
            GL_FUNCTION("glVertexAttribDivisor", vertex_attrib_divisor),
            GL_FUNCTION("glVertexAttribDivisorARB", vertex_attrib_divisor),
            GL_FUNCTION("glGetVertexAttribiv", (get_vertex_attrib<VertexAttribValue::Int, GLint>)),
            GL_FUNCTION("glGetVertexAttribfv", (get_vertex_attrib<VertexAttribValue::Float, GLfloat>)),
            GL_FUNCTION("glGetVertexAttribdv", (get_vertex_attrib<VertexAttribValue::Double, GLdouble>)),
        };
        for (const auto& fn : instanced_functions) {
            if (std::strcmp(name, fn.name) == 0) return fn.proc;
        }
    }
    if (current.state->features & kSamplerObjects) {
        const GlFunction sampler_functions[] = {
            GL_FUNCTION("glGenSamplers", gen_samplers),
            GL_FUNCTION("glDeleteSamplers", delete_samplers),
            GL_FUNCTION("glIsSampler", is_sampler),
            GL_FUNCTION("glBindSampler", bind_sampler),
            GL_FUNCTION("glSamplerParameteri", (set_sampler_scalar<SamplerValue::Int, GLint>)),
            GL_FUNCTION("glSamplerParameterf", (set_sampler_scalar<SamplerValue::Float, GLfloat>)),
            GL_FUNCTION("glSamplerParameteriv", (set_sampler_parameter<SamplerValue::Int, GLint>)),
            GL_FUNCTION("glSamplerParameterfv", (set_sampler_parameter<SamplerValue::Float, GLfloat>)),
            GL_FUNCTION("glSamplerParameterIiv", (set_sampler_parameter<SamplerValue::SignedInteger, GLint>)),
            GL_FUNCTION("glSamplerParameterIuiv", (set_sampler_parameter<SamplerValue::UnsignedInteger, GLuint>)),
            GL_FUNCTION("glGetSamplerParameteriv", (get_sampler_parameter<SamplerValue::Int, GLint>)),
            GL_FUNCTION("glGetSamplerParameterfv", (get_sampler_parameter<SamplerValue::Float, GLfloat>)),
            GL_FUNCTION("glGetSamplerParameterIiv", (get_sampler_parameter<SamplerValue::SignedInteger, GLint>)),
            GL_FUNCTION("glGetSamplerParameterIuiv", (get_sampler_parameter<SamplerValue::UnsignedInteger, GLuint>)),
        };
        for (const auto& fn : sampler_functions) {
            if (std::strcmp(name, fn.name) == 0) return fn.proc;
        }
    }
    if (current.state->features & kTimerQueries) {
        const GlFunction query_functions[] = {
            GL_FUNCTION("glGenQueries", gen_queries),
            GL_FUNCTION("glDeleteQueries", delete_queries),
            GL_FUNCTION("glIsQuery", is_query),
            GL_FUNCTION("glBeginQuery", begin_query),
            GL_FUNCTION("glEndQuery", end_query),
            GL_FUNCTION("glQueryCounter", query_counter),
            GL_FUNCTION("glGetQueryiv", get_query),
            GL_FUNCTION("glGetQueryObjectiv", (get_query_object<QueryValue::Int, GLint>)),
            GL_FUNCTION("glGetQueryObjectuiv", (get_query_object<QueryValue::UnsignedInt, GLuint>)),
            GL_FUNCTION("glGetQueryObjecti64v", (get_query_object<QueryValue::Int64, GLint64>)),
            GL_FUNCTION("glGetQueryObjectui64v", (get_query_object<QueryValue::UnsignedInt64, GLuint64>)),
            GL_FUNCTION("glGetInteger64v", get_integer64),
        };
        for (const auto& fn : query_functions) {
            if (std::strcmp(name, fn.name) == 0) return fn.proc;
        }
    }
    if ((current.state->features & kAdvancedBlend) && std::strcmp(name, "glBlendBarrierKHR") == 0)
        return reinterpret_cast<PROC>(blend_barrier);
    if (current.state->features & kDualBlend) {
        const GlFunction dual_functions[] = {
            GL_FUNCTION("glBlendColor", blend_color),
            GL_FUNCTION("glBindFragDataLocation", bind_frag_data_location),
            GL_FUNCTION("glBindFragDataLocationIndexed", bind_frag_data_location_indexed),
            GL_FUNCTION("glGetFragDataLocation", get_frag_data_location),
            GL_FUNCTION("glGetFragDataIndex", get_frag_data_index),
        };
        for (const auto& fn : dual_functions)
            if (std::strcmp(name, fn.name) == 0) return fn.proc;
    }
#undef GL_FUNCTION
    return nullptr;
}

EXPORT const GLubyte* APIENTRY glGetString(GLenum name)
{
    if (name == GL_EXTENSIONS && current.state && !current.state->core) {
        static const auto names = [] {
            std::string base;
            for (const char* name : kCompatibilityExtensions) {
                if (!base.empty()) base.push_back(' ');
                base += name;
            }
            std::array<std::string, kOptionalFeatures + 1> values;
            for (uint32_t features = 0; features < values.size(); ++features) {
                auto& text = values[features];
                text = base;
                for (const auto& ext : kOptionalExtensions) {
                    if (features & ext.feature) {
                        text.push_back(' ');
                        text += ext.name;
                    }
                }
            }
            return values;
        }();
        return reinterpret_cast<const GLubyte*>(names[current.state->features & kOptionalFeatures].c_str());
    }
    unsigned index;
    switch (name) {
    case GL_VENDOR: index = 0; break;
    case GL_RENDERER: index = 1; break;
    case GL_VERSION: index = 2; break;
    case GL_SHADING_LANGUAGE_VERSION: index = 3; break;
    case GL_EXTENSIONS: index = 4; break;
    default:
        if (current.id) bridge_error = GL_INVALID_ENUM;
        return nullptr;
    }
    thread_local std::array<std::array<GLubyte, 256>, 5> strings;
    auto& value = strings[index];
    return gl_call(Op::GetString, {name}, nullptr, 0, value.data(), value.size()) ? value.data() : nullptr;
}

EXPORT GLenum APIENTRY glGetError()
{
    const auto saved = bridge_error;
    bridge_error = GL_NO_ERROR;
    return saved ? saved : gl_call(Op::GetError);
}

EXPORT void APIENTRY glBegin(GLenum mode)
{
    if (current.state && !current.state->core && mode <= GL_POLYGON) current.state->immediate = true;
    submit(Scalar::Begin, mode);
}

EXPORT void APIENTRY glEnd()
{
    submit(Scalar::End);
    if (current.state) current.state->immediate = false;
    flush_commands();
}

EXPORT GLboolean APIENTRY glIsList(GLuint list)
{
    const auto command = GL11Command::pack(Scalar::IsList, list);
    return gl_call(Op::GL11Commands, {}, &command, sizeof(command));
}

EXPORT GLboolean APIENTRY glIsTexture(GLuint texture)
{
    const auto command = GL11Command::pack(Scalar::IsTexture, texture);
    return gl_call(Op::GL11Commands, {}, &command, sizeof(command));
}

#define GL11_CUSTOM(name)
#define GL11_SCALAR(name, params, ...) \
    EXPORT void APIENTRY gl##name params { submit(Scalar::name __VA_OPT__(,) __VA_ARGS__); }
#define GL11_ARGS_1(t) (t x), x
#define GL11_ARGS_2(t) (t x, t y), x, y
#define GL11_ARGS_3(t) (t x, t y, t z), x, y, z
#define GL11_ARGS_4(t) (t x, t y, t z, t w), x, y, z, w
#define GL11_EXPAND(...) GL11_SCALAR(__VA_ARGS__)
#define GL11_VECTOR(count, name, type) \
    GL11_EXPAND(name, GL11_ARGS_##count(type)) \
    EXPORT void APIENTRY gl##name##v(const type* values) \
    { submit_vector(Scalar::name, values, std::make_index_sequence<count>{}); }
#define GL11_RECT(name, type) \
    GL11_EXPAND(name, GL11_ARGS_4(type)) \
    EXPORT void APIENTRY gl##name##v(const type* a, const type* b) \
    { \
        if (!a || !b) { bridge_error = GL_INVALID_VALUE; return; } \
        submit(Scalar::name, a[0], a[1], b[0], b[1]); \
    }
#include "gl11_commands.inc"
#undef GL11_EXPAND
#undef GL11_ARGS_1
#undef GL11_ARGS_2
#undef GL11_ARGS_3
#undef GL11_ARGS_4

EXPORT void APIENTRY glTexEnvf(GLenum target, GLenum name, GLfloat value)
{
    gl_call(Op::TexEnvf, {target, name, std::bit_cast<uint32_t>(value)});
}

EXPORT void APIENTRY glTexEnvi(GLenum target, GLenum name, GLint value)
{
    gl_call(Op::TexEnvi, {target, name, static_cast<uint32_t>(value)});
}

#define GL11_IN0(fn, type, n) \
    EXPORT void APIENTRY gl##fn(const type* values) \
    { set_vector(Vector::fn, 0, 0, values, n); }
#define GL11_IN1(fn, type, n) \
    EXPORT void APIENTRY gl##fn(GLenum pname, const type* values) \
    { set_vector(Vector::fn, 0, pname, values, n); }
#define GL11_IN2(fn, type, n) \
    EXPORT void APIENTRY gl##fn(GLenum target, GLenum pname, const type* values) \
    { set_vector(Vector::fn, target, pname, values, n); }
#define GL11_OUT1(fn, type, n) \
    EXPORT void APIENTRY gl##fn(GLenum pname, type* values) \
    { get_vector(Vector::fn, 0, pname, 0, values, n); }
#define GL11_OUT2(fn, type, n) \
    EXPORT void APIENTRY gl##fn(GLenum target, GLenum pname, type* values) \
    { get_vector(Vector::fn, target, pname, 0, values, n); }
#define GL11_OUT3(fn, type, n) \
    EXPORT void APIENTRY gl##fn(GLenum target, GLint level, GLenum pname, type* values) \
    { get_vector(Vector::fn, target, pname, level, values, n); }
#include "gl11_vectors.inc"

EXPORT void APIENTRY glPushAttrib(GLbitfield groups) { gl_call(Op::PushAttrib, {groups}); }
EXPORT void APIENTRY glPopAttrib() { gl_call(Op::PopAttrib); }

EXPORT void APIENTRY glLineWidth(GLfloat width) { gl_call(Op::LineWidth, {std::bit_cast<uint32_t>(width)}); }
EXPORT void APIENTRY glPointSize(GLfloat size) { gl_call(Op::PointSize, {std::bit_cast<uint32_t>(size)}); }

EXPORT void APIENTRY glShadeModel(GLenum mode) { gl_call(Op::ShadeModel, {mode}); }
EXPORT void APIENTRY glMatrixMode(GLenum mode) { gl_call(Op::MatrixMode, {mode}); }
EXPORT void APIENTRY glLoadIdentity() { gl_call(Op::LoadIdentity); }
EXPORT void APIENTRY glPushMatrix() { gl_call(Op::PushMatrix); }
EXPORT void APIENTRY glPopMatrix() { gl_call(Op::PopMatrix); }

EXPORT void APIENTRY glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    gl_call(Op::Translatef, {std::bit_cast<uint32_t>(x), std::bit_cast<uint32_t>(y), std::bit_cast<uint32_t>(z)});
}

EXPORT void APIENTRY glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    gl_call(Op::Rotatef, {std::bit_cast<uint32_t>(angle), std::bit_cast<uint32_t>(x),
                         std::bit_cast<uint32_t>(y), std::bit_cast<uint32_t>(z)});
}

EXPORT void APIENTRY glFrustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
                               GLdouble near_plane, GLdouble far_plane)
{
    const GLdouble planes[] = {left, right, bottom, top, near_plane, far_plane};
    gl_call(Op::Projection, {1}, planes, sizeof(planes));
}

EXPORT void APIENTRY glOrtho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
                             GLdouble near_plane, GLdouble far_plane)
{
    const GLdouble planes[] = {left, right, bottom, top, near_plane, far_plane};
    gl_call(Op::Projection, {0}, planes, sizeof(planes));
}

EXPORT GLuint APIENTRY glGenLists(GLsizei count) { return gl_call(Op::GenLists, {static_cast<uint32_t>(count)}); }
EXPORT void APIENTRY glNewList(GLuint list, GLenum mode) { gl_call(Op::NewList, {list, mode}); }
EXPORT void APIENTRY glEndList() { gl_call(Op::EndList); }
EXPORT void APIENTRY glCallList(GLuint list) { gl_call(Op::CallList, {list}); }
EXPORT void APIENTRY glDeleteLists(GLuint list, GLsizei count)
{
    gl_call(Op::DeleteLists, {list, static_cast<uint32_t>(count)});
}

EXPORT void APIENTRY glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (width >= 0 && height >= 0 && !sync_drawable_size()) return;
    gl_call(Op::Viewport, {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                           static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

EXPORT void APIENTRY glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    gl_call(Op::ClearColor, {std::bit_cast<uint32_t>(r), std::bit_cast<uint32_t>(g),
                            std::bit_cast<uint32_t>(b), std::bit_cast<uint32_t>(a)});
}

EXPORT void APIENTRY glClear(GLbitfield mask)
{
    if (sync_drawable_size()) gl_call(Op::Clear, {mask});
}
EXPORT void APIENTRY glClearDepth(GLclampd value)
{
    const auto bits = std::bit_cast<uint64_t>(value);
    gl_call(Op::ClearDepth, {static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32)});
}
EXPORT void APIENTRY glDepthFunc(GLenum func) { gl_call(Op::DepthFunc, {func}); }
EXPORT void APIENTRY glDepthMask(GLboolean enabled) { gl_call(Op::DepthMask, {enabled}); }
EXPORT void APIENTRY glCullFace(GLenum mode) { gl_call(Op::CullFace, {mode}); }
EXPORT void APIENTRY glFrontFace(GLenum mode) { gl_call(Op::FrontFace, {mode}); }
EXPORT void APIENTRY glClearStencil(GLint value) { gl_call(Op::ClearStencil, {static_cast<uint32_t>(value)}); }
EXPORT void APIENTRY glStencilFunc(GLenum func, GLint ref, GLuint mask)
{
    gl_call(Op::StencilFunc, {func, static_cast<uint32_t>(ref), mask});
}
EXPORT void APIENTRY glStencilMask(GLuint mask) { gl_call(Op::StencilMask, {mask}); }
EXPORT void APIENTRY glStencilOp(GLenum fail, GLenum depth_fail, GLenum pass)
{
    gl_call(Op::StencilOp, {fail, depth_fail, pass});
}
EXPORT void APIENTRY glDrawBuffer(GLenum buffer) { gl_call(Op::DrawBuffer, {buffer}); }
EXPORT void APIENTRY glReadBuffer(GLenum buffer) { gl_call(Op::ReadBuffer, {buffer}); }
EXPORT void APIENTRY glFinish() { gl_call(Op::Finish); }

EXPORT void APIENTRY glGetIntegerv(GLenum name, GLint* values) { get_state(Op::GetIntegerv, name, values); }
EXPORT void APIENTRY glGetFloatv(GLenum name, GLfloat* values) { get_state(Op::GetFloatv, name, values); }
EXPORT void APIENTRY glGetDoublev(GLenum name, GLdouble* values) { get_state(Op::GetDoublev, name, values); }
EXPORT void APIENTRY glGetBooleanv(GLenum name, GLboolean* values) { get_state(Op::GetBooleanv, name, values); }

EXPORT void APIENTRY glGetPointerv(GLenum name, void** value)
{
    if (!current.state) return;
    const auto array = client_array(name);
    if (array == ClientArray::Count || name < GL_VERTEX_ARRAY_POINTER) {
        bridge_error = GL_INVALID_ENUM;
        return;
    }
    if (current.state->vertex_array) {
        bridge_error = GL_INVALID_OPERATION;
        return;
    }
    *value = const_cast<void*>(current.state->client_arrays[static_cast<size_t>(array)].pointer);
}

EXPORT void APIENTRY glEnableClientState(GLenum name) { set_client_enabled(name, true); }
EXPORT void APIENTRY glDisableClientState(GLenum name) { set_client_enabled(name, false); }

EXPORT void APIENTRY glVertexPointer(GLint components, GLenum type, GLsizei stride, const void* data)
{
    set_client_array(ClientArray::Vertex, components, type, stride, data);
}

EXPORT void APIENTRY glColorPointer(GLint components, GLenum type, GLsizei stride, const void* data)
{
    set_client_array(ClientArray::Color, components, type, stride, data);
}

EXPORT void APIENTRY glNormalPointer(GLenum type, GLsizei stride, const void* data)
{
    set_client_array(ClientArray::Normal, 3, type, stride, data);
}

EXPORT void APIENTRY glTexCoordPointer(GLint components, GLenum type, GLsizei stride, const void* data)
{
    set_client_array(ClientArray::TexCoord, components, type, stride, data);
}

EXPORT void APIENTRY glEnable(GLenum cap) { gl_call(Op::Enable, {cap}); }
EXPORT void APIENTRY glDisable(GLenum cap) { gl_call(Op::Disable, {cap}); }
EXPORT GLboolean APIENTRY glIsEnabled(GLenum cap)
{
    const auto array = client_array(cap);
    if (current.state && !current.state->core && !current.state->vertex_array &&
        cap < GL_VERTEX_ARRAY_POINTER && array != ClientArray::Count)
        return current.state->client_arrays[static_cast<size_t>(array)].enabled;
    return gl_call(Op::IsEnabled, {cap});
}

EXPORT void APIENTRY glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    gl_call(Op::Scissor, {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                         static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

EXPORT void APIENTRY glPolygonMode(GLenum face, GLenum mode) { gl_call(Op::PolygonMode, {face, mode}); }

EXPORT void APIENTRY glBlendFunc(GLenum src, GLenum dst) { blend_func_separate(src, dst, src, dst); }
EXPORT void APIENTRY glColorMask(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha)
{
    gl_call(Op::ColorMask, {red, green, blue, alpha});
}

EXPORT void APIENTRY glGenTextures(GLsizei count, GLuint* names) { create_names(Op::GenTextures, count, names); }
EXPORT void APIENTRY glDeleteTextures(GLsizei count, const GLuint* names) { delete_names(Op::DeleteTextures, count, names); }
EXPORT void APIENTRY glBindTexture(GLenum target, GLuint name) { gl_call(Op::BindTexture, {target, name}); }

EXPORT void APIENTRY glTexParameteri(GLenum target, GLenum name, GLint value)
{
    gl_call(Op::TexParameteri, {target, name, static_cast<uint32_t>(value)});
}

EXPORT void APIENTRY glPixelStorei(GLenum name, GLint value)
{
    gl_call(Op::PixelStorei, {name, static_cast<uint32_t>(value)});
}

EXPORT void APIENTRY glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height,
                                  GLint border, GLenum format, GLenum type, const void* pixels)
{
    uint32_t bytes = 0;
    if (!texture_bytes(width, height, format, type, pixels, bytes)) return;
    gl_call(Op::TexImage2D, {target, static_cast<uint32_t>(level), static_cast<uint32_t>(internal),
        static_cast<uint32_t>(width), static_cast<uint32_t>(height), static_cast<uint32_t>(border), format, type},
        pixels, bytes);
}

EXPORT void APIENTRY glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height,
                                     GLenum format, GLenum type, const void* pixels)
{
    uint32_t bytes = 0;
    if (!texture_bytes(width, height, format, type, pixels, bytes)) return;
    gl_call(Op::TexSubImage2D, {target, static_cast<uint32_t>(level), static_cast<uint32_t>(x), static_cast<uint32_t>(y),
        static_cast<uint32_t>(width), static_cast<uint32_t>(height), format, type}, pixels, bytes);
}

EXPORT void APIENTRY glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices)
{
    draw_elements_base_vertex(mode, count, type, indices, 0);
}

EXPORT void APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (!draw_client_arrays(mode, first, count))
        gl_call(Op::DrawArrays, {mode, static_cast<uint32_t>(first), static_cast<uint32_t>(count)});
}

EXPORT void APIENTRY glDrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels)
{
    uint32_t bytes = 0;
    if (!texture_bytes(width, height, format, type, pixels, bytes)) return;
    gl_call(Op::DrawPixels, {static_cast<uint32_t>(width), static_cast<uint32_t>(height), format, type}, pixels, bytes);
}

EXPORT void APIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid* pixels)
{
    if (!current.state) return;
    GLint row_length = 0, alignment = 4;
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    uint32_t bytes = 0;
    if (!pixel_span(width, height, 4, row_length, alignment, bytes)) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(Op::ReadPixels, {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                            static_cast<uint32_t>(width), static_cast<uint32_t>(height), format, type},
            nullptr, 0, pixels, bytes);
}
