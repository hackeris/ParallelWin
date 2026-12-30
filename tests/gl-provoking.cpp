// Check provoking corner selection for flat GLSL and compatibility colors.
// Link opengl32, gdi32 and user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <string>
#include <cstdio>
#include <cstdlib>

template<typename T> T entry(const char* name) {
    const auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!p || p == -1 || (p >= 1 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

static GLuint program(const char* fragment)
{
    const auto shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto getShader = entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto shaderLog = entry<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    const auto make = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto release = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto getProgram = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto programLog = entry<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    char log[2048]{};
    const char* vertex="#version 330\nlayout(location=0) in vec2 pos;layout(location=1) in vec3 tint;"
        "flat out vec3 shade;void main(){gl_Position=vec4(pos,0,1);shade=tint;}";
    const GLuint p = make();
    GLint ok = 0;
    for (int i = 0; i < 2; ++i) {
        const char* text = i ? fragment : vertex;
        const GLuint s = shader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        source(s, 1, &text, nullptr);
        compile(s);
        getShader(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            shaderLog(s, sizeof(log), nullptr, log);
            std::printf("shader %d failed %s\n", i, log);
            return 0;
        }
        attach(p, s);
        release(s);
    }
    link(p);
    getProgram(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        programLog(p, sizeof(log), nullptr, log);
        std::printf("link failed %s\n", log);
        return 0;
    }
    return p;
}

static unsigned checks, errors;

static void exercise() {
    const auto set = entry<PFNGLPROVOKINGVERTEXPROC>("glProvokingVertex");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto remove = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto gen = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto data = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto sub = entry<PFNGLBUFFERSUBDATAPROC>("glBufferSubData");
    const auto destroy = entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    const auto pointer = entry<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    const auto enable = entry<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    const auto draw = entry<PFNGLDRAWELEMENTSBASEVERTEXPROC>("glDrawElementsBaseVertex");
    const auto restart = entry<PFNGLPRIMITIVERESTARTINDEXPROC>("glPrimitiveRestartIndex");
    const auto prog = program("#version 330\nflat in vec3 shade;out vec4 color;void main(){color=vec4(shade,1.0);}");
    if (!prog) { ++errors;return; }

    const GLfloat vertices[][5] = {
        {-.75f,-.625f,1,0,0}, {.75f,-.625f,0,1,0}, {-.75f,.75f,0,0,1}
    };
    GLushort list[] = {1,1,4,5,6,1};
    GLuint b[2];
    gen(2,b);
    bind(GL_ARRAY_BUFFER,b[0]);
    data(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    bind(GL_ELEMENT_ARRAY_BUFFER,b[1]);
    data(GL_ELEMENT_ARRAY_BUFFER,sizeof(list),list,GL_DYNAMIC_DRAW);
    bind(GL_COPY_WRITE_BUFFER,b[1]);
    glViewport(0,0,16,16);
    glShadeModel(GL_FLAT);
    glDisable(GL_DITHER);
    glClearColor(0,0,0,1);
    restart(1);
    glEnable(GL_PRIMITIVE_RESTART);
    const auto rgb = reinterpret_cast<const void*>(2*sizeof(GLfloat));
    const auto offset = reinterpret_cast<const void*>(2*sizeof(GLushort));

    const GLenum conventions[] = {0,GL_FIRST_VERTEX_CONVENTION,GL_LAST_VERTEX_CONVENTION};
    for (GLenum mode : conventions) {
        if (mode) set(mode);
        GLint current=0;
        glGetIntegerv(GL_PROVOKING_VERTEX,&current);
        const auto error = glGetError();
        ++checks;
        const bool first=mode==GL_FIRST_VERTEX_CONVENTION;
        if (error || current!=GLint(first?GL_FIRST_VERTEX_CONVENTION:GL_LAST_VERTEX_CONVENTION)) {
            std::printf("mode=%x current=%x error=%x\n",mode,current,error);
            ++errors;
        }
        for (unsigned legacy=0;legacy<2;++legacy) {
            use(legacy?0:prog);
            if (legacy) {
                glEnableClientState(GL_VERTEX_ARRAY);
                glEnableClientState(GL_COLOR_ARRAY);
                glVertexPointer(2,GL_FLOAT,sizeof(vertices[0]),nullptr);
                glColorPointer(3,GL_FLOAT,sizeof(vertices[0]),rgb);
            } else {
                pointer(0,2,GL_FLOAT,0,sizeof(vertices[0]),nullptr);
                pointer(1,3,GL_FLOAT,0,sizeof(vertices[0]),rgb);
                enable(0);enable(1);
            }
            for (GLenum shape : {GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN, GL_LINES, GL_LINE_STRIP}) {
                const int count=(shape==GL_LINES || shape==GL_LINE_STRIP)?2:3;
                for (int step=0;step<5;++step) {
                    glClear(GL_COLOR_BUFFER_BIT);
                    // Keep the same EBO range, then change it through a different
                    // binding without disturbing the element array binding.
                    const bool rotate=step==3;
                    if (step>=3) {
                        const GLushort indices[][3]={{4,5,6},{5,6,4}};
                        sub(GL_COPY_WRITE_BUFFER,2*sizeof(GLushort),3*sizeof(GLushort),indices[rotate]);
                    }
                    if (!step) glDrawArrays(shape,0,count);
                    else draw(shape,count,GL_UNSIGNED_SHORT,offset,-4);
                    GLubyte pixels[16*16][4]{};
                    glReadPixels(0,0,16,16,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
                    const auto error = glGetError();
                    const unsigned slot=first?unsigned(shape==GL_TRIANGLE_FAN):unsigned(count-1);
                    const unsigned selected=(slot+rotate)%3;
                    unsigned covered=0, wrong=0;
                    for (const auto& c:pixels) if (c[0] || c[1] || c[2]) {
                        ++covered;
                        if(c[selected]!=255) ++wrong;
                    }
                    ++checks;
                    if ((error || !covered || wrong) && ++errors<10) {
                        std::printf("mode=%x legacy=%u prim=%x step=%d want=%u covered=%u wrong=%u error=%x\n",
                            mode,legacy,shape,step,selected,covered,wrong,error);
                    }
                }
            }
        }
    }
    remove(prog);
    destroy(2,b);
}

// A four-corner strip catches the odd triangle. Quads may report either
// convention, but both of their triangles must take the same color.
static void corners() {
    const auto set = entry<PFNGLPROVOKINGVERTEXPROC>("glProvokingVertex");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto remove = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto pointer = entry<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    const auto enable = entry<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    const auto prog = program("#version 330\nflat in vec3 shade;out vec4 color;void main(){color=vec4(shade,1.0);}");
    if (!prog) { ++errors; return; }
    use(prog);
    const GLfloat v[][5] = {
        {-.75f,-.75f,1,0,0}, {.75f,-.75f,0,1,0}, {-.75f,.75f,0,0,1}, {.75f,.75f,1,1,0}
    };
    pointer(0,2,GL_FLOAT,0,sizeof v[0],v[0]);
    pointer(1,3,GL_FLOAT,0,sizeof v[0],v[0]+2);
    enable(0);
    enable(1);
    glViewport(0,0,16,16);
    glDisable(GL_DITHER);
    glClearColor(0,0,0,1);
    GLboolean follows=0;
    glGetBooleanv(GL_QUADS_FOLLOW_PROVOKING_VERTEX_CONVENTION,&follows);
    ++checks;
    if (const auto error=glGetError()) {std::printf("quads %x\n",error);++errors;}
    set(GL_FIRST_VERTEX_CONVENTION);
    // OpenGL compatibility state tables put provoking mode in the lighting group.
    glPushAttrib(GL_LIGHTING_BIT);
    set(GL_LAST_VERTEX_CONVENTION);
    glPopAttrib();
    set(GL_TRIANGLE_STRIP);
    ++checks;
    if (const auto error=glGetError(); error!=GL_INVALID_ENUM) {std::printf("invalid enum %x\n",error);++errors;}
    GLint current=0;
    glGetIntegerv(GL_PROVOKING_VERTEX,&current);
    ++checks;
    if (glGetError() || current!=GL_FIRST_VERTEX_CONVENTION) {std::printf("attrib %x\n",current);++errors;}
    const GLubyte strip[]={0,1,2,3}, fan[]={0,1,3,2};
    const GLubyte adj[]={0,2,1,0,2,1,3,0}, line[]={2,0,1,3};
    const GLubyte split[]={0xff,0,1,2,0xff,0xff,1,3,2,0xff};
    entry<PFNGLPRIMITIVERESTARTINDEXPROC>("glPrimitiveRestartIndex")(0xff);
    glEnable(GL_PRIMITIVE_RESTART);
    const GLubyte pair[]={0,0,1,1,2,2, 1,1,3,3,2,2};
    for (bool first:{true,false,true}) {
        set(first?GL_FIRST_VERTEX_CONVENTION:GL_LAST_VERTEX_CONVENTION);
        auto probe=[&](GLenum mode, const GLubyte* indices, unsigned n, int a, int b, bool diagonal=false) {
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawElements(mode,n,GL_UNSIGNED_BYTE,indices);
            GLubyte pixels[16][16][4]{};
            glReadPixels(0,0,16,16,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
            auto match=[&](unsigned corner, int x, int y) {
                for (int i=0;i<3;++i) if (pixels[y][x][i]!=255*v[corner][i+2]) return false;
                return true;
            };
            ++checks;
            if (glGetError() || !match(a,diagonal?10:4,4) || !match(b,diagonal?4:11,11)) {
                std::printf("corners mode=%x first=%d want=%d/%d\n",mode,first,a,b);
                ++errors;
            }
        };
        probe(GL_TRIANGLE_STRIP,strip,4,first?0:2,first?1:3);
        probe(GL_TRIANGLE_FAN,fan,4,first?1:3,first?3:2,true);
        probe(GL_QUADS,fan,4,first&&follows?0:2,first&&follows?0:2,true);
        probe(GL_QUAD_STRIP,strip,4,first&&follows?0:3,first&&follows?0:3);
        probe(GL_POLYGON,fan,4,0,0,true);
        probe(GL_TRIANGLE_STRIP,split,sizeof split,first?0:2,first?1:2);
        probe(GL_TRIANGLES_ADJACENCY,pair,12,first?0:2,first?1:2);
        probe(GL_TRIANGLE_STRIP_ADJACENCY,adj,8,first?0:2,first?1:3);
        for (GLenum mode:{GL_LINES_ADJACENCY,GL_LINE_STRIP_ADJACENCY}) {
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawElements(mode,4,GL_UNSIGNED_BYTE,line);
            GLubyte pixels[16*16][4]{};
            glReadPixels(0,0,16,16,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
            unsigned seen=0,wrong=0;
            for (const auto& p:pixels) if (p[0] || p[1] || p[2]) {
                ++seen;
                if (p[first?0:1]!=255) ++wrong;
            }
            ++checks;
            if (glGetError() || wrong || !seen) {
                std::printf("line mode=%x first=%d covered=%u wrong=%u\n",mode,first,seen,wrong);
                ++errors;
            }
        }
    }
    use(0);
    remove(prog);
}

static void switch_contexts(HDC dc, HGLRC first, HGLRC last) {
    const auto set = entry<PFNGLPROVOKINGVERTEXPROC>("glProvokingVertex");
    for (unsigned i=0;i<6;++i) {
        if (!wglMakeCurrent(dc,i%2?last:first)) { ++errors;return; }
        if (i<2) set(i?GL_LAST_VERTEX_CONVENTION:GL_FIRST_VERTEX_CONVENTION);
        glViewport(0,0,16,16);
        glShadeModel(GL_FLAT);
        glClear(GL_COLOR_BUFFER_BIT);
        glBegin(GL_TRIANGLES);
        glColor3f(1,0,0); glVertex2f(-1,-1);
        glColor3f(0,1,0); glVertex2f(1,-1);
        glColor3f(0,0,1); glVertex2f(-1,1);
        glEnd();
        GLubyte color[4]{};
        glReadPixels(4,4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,color);
        ++checks;
        if (glGetError() || color[i%2?2:0]!=255) {
            std::printf("context %u: %u,%u,%u\n",i,color[0],color[1],color[2]);
            ++errors;
        }
    }
}

int main() {
    auto window=CreateWindowW(L"STATIC", L"GL provoking vertex", WS_POPUP, 0, 0, 96, 48,
                             nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    auto dc=window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR f{};
    f.nSize = sizeof f;
    f.nVersion = 1;
    f.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    f.iPixelType = PFD_TYPE_RGBA;
    f.cColorBits = 32;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &f), &f)) return 2;
    auto ctx=wglCreateContext(dc);
    if (!ctx || !wglMakeCurrent(dc, ctx)) return 3;
    exercise();
    auto other=wglCreateContext(dc);
    if (!other || !wglMakeCurrent(dc,other)) return 4;
    corners();
    switch_contexts(dc,ctx,other);
    wglMakeCurrent(nullptr,nullptr);
    wglDeleteContext(other);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(ctx);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::printf("checks=%u errors=%u\n", checks, errors);
    std::puts(errors ? "GL_PROVOKING_FAIL" : "GL_PROVOKING_OK");
    return errors != 0;
}
