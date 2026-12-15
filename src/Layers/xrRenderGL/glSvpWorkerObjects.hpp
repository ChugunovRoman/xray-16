#pragma once

namespace xray::render::RENDER_NAMESPACE
{
struct SDeclaration;

// R16 stage 2d: the per-context GL object layer for the scope worker.
//
// Measured on the worker context (runs 5-8 in plans/plan-svp-gl-worker-geometry.md): every draw of the scope
// recording failed with GL_INVALID_OPERATION while the FBO was correct and complete. The reason is the GL object
// model, not the render target:
//
//   * container objects - vertex array objects and program pipelines - are NOT shared between contexts even when
//     both contexts are in one share group. A name created on the primary context cannot be bound on the worker
//     (glIsVertexArray/glIsProgramPipeline answer GL_FALSE there, the bind raises GL_INVALID_OPERATION and leaves
//     the binding at 0 - which is exactly the "prog=0 pipe=0 err_before=0x502" the draw probe reported);
//   * program objects ARE shared, but their uniform storage belongs to the object, so a worker writing uniforms
//     into a program the main thread is drawing with corrupts the main view (glProgramUniform reaches the object
//     directly, see glr_constants_cache.h);
//   * buffers, textures and sampler objects are shared and are only read here, so they are used as they are.
//
// This file mirrors, lazily and on the worker thread, exactly the three per-context kinds the recording touches:
//
//   * stage programs  - a worker copy of a shared program, loaded from that program's binary (same binary, so
//                       the uniform layout, and therefore every L.location the constant table parsed on the
//                       primary context, is identical);
//   * pass programs   - a worker program pipeline built from the worker stage programs (ARB_separate_shader_objects),
//                       or a worker copy of the monolithic program when the driver has no separate shader objects;
//   * vertex arrays   - one worker VAO per vertex declaration, carrying the same attribute formats (containers,
//                       so one per context).
//
// Every translation returns the PRIMARY name unchanged when the calling thread is not the worker, so the hooks in
// the backend stay unconditional and the main render path keeps its exact behaviour. Objects are created lazily
// with a per-job budget: the first scope frames build the set over several jobs instead of hitching once.

struct SSvpWorkerObjectStats
{
    u32 programs{};   // worker copies of programs (stage programs, or monolithic pass programs)
    u32 passes{};     // worker pass programs (pipelines, or monolithic program copies)
    u32 vaos{};       // worker vertex arrays
    u32 requests{};   // translations asked for
    u32 misses{};     // translations that answered 0 (a per-job budget or a not-yet-registered pass)
    bool dead{};      // a copy could not be created at all: the geometry path must stay off
};

// True only while the SVP worker thread is inside a geometry job. Cheap (thread-local load): it is called from
// the constant upload, i.e. a dozen times per draw.
bool SvpWorkerObjectsActive();

// PRIMARY thread, from _LinkPP: remembers from which stage programs a pass program was built, so the worker can
// build its own pipeline for it. No-op when the driver has no separate shader objects (the pass is one program and
// the worker copies that program instead).
void SvpWorkerObjectsRegisterPass(GLuint pass_program, GLuint vs, GLuint ps, GLuint gs);
// PRIMARY thread: invalidate copies when a primary pass is destroyed, before its name can be reused.
void SvpWorkerObjectsForgetPass(GLuint pass_program);

// Worker thread (identity elsewhere): the worker-context object that stands for a primary-context one.
GLuint SvpWorkerObjectsProgram(GLuint primary_program);
GLuint SvpWorkerObjectsPass(GLuint primary_pass);
GLuint SvpWorkerObjectsVertexArray(SDeclaration* decl);

// Worker thread: brackets one job. BeginJob consumes a pending drop (level unload) and resets the per-job budget.
void SvpWorkerObjectsBeginJob();
void SvpWorkerObjectsEndJob();

// PRIMARY thread: everything the worker created is deleted at its next job (a new level recreates every pass and
// declaration, so the old copies would only leak) - GL object deletion needs the worker context current.
void SvpWorkerObjectsDropOnNextJob();

// Worker thread, at shutdown: delete every worker-context object, then forget the pass recipes.
void SvpWorkerObjectsDestroy();

// Any thread: counters for the log lines of the worker context.
SSvpWorkerObjectStats SvpWorkerObjectsStats();
} // namespace xray::render::RENDER_NAMESPACE
