#include "opengl_renderer.hpp"

#include "opengl_bridge.hpp"
#include "opengl_egl.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/glcorearb.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <bit>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace {
using namespace pntgl;
using hondows::gl::Egl;

struct OpenGL {
    const Egl& egl;
#define GL_ENTRY(name) decltype(&gl##name) name = reinterpret_cast<decltype(name)>(egl.get_proc("gl" #name))
    GL_ENTRY(GetString);
    GL_ENTRY(GetError);
    GL_ENTRY(GetIntegerv);
    GL_ENTRY(Viewport);
    GL_ENTRY(ClearColor);
    GL_ENTRY(Clear);
    GL_ENTRY(DrawArrays);
    GL_ENTRY(ReadPixels);
    GL_ENTRY(CreateShader);
    GL_ENTRY(ShaderSource);
    GL_ENTRY(CompileShader);
    GL_ENTRY(GetShaderiv);
    GL_ENTRY(DeleteShader);
    GL_ENTRY(CreateProgram);
    GL_ENTRY(AttachShader);
    GL_ENTRY(LinkProgram);
    GL_ENTRY(GetProgramiv);
    GL_ENTRY(UseProgram);
    GL_ENTRY(DeleteProgram);
    GL_ENTRY(GenVertexArrays);
    GL_ENTRY(BindVertexArray);
    GL_ENTRY(DeleteVertexArrays);
    GL_ENTRY(GenBuffers);
    GL_ENTRY(BindBuffer);
    GL_ENTRY(BufferData);
    GL_ENTRY(DeleteBuffers);
    GL_ENTRY(VertexAttribPointer);
    GL_ENTRY(EnableVertexAttribArray);
    GL_ENTRY(GetAttribLocation);
    GL_ENTRY(Finish);
#undef GL_ENTRY
};

struct Context {
    EGLContext egl = EGL_NO_CONTEXT;
    EGLSurface pbuffer = EGL_NO_SURFACE;
    uint32_t width = 0, height = 0;
};

class Renderer {
public:
    Renderer(const Egl& egl, void* transfer) : egl_(egl), gl_{egl}, transfer_(transfer) {}

    ~Renderer()
    {
        if (display_ == EGL_NO_DISPLAY) return;
        egl_.make_current(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        for (auto& entry : contexts_) destroy(entry.second);
        egl_.terminate(display_);
    }

    bool open()
    {
        display_ = egl_.get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
        const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                               EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                               EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE};
        EGLint count = 0;
        return display_ != EGL_NO_DISPLAY && egl_.initialize(display_, nullptr, nullptr) &&
            egl_.bind_api(EGL_OPENGL_API) && egl_.choose_config(display_, attrs, &config_, 1, &count) && count &&
            gl_.GetString && gl_.GetError && gl_.GetIntegerv && gl_.Viewport && gl_.ClearColor && gl_.Clear &&
            gl_.DrawArrays && gl_.ReadPixels && gl_.CreateShader && gl_.ShaderSource && gl_.CompileShader &&
            gl_.GetShaderiv && gl_.DeleteShader && gl_.CreateProgram && gl_.AttachShader && gl_.LinkProgram &&
            gl_.GetProgramiv && gl_.UseProgram && gl_.DeleteProgram && gl_.GenVertexArrays && gl_.BindVertexArray &&
            gl_.DeleteVertexArrays && gl_.GenBuffers && gl_.BindBuffer && gl_.BufferData && gl_.DeleteBuffers &&
            gl_.VertexAttribPointer && gl_.EnableVertexAttribArray && gl_.GetAttribLocation && gl_.Finish;
    }

    Reply call(const Request& request)
    {
        const auto& a = request.args;
        if (request.input_size > kTransferBytes || request.output_capacity > kTransferBytes) return {};
        if (request.op == Op::Create) return create(a[0], a[1], a[2] != 0, request.context);

        auto found = contexts_.find(request.context);
        if (found == contexts_.end()) return {};
        auto& context = found->second;
        if (request.op == Op::Destroy) {
            destroy(context);
            contexts_.erase(found);
            return {1, 0, 0};
        }
        if (request.op == Op::Bind) return {bind(context, a[0], a[1]), 0, 0};
        if (!select(context)) return {};

        auto* names = static_cast<GLuint*>(transfer_);
        auto* text = static_cast<char*>(transfer_);
        switch (request.op) {
        case Op::GetString: {
            const auto* value = reinterpret_cast<const char*>(gl_.GetString(a[0]));
            if (!value || a[0] == GL_EXTENSIONS) return {};
            const auto length = std::strlen(value) + 1;
            if (length > request.output_capacity) return {};
            std::memcpy(transfer_, value, length);
            return {1, 0, static_cast<uint32_t>(length)};
        }
        case Op::GetError: return {1, gl_.GetError(), 0};
        case Op::Viewport: gl_.Viewport(a[0], a[1], a[2], a[3]); break;
        case Op::ClearColor:
            gl_.ClearColor(std::bit_cast<float>(a[0]), std::bit_cast<float>(a[1]),
                           std::bit_cast<float>(a[2]), std::bit_cast<float>(a[3]));
            break;
        case Op::Clear: gl_.Clear(a[0]); break;
        case Op::DrawArrays: gl_.DrawArrays(a[0], a[1], a[2]); break;
        case Op::ReadPixels:
            if ((a[4] != GL_RGBA && a[4] != GL_BGRA) || a[5] != GL_UNSIGNED_BYTE) return {};
            return read_pixels(request, a[0], a[1], a[2], a[3], a[4]);
        case Op::Present:
            return read_pixels(request, 0, 0, context.width, context.height, GL_BGRA);
        case Op::CreateShader: return {1, gl_.CreateShader(a[0]), 0};
        case Op::ShaderSource: {
            const GLint size = request.input_size;
            const char* source = text;
            gl_.ShaderSource(a[0], 1, &source, &size);
            break;
        }
        case Op::CompileShader: gl_.CompileShader(a[0]); break;
        case Op::GetShaderiv: {
            GLint value = 0;
            gl_.GetShaderiv(a[0], a[1], &value);
            return {1, static_cast<uint32_t>(value), 0};
        }
        case Op::DeleteShader: gl_.DeleteShader(a[0]); break;
        case Op::CreateProgram: return {1, gl_.CreateProgram(), 0};
        case Op::AttachShader: gl_.AttachShader(a[0], a[1]); break;
        case Op::LinkProgram: gl_.LinkProgram(a[0]); break;
        case Op::GetProgramiv: {
            if (a[1] == GL_COMPUTE_WORK_GROUP_SIZE) return {};
            GLint value = 0;
            gl_.GetProgramiv(a[0], a[1], &value);
            return {1, static_cast<uint32_t>(value), 0};
        }
        case Op::UseProgram: gl_.UseProgram(a[0]); break;
        case Op::DeleteProgram: gl_.DeleteProgram(a[0]); break;
        case Op::GenVertexArrays:
        case Op::GenBuffers:
            if (a[0] > request.output_capacity / sizeof(GLuint)) return {};
            std::memset(names, 0, a[0] * sizeof(GLuint));
            if (request.op == Op::GenVertexArrays) gl_.GenVertexArrays(a[0], names);
            else gl_.GenBuffers(a[0], names);
            return {1, 0, static_cast<uint32_t>(a[0] * sizeof(GLuint))};
        case Op::BindVertexArray: gl_.BindVertexArray(a[0]); break;
        case Op::DeleteVertexArrays:
        case Op::DeleteBuffers:
            if (a[0] > request.input_size / sizeof(GLuint)) return {};
            if (request.op == Op::DeleteVertexArrays) gl_.DeleteVertexArrays(a[0], names);
            else gl_.DeleteBuffers(a[0], names);
            break;
        case Op::BindBuffer:
            if (a[0] != GL_ARRAY_BUFFER && a[0] != GL_ELEMENT_ARRAY_BUFFER) return {};
            gl_.BindBuffer(a[0], a[1]);
            break;
        case Op::BufferData:
            if (a[1] > kTransferBytes || (request.input_size != 0 && request.input_size != a[1])) return {};
            gl_.BufferData(a[0], a[1], request.input_size ? transfer_ : nullptr, a[2]);
            break;
        case Op::VertexAttribPointer: {
            GLint buffer = 0;
            gl_.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
            if (!buffer) return {};
            const uint64_t offset = (uint64_t(a[6]) << 32) | a[5];
            gl_.VertexAttribPointer(a[0], a[1], a[2], a[3] != 0, a[4], reinterpret_cast<const void*>(offset));
            break;
        }
        case Op::EnableVertexAttribArray: gl_.EnableVertexAttribArray(a[0]); break;
        case Op::GetAttribLocation:
            if (!request.input_size || text[request.input_size - 1] != '\0') return {};
            return {1, static_cast<uint32_t>(gl_.GetAttribLocation(a[0], text)), 0};
        case Op::Finish: gl_.Finish(); break;
        default: return {};
        }
        return {1, 0, 0};
    }

private:
    Reply create(uint32_t major, uint32_t minor, bool core, uint32_t share_id)
    {
        EGLContext share = EGL_NO_CONTEXT;
        if (share_id) {
            const auto other = contexts_.find(share_id);
            if (other == contexts_.end()) return {};
            share = other->second.egl;
        }
        if (!next_id_ || major > 4 || minor > 9 || (core && (major < 3 || (major == 3 && minor < 2)))) return {};
        const EGLint defaults[] = {EGL_NONE};
        const EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION, static_cast<EGLint>(major),
                                 EGL_CONTEXT_MINOR_VERSION, static_cast<EGLint>(minor), EGL_NONE};
        const EGLint profile[] = {EGL_CONTEXT_MAJOR_VERSION, static_cast<EGLint>(major),
                                 EGL_CONTEXT_MINOR_VERSION, static_cast<EGLint>(minor), EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                 core ? EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT : EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT,
                                 EGL_NONE};
        const bool has_profile = major > 3 || (major == 3 && minor >= 2);
        const EGLContext context = egl_.create_context(display_, config_, share,
                                                        major == 0 ? defaults : (has_profile ? profile : version));
        if (context == EGL_NO_CONTEXT) return {};
        const auto id = next_id_++;
        contexts_.emplace(id, Context{context});
        return {1, id, 0};
    }

    bool bind(Context& context, uint32_t width, uint32_t height)
    {
        if (!width || !height || width > kMaxSide || height > kMaxSide) return false;
        if (context.width == width && context.height == height) return select(context);
        const EGLint attrs[] = {EGL_WIDTH, static_cast<EGLint>(width),
                               EGL_HEIGHT, static_cast<EGLint>(height), EGL_NONE};
        const EGLSurface next = egl_.create_pbuffer(display_, config_, attrs);
        if (next == EGL_NO_SURFACE) return false;
        if (!egl_.make_current(display_, next, next, context.egl)) {
            egl_.destroy_surface(display_, next);
            return false;
        }
        const auto previous = context.pbuffer;
        context.pbuffer = next;
        context.width = width;
        context.height = height;
        current_ = context.egl;
        if (previous != EGL_NO_SURFACE) egl_.destroy_surface(display_, previous);
        return true;
    }

    bool select(const Context& context)
    {
        if (current_ == context.egl) return true;
        if (context.pbuffer == EGL_NO_SURFACE ||
            !egl_.make_current(display_, context.pbuffer, context.pbuffer, context.egl)) return false;
        current_ = context.egl;
        return true;
    }

    void destroy(Context& context)
    {
        if (current_ == context.egl) {
            egl_.make_current(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            current_ = EGL_NO_CONTEXT;
        }
        if (context.pbuffer != EGL_NO_SURFACE) egl_.destroy_surface(display_, context.pbuffer);
        egl_.destroy_context(display_, context.egl);
    }

    Reply read_pixels(const Request& request, GLint x, GLint y, uint32_t width, uint32_t height, GLenum format)
    {
        if (width > kMaxSide || height > kMaxSide) return {};
        const uint32_t size = width * height * 4;
        if (size > request.output_capacity) return {};
        std::memset(transfer_, 0, size);
        gl_.ReadPixels(x, y, width, height, format, GL_UNSIGNED_BYTE, transfer_);
        return {1, 0, size};
    }

    const Egl& egl_;
    OpenGL gl_;
    void* transfer_;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLConfig config_ = nullptr;
    EGLContext current_ = EGL_NO_CONTEXT;
    std::unordered_map<uint32_t, Context> contexts_;
    uint32_t next_id_ = 1;
};

int serve(int socket, void* transfer)
{
    setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", 1);
    void* library = dlopen("libEGL_hondows.so", RTLD_LOCAL | RTLD_NOW);
    if (!library) {
        dprintf(STDERR_FILENO, "[opengl] %s\n", dlerror());
        return 1;
    }
    const Egl egl(library);
    if (!egl.usable(true)) return 1;
    Renderer renderer(egl, transfer);
    if (!renderer.open()) {
        dprintf(STDERR_FILENO, "[opengl] could not initialize Zink EGL (0x%x)\n", egl.get_error());
        return 1;
    }
    for (Request request{};;) {
        const auto size = recv(socket, &request, sizeof(request), MSG_TRUNC);
        if (size < 0 && errno == EINTR) continue;
        if (size != sizeof(request)) return size != 0;
        const Reply reply = renderer.call(request);
        ssize_t sent;
        do sent = send(socket, &reply, sizeof(reply), MSG_NOSIGNAL);
        while (sent < 0 && errno == EINTR);
        if (sent != sizeof(reply)) return 1;
    }
}
}

int run_opengl_renderer(int socket, int memory_fd)
{
    void* transfer = mmap(nullptr, pntgl::kTransferBytes, PROT_READ | PROT_WRITE, MAP_SHARED, memory_fd, 0);
    close(memory_fd);
    if (transfer == MAP_FAILED) return 1;
    const int status = serve(socket, transfer);
    munmap(transfer, pntgl::kTransferBytes);
    return status;
}
