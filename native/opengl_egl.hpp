#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>

namespace hondows::gl {
struct Egl {
    void* library;
    PFNEGLGETPROCADDRESSPROC get_proc = symbol<PFNEGLGETPROCADDRESSPROC>("eglGetProcAddress");
    PFNEGLGETDISPLAYPROC get_display = symbol<PFNEGLGETDISPLAYPROC>("eglGetDisplay");
    PFNEGLGETPLATFORMDISPLAYPROC get_platform_display = symbol<PFNEGLGETPLATFORMDISPLAYPROC>("eglGetPlatformDisplay");
    PFNEGLINITIALIZEPROC initialize = symbol<PFNEGLINITIALIZEPROC>("eglInitialize");
    PFNEGLBINDAPIPROC bind_api = symbol<PFNEGLBINDAPIPROC>("eglBindAPI");
    PFNEGLCHOOSECONFIGPROC choose_config = symbol<PFNEGLCHOOSECONFIGPROC>("eglChooseConfig");
    PFNEGLCREATECONTEXTPROC create_context = symbol<PFNEGLCREATECONTEXTPROC>("eglCreateContext");
    PFNEGLCREATEPBUFFERSURFACEPROC create_pbuffer = symbol<PFNEGLCREATEPBUFFERSURFACEPROC>("eglCreatePbufferSurface");
    PFNEGLMAKECURRENTPROC make_current = symbol<PFNEGLMAKECURRENTPROC>("eglMakeCurrent");
    PFNEGLDESTROYSURFACEPROC destroy_surface = symbol<PFNEGLDESTROYSURFACEPROC>("eglDestroySurface");
    PFNEGLDESTROYCONTEXTPROC destroy_context = symbol<PFNEGLDESTROYCONTEXTPROC>("eglDestroyContext");
    PFNEGLTERMINATEPROC terminate = symbol<PFNEGLTERMINATEPROC>("eglTerminate");
    PFNEGLGETERRORPROC get_error = symbol<PFNEGLGETERRORPROC>("eglGetError");

    explicit Egl(void* handle) : library(handle) {}

    template<typename T> T symbol(const char* name) const
    {
        return reinterpret_cast<T>(dlsym(library, name));
    }

    bool usable(bool surfaceless) const
    {
        return get_proc && (surfaceless ? get_platform_display != nullptr : get_display != nullptr) &&
            initialize && bind_api && choose_config && create_context && create_pbuffer &&
            make_current && destroy_surface && destroy_context && terminate && get_error;
    }
};

} // namespace hondows::gl
