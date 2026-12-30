#include "stdafx.h"

#include "Layers/xrRenderGL/glUploadContext.hpp"

namespace xray::render::RENDER_NAMESPACE
{
namespace
{
Lock s_oglGpuUploadLock;
}

Lock& OglGpuUploadLock() { return s_oglGpuUploadLock; }

OglUploadContext::OglUploadContext()
{
    if (!GEnv.Render)
        return;
    if (GEnv.Render->GetCurrentContext() == IRender::PrimaryContext)
        return;
    if (GEnv.Render->GetCurrentContext() == IRender::HelperContext)
        return;
    if (!HW.HasLoaderContext())
    {
        Msg("! OpenGL: no shared loader context; cannot issue GL from this thread");
        return;
    }
    previousWindow = SDL_GL_GetCurrentWindow();
    previousContext = SDL_GL_GetCurrentContext();
    mustRestore = true;
    int err = HW.MakeContextCurrent(IRender::HelperContext);
    if (err != 0)
    {
        for (int i = 0; i < 64; ++i)
        {
            SDL_Delay(1);
            err = HW.MakeContextCurrent(IRender::HelperContext);
            if (err == 0)
                break;
        }
    }
    if (err != 0)
    {
        Msg("! OpenGL: could not bind shared loader context: %s", SDL_GetError());
        return;
    }
}

bool OglUploadContext::ok() const
{
    if (!GEnv.Render)
        return false;
    const IRender::RenderContext c = GEnv.Render->GetCurrentContext();
    return c == IRender::PrimaryContext || c == IRender::HelperContext;
}

OglUploadContext::~OglUploadContext()
{
    if (mustRestore && SDL_GL_MakeCurrent(previousWindow, previousContext) != 0)
        Msg("! OpenGL: could not restore the previous context: %s", SDL_GetError());
}

OglGpuScope::OglGpuScope() : m_mux(&OglGpuUploadLock()) {}

namespace
{
// the last checkpoint this thread passed, with its detail (a shader, a texture), and the one before the error
thread_local string_path t_gl_last_checkpoint = "context start";

pcstr GlErrorName(GLenum error)
{
    switch (error)
    {
    case GL_INVALID_ENUM: return "INVALID_ENUM";
    case GL_INVALID_VALUE: return "INVALID_VALUE";
    case GL_INVALID_OPERATION: return "INVALID_OPERATION";
    case GL_INVALID_FRAMEBUFFER_OPERATION: return "INVALID_FRAMEBUFFER_OPERATION";
    case GL_OUT_OF_MEMORY: return "OUT_OF_MEMORY";
    default: return "unknown";
    }
}
} // namespace

thread_local u32 g_gl_draw_trace_until = 0;
static thread_local GLenum t_checkpoint_error = GL_NO_ERROR;

u32 GlTakePhaseError()
{
    GLenum first = t_checkpoint_error;
    t_checkpoint_error = GL_NO_ERROR;
    for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError())
        if (first == GL_NO_ERROR)
            first = error;
    return first;
}

void GlCheckpoint(pcstr where, pcstr detail)
{
    const GLenum error = glGetError();
    string_path previous;
    xr_strcpy(previous, t_gl_last_checkpoint);
    xr_sprintf(t_gl_last_checkpoint, "%s%s%s", where, detail ? ": " : "", detail ? detail : "");
    if (error == GL_NO_ERROR)
        return;
    if (t_checkpoint_error == GL_NO_ERROR)
        t_checkpoint_error = error;
    // one call can set several flags; all of them belong to the same span
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {}
    // trace the draws of the next frames to name the one that fails (the frame checkpoints only bound a pass)
    if (Device.dwFrame >= g_gl_draw_trace_until)
        g_gl_draw_trace_until = Device.dwFrame + 120;

    // the first three of every span and code, then every 1000th
    static Lock s_lock;
    static xr_map<xr_string, u32> s_seen;
    u32 count;
    {
        ScopeLock guard(&s_lock);
        string_path key;
        xr_sprintf(key, "%s|%s|%x", previous, where, error);
        count = ++s_seen[key];
    }
    if (count <= 3 || count % 1000 == 0)
        Msg("! [gl] 0x%x %s between '%s' and '%s' (frame %u, %u time(s))", error, GlErrorName(error), previous,
            t_gl_last_checkpoint, Device.dwFrame, count);
}
} // namespace xray::render::RENDER_NAMESPACE
