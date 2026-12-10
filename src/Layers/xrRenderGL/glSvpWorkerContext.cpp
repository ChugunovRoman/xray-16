#include "stdafx.h"
#include "xrEngine/CameraManager.h" // Device.m_SecondViewport::IsSVPFrame - the geometry gate below

#include "Layers/xrRenderGL/glSvpWorkerContext.hpp"
#include "Layers/xrRenderGL/glSvpScopeTarget.hpp"
#include "Layers/xrRenderGL/glSvpWorkerObjects.hpp" // R16 stage 2d: per-context program/pipeline/VAO copies

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace xray::render::RENDER_NAMESPACE
{
namespace
{
// The PoC target: a small RGBA8 texture, created on the PRIMARY context and therefore visible in the
// worker's object namespace (shared group). Big enough to be a real render target, small enough to be
// irrelevant for performance.
constexpr u32 svp_poc_target_size = 64;
// Research switch (stage 2a/2b), now a runtime cvar: run the scope visibility build AND the geometry recording
// inside the worker context instead of the diagnostic marker. Console: r__svp_gl_worker_geometry (needs
// r__svp_gl_worker_ctx 2). Runtime on purpose - this path is still being brought up (with the local target state it
// produced GL_INVALID_OPERATION err_rec=0x502 on every job and the pooled dsgraph then crashed inside build_subspace,
// _purecall at r__dsgraph_build.cpp:2194), so it must be flippable without a rebuild of the render.
inline bool svp_worker_geometry_enabled() { return ps_r__svp_gl_worker_geometry != 0; }


struct SvpWorkerCtx
{
    // Primary-thread state.
    SDL_Window* window{};
    SDL_GLContext context{};
    GLuint target_texture{};   // created on the primary context, shared into the worker's namespace
    GLuint read_fbo{};         // primary-thread readback FBO
    GLuint worker_fbo{};       // context-local: created and used only by the worker thread
    std::thread thread;

    // One job in flight at most: main arms a job, the worker renders it and publishes a fence.
    std::mutex mtx;
    std::condition_variable job_cv;   // main -> worker: a job is waiting
    std::condition_variable done_cv;  // worker -> main: the fence is published
    bool job_pending{};
    bool job_in_flight{};
    bool sync_ready{};
    bool exit_requested{};
    u32 job_index{};
    GLsync job_sync{};
    // Stage 2c ownership of the scope pass's dsgraph: allocated by the MAIN thread at arm time (see
    // SvpWorkerCtxFrameBegin) and released by it at the join point; the worker only borrows the pointer.
    R_dsgraph_structure* job_ds{};
    u32 job_ctx_id{};
    u32 jobs_finished{};
    // True when the fence published above belongs to a job that actually recorded the scope G-buffer twins. The main
    // thread must not skip its own recording (or its own clear) for a frame whose fence came from a marker-only job.
    bool has_geometry{};
    // R16 stage 2b: the first job of a fresh context builds the worker's copies of every program (glProgramBinary ->
    // driver JIT), its pipelines and its VAOs - the expensive one. Set by SvpWorkerCtxCreate, cleared by the arm that
    // actually queued that job, so BeginSecondVPCalculateParallel can join it before the main pass issues anything.
    bool first_job_pending{};

    u32 join_logged{};
    // Diagnostics.
    bool created{};
    bool failed{};
    bool logged_failure{};
    u32 jobs{};
    u32 verified{};
    u32 mismatched{};
    u32 missed{};
    u8 last_pixel[4]{};
};

SvpWorkerCtx g_svp;
// The worker-side render target (context-local FBO/VAO + the shared texture it draws into).
OglSvpScopeTarget g_svp_scope;

// ---------------------------------------------------------------------------------------------------------------------
// The worker: owns the third context for the whole thread life. Nothing of the scene is rendered here yet -
// the job clears the shared target in the worker's OWN FBO and publishes a fence for the main thread.
// ---------------------------------------------------------------------------------------------------------------------
namespace
{
// Same contract as SVPWorkerRenderGuard in r2_R_calculate.cpp: the worker id is published only while the worker
// renders, and cleared when the job ends. g_svp_worker_thread_id / svp_worker_is_current_thread() are ENGINE_API
// (xrEngine/device.h), so this needs no new interface and no header outside this translation unit.
struct SvpWorkerIdGuard
{
    SvpWorkerIdGuard() { g_svp_worker_thread_id.store(std::this_thread::get_id(), std::memory_order_relaxed); }
    ~SvpWorkerIdGuard() { g_svp_worker_thread_id.store(std::thread::id{}, std::memory_order_relaxed); }
};
} // namespace

void SvpWorkerBody()
{
    if (SDL_GL_MakeCurrent(g_svp.window, g_svp.context) != 0)
    {
        Msg("! SVP GL worker ctx: could not make the worker context current: %s", SDL_GetError());
        return;
    }
#ifdef _WIN32
    // The job now overlaps the MAIN pass (armed in BeginSecondVPCalculateParallel, see the crash fix), i.e. exactly the
    // window where the engine runs its own parallel static render tasks. On a CPU-bound scene the worker then competes
    // for a core with the frame's critical path, which showed up as a slower MAIN pass (`main render` 3.7-6.7 ms) and a
    // lower overall FPS. Below-normal priority makes the frame win every contest; the job has a whole main pass to
    // finish in, so it does not need the cores urgently.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif


    for (;;)
    {
        u32 index = 0;
        // The dsgraph armed by the main thread for THIS job (borrowed, see SvpWorkerCtxFrameBegin).
        R_dsgraph_structure* job_ds = nullptr;
        {
            std::unique_lock<std::mutex> lock(g_svp.mtx);
            g_svp.job_cv.wait(lock, [] { return g_svp.exit_requested || g_svp.job_pending; });
            if (g_svp.exit_requested)
                break;
            g_svp.job_pending = false;
            index = g_svp.job_index;
            job_ds = g_svp.job_ds;
        }

        // Publishes this thread's id for the duration of ONE job: the game-side render callbacks compare it with
        // their own thread and go no-op on the worker (GameObject.cpp:1626, SkeletonAnimated.cpp:90,
        // LightTrack.cpp:393). Without it the worker executes game code that assumes the main thread.
        SvpWorkerIdGuard worker_id_guard;
        // Did THIS job record the scope G-buffer? Published with the fence, so the main thread knows whether the twins
        // hold a recording it can light (see SvpWorkerCtxWaitFence).
        bool recorded_geometry = false;

        // R16 stage 2d: from here on every backend call of this thread goes through the per-context object layer
        // (worker copies of programs, pipelines and vertex arrays) and a pending drop from a level unload is executed.
        // It is paired with SvpWorkerObjectsEndJob() right before the fence is published, and it runs for the marker
        // path too, so a drop is never missed.
        SvpWorkerObjectsBeginJob();

        // When a scope target is attached, the worker draws into it: its FBO/VAO are context-local objects, so
        // they are created here, on the worker context, by the first job. Otherwise this stays the stage-1 PoC.
        if (g_svp_scope.HasAttachment())
        {
            if (g_svp_scope.EnsureCreated())
            {
                g_svp_scope.Bind();
                // Stage 2a/2b: the scope visibility build AND the geometry recording run here, in the worker
                // context, into the worker's own FBO. Lighting/combine stay on the main thread (stage 2b).
                // The dsgraph is BORROWED: armed by the main thread in SvpWorkerCtxFrameBegin and released by it
                // after SvpWorkerCtxWaitJob. The job itself never allocates or releases a pool context - the pool
                // is main-thread state reset by cleanup_contexts() at every frame end, and a reset under a running
                // job is exactly the _purecall crash (r__dsgraph_build.cpp:2194) seen when this path was switched
                // on before the ownership was fixed. With the flag off, mode 2 keeps its measured FPS win and
                // draws the diagnostic marker in the lens.
                // R16 stage 2d: the per-context object layer can refuse to work (no program binaries on this driver):
                // from then on the geometry path stays off for the whole session instead of drawing the main view's
                // objects, and the marker is drawn exactly as with the switch off.
                if (svp_worker_geometry_enabled() && job_ds && !SvpWorkerObjectsStats().dead)
                {
                    R_dsgraph_structure& ds = *job_ds;

                    // Per-JOB baseline: stat.render.calls accumulates for the life of the pooled backend, so the
                    // number that matters is the delta this job produced, not the running total.
                    const u32 ctx_slot = ds.cmd_list.context_id;
                    // Full Invalidate(), not ResetDeferredCache(): the latter leaves the PROGRAM cache (pp/vs/ps)
                    // untouched (R_Backend_Runtime.cpp:256-283), and on GL set_Pass binds a program ONLY through P->pp
                    // (set_VS/set_PS are no-ops). With a stale pp the whole recording ran with nothing bound
                    // (probe: prog=0 pipe=0 at every draw -> GL_INVALID_OPERATION). Invalidate() resets context_id to
                    // IMM_CTX_ID, so our own slot is restored right after.
                    ds.cmd_list.Invalidate();
                    ds.cmd_list.context_id = ctx_slot;
                    // Baselines AFTER the cache reset: Invalidate() may zero the backend counters.
                    const u32 draws0 = ds.cmd_list.stat.render.calls;
                    // Drain whatever an earlier phase left behind, so each code below belongs to ITS phase.
                    while (glGetError() != GL_NO_ERROR) {}
                    RImplementation.r_main.calculate_into(ds, &RImplementation.svp_calc_params);
                    const GLenum err_calc = glGetError();
                    // The scope twin ids travelled here as raw GLuints (CRender::svp_gl_scope_tex): the worker must not
                    // read svp_seed_rt - the arm point runs after release_svp_seed_targets() and the job overlaps the next
                    // frame's capture (that null dereference was the crash in record_second_vp_geometry_into).
                    RImplementation.record_second_vp_geometry_into(ds, /*worker_targets=*/true, g_svp_scope.TwinWidth(),
                        g_svp_scope.TwinHeight(), g_svp_scope.Fbo(), g_svp_scope.TwinTextures());
                    recorded_geometry = true; // the fence published below belongs to a job that wrote the twins
                    const GLenum err_rec = glGetError();
                    if ((index % 240) == 0)
                    {
                        const SRVPCalcParams& p = RImplementation.svp_calc_params;
                        const SSvpWorkerObjectStats objects = SvpWorkerObjectsStats();
                        Msg("* SVP worker scope: fov=%.2f pos=(%.1f %.1f %.1f) vp=%ux%u sector=%u ds=%u draws=%u "
                            "err_calc=0x%x err_rec=0x%x objects=%u/%u/%u misses=%u",
                            p.fov, p.view_pos.x, p.view_pos.y, p.view_pos.z, p.width, p.height, p.sector_id,
                            g_svp.job_ctx_id, (ds.cmd_list.stat.render.calls - draws0), u32(err_calc), u32(err_rec),
                            objects.passes, objects.programs, objects.vaos, objects.misses);
                    }
                    // The recording left a GL error: dump what is bound on the worker context. prog=0 or vao=0 explain a
                    // GL_INVALID_OPERATION on a draw, draw_fbo != the scope FBO means the pass hit someone else's surface,
                    // tex2d == the lens texture means a feedback loop.
                    if (err_rec != GL_NO_ERROR && (index % 240) == 0)
                    {
                        GLint prog = -1, vao = -1, draw_fbo = -1, tex2d = -1;
                        glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
                        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
                        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
                        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2d);
                        Msg("* SVP worker scope state: prog=%d vao=%d draw_fbo=%d tex2d=%d scope_fbo=%u status=0x%x",
                            prog, vao, draw_fbo, tex2d, g_svp_scope.Fbo(),
                            u32(glCheckFramebufferStatus(GL_FRAMEBUFFER)));
                    }
                }
                else
                {
                    // Geometry requested but no dsgraph armed (alloc_context failed, or no scope target): report it
                    // instead of silently drawing the marker - a silent fallback is indistinguishable from a bug.
                    if (svp_worker_geometry_enabled() && (index % 240) == 0)
                        Msg("! SVP GL worker ctx: r__svp_gl_worker_geometry is on but no scope dsgraph is armed - "
                            "marker only (target attached: %d)",
                            g_svp_scope.HasAttachment() ? 1 : 0);
                    g_svp_scope.EnsureDrawObjects();
                    g_svp_scope.DrawDiagnosticTriangle(f32(index & 7) * 0.125f);
                }
                g_svp_scope.Unbind();
            }
        }
        else
        {
            // Stage 1 PoC: context-local FBO on a texture created by the primary context, frame-dependent colour.
            if (!g_svp.worker_fbo)
            {
                glGenFramebuffers(1, &g_svp.worker_fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, g_svp.worker_fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_svp.target_texture, 0);
                const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
                if (status != GL_FRAMEBUFFER_COMPLETE)
                    Msg("! SVP GL worker ctx: worker FBO incomplete (0x%x)", u32(status));
            }

            glBindFramebuffer(GL_FRAMEBUFFER, g_svp.worker_fbo);
            glViewport(0, 0, svp_poc_target_size, svp_poc_target_size);
            // A frame-dependent colour: the main thread verifies that it reads THIS frame's value, which is the
            // whole point of the PoC (the value must travel from the worker's queue to the primary queue).
            glClearColor(f32(index & 0xFF) / 255.f, f32((index >> 8) & 0xFF) / 255.f, 0.25f, 1.f);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        // The producer side must flush explicitly: GL_SYNC_FLUSH_COMMANDS_BIT on the consumer never flushes
        // another context's queue.
        // R16 stage 2d: the job is done recording - leave the per-context object layer before the fence is published,
        // so no translation can run outside a job (the drop of a level unload is executed at the next BeginJob).
        SvpWorkerObjectsEndJob();
        glFlush();
        GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

        {
            std::lock_guard<std::mutex> lock(g_svp.mtx);
            g_svp.job_sync = sync;
            g_svp.sync_ready = true;
            g_svp.has_geometry = recorded_geometry;
            ++g_svp.jobs_finished;
        }
        g_svp.done_cv.notify_all(); // two waiters: FrameEnd (the fence) and WaitJob (the join)
    }

    if (g_svp.worker_fbo)
    {
        glDeleteFramebuffers(1, &g_svp.worker_fbo);
        g_svp.worker_fbo = 0;
    }
    SvpWorkerObjectsDestroy(); // worker context is still current here: every worker-copy object is deleted
    g_svp_scope.DestroyWorkerObjects(); // worker context is still current here
    SDL_GL_MakeCurrent(nullptr, nullptr);
}
} // namespace

bool SvpWorkerCtxEnabled()
{
    return g_svp.created;
}

bool SvpWorkerCtxCreate()
{
    if (g_svp.created)
        return true;
    if (g_svp.failed || !ps_r__svp_gl_worker_ctx)
        return false;

    // Every GL call below must come from the primary context.
    if (GEnv.Render && GEnv.Render->GetCurrentContext() != IRender::PrimaryContext &&
        HW.MakeContextCurrent(IRender::PrimaryContext) != 0)
    {
        Msg("! SVP GL worker ctx: primary context is not current: %s", SDL_GetError());
        g_svp.failed = true;
        return false;
    }

    // A separate hidden window: two GL contexts on the same HWND cannot reliably be current in different
    // threads (WGL: resource in use), which is exactly what the loader context already works around.
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
    g_svp.window = SDL_CreateWindow("XR_GL_SvpWorker", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1, 1,
        SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
    if (!g_svp.window)
    {
        Msg("! SVP GL worker ctx: could not create the hidden window: %s", SDL_GetError());
        g_svp.failed = true;
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
        return false;
    }

    g_svp.context = SDL_GL_CreateContext(g_svp.window);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    if (!g_svp.context)
    {
        Msg("! SVP GL worker ctx: could not create the shared worker context: %s", SDL_GetError());
        SDL_DestroyWindow(g_svp.window);
        g_svp.window = nullptr;
        g_svp.failed = true;
        return false;
    }

    // SDL makes a newly created context current; the frame must keep rendering into the primary one.
    HW.MakeContextCurrent(IRender::PrimaryContext);

    // The PoC render target, created here on the primary context: textures/buffers belong to the shared
    // group, so the worker can attach it to its own FBO.
    glGenTextures(1, &g_svp.target_texture);
    glBindTexture(GL_TEXTURE_2D, g_svp.target_texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, svp_poc_target_size, svp_poc_target_size, 0, GL_RGBA,
        GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    g_svp.thread = std::thread(SvpWorkerBody);
    g_svp.created = true;
    // The first job after this point pays for the worker's copies of every program/pipeline/VAO (see the member).
    g_svp.first_job_pending = true;
    Msg("* SVP GL worker ctx: third shared context created (%ux%u PoC target), worker thread started",
        svp_poc_target_size, svp_poc_target_size);
    return true;
}

bool SvpWorkerCtxEnsureStarted()
{
    // Called from CHW::BeginScene on every frame with r__svp_gl_worker_ctx 2. Creating a shared GL context plus its
    // thread costs ~120 ms on NVIDIA; paying that lazily inside the first scope frame made the player see a hitch
    // exactly when he first looked through the lens (and the frame around it came out half-drawn). Here it lands on
    // the first frame of the level instead, where a one-off stall is expected. Idempotent and free afterwards.
    if (g_svp.created)
        return true;
    return SvpWorkerCtxCreate();
}

bool SvpWorkerCtxFirstJobPending()
{
    // Main thread only (the flag is set by Create and cleared by the arm, both on the primary thread).
    return g_svp.created && g_svp.first_job_pending;
}

void SvpWorkerCtxOnDeviceReset()
{
    if (!g_svp.created)
        return;

    // A job of the previous frame must be over before the primary context starts recreating its objects.
    if (!SvpWorkerCtxWaitJob(/*timeout_ms=*/200))
        Msg("! SVP GL worker ctx: device reset while a job is still running - the next arm joins it");
    // Every translation the worker holds (primary program -> its own copy, pipeline, VAO) now points at objects that
    // were destroyed or, worse, at names the driver gave to other objects after the reset. The next job drops them in
    // its own context and builds them again.
    SvpWorkerObjectsDropOnNextJob();
    {
        std::lock_guard<std::mutex> lock(g_svp.mtx);
        // That rebuild is the expensive job (see SvpWorkerCtxFirstJobPending): no overlap with the main pass for it.
        g_svp.first_job_pending = true;
        // The fence of the last job belongs to the pre-reset surfaces: nothing in the twins may be trusted this frame.
        g_svp.has_geometry = false;
    }
    Msg("* SVP GL worker ctx: device reset - worker object cache dropped, the next job rebuilds it unoverlapped");
}

void SvpWorkerCtxDestroy()
{
    if (!g_svp.created)
        return;

    {
        std::lock_guard<std::mutex> lock(g_svp.mtx);
        g_svp.exit_requested = true;
        g_svp.job_pending = true; // wake a parked worker
    }
    g_svp.job_cv.notify_one();
    if (g_svp.thread.joinable())
        g_svp.thread.join();
    // The renderer is going away: the pool is reset by the teardown, so the borrowed context is only dropped
    // here, never handed back (release_context after a device destroy would touch freed state).
    g_svp.job_ds = nullptr;
    g_svp.job_ctx_id = 0;

    if (GEnv.Render)
        HW.MakeContextCurrent(IRender::PrimaryContext);

    if (g_svp.job_sync)
    {
        glDeleteSync(g_svp.job_sync); // sync objects live in the shared group
        g_svp.job_sync = nullptr;
    }
    if (g_svp.read_fbo)
    {
        glDeleteFramebuffers(1, &g_svp.read_fbo);
        g_svp.read_fbo = 0;
    }
    if (g_svp.target_texture)
    {
        glDeleteTextures(1, &g_svp.target_texture);
        g_svp.target_texture = 0;
    }
    if (g_svp.context)
    {
        SDL_GL_DeleteContext(g_svp.context);
        g_svp.context = nullptr;
    }
    if (g_svp.window)
    {
        SDL_DestroyWindow(g_svp.window);
        g_svp.window = nullptr;
    }

    Msg("* SVP GL worker ctx: stopped - %u jobs, %u verified, %u mismatched, %u missed",
        g_svp.jobs, g_svp.verified, g_svp.mismatched, g_svp.missed);
    g_svp.created = false;
    g_svp.job_in_flight = false;
    g_svp.sync_ready = false;
    g_svp.exit_requested = false;
    g_svp.job_pending = false;
    // The joined worker may have exited with a job it never finished: keep the counters consistent so the first
    // WaitJob after a device reset does not wait for a job that will never complete.
    g_svp.jobs_finished = g_svp.jobs;
}
void SvpWorkerCtxFrameBegin()
{
    if (!g_svp.created && !SvpWorkerCtxCreate())
        return;

    // Say it once whenever the switch changes. Without this a silently inactive geometry path looks exactly like a
    // broken render - that is how the first run of the cvar looked: not a single "* SVP worker scope" line.
    {
        static int s_last_geometry = -1;
        const int geometry = svp_worker_geometry_enabled() ? 1 : 0;
        if (geometry != s_last_geometry)
        {
            s_last_geometry = geometry;
            Msg("* SVP GL worker ctx: geometry %s (r__svp_gl_worker_geometry %d)", geometry ? "ON" : "OFF", geometry);
        }
    }

    // Safety net: the primary join is at the end of CRender::Render() (the latest point of the frame body, before
    // the pool reset). A frame path that never reaches it (main menu, aborted level) must still not leave the
    // previous job's dsgraph behind - the arm below overwrites the handle and would leak the context.
    // Short timeout on purpose: the primary join (end of CRender::Render) has already done the waiting, this only
    // covers frame paths that never reach it, and a long wait here would hitch Present.
    SvpWorkerCtxWaitJob(/*timeout_ms=*/5);

    std::lock_guard<std::mutex> lock(g_svp.mtx);
    if (g_svp.job_in_flight)
    {
        // The previous job was not consumed yet: skip this frame instead of overwriting a target the GPU
        // may still be reading. The slot is released by the next FrameEnd.
        ++g_svp.missed;
        return;
    }
    g_svp.job_index = ++g_svp.jobs;
    g_svp.job_in_flight = true;
    g_svp.sync_ready = false;

    // Stage 2c: the scope pass runs on the worker, so its dsgraph is allocated HERE - on the main thread, right
    // before the wake - and released by SvpWorkerCtxWaitJob once the job is over. Two reasons for that ownership:
    // the pool is main-thread state (the worker must never alloc/release into it), and the context has to be
    // created after this frame's cleanup_contexts() but released before the next one - exactly the window between
    // this arm and the join at the end of the following frame's Render().
    g_svp.job_ds = nullptr;
    g_svp.job_ctx_id = 0;
    // R16 stage 2d: hand the scope twin set to the worker while its refs are still alive on this thread. The job runs
    // later (right after this arm) and must not read CRender::svp_seed_rt itself - by then release_svp_seed_targets()
    // has run and the next frame may be re-capturing the array.
    if (svp_worker_geometry_enabled())
    {
        g_svp_scope.AttachTwinTargets(RImplementation.svp_gl_scope_w, RImplementation.svp_gl_scope_h,
            RImplementation.svp_gl_scope_tex);
    }
    else
    {
        // Geometry switched off (or never on): drop the twin set, otherwise EnsureCreated keeps seeing it and stops
        // attaching the lens texture that the diagnostic marker draws into.
        g_svp_scope.AttachTwinTargets(0, 0, nullptr);
    }
    // Geometry runs ONLY on a real SVP frame. Outside one (level load, teardown, menu) the job would walk spatial
    // data the main thread is about to free - that is the crash seen at startup: SvpWorkerBody -> calculate_into ->
    // build_subspace -> q_frustum -> walker::walk (ISpatial_q_frustum.cpp:33), with no join point to stop it.
    // The cvar is persisted, so it can be on long before the first scope frame.
    if (svp_worker_geometry_enabled() && g_svp_scope.HasAttachment() && g_svp_scope.HasTwinTargets() &&
        Device.m_SecondViewport.IsSVPFrame())
    {
        // alloc_cmd_list=true: GL has no deferred command lists (svp_record_available() is false), but the flag ALSO
        // sets cmd_list.context_id = id instead of IMM_CTX_ID. Without it every per-context table the backend keeps is
        // the MAIN pass's slot, i.e. the worker writes where the main thread reads - the flicker and the FPS drop seen
        // with the geometry path on. One id per job, released at the join.
        const u32 ds_id = RImplementation.alloc_context(/*alloc_cmd_list=*/true);
        if (ds_id != R_dsgraph_structure::INVALID_CONTEXT_ID)
        {
            g_svp.job_ds = &RImplementation.get_context(ds_id);
            g_svp.job_ctx_id = ds_id;
        }
        else if ((g_svp.jobs % 240) == 0)
            Msg("! SVP GL worker ctx: no free dsgraph context for the scope job");
    }
    // R16 stage 2b: this arm queued the job that builds the worker's objects - the caller joins it right away
    // (SvpWorkerCtxFirstJobPending was read before this call), so the flag has done its job.
    if (g_svp.first_job_pending)
    {
        g_svp.first_job_pending = false;
        Msg("* SVP GL worker ctx: first job - the caller joins it before the main pass (worker objects are built here)");
    }
    g_svp.job_pending = true;
    g_svp.job_cv.notify_one();
}

void SvpWorkerCtxFrameEnd()
{
    if (!g_svp.created)
        return;

    GLsync sync = nullptr;
    u32 index = 0;
    {
        std::unique_lock<std::mutex> lock(g_svp.mtx);
        if (!g_svp.job_in_flight)
            return;
        if (!g_svp.sync_ready &&
            !g_svp.done_cv.wait_for(lock, std::chrono::milliseconds(2), [] { return g_svp.sync_ready; }))
        {
            // The worker is late: keep the slot, the next FrameEnd consumes this fence. No overwrite risk.
            ++g_svp.missed;
            return;
        }
        sync = g_svp.job_sync;
        g_svp.job_sync = nullptr;
        g_svp.sync_ready = false;
        index = g_svp.job_index;
        g_svp.job_in_flight = false;
    }

    // GPU-side ordering only: the primary queue waits for the worker's commands before anything it submits
    // after this point reads the target. The CPU must NOT block here - that is the whole point of the fence.
    if (!sync) // nothing usable was published: no GPU dependency to place
        return;

    glWaitSync(sync, 0, GL_TIMEOUT_IGNORED);
    glDeleteSync(sync);

    // Verification is deliberately rare: glReadPixels stalls the pipeline, so it must not run per frame.
    // With a scope target attached (mode 2) the PoC texture is no longer drawn into, so there is nothing to verify.
    if (g_svp_scope.HasAttachment() || (index % 120) != 0)
        return;

    GLint prev_read = 0;
    GLint prev_draw = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_draw);

    if (!g_svp.read_fbo)
    {
        glGenFramebuffers(1, &g_svp.read_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, g_svp.read_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_svp.target_texture, 0);
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_svp.read_fbo);
    u8 pixel[4]{};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(prev_read));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(prev_draw));

    const u8 want_r = u8(index & 0xFF);
    const u8 want_g = u8((index >> 8) & 0xFF);
    if (pixel[0] == want_r && pixel[1] == want_g)
        ++g_svp.verified;
    else
        ++g_svp.mismatched;
    g_svp.last_pixel[0] = pixel[0];
    g_svp.last_pixel[1] = pixel[1];
    g_svp.last_pixel[2] = pixel[2];

}

bool SvpWorkerCtxWaitJob(int timeout_ms)
{
    if (!g_svp.created)
        return true;

    {
        std::unique_lock<std::mutex> lock(g_svp.mtx);
        const u32 armed = g_svp.jobs;
        if (g_svp.jobs_finished < armed)
        {
            const bool finished = g_svp.done_cv.wait_for(
                lock, std::chrono::milliseconds(timeout_ms), [armed] { return g_svp.jobs_finished >= armed; });
            if (!finished)
            {
                // Never free the dsgraph of a RUNNING job: the pool must not be touched while the worker records
                // into it. The handle is kept; the next call (the arm path of the following frame) retries.
                // No warning when nothing is held: on the first frames the worker thread is still initialising its
                // context (SDL_GL_MakeCurrent + driver warm-up) and there is no dsgraph to protect - only a stall
                // with a borrowed dsgraph is worth reporting (it means the pool cannot be released in time).
                if (g_svp.job_ds)
                    Msg("! SVP GL worker ctx: job %u of %u still running after %d ms - dsgraph %u kept", armed,
                        g_svp.jobs_finished, timeout_ms, g_svp.job_ctx_id);
                return false;
            }
        }
        // Diagnostics (about every 1200 frames): proof in the log that the join runs and never has to free the
        // dsgraph of a live job. Printed once per armed job - both call sites (frame end and the arm path) can see
        // the same counter value, which is what produced the duplicate lines in the first run of this build.
        if (g_svp.jobs != 0 && (g_svp.jobs % 1200) == 0 && g_svp.join_logged != g_svp.jobs)
        {
            g_svp.join_logged = g_svp.jobs;
            Msg("* SVP GL worker ctx: joined job %u/%u, dsgraph %s", armed, g_svp.jobs_finished,
                g_svp.job_ds ? "released" : "none");
        }
        if (g_svp.job_ds)
        {
            // CPU-side the job is over (the GPU fence is separate), so the borrowed pool context can go back
            // before the frame-end cleanup_contexts() resets the pool under it.
            RImplementation.release_context(g_svp.job_ctx_id);
            g_svp.job_ds = nullptr;
            g_svp.job_ctx_id = 0;
        }
    }
    return true;
}

void SvpWorkerCtxAttachScopeTarget(u32 width, u32 height, GLuint color_tex)
{
    // Main thread, primary context. Only the id travels: the texture belongs to the shared namespace and stays
    // owned by the primary context, while the FBO that will use it is created later by the worker. Called every frame
    // with the same target - the call is idempotent.
    g_svp_scope.AttachColorTexture(width, height, color_tex);
}

bool SvpWorkerCtxScopeTargetReady()
{
    return g_svp_scope.HasAttachment() && g_svp_scope.FboValid();
}

bool SvpWorkerCtxWaitFence()
{
    if (!g_svp.created)
        return false;

    // Main thread, primary context. The fence is NOT consumed here: SvpWorkerCtxFrameEnd (HW.Present) owns it and deletes
    // it. Waiting twice on one GLsync is legal - both waits queue behind the worker's commands and the later one is a
    // no-op by then. This is what makes the scope lighting read the G-buffer the worker recorded, and it keeps the CPU
    // free: the wait is a GPU-side dependency, not a block.
    GLsync sync = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_svp.mtx);
        if (!g_svp.sync_ready || !g_svp.has_geometry)
            return false; // no recording of the twins was published (first frame, or the geometry switch is off)
        sync = g_svp.job_sync;
    }
    if (!sync)
        return false;
    glWaitSync(sync, 0, GL_TIMEOUT_IGNORED);
    return true;
}
} // namespace xray::render::RENDER_NAMESPACE
