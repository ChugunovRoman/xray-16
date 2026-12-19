#include "stdafx.h"
#include "r__sync_point.h"

#include "QueryHelper.h"

// r__gl_sync_point_poll (declared in xrEngine/Render.h). Declared here at global scope, exactly like the definition in
// xr_ioc_cmd.cpp - this layer does not include xrEngine headers.
extern ENGINE_API int ps_r__gl_sync_point_poll;

#ifdef USE_OGL
#include <chrono>
#include <thread>
#endif

namespace xray::render::RENDER_NAMESPACE
{
#ifdef USE_OGL
// Assert this just in case
static_assert(sizeof(void*) == sizeof(GLsync), "void* is used instead of GLsync, sizes should match");

void R_sync_point::Create()
{
    // Nothing to create up front: the fences are made by End() (see the polling mode below).
}

void R_sync_point::Destroy()
{
    for (u32 i = 0; i < HW.Caps.iGPUNum; ++i)
    {
        if (q_sync_point[i])
        {
            glDeleteSync((GLsync)q_sync_point[i]);
            q_sync_point[i] = nullptr;
        }
    }
}

bool R_sync_point::Wait(u32 wait_sleep, u64 timeout)
{
    ZoneScoped;

    if (!ps_r__gl_sync_point_poll)
    {
        // Historical GL behaviour: arm a fence right here and block the CPU until the GPU consumed everything
        // submitted so far - a full queue drain. Measured 0.2 ms in the main pass and 0.6 ms in the scope pass,
        // because the GPU is always about one pass behind at this point.
        if (q_sync_point[q_sync_count]) // left behind by the poll mode (cvar switched at runtime): free it first
        {
            glDeleteSync((GLsync)q_sync_point[q_sync_count]);
            q_sync_point[q_sync_count] = nullptr;
        }
        CHK_GL(q_sync_point[q_sync_count] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0));

        const auto status = glClientWaitSync((GLsync)q_sync_point[q_sync_count],
            GL_SYNC_FLUSH_COMMANDS_BIT, timeout * 1000 * 1000);

        bool result = false;
        switch (status)
        {
        case GL_ALREADY_SIGNALED:
        case GL_CONDITION_SATISFIED:
            result = true;
            break;

        case GL_TIMEOUT_EXPIRED:
            // This is bad, but we skip it.
            break;

        case GL_WAIT_FAILED:
            Log("! R_sync_point::Wait raised GL_WAIT_FAILED");
            [[fallthrough]];
        default:
            NODEFAULT;
        }
        return result;
    }

    // r__gl_sync_point_poll 1 (default): the DX11 semantics - poll the fence End() armed at the same point of the
    // PREVIOUS frame instead of draining the queue. Nothing submitted after that fence has to be finished, so the
    // CPU normally finds it signalled and the GPU keeps a frame of work in flight.
    const GLsync sync = (GLsync)q_sync_point[q_sync_count];
    if (!sync)
        return true; // nothing armed yet (first frame)

    // The driver may still hold the batch that contains this fence; without a flush the poll below could spin until the
    // timeout. glFlush() only hands the commands to the GPU, it does not wait.
    glFlush();
    const auto t0 = std::chrono::steady_clock::now();
    for (;;)
    {
        // Poll only: without GL_SYNC_FLUSH_COMMANDS_BIT this never submits, it just checks. The commands were flushed
        // once above, so the fence is reachable by the GPU.
        const GLenum status = glClientWaitSync(sync, 0, 0);
        if (status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED)
            return true;
        if (status == GL_WAIT_FAILED)
        {
            Log("! R_sync_point::Wait raised GL_WAIT_FAILED (poll mode)");
            return false;
        }
        const u64 elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (elapsed_ms > timeout)
            return false;
        // wait_sleep is in milliseconds (same contract as the DX11 branch's Sleep): never busy-spin on the yield alone.
        if (wait_sleep)
            std::this_thread::sleep_for(std::chrono::milliseconds(wait_sleep));
        else
            std::this_thread::yield();
    }
}

void R_sync_point::End()
{
    q_sync_count = (q_sync_count + 1) % HW.Caps.iGPUNum;
    if (q_sync_point[q_sync_count])
    {
        glDeleteSync((GLsync)q_sync_point[q_sync_count]);
        q_sync_point[q_sync_count] = nullptr;
    }
    // Poll mode needs a fence armed HERE (the same frame point the DX11 query is armed at); the historical mode armed
    // its fence inside Wait() instead, so it leaves this index empty.
    if (ps_r__gl_sync_point_poll)
        CHK_GL(q_sync_point[q_sync_count] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0));
}
#elif defined(USE_DX11)
void R_sync_point::Create()
{
    for (u32 i = 0; i < HW.Caps.iGPUNum; ++i)
        R_CHK(CreateQuery((ID3DQuery**)&q_sync_point[i], D3D_QUERY_EVENT));
    // Prevent error on first get data
    CHK_DX(EndQuery((ID3DQuery*)q_sync_point[0]));
}

void R_sync_point::Destroy()
{
    for (u32 i = 0; i < HW.Caps.iGPUNum; ++i)
        R_CHK(ReleaseQuery((ID3DQuery*)q_sync_point[i]));
}

bool R_sync_point::Wait(u32 wait_sleep, u64 timeout)
{
    ZoneScoped;
    CTimer T;
    T.Start();
    BOOL result = FALSE;
    HRESULT hr = S_FALSE;
    while ((hr = GetData((ID3DQuery*)q_sync_point[q_sync_count], &result, sizeof(result))) == S_FALSE)
    {
        if (!SwitchToThread())
            Sleep(wait_sleep);
        if (T.GetElapsed_ms() > timeout)
        {
            HW.NoteSyncTimeout();
            result = FALSE;
            break;
        }
    }
    return result;
}

void R_sync_point::End()
{
    q_sync_count = (q_sync_count + 1) % HW.Caps.iGPUNum;
    CHK_DX(EndQuery((ID3DQuery*)q_sync_point[q_sync_count]));
}
#else
#   error No graphics API selected or enabled!
#endif
} // namespace xray::render::RENDER_NAMESPACE
