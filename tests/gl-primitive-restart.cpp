// Compare restarting a draw with issuing its complete segments separately.
// Link opengl32, gdi32 and user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

template<typename T> T entry(const char* name) {
    const auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!p || p == -1 || (p >= 1 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

struct Shape {
    GLenum mode;
    unsigned count, tail;
    GLubyte vertex[6];
};
constexpr Shape shapes[] = {
    {GL_POINTS, 2, 0, {0,3}},
    {GL_LINES, 2, 1, {0,3}},
    {GL_LINE_STRIP, 3, 0, {0,1,3}},
    {GL_LINE_LOOP, 3, 0, {0,1,3}},
    {GL_TRIANGLES, 3, 2, {0,1,2}},
    {GL_TRIANGLE_STRIP, 4, 0, {0,1,2,3}},
    {GL_TRIANGLE_FAN, 4, 0, {0,1,3,2}},
    {GL_QUADS, 4, 0, {0,1,3,2}},
    {GL_QUAD_STRIP, 4, 1, {0,1,2,3}},
    {GL_POLYGON, 4, 0, {0,1,3,2}},
    {GL_LINES_ADJACENCY, 4, 3, {1,0,3,2}},
    {GL_LINE_STRIP_ADJACENCY, 4, 0, {1,0,3,2}},
    {GL_TRIANGLES_ADJACENCY, 6, 5, {0,3,1,3,2,3}},
    {GL_TRIANGLE_STRIP_ADJACENCY, 6, 0, {0,3,1,3,2,3}}
};
enum Path { Client, Buffer, Indirect, Multi, Empty, Tails, Uncut, Alias, Mixed };
struct Case { GLenum mode, type; Path path; };

static bool exercise() {
    const auto gen = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto data = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto sub = entry<PFNGLBUFFERSUBDATAPROC>("glBufferSubData");
    const auto destroy = entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    const auto restart = entry<PFNGLPRIMITIVERESTARTINDEXPROC>("glPrimitiveRestartIndex");
    const auto draw = entry<PFNGLDRAWELEMENTSBASEVERTEXPROC>("glDrawElementsBaseVertex");
    const auto indirect = entry<PFNGLDRAWELEMENTSINDIRECTPROC>("glDrawElementsIndirect");
    const auto multi = entry<PFNGLMULTIDRAWELEMENTSINDIRECTPROC>("glMultiDrawElementsIndirect");
    const GLfloat vertices[][2] = {
        {-.85f,-.7f},{-.2f,-.7f},{-.85f,.7f},{-.2f,.7f},
        { .2f,-.7f},{ .85f,-.7f},{ .2f,.7f},{ .85f,.7f}
    };
    GLuint b[3]{};
    gen(3, b);
    bind(GL_ARRAY_BUFFER,b[0]);
    data(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2,GL_FLOAT,0,nullptr);
    // Additive color also detects stray primitives that overlap a valid one.
    glColor4f(.125f,.125f,.125f,1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE,GL_ONE);
    glDisable(GL_DITHER);
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    constexpr unsigned tile=16, columns=16, rows=14;
    std::array<Case,columns*rows> tests{};
    unsigned n=0, errors=0;
    auto run = [&]<typename T>(GLenum type, const Shape& shape, Path path) {
        if (n>=tests.size()) std::exit(3);
        tests[n] = {shape.mode,type,path};
        const unsigned x=n%columns*tile*2, y=n/columns*tile;
        ++n;
        glViewport(x,y,tile,tile);
        bind(GL_ELEMENT_ARRAY_BUFFER,0);
        if (path != Empty && path != Tails) {
            for (int first : {0,4}) draw(shape.mode,shape.count,GL_UNSIGNED_BYTE,shape.vertex,first);
        }

        // For fixed restart, the user-defined marker is a real vertex. In
        // other draws compare the marker before adding a negative base. Include
        // 0xff and 0xffff as valid indices and distinguish 32-bit values.
        constexpr GLuint maxIndex=std::numeric_limits<T>::max();
        const bool fixed=path==Buffer || path==Multi || path==Mixed;
        const GLuint bias=path==Indirect ? (sizeof(T)==4 ? 65536u : maxIndex-7u) : (path==Buffer || path==Empty) ? 0u : 2u;
        const GLuint marker=fixed ? maxIndex : path==Indirect && sizeof(T)==4 ? 0xfffe0001u : 1u;
        constexpr unsigned prefix=3;
        T list[32]{};
        unsigned count=prefix;
        auto cut=[&] { list[count++]=T(marker); };
        auto segment=[&](unsigned first) {
            const bool uninterrupted=path==Alias || path==Uncut || (path==Mixed && !first);
            if (!uninterrupted) cut();
            if (path!=Empty && path!=Tails)
                for (unsigned j=0;j<shape.count;++j) list[count++]=T(bias+first+shape.vertex[j]);
            if (uninterrupted) return;
            if (path!=Empty)
                for (unsigned j=0;j<shape.tail;++j) list[count++]=T(bias+first+(j % 2 ? 3 : 0));
            cut();
        };
        segment(0);
        const unsigned second=count;
        segment(4);
        list[prefix-1]=list[count]=T(marker);  // markers outside the requested range
        glViewport(x+tile,y,tile,tile);
        restart(fixed ? 1 : marker);
        glEnable(GL_PRIMITIVE_RESTART);
        if (fixed) glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
        if (path==Client) {
            draw(shape.mode,count-prefix,type,list+prefix,-GLint(bias));
        } else {
            bind(GL_ELEMENT_ARRAY_BUFFER,b[1]);
            data(GL_ELEMENT_ARRAY_BUFFER,sizeof(list),list,GL_DYNAMIC_DRAW);
            if (path==Alias) {
                // The same bytes alternate between a complete segment and
                // markers. Update an active index buffer via a different target.
                const auto at=reinterpret_cast<void*>(prefix*sizeof(T));
                T cuts[6];
                for (auto& v : cuts) v=T(marker);
                bind(GL_COPY_WRITE_BUFFER,b[1]);
                draw(shape.mode,shape.count,type,at,-GLint(bias));
                for (const T* next : {cuts,list+second}) {
                    sub(GL_COPY_WRITE_BUFFER,prefix*sizeof(T),shape.count*sizeof(T),next);
                    draw(shape.mode,shape.count,type,at,-GLint(bias));
                }
                bind(GL_COPY_WRITE_BUFFER,0);
            } else if (path==Indirect || path==Multi || path==Mixed) {
                struct Command { GLuint count, instances, first; GLint base; GLuint instance, pad; };
                Command cmds[]={{path==Indirect ? count-prefix : second-prefix,1,prefix,-GLint(bias),0,0},
                                {},{count-second,1,second,-GLint(bias),0,0}};
                bind(GL_DRAW_INDIRECT_BUFFER,b[2]);
                data(GL_DRAW_INDIRECT_BUFFER,sizeof(cmds),cmds,GL_DYNAMIC_DRAW);
                if (path==Multi || path==Mixed) multi(shape.mode,type,nullptr,3,sizeof(Command));
                else indirect(shape.mode,type,nullptr);
                bind(GL_DRAW_INDIRECT_BUFFER,0);
            } else {
                draw(shape.mode,count-prefix,type,reinterpret_cast<void*>(prefix*sizeof(T)),-GLint(bias));
            }
        }
        glDisable(GL_PRIMITIVE_RESTART);
        if (fixed) glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
        if (const auto error=glGetError(); error && ++errors<=10)
            std::printf("mode=%x type=%x path=%d error=%04x\n",shape.mode,type,path,error);
    };
    for (const auto& shape : shapes) {
        for (auto path : {Client,Buffer,Indirect,Multi,Empty,Tails}) {
            if ((path==Indirect || path==Multi) && (shape.mode>=GL_QUADS && shape.mode<=GL_POLYGON)) continue;
            if (path==Tails && !shape.tail) continue;
            run.operator()<GLubyte>(GL_UNSIGNED_BYTE,shape,path);
            run.operator()<GLushort>(GL_UNSIGNED_SHORT,shape,path);
            run.operator()<GLuint>(GL_UNSIGNED_INT,shape,path);
        }
    }
    for (const auto& shape : shapes) {
        if (shape.mode!=GL_POINTS && shape.mode!=GL_LINES && shape.mode!=GL_TRIANGLES &&
            shape.mode!=GL_LINES_ADJACENCY && shape.mode!=GL_TRIANGLES_ADJACENCY) continue;
        run.operator()<GLushort>(GL_UNSIGNED_SHORT,shape,Uncut);
        run.operator()<GLuint>(GL_UNSIGNED_INT,shape,Alias);
        run.operator()<GLushort>(GL_UNSIGNED_SHORT,shape,Mixed);
    }
    constexpr unsigned width=columns*2*tile;
    static GLubyte pixels[rows*tile][width][4];
    glReadPixels(0,0,width,rows*tile,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    destroy(3,b);
    for (unsigned i=0;i<n;++i) {
        const auto& t=tests[i];
        unsigned expected=0,actual=0,different=0;
        for (unsigned r=0;r<tile;++r) for (unsigned c=0;c<tile;++c) {
            const auto* p=pixels[i/columns*tile+r]+i%columns*tile*2+c;
            expected+=p[0][0]!=0;
            actual+=p[tile][0]!=0;
            different+=std::memcmp(p[0],p[tile],4)!=0;
        }
        if ((different || (!expected && t.path!=Empty && t.path!=Tails)) && ++errors<=10)
            std::printf("mode=%x type=%x path=%d expected=%u actual=%u different=%u\n",
                        t.mode,t.type,t.path,expected,actual,different);
    }
    const auto error=glGetError();
    std::printf("cases=%u errors=%u final=%04x\n",n,errors,error);
    return !errors && error==GL_NO_ERROR;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"Primitive restart", WS_OVERLAPPEDWINDOW,
        0, 0, 650, 320, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR f{};
    f.nSize = sizeof(f);
    f.nVersion = 1;
    f.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    f.iPixelType = PFD_TYPE_RGBA;
    f.cColorBits = 32;
    f.cDepthBits = 24;
    f.cStencilBits = 8;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &f), &f)) return 3;
    const auto first = wglCreateContext(dc);
    if (!first || !wglMakeCurrent(dc, first)) return 4;
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    const bool ok = exercise();
    std::puts(ok ? "GL_PRIMITIVE_RESTART_OK" : "GL_PRIMITIVE_RESTART_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
