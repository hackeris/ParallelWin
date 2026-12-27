#define WIN32_LEAN_AND_MEAN
#define WINGDIAPI
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include "opengl_bridge.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define EXPORT extern "C" __declspec(dllexport)

namespace {
using namespace pntgl;

struct KmtEscape {
    UINT adapter, device, type, flags;
    void* data;
    UINT size, context;
};

bool send(pntgl::Escape& packet)
{
    using EscapeFn = LONG(WINAPI*)(const KmtEscape*);
    static const auto escape = reinterpret_cast<EscapeFn>(GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTEscape"));
    const KmtEscape request{0, 0, 0, 0, &packet, sizeof(packet), 0};
    return escape && escape(&request) >= 0 && packet.reply.ok;
}

struct Context {
    DWORD owner = 0;
    uint32_t width = 0, height = 0;
};
std::mutex context_lock;
std::unordered_map<uint32_t, Context> contexts;

struct Binding {
    uint32_t id = 0;
    HDC dc = nullptr;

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

uint32_t gl_call(Op op, std::initializer_list<uint32_t> args = {}, const void* input = nullptr,
                 uint32_t input_size = 0, void* output = nullptr, uint32_t output_capacity = 0)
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
    return output ? packet.reply.output_size : packet.reply.value;
}

HGLRC create_context(HDC dc, HGLRC share, uint32_t major, uint32_t minor, bool core)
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
    auto packet = make_call(Op::Create, parent, {major, minor, core});
    if (!send(packet) || !packet.reply.value) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return nullptr;
    }
    contexts.emplace(packet.reply.value, Context{});
    return handle_of(packet.reply.value);
}

HGLRC WINAPI create_context_attributes(HDC dc, HGLRC share, const int* attrs)
{
    uint32_t major = 1, minor = 0;
    bool core = false;
    for (unsigned i = 0; attrs && attrs[i]; i += 2) {
        if (i == 32) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        const int value = attrs[i + 1];
        switch (attrs[i]) {
        case WGL_CONTEXT_MAJOR_VERSION_ARB: major = value; break;
        case WGL_CONTEXT_MINOR_VERSION_ARB: minor = value; break;
        case WGL_CONTEXT_PROFILE_MASK_ARB:
            if (value == WGL_CONTEXT_CORE_PROFILE_BIT_ARB || value == WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB) {
                core = value == WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
                break;
            }
            SetLastError(ERROR_INVALID_PROFILE_ARB);
            return nullptr;
        case WGL_CONTEXT_FLAGS_ARB:
            if (value == 0) break;
            [[fallthrough]];
        default:
            SetLastError(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
    }
    if (!major || major > 4 || minor > 9) {
        SetLastError(ERROR_INVALID_VERSION_ARB);
        return nullptr;
    }
    return create_context(dc, share, major, minor, core);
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
    return true;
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
void APIENTRY link_program(GLuint program) { gl_call(Op::LinkProgram, {program}); }
void APIENTRY get_program_iv(GLuint program, GLenum name, GLint* value) { *value = gl_call(Op::GetProgramiv, {program, name}); }
void APIENTRY use_program(GLuint program) { gl_call(Op::UseProgram, {program}); }
void APIENTRY delete_program(GLuint program) { gl_call(Op::DeleteProgram, {program}); }
void APIENTRY gen_vertex_arrays(GLsizei count, GLuint* names) { create_names(Op::GenVertexArrays, count, names); }
void APIENTRY bind_vertex_array(GLuint name) { gl_call(Op::BindVertexArray, {name}); }
void APIENTRY delete_vertex_arrays(GLsizei count, const GLuint* names) { delete_names(Op::DeleteVertexArrays, count, names); }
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

void APIENTRY vertex_attrib_pointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer)
{
    const auto offset = reinterpret_cast<uintptr_t>(pointer);
    gl_call(Op::VertexAttribPointer, {index, static_cast<uint32_t>(size), type, normalized, static_cast<uint32_t>(stride),
                                    static_cast<uint32_t>(offset), static_cast<uint32_t>(offset >> 32)});
}

void APIENTRY enable_vertex_attrib_array(GLuint index) { gl_call(Op::EnableVertexAttribArray, {index}); }

GLint APIENTRY get_attrib_location(GLuint program, const GLchar* name)
{
    const auto size = std::strlen(name) + 1;
    if (size > kTransferBytes) return -1;
    return gl_call(Op::GetAttribLocation, {program}, name, static_cast<uint32_t>(size));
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

EXPORT BOOL WINAPI wglMakeCurrent(HDC dc, HGLRC handle)
{
    std::lock_guard lock(context_lock);
    const auto id = id_of(handle);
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
    }
    if (current.id && current.id != id) contexts.at(current.id).owner = 0;
    current.id = id;
    current.dc = id ? dc : nullptr;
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
    }
    contexts.erase(it);
    return TRUE;
}

EXPORT BOOL WINAPI wglSwapBuffers(HDC dc)
{
    if (!current.id || dc != current.dc) return FALSE;
    std::lock_guard lock(context_lock);
    auto& context = contexts.at(current.id);
    thread_local std::vector<uint32_t> frame;
    frame.resize(context.width * context.height);
    const uint32_t size = static_cast<uint32_t>(frame.size() * sizeof(uint32_t));
    if (gl_call(Op::Present, {}, nullptr, 0, frame.data(), size) != size) return FALSE;
    RECT bounds{};
    if (!area(dc, bounds)) return FALSE;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = context.width;
    bitmap.bmiHeader.biHeight = context.height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    if (StretchDIBits(dc, 0, 0, bounds.right, bounds.bottom, 0, 0, context.width, context.height,
                     frame.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY) <= 0) return FALSE;
    return (bounds.right == static_cast<LONG>(context.width) && bounds.bottom == static_cast<LONG>(context.height)) ||
           bind(context, current.id, bounds);
}

EXPORT PROC WINAPI wglGetProcAddress(LPCSTR name)
{
    if (!name || !current.id) return nullptr;
#define GL_FUNCTION(symbol, fn) {symbol, reinterpret_cast<PROC>(fn)}
    const struct { const char* name; PROC proc; } functions[] = {
        GL_FUNCTION("wglCreateContextAttribsARB", create_context_attributes),
        GL_FUNCTION("wglGetExtensionsStringARB", extension_string),
        GL_FUNCTION("glCreateShader", create_shader),
        GL_FUNCTION("glShaderSource", shader_source),
        GL_FUNCTION("glCompileShader", compile_shader),
        GL_FUNCTION("glGetShaderiv", get_shader_iv),
        GL_FUNCTION("glDeleteShader", delete_shader),
        GL_FUNCTION("glCreateProgram", create_program),
        GL_FUNCTION("glAttachShader", attach_shader),
        GL_FUNCTION("glLinkProgram", link_program),
        GL_FUNCTION("glGetProgramiv", get_program_iv),
        GL_FUNCTION("glUseProgram", use_program),
        GL_FUNCTION("glDeleteProgram", delete_program),
        GL_FUNCTION("glGenVertexArrays", gen_vertex_arrays),
        GL_FUNCTION("glBindVertexArray", bind_vertex_array),
        GL_FUNCTION("glDeleteVertexArrays", delete_vertex_arrays),
        GL_FUNCTION("glGenBuffers", gen_buffers),
        GL_FUNCTION("glBindBuffer", bind_buffer),
        GL_FUNCTION("glBufferData", buffer_data),
        GL_FUNCTION("glDeleteBuffers", delete_buffers),
        GL_FUNCTION("glVertexAttribPointer", vertex_attrib_pointer),
        GL_FUNCTION("glEnableVertexAttribArray", enable_vertex_attrib_array),
        GL_FUNCTION("glGetAttribLocation", get_attrib_location),
    };
#undef GL_FUNCTION
    for (const auto& fn : functions) {
        if (std::strcmp(name, fn.name) == 0) return fn.proc;
    }
    return nullptr;
}

EXPORT const GLubyte* APIENTRY glGetString(GLenum name)
{
    unsigned index;
    switch (name) {
    case GL_VENDOR: index = 0; break;
    case GL_RENDERER: index = 1; break;
    case GL_VERSION: index = 2; break;
    case GL_SHADING_LANGUAGE_VERSION: index = 3; break;
    default:
        if (current.id) bridge_error = GL_INVALID_ENUM;
        return nullptr;
    }
    thread_local std::array<std::array<GLubyte, 256>, 4> strings;
    auto& value = strings[index];
    return gl_call(Op::GetString, {name}, nullptr, 0, value.data(), value.size()) ? value.data() : nullptr;
}

EXPORT GLenum APIENTRY glGetError()
{
    const auto saved = bridge_error;
    bridge_error = GL_NO_ERROR;
    return saved ? saved : gl_call(Op::GetError);
}

EXPORT void APIENTRY glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    gl_call(Op::Viewport, {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                           static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

EXPORT void APIENTRY glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    gl_call(Op::ClearColor, {std::bit_cast<uint32_t>(r), std::bit_cast<uint32_t>(g),
                            std::bit_cast<uint32_t>(b), std::bit_cast<uint32_t>(a)});
}

EXPORT void APIENTRY glClear(GLbitfield mask) { gl_call(Op::Clear, {mask}); }
EXPORT void APIENTRY glFinish() { gl_call(Op::Finish); }

EXPORT void APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    gl_call(Op::DrawArrays, {mode, static_cast<uint32_t>(first), static_cast<uint32_t>(count)});
}

EXPORT void APIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid* pixels)
{
    if (width < 0 || height < 0 || width > kMaxSide || height > kMaxSide) {
        bridge_error = GL_INVALID_VALUE;
        return;
    }
    gl_call(Op::ReadPixels, {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                            static_cast<uint32_t>(width), static_cast<uint32_t>(height), format, type},
            nullptr, 0, pixels, width * height * 4);
}
