#include "opengl_renderer.hpp"

#include "opengl_bridge.hpp"
#include "opengl_egl.hpp"

#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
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
    GL_ENTRY(ClearDepth);
    GL_ENTRY(DepthFunc);
    GL_ENTRY(DepthMask);
    GL_ENTRY(ClearStencil);
    GL_ENTRY(StencilFunc);
    GL_ENTRY(StencilMask);
    GL_ENTRY(StencilOp);
    GL_ENTRY(DrawArrays);
    GL_ENTRY(DrawElementsBaseVertex);
    GL_ENTRY(ReadPixels);
    GL_ENTRY(Enable);
    GL_ENTRY(Disable);
    GL_ENTRY(IsEnabled);
    GL_ENTRY(Scissor);
    GL_ENTRY(PolygonMode);
    GL_ENTRY(BlendEquationSeparate);
    GL_ENTRY(BlendFuncSeparate);
    GL_ENTRY(ActiveTexture);
    GL_ENTRY(GenTextures);
    GL_ENTRY(BindTexture);
    GL_ENTRY(DeleteTextures);
    GL_ENTRY(TexParameteri);
    GL_ENTRY(TexImage2D);
    GL_ENTRY(TexSubImage2D);
    GL_ENTRY(TexImage2DMultisample);
    GL_ENTRY(SampleMaski);
    GL_ENTRY(PixelStorei);
    GL_ENTRY(GenFramebuffers);
    GL_ENTRY(BindFramebuffer);
    GL_ENTRY(DeleteFramebuffers);
    GL_ENTRY(IsFramebuffer);
    GL_ENTRY(CheckFramebufferStatus);
    GL_ENTRY(FramebufferTexture2D);
    GL_ENTRY(FramebufferRenderbuffer);
    GL_ENTRY(GetFramebufferAttachmentParameteriv);
    GL_ENTRY(BlitFramebuffer);
    GL_ENTRY(GenRenderbuffers);
    GL_ENTRY(BindRenderbuffer);
    GL_ENTRY(DeleteRenderbuffers);
    GL_ENTRY(IsRenderbuffer);
    GL_ENTRY(RenderbufferStorage);
    GL_ENTRY(RenderbufferStorageMultisample);
    GL_ENTRY(GetRenderbufferParameteriv);
    GL_ENTRY(GenerateMipmap);
    GL_ENTRY(DrawBuffers);
    GL_ENTRY(DrawBuffer);
    GL_ENTRY(ReadBuffer);
    GL_ENTRY(CreateShader);
    GL_ENTRY(ShaderSource);
    GL_ENTRY(CompileShader);
    GL_ENTRY(GetShaderiv);
    GL_ENTRY(GetShaderInfoLog);
    GL_ENTRY(DeleteShader);
    GL_ENTRY(CreateProgram);
    GL_ENTRY(AttachShader);
    GL_ENTRY(DetachShader);
    GL_ENTRY(LinkProgram);
    GL_ENTRY(GetProgramiv);
    GL_ENTRY(GetProgramInfoLog);
    GL_ENTRY(IsProgram);
    GL_ENTRY(UseProgram);
    GL_ENTRY(DeleteProgram);
    GL_ENTRY(GenVertexArrays);
    GL_ENTRY(BindVertexArray);
    GL_ENTRY(DeleteVertexArrays);
    GL_ENTRY(GenBuffers);
    GL_ENTRY(BindBuffer);
    GL_ENTRY(BufferData);
    GL_ENTRY(BufferSubData);
    GL_ENTRY(DeleteBuffers);
    GL_ENTRY(VertexAttribPointer);
    GL_ENTRY(EnableVertexAttribArray);
    GL_ENTRY(DisableVertexAttribArray);
    GL_ENTRY(GetAttribLocation);
    GL_ENTRY(GetUniformLocation);
    GL_ENTRY(Uniform1i);
    GL_ENTRY(Uniform1fv);
    GL_ENTRY(Uniform2fv);
    GL_ENTRY(Uniform3fv);
    GL_ENTRY(Uniform4fv);
    GL_ENTRY(UniformMatrix4fv);
    GL_ENTRY(Finish);
    GL_ENTRY(Begin);
    GL_ENTRY(End);
    GL_ENTRY(Vertex3f);
    GL_ENTRY(Normal3f);
    GL_ENTRY(Color4f);
    GL_ENTRY(ShadeModel);
    GL_ENTRY(MatrixMode);
    GL_ENTRY(LoadIdentity);
    GL_ENTRY(PushMatrix);
    GL_ENTRY(PopMatrix);
    GL_ENTRY(Translatef);
    GL_ENTRY(Rotatef);
    GL_ENTRY(Frustum);
    GL_ENTRY(Ortho);
    GL_ENTRY(Lightfv);
    GL_ENTRY(Materialfv);
    GL_ENTRY(GenLists);
    GL_ENTRY(NewList);
    GL_ENTRY(EndList);
    GL_ENTRY(CallList);
    GL_ENTRY(DeleteLists);
#undef GL_ENTRY

    bool has_fixed_function() const
    {
        return Begin && End && Vertex3f && Normal3f && Color4f && ShadeModel && MatrixMode &&
            LoadIdentity && PushMatrix && PopMatrix && Translatef && Rotatef && Frustum && Ortho &&
            Lightfv && Materialfv && GenLists && NewList && EndList && CallList && DeleteLists;
    }
};

struct Context {
    EGLContext egl = EGL_NO_CONTEXT;
    EGLSurface pbuffer = EGL_NO_SURFACE;
    uint32_t width = 0, height = 0;
    GLint default_read_buffer = GL_BACK;
    uint32_t share_group = 0;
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
            gl_.VertexAttribPointer && gl_.EnableVertexAttribArray && gl_.GetAttribLocation && gl_.Finish &&
            gl_.DrawElementsBaseVertex && gl_.Enable && gl_.Disable && gl_.IsEnabled && gl_.Scissor &&
            gl_.PolygonMode && gl_.BlendEquationSeparate && gl_.BlendFuncSeparate && gl_.ActiveTexture &&
            gl_.GenTextures && gl_.BindTexture && gl_.DeleteTextures && gl_.TexParameteri && gl_.TexImage2D &&
            gl_.TexSubImage2D && gl_.PixelStorei && gl_.GetShaderInfoLog && gl_.GetProgramInfoLog &&
            gl_.DetachShader && gl_.IsProgram && gl_.BufferSubData && gl_.DisableVertexAttribArray &&
            gl_.GetUniformLocation && gl_.Uniform1i && gl_.UniformMatrix4fv &&
            gl_.Uniform1fv && gl_.Uniform2fv && gl_.Uniform3fv && gl_.Uniform4fv && gl_.ClearDepth &&
            gl_.DepthFunc && gl_.DepthMask && gl_.ClearStencil && gl_.StencilFunc && gl_.StencilMask && gl_.StencilOp &&
            gl_.GenFramebuffers && gl_.BindFramebuffer && gl_.DeleteFramebuffers && gl_.IsFramebuffer &&
            gl_.CheckFramebufferStatus && gl_.FramebufferTexture2D && gl_.FramebufferRenderbuffer &&
            gl_.GetFramebufferAttachmentParameteriv && gl_.BlitFramebuffer && gl_.GenRenderbuffers &&
            gl_.BindRenderbuffer && gl_.DeleteRenderbuffers && gl_.IsRenderbuffer && gl_.RenderbufferStorage &&
            gl_.RenderbufferStorageMultisample && gl_.GetRenderbufferParameteriv && gl_.GenerateMipmap &&
            gl_.DrawBuffers && gl_.DrawBuffer && gl_.ReadBuffer && gl_.TexImage2DMultisample && gl_.SampleMaski;
    }

    Reply call(const Request& request)
    {
        const auto& a = request.args;
        if (request.input_size > kTransferBytes || request.output_capacity > kTransferBytes) return {};
        if (request.op >= Op::Begin && request.op <= Op::DeleteLists && !fixed_function_) return {};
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
        if (request.op == Op::ShareLists) return {share_lists(context, a[0]), 0, 0};
        if (!select(context)) return {};

        auto* text = static_cast<char*>(transfer_);
        switch (request.op) {
        case Op::GetString: {
            if (a[0] == GL_EXTENSIONS) {
                if (!request.output_capacity) return {};
                *text = '\0';
                return {1, 0, 1};
            }
            const auto* value = reinterpret_cast<const char*>(gl_.GetString(a[0]));
            if (!value) return {};
            const auto length = std::strlen(value) + 1;
            if (length > request.output_capacity) return {};
            std::memcpy(transfer_, value, length);
            return {1, 0, static_cast<uint32_t>(length)};
        }
        case Op::GetError: return {1, gl_.GetError(), 0};
        case Op::GetIntegerv: return get_integers(request, a[0]);
        case Op::Viewport: gl_.Viewport(a[0], a[1], a[2], a[3]); break;
        case Op::ClearColor:
            gl_.ClearColor(std::bit_cast<float>(a[0]), std::bit_cast<float>(a[1]),
                           std::bit_cast<float>(a[2]), std::bit_cast<float>(a[3]));
            break;
        case Op::Clear: gl_.Clear(a[0]); break;
        case Op::ClearDepth: gl_.ClearDepth(std::bit_cast<double>((uint64_t(a[1]) << 32) | a[0])); break;
        case Op::DepthFunc: gl_.DepthFunc(a[0]); break;
        case Op::DepthMask: gl_.DepthMask(a[0] != 0); break;
        case Op::ClearStencil: gl_.ClearStencil(a[0]); break;
        case Op::StencilFunc: gl_.StencilFunc(a[0], a[1], a[2]); break;
        case Op::StencilMask: gl_.StencilMask(a[0]); break;
        case Op::StencilOp: gl_.StencilOp(a[0], a[1], a[2]); break;
        case Op::DrawArrays: gl_.DrawArrays(a[0], a[1], a[2]); break;
        case Op::DrawElementsBaseVertex: {
            GLint buffer = 0;
            gl_.GetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &buffer);
            if (!buffer) return {};
            const uint64_t offset = (uint64_t(a[4]) << 32) | a[3];
            gl_.DrawElementsBaseVertex(a[0], a[1], a[2], reinterpret_cast<const void*>(offset), a[5]);
            break;
        }
        case Op::Enable: gl_.Enable(a[0]); break;
        case Op::Disable: gl_.Disable(a[0]); break;
        case Op::IsEnabled: return {1, gl_.IsEnabled(a[0]), 0};
        case Op::Scissor: gl_.Scissor(a[0], a[1], a[2], a[3]); break;
        case Op::PolygonMode: gl_.PolygonMode(a[0], a[1]); break;
        case Op::BlendEquationSeparate: gl_.BlendEquationSeparate(a[0], a[1]); break;
        case Op::BlendFuncSeparate: gl_.BlendFuncSeparate(a[0], a[1], a[2], a[3]); break;
        case Op::ActiveTexture: gl_.ActiveTexture(a[0]); break;
        case Op::BindTexture: gl_.BindTexture(a[0], a[1]); break;
        case Op::TexParameteri: gl_.TexParameteri(a[0], a[1], a[2]); break;
        case Op::PixelStorei:
            if (a[0] != GL_UNPACK_ALIGNMENT && a[0] != GL_UNPACK_ROW_LENGTH) return {};
            gl_.PixelStorei(a[0], a[1]);
            break;
        case Op::TexImage2D:
        case Op::TexSubImage2D:
            return upload_texture(request);
        case Op::TexImage2DMultisample:
            if (a[3] > kMaxSide || a[4] > kMaxSide) return {};
            gl_.TexImage2DMultisample(a[0], a[1], a[2], a[3], a[4], a[5] != 0);
            break;
        case Op::SampleMaski: gl_.SampleMaski(a[0], a[1]); break;
        case Op::GenerateMipmap: gl_.GenerateMipmap(a[0]); break;
        case Op::ReadPixels:
            if (!((a[4] == GL_RGBA || a[4] == GL_BGRA) && a[5] == GL_UNSIGNED_BYTE) &&
                !(a[4] == GL_DEPTH_COMPONENT && a[5] == GL_FLOAT) &&
                !(a[4] == GL_DEPTH_STENCIL && a[5] == GL_UNSIGNED_INT_24_8)) return {};
            return read_pixels(request, a[0], a[1], a[2], a[3], a[4], a[5]);
        case Op::Present: return present(request, context);
        case Op::GenFramebuffers: return generate_names(request, gl_.GenFramebuffers);
        case Op::BindFramebuffer: gl_.BindFramebuffer(a[0], a[1]); break;
        case Op::DeleteFramebuffers: return delete_names(request, gl_.DeleteFramebuffers);
        case Op::IsFramebuffer: return {1, gl_.IsFramebuffer(a[0]), 0};
        case Op::CheckFramebufferStatus: return {1, gl_.CheckFramebufferStatus(a[0]), 0};
        case Op::FramebufferTexture2D: gl_.FramebufferTexture2D(a[0], a[1], a[2], a[3], a[4]); break;
        case Op::FramebufferRenderbuffer: gl_.FramebufferRenderbuffer(a[0], a[1], a[2], a[3]); break;
        case Op::GetFramebufferAttachmentParameteriv: {
            GLint value = 0;
            gl_.GetFramebufferAttachmentParameteriv(a[0], a[1], a[2], &value);
            return {1, static_cast<uint32_t>(value), 0};
        }
        case Op::BlitFramebuffer: {
            if (request.input_size != sizeof(BlitMode)) return {};
            const auto& mode = *static_cast<const BlitMode*>(transfer_);
            gl_.BlitFramebuffer(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], mode.mask, mode.filter);
            break;
        }
        case Op::GenRenderbuffers: return generate_names(request, gl_.GenRenderbuffers);
        case Op::BindRenderbuffer: gl_.BindRenderbuffer(a[0], a[1]); break;
        case Op::DeleteRenderbuffers: return delete_names(request, gl_.DeleteRenderbuffers);
        case Op::IsRenderbuffer: return {1, gl_.IsRenderbuffer(a[0]), 0};
        case Op::RenderbufferStorage:
            if (a[2] > kMaxSide || a[3] > kMaxSide) return {};
            gl_.RenderbufferStorage(a[0], a[1], a[2], a[3]);
            break;
        case Op::RenderbufferStorageMultisample:
            if (a[3] > kMaxSide || a[4] > kMaxSide) return {};
            gl_.RenderbufferStorageMultisample(a[0], a[1], a[2], a[3], a[4]);
            break;
        case Op::GetRenderbufferParameteriv: {
            GLint value = 0;
            gl_.GetRenderbufferParameteriv(a[0], a[1], &value);
            return {1, static_cast<uint32_t>(value), 0};
        }
        case Op::DrawBuffers:
            if (a[0] > request.input_size / sizeof(GLenum)) return {};
            gl_.DrawBuffers(a[0], static_cast<const GLenum*>(transfer_));
            break;
        case Op::DrawBuffer: gl_.DrawBuffer(a[0]); break;
        case Op::ReadBuffer: gl_.ReadBuffer(a[0]); break;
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
        case Op::GetShaderInfoLog:
        case Op::GetProgramInfoLog: {
            GLsizei length = 0;
            auto read_log = request.op == Op::GetShaderInfoLog ? gl_.GetShaderInfoLog : gl_.GetProgramInfoLog;
            if (request.output_capacity) text[0] = '\0';
            read_log(a[0], request.output_capacity, &length, request.output_capacity ? text : nullptr);
            const auto bytes = request.output_capacity ? static_cast<uint32_t>(length) + 1 : 0;
            return {1, static_cast<uint32_t>(length), bytes};
        }
        case Op::CreateProgram: return {1, gl_.CreateProgram(), 0};
        case Op::AttachShader: gl_.AttachShader(a[0], a[1]); break;
        case Op::DetachShader: gl_.DetachShader(a[0], a[1]); break;
        case Op::LinkProgram: gl_.LinkProgram(a[0]); break;
        case Op::GetProgramiv: {
            if (a[1] == GL_COMPUTE_WORK_GROUP_SIZE) return {};
            GLint value = 0;
            gl_.GetProgramiv(a[0], a[1], &value);
            return {1, static_cast<uint32_t>(value), 0};
        }
        case Op::UseProgram: gl_.UseProgram(a[0]); break;
        case Op::IsProgram: return {1, gl_.IsProgram(a[0]), 0};
        case Op::DeleteProgram: gl_.DeleteProgram(a[0]); break;
        case Op::GenVertexArrays: return generate_names(request, gl_.GenVertexArrays);
        case Op::GenBuffers: return generate_names(request, gl_.GenBuffers);
        case Op::GenTextures: return generate_names(request, gl_.GenTextures);
        case Op::BindVertexArray: gl_.BindVertexArray(a[0]); break;
        case Op::DeleteVertexArrays: return delete_names(request, gl_.DeleteVertexArrays);
        case Op::DeleteBuffers: return delete_names(request, gl_.DeleteBuffers);
        case Op::DeleteTextures: return delete_names(request, gl_.DeleteTextures);
        case Op::BindBuffer:
            if (a[0] != GL_ARRAY_BUFFER && a[0] != GL_ELEMENT_ARRAY_BUFFER &&
                !(a[0] == GL_PIXEL_UNPACK_BUFFER && !a[1])) return {};
            gl_.BindBuffer(a[0], a[1]);
            break;
        case Op::BufferData:
            if (a[1] > kTransferBytes || (request.input_size != 0 && request.input_size != a[1])) return {};
            gl_.BufferData(a[0], a[1], request.input_size ? transfer_ : nullptr, a[2]);
            break;
        case Op::BufferSubData: {
            const uint64_t offset = (uint64_t(a[2]) << 32) | a[1];
            if (offset > INT64_MAX) return {};
            gl_.BufferSubData(a[0], static_cast<GLintptr>(offset), request.input_size, transfer_);
            break;
        }
        case Op::VertexAttribPointer: {
            GLint buffer = 0;
            gl_.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
            if (!buffer) return {};
            const uint64_t offset = (uint64_t(a[6]) << 32) | a[5];
            gl_.VertexAttribPointer(a[0], a[1], a[2], a[3] != 0, a[4], reinterpret_cast<const void*>(offset));
            break;
        }
        case Op::EnableVertexAttribArray: gl_.EnableVertexAttribArray(a[0]); break;
        case Op::DisableVertexAttribArray: gl_.DisableVertexAttribArray(a[0]); break;
        case Op::GetAttribLocation:
        case Op::GetUniformLocation: {
            if (!request.input_size || text[request.input_size - 1] != '\0') return {};
            auto lookup = request.op == Op::GetAttribLocation ? gl_.GetAttribLocation : gl_.GetUniformLocation;
            return {1, static_cast<uint32_t>(lookup(a[0], text)), 0};
        }
        case Op::Uniform1i: gl_.Uniform1i(a[0], a[1]); break;
        case Op::UniformFloats: {
            const auto components = a[1];
            if (components < 1 || components > 4) return {};
            const uint32_t vector_bytes = components * sizeof(GLfloat);
            if (request.input_size % vector_bytes) return {};
            const decltype(gl_.Uniform1fv) setters[] = {gl_.Uniform1fv, gl_.Uniform2fv, gl_.Uniform3fv, gl_.Uniform4fv};
            setters[components - 1](static_cast<GLint>(a[0]), request.input_size / vector_bytes,
                                    static_cast<const GLfloat*>(transfer_));
            break;
        }
        case Op::UniformMatrix4fv:
            if (request.input_size % (16 * sizeof(GLfloat))) return {};
            gl_.UniformMatrix4fv(a[0], request.input_size / (16 * sizeof(GLfloat)), a[1] != 0,
                                static_cast<const GLfloat*>(transfer_));
            break;
        case Op::Finish: gl_.Finish(); break;
        case Op::Begin: gl_.Begin(a[0]); break;
        case Op::End: gl_.End(); break;
        case Op::Vertex3f:
            gl_.Vertex3f(std::bit_cast<GLfloat>(a[0]), std::bit_cast<GLfloat>(a[1]), std::bit_cast<GLfloat>(a[2]));
            break;
        case Op::Normal3f:
            gl_.Normal3f(std::bit_cast<GLfloat>(a[0]), std::bit_cast<GLfloat>(a[1]), std::bit_cast<GLfloat>(a[2]));
            break;
        case Op::Color4f:
            gl_.Color4f(std::bit_cast<GLfloat>(a[0]), std::bit_cast<GLfloat>(a[1]),
                        std::bit_cast<GLfloat>(a[2]), std::bit_cast<GLfloat>(a[3]));
            break;
        case Op::ShadeModel: gl_.ShadeModel(a[0]); break;
        case Op::MatrixMode: gl_.MatrixMode(a[0]); break;
        case Op::LoadIdentity: gl_.LoadIdentity(); break;
        case Op::PushMatrix: gl_.PushMatrix(); break;
        case Op::PopMatrix: gl_.PopMatrix(); break;
        case Op::Translatef:
            gl_.Translatef(std::bit_cast<GLfloat>(a[0]), std::bit_cast<GLfloat>(a[1]), std::bit_cast<GLfloat>(a[2]));
            break;
        case Op::Rotatef:
            gl_.Rotatef(std::bit_cast<GLfloat>(a[0]), std::bit_cast<GLfloat>(a[1]),
                        std::bit_cast<GLfloat>(a[2]), std::bit_cast<GLfloat>(a[3]));
            break;
        case Op::Projection: {
            GLdouble planes[6];
            if (request.input_size != sizeof(planes)) return {};
            std::memcpy(planes, transfer_, sizeof(planes));
            const auto project = a[0] ? gl_.Frustum : gl_.Ortho;
            project(planes[0], planes[1], planes[2], planes[3], planes[4], planes[5]);
            break;
        }
        case Op::Lightfv:
        case Op::Materialfv: {
            const GLfloat values[] = {std::bit_cast<GLfloat>(a[2]), std::bit_cast<GLfloat>(a[3]),
                                      std::bit_cast<GLfloat>(a[4]), std::bit_cast<GLfloat>(a[5])};
            const auto set = request.op == Op::Lightfv ? gl_.Lightfv : gl_.Materialfv;
            set(a[0], a[1], values);
            break;
        }
        case Op::GenLists: return {1, gl_.GenLists(a[0]), 0};
        case Op::NewList: gl_.NewList(a[0], a[1]); break;
        case Op::EndList: gl_.EndList(); break;
        case Op::CallList: gl_.CallList(a[0]); break;
        case Op::DeleteLists: gl_.DeleteLists(a[0], a[1]); break;
        default: return {};
        }
        return {1, 0, 0};
    }

private:
    Reply generate_names(const Request& request, PFNGLGENBUFFERSPROC generate)
    {
        const auto count = request.args[0];
        if (count > request.output_capacity / sizeof(GLuint)) return {};
        const uint32_t bytes = count * sizeof(GLuint);
        std::memset(transfer_, 0, bytes);
        generate(count, static_cast<GLuint*>(transfer_));
        return {1, 0, bytes};
    }

    Reply delete_names(const Request& request, PFNGLDELETEBUFFERSPROC erase)
    {
        const auto count = request.args[0];
        if (count > request.input_size / sizeof(GLuint)) return {};
        erase(count, static_cast<const GLuint*>(transfer_));
        return {1, 0, 0};
    }

    Reply get_integers(const Request& request, GLenum name)
    {
        // GL query destinations have different lengths. Only forward queries
        // whose result size is known to the bridge.
        auto* values = static_cast<GLint*>(transfer_);
        uint32_t count = 1;
        switch (name) {
        case GL_VIEWPORT:
        case GL_SCISSOR_BOX: count = 4; break;
        case GL_POLYGON_MODE: count = 2; break;
        case GL_NUM_EXTENSIONS:
        case GL_MAJOR_VERSION:
        case GL_MINOR_VERSION:
        case GL_CONTEXT_FLAGS:
        case GL_CONTEXT_PROFILE_MASK:
        case GL_ACTIVE_TEXTURE:
        case GL_CURRENT_PROGRAM:
        case GL_TEXTURE_BINDING_2D:
        case GL_TEXTURE_BINDING_2D_MULTISAMPLE:
        case GL_UNPACK_ALIGNMENT:
        case GL_UNPACK_ROW_LENGTH:
        case GL_PIXEL_UNPACK_BUFFER_BINDING:
        case GL_ARRAY_BUFFER_BINDING:
        case GL_ELEMENT_ARRAY_BUFFER_BINDING:
        case GL_VERTEX_ARRAY_BINDING:
        case GL_BLEND_SRC_RGB:
        case GL_BLEND_DST_RGB:
        case GL_BLEND_SRC_ALPHA:
        case GL_BLEND_DST_ALPHA:
        case GL_BLEND_EQUATION_RGB:
        case GL_BLEND_EQUATION_ALPHA:
        case GL_DRAW_FRAMEBUFFER_BINDING:
        case GL_READ_FRAMEBUFFER_BINDING:
        case GL_RENDERBUFFER_BINDING:
        case GL_READ_BUFFER:
        case GL_DRAW_BUFFER:
        case GL_DEPTH_FUNC:
        case GL_DEPTH_WRITEMASK:
        case GL_STENCIL_FUNC:
        case GL_STENCIL_REF:
        case GL_STENCIL_VALUE_MASK:
        case GL_STENCIL_WRITEMASK:
        case GL_STENCIL_FAIL:
        case GL_STENCIL_PASS_DEPTH_FAIL:
        case GL_STENCIL_PASS_DEPTH_PASS:
        case GL_MAX_RENDERBUFFER_SIZE:
        case GL_MAX_COLOR_ATTACHMENTS:
        case GL_MAX_DRAW_BUFFERS:
        case GL_MAX_SAMPLES:
        case GL_MAX_COLOR_TEXTURE_SAMPLES:
        case GL_MAX_DEPTH_TEXTURE_SAMPLES:
        case GL_MAX_INTEGER_SAMPLES:
        case GL_MAX_SAMPLE_MASK_WORDS:
        case GL_SAMPLE_BUFFERS:
        case GL_SAMPLES:
        case GL_MAX_VERTEX_ATTRIBS:
        case GL_MAX_TEXTURE_SIZE:
        case GL_MAX_TEXTURE_IMAGE_UNITS:
        case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: break;
        default:
            if (name < GL_DRAW_BUFFER0 || name > GL_DRAW_BUFFER15) return {};
            break;
        }
        const uint32_t bytes = count * sizeof(GLint);
        if (bytes > request.output_capacity) return {};
        std::memset(values, 0, bytes);
        if (name == GL_MAX_TEXTURE_SIZE || name == GL_MAX_RENDERBUFFER_SIZE) {
            gl_.GetIntegerv(name, values);
            if (*values > kMaxSide) *values = kMaxSide;
        } else if (name != GL_NUM_EXTENSIONS) {
            gl_.GetIntegerv(name, values);
        }
        return {1, 0, bytes};
    }

    Reply upload_texture(const Request& request)
    {
        const auto& a = request.args;
        const bool replace = request.op == Op::TexImage2D;
        const auto width = a[replace ? 3 : 4], height = a[replace ? 4 : 5];
        if (a[0] != GL_TEXTURE_2D || width > kMaxSide || height > kMaxSide) return {};
        if (replace && !request.input_size) {
            gl_.TexImage2D(a[0], a[1], a[2], width, height, a[5], a[6], a[7], nullptr);
            return {1, 0, 0};
        }
        if (a[7] != GL_UNSIGNED_BYTE) return {};
        uint32_t channels;
        switch (a[6]) {
        case GL_RED:
        case GL_ALPHA:
        case GL_LUMINANCE: channels = 1; break;
        case GL_RG:
        case GL_LUMINANCE_ALPHA: channels = 2; break;
        case GL_RGB:
        case GL_BGR: channels = 3; break;
        case GL_RGBA:
        case GL_BGRA: channels = 4; break;
        default: return {};
        }
        GLint row_length = 0, alignment = 0;
        gl_.GetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
        gl_.GetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        uint32_t bytes = 0;
        if (!pixel_span(width, height, channels, row_length, alignment, bytes)) return {};
        if (request.input_size != bytes) return {};
        if (replace) {
            gl_.TexImage2D(a[0], a[1], a[2], width, height, a[5], a[6], a[7],
                           transfer_);
        } else {
            gl_.TexSubImage2D(a[0], a[1], a[2], a[3], width, height, a[6], a[7], transfer_);
        }
        return {1, 0, 0};
    }

    Reply create(uint32_t major, uint32_t minor, bool core, uint32_t share_id)
    {
        const auto other = contexts_.find(share_id);
        if (share_id && other == contexts_.end()) return {};
        const EGLContext share = share_id ? other->second.egl : EGL_NO_CONTEXT;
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
        Context entry{context};
        if (share_id) {
            auto& group = other->second.share_group;
            if (!group) group = share_id;
            entry.share_group = group;
        }
        contexts_.emplace(id, entry);
        return {1, id, 0};
    }

    bool share_lists(Context& destination, uint32_t source_id)
    {
        const auto found = contexts_.find(source_id);
        if (found == contexts_.end()) return false;
        auto& source = found->second;
        if (&source == &destination ||
            (source.share_group && source.share_group == destination.share_group)) return true;
        if (destination.share_group || !share_contexts_ ||
            !share_contexts_(display_, source.egl, destination.egl)) return false;
        if (!source.share_group) source.share_group = source_id;
        destination.share_group = source.share_group;
        return true;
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
        if (previous == EGL_NO_SURFACE) gl_.GetIntegerv(GL_READ_BUFFER, &context.default_read_buffer);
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

    Reply read_pixels(const Request& request, GLint x, GLint y, uint32_t width, uint32_t height, GLenum format, GLenum type)
    {
        if (width > kMaxSide || height > kMaxSide) return {};
        const uint32_t size = width * height * 4;
        if (size > request.output_capacity) return {};
        std::memset(transfer_, 0, size);
        gl_.ReadPixels(x, y, width, height, format, type, transfer_);
        return {1, 0, size};
    }

    Reply present(const Request& request, const Context& context)
    {
        GLint read_framebuffer = 0;
        gl_.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_framebuffer);
        if (read_framebuffer) gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        GLint read_buffer = GL_NONE;
        gl_.GetIntegerv(GL_READ_BUFFER, &read_buffer);
        if (read_buffer != context.default_read_buffer) gl_.ReadBuffer(context.default_read_buffer);
        const auto reply = read_pixels(request, 0, 0, context.width, context.height, GL_BGRA, GL_UNSIGNED_BYTE);
        if (read_buffer != context.default_read_buffer) gl_.ReadBuffer(read_buffer);
        if (read_framebuffer) gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, read_framebuffer);
        return reply;
    }

    const Egl& egl_;
    using ShareContexts = EGLBoolean(EGLAPIENTRY *)(EGLDisplay, EGLContext, EGLContext);
    const ShareContexts share_contexts_ = egl_.symbol<ShareContexts>("pntEglShareLists");
    OpenGL gl_;
    const bool fixed_function_ = gl_.has_fixed_function();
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
