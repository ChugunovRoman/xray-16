#pragma once

namespace xray::render::RENDER_NAMESPACE
{
// Persistent shared GL context for the diagnostic job (mode 1) and scope geometry (mode 2).
// Entry points run on the main thread with the primary context current; only the worker body
// owns the worker context. The renderer owns the scope graph and every shared render target.

// True when the cvar is on and the context was created successfully.
bool SvpWorkerCtxEnabled();

// Creates the hidden window + shared context and starts the worker thread. Primary context must be
// current. Safe to call repeatedly; returns false (and logs once) if the chain is unavailable.
bool SvpWorkerCtxCreate();

// R16 stage 2b: create the context on the first frame with r__svp_gl_worker_ctx 2 instead of waiting for the first
// scope frame (see the comment on the definition). Idempotent.
bool SvpWorkerCtxEnsureStarted();

// Joins outstanding work, orders the GPU queues and invalidates worker copies for device reset.
// Live primary shader programs keep their pass recipes. The next job rebuilds copies without overlap.
void SvpWorkerCtxOnDeviceReset();

// True while the first job of a fresh context is still ahead: that job builds the worker's copies of programs,
// pipelines and VAOs, so the arm path joins it immediately instead of overlapping it with the main pass.
bool SvpWorkerCtxFirstJobPending();

// Stops the worker, deletes every GL object it owned and the context itself.
void SvpWorkerCtxDestroy();

// Arms one job. The optional scope graph remains owned by CRender until the scope pass finishes.
// Returns false when disabled, unavailable, or still busy.
struct R_dsgraph_structure;
bool SvpWorkerCtxFrameBegin(R_dsgraph_structure* dsgraph = nullptr);

// Orders the primary GPU queue after the current job, including a partial/failed recording.
// Call after WaitJob. Returns true only when the job produced usable scope geometry.
bool SvpWorkerCtxWaitFence();
// Main side of the hand-over: GPU-side wait for the worker's fence, one-pixel verification, release of
// the job slot. Also consumes outstanding work after the cvar is switched off.
void SvpWorkerCtxFrameEnd();

// Joins all armed CPU work without releasing the borrowed scope graph. A negative timeout waits
// until completion and is required before resetting graphs, snapshots, targets, or scene objects.
// A timed-out caller must retain every resource the job can touch.
bool SvpWorkerCtxWaitJob(int timeout_ms);


// Binds the shared colour texture (owned by the primary context) as the worker's render target and switches the
// worker job from the PoC clear to a real draw into it. Main thread, primary context. Passing 0 detaches.
void SvpWorkerCtxAttachScopeTarget(u32 width, u32 height, GLuint color_tex);

// True when a scope target is attached and its worker-side FBO exists.
bool SvpWorkerCtxScopeTargetReady();

} // namespace xray::render::RENDER_NAMESPACE
