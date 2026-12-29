#pragma once

#include "Common/Noncopyable.hpp"
#include "xrCore/Threading/Lock.hpp"
#include "xrCore/Threading/ScopeLock.hpp"
#include "xrEngine/Render.h"
#include <SDL_video.h>

namespace xray::render::RENDER_NAMESPACE
{
/** Single lock for cross-thread GL work on shared loader / primary contexts (textures, buffers, etc.). */
Lock& OglGpuUploadLock();

/**
 * If the current thread does not hold the primary GL context, bind the secondary shared "loader"
 * context so GL calls are valid. Restores previous binding on destruction.
 */
class OglUploadContext final : Noncopyable
{
    SDL_Window* previousWindow{};
    SDL_GLContext previousContext{};
    bool mustRestore{ false };

public:
    OglUploadContext();
    bool ok() const;
    ~OglUploadContext();
};

/** Lock + OglUploadContext (mutex released only after GL state is restored). */
class OglGpuScope final : Noncopyable
{
    ScopeLock m_mux;
    OglUploadContext ctx;

public:
    OglGpuScope();
    bool ok() const { return ctx.ok(); }
};

/**
 * Release builds compile CHK_GL away, so a failing GL call stays unnoticed until the next glGetError
 * (usually the texture loader's, which then reports an unrelated file as "Invalid 2D texture").
 * A checkpoint drains the current context's error flag at a known point and logs which two checkpoints
 * of this thread the error appeared between. Cheap: one glGetError.
 */
void GlCheckpoint(pcstr where, pcstr detail = nullptr);
// After an error at a frame checkpoint every draw is checked too, with its pipeline name, until this frame.
extern thread_local u32 g_gl_draw_trace_until;
// Return the first error of this worker phase, including errors already logged by checkpoints.
u32 GlTakePhaseError();
} // namespace xray::render::RENDER_NAMESPACE
