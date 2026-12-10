#pragma once

namespace xray::render::RENDER_NAMESPACE
{
// R16 stage 1 (PoC): a THIRD GL context that shares the object namespace with the primary one, owned by
// a persistent worker thread - the GL counterpart of the DX11 deferred context. Nothing of the scene is
// rendered on it yet: the worker clears a small shared texture in its OWN FBO, publishes a GLsync, and
// the main thread does a GPU-side glWaitSync on it and reads one pixel back. That proves the whole
// ownership chain (context per thread, shared objects, context-local FBO/VAO, fence hand-over) before
// any real pass is moved there.
//
// Enabled by r__svp_gl_worker_ctx 1 (default 0). Every entry point below must be called from the main
// thread with the PRIMARY context current, except the worker body itself.

// True when the cvar is on and the context was created successfully.
bool SvpWorkerCtxEnabled();

// Creates the hidden window + shared context and starts the worker thread. Primary context must be
// current. Safe to call repeatedly; returns false (and logs once) if the chain is unavailable.
bool SvpWorkerCtxCreate();

// R16 stage 2b: create the context on the first frame with r__svp_gl_worker_ctx 2 instead of waiting for the first
// scope frame (see the comment on the definition). Idempotent.
bool SvpWorkerCtxEnsureStarted();

// R16 stage 2b: vid_restart (Device.Reset) recreates every render target and every shader program in the SAME GL
// context, so every object the worker translated (primary program -> its own copy, pipeline, VAO) is stale - the
// primary names now belong to other objects. The first scope frame after the restart then drew with pipeline 0
// (probe: pipe=0 pipe_local=0, GL_INVALID_VALUE 0x501) and the lens showed a stale/garbage image.
// Waits for an outstanding job, drops the worker's caches and makes the next job run without overlap (it rebuilds them).
void SvpWorkerCtxOnDeviceReset();

// True while the first job of a fresh context is still ahead: that job builds the worker's copies of programs,
// pipelines and VAOs, so the arm path joins it immediately instead of overlapping it with the main pass.
bool SvpWorkerCtxFirstJobPending();

// Stops the worker, deletes every GL object it owned and the context itself.
void SvpWorkerCtxDestroy();

// One job: hands the worker a frame index, does not block. No-op when disabled.
void SvpWorkerCtxFrameBegin();

// R16 stage 2d: the GPU side of the hand-over. The worker's recording of THIS frame's scope G-buffer was kicked in the
// PREVIOUS frame's Present(), so the main thread only has to order its own commands behind it - no CPU wait.
// Returns true only when a fence really was published, i.e. when the twins hold a recording this frame can light. The
// caller uses that to fall back to its own recording (and to its own clear) on the first scope frame or right after the
// worker was switched on - otherwise the pass would light whatever the twins happened to hold.
bool SvpWorkerCtxWaitFence();
// Main side of the hand-over: GPU-side wait for the worker's fence, one-pixel verification, release of
// the job slot. No-op when disabled.
void SvpWorkerCtxFrameEnd();

// Main side of the job join (stage 2c): waits (CPU-side, not the GPU fence) until every armed job has finished,
// then releases the dsgraph the job borrowed. Must be called from the main thread inside the frame body, BEFORE
// D3DXRenderBase::End() -> cleanup_contexts() resets the pool under a still-running job. Returns false when the
// worker did not finish within timeout_ms - the dsgraph is then KEPT and the next call retries.
bool SvpWorkerCtxWaitJob(int timeout_ms);


// Binds the shared colour texture (owned by the primary context) as the worker's render target and switches the
// worker job from the PoC clear to a real draw into it. Main thread, primary context. Passing 0 detaches.
void SvpWorkerCtxAttachScopeTarget(u32 width, u32 height, GLuint color_tex);

// True when a scope target is attached and its worker-side FBO exists.
bool SvpWorkerCtxScopeTargetReady();

} // namespace xray::render::RENDER_NAMESPACE
