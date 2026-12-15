#include "stdafx.h"

#include "Layers/xrRender/BufferUtils.h" // ApplyVertexDeclarationFormat
#include "Layers/xrRender/ResourceManager.h" // SDeclaration (dcl, dcl_code)
#include "Layers/xrRenderGL/glSvpWorkerObjects.hpp"

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace xray::render::RENDER_NAMESPACE
{
namespace
{
// Per-job budget. The first scope frame with the geometry switch on would otherwise copy every program and every
// vertex declaration of the level in one job, i.e. a visible hitch. The rest of the set is built over the
// following jobs; until then a translation answers 0, the draw of that pass is skipped and the reason is counted.
constexpr u32 svp_objects_per_job = 32;

// "This thread is the scope worker inside a geometry job": a thread-local load on the hot path (the constant
// upload asks once per constant write). The main thread never sets it, so every translation below is identity
// there and the main render path is untouched.
thread_local bool t_active = false;
thread_local u32 t_created_this_job = 0;
thread_local u32 t_misses_this_job = 0;
// One-entry cache of the program translation: the constant upload of one pass writes a dozen uniforms of the
// same program in a row.
thread_local GLuint t_last_primary = 0;
thread_local GLuint t_last_worker = 0;

struct SWorkerPassRecipe
{
    GLuint vs{};
    GLuint ps{};
    GLuint gs{};
};

// Written by the primary thread when a pass program is linked, read by the worker when it builds its copy.
std::mutex g_recipe_mtx;
std::unordered_map<GLuint, SWorkerPassRecipe> g_recipes;

// Worker-thread only (created, read and deleted inside a job): no locking needed.
std::unordered_map<GLuint, GLuint> g_wprograms; // primary program -> worker copy
std::unordered_map<GLuint, GLuint> g_wpasses;   // primary pass program -> worker pipeline / program copy
std::unordered_map<GLuint, GLuint> g_wvaos;     // primary VAO -> worker VAO

// Between the threads: the primary thread asks for a drop, the worker performs it at its next job (deleting GL
// objects needs the worker context current) - and the counters the log lines print.
std::atomic<bool> g_drop_pending{ false };
std::atomic<bool> g_dead{ false };
std::atomic<u32> g_programs{ 0 };
std::atomic<u32> g_passes{ 0 };
std::atomic<u32> g_vaos{ 0 };
std::atomic<u32> g_requests{ 0 };
std::atomic<u32> g_misses{ 0 };

void count_miss()
{
    ++t_misses_this_job;
    g_misses.fetch_add(1, std::memory_order_relaxed);
}

// A copy that cannot be made at all (no program binary support, a broken binary) is not a warm-up: the whole
// geometry path stays off, loudly, instead of drawing the main view with foreign objects.
void mark_dead(pcstr reason)
{
    if (!g_dead.exchange(true, std::memory_order_relaxed))
        Msg("! SVP GL worker objects: %s - the scope geometry stays off (r__svp_gl_worker_geometry has no effect)",
            reason);
}

void drop_worker_objects()
{
    // Worker context is current here.
    for (const auto& entry : g_wpasses)
    {
        GLuint object = entry.second;
        if (!object)
            continue;
        if (GLAD_GL_ARB_separate_shader_objects)
            glDeleteProgramPipelines(1, &object);
        // Monolithic passes alias g_wprograms; that map owns their deletion.
    }
    for (const auto& entry : g_wprograms)
    {
        GLuint object = entry.second;
        if (object)
            glDeleteProgram(object);
    }
    for (const auto& entry : g_wvaos)
    {
        GLuint object = entry.second;
        if (object)
            glDeleteVertexArrays(1, &object);
    }
    g_wpasses.clear();
    g_wprograms.clear();
    g_wvaos.clear();
    t_last_primary = 0;
    t_last_worker = 0;
}

// True for every sampler type this engine can bind as a texture stage.
bool is_sampler_type(GLenum type)
{
    switch (type)
    {
    case GL_SAMPLER_1D:
    case GL_SAMPLER_2D:
    case GL_SAMPLER_3D:
    case GL_SAMPLER_CUBE:
    case GL_SAMPLER_1D_SHADOW:
    case GL_SAMPLER_2D_SHADOW:
    case GL_SAMPLER_1D_ARRAY:
    case GL_SAMPLER_2D_ARRAY:
    case GL_SAMPLER_1D_ARRAY_SHADOW:
    case GL_SAMPLER_2D_ARRAY_SHADOW:
    case GL_SAMPLER_2D_MULTISAMPLE:
    case GL_SAMPLER_2D_MULTISAMPLE_ARRAY:
    case GL_SAMPLER_CUBE_SHADOW:
    case GL_SAMPLER_CUBE_MAP_ARRAY:
    case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:
    case GL_INT_SAMPLER_1D:
    case GL_INT_SAMPLER_2D:
    case GL_INT_SAMPLER_3D:
    case GL_INT_SAMPLER_CUBE:
    case GL_INT_SAMPLER_2D_ARRAY:
    case GL_UNSIGNED_INT_SAMPLER_1D:
    case GL_UNSIGNED_INT_SAMPLER_2D:
    case GL_UNSIGNED_INT_SAMPLER_3D:
    case GL_UNSIGNED_INT_SAMPLER_CUBE:
    case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
        return true;
    default:
        return false;
    }
}

// Samplers are the ONE kind of constant that has to travel with the program copy.
//
// Every other uniform is re-sent by the recording on each pass (set_Pass -> set_Constants -> R_constants, which reaches the
// WORKER program through SvpWorkerObjectsProgram in glr_constants_cache.h). A sampler's texture UNIT, though, is assigned
// exactly once - when the engine parses the program's uniforms at link time (glr_constants.cpp:
// glProgramUniform1i(C->samp.program, C->samp.location, C->samp.index)) - and never again. Uniform storage is not part of
// a program binary, so a copy loaded with glProgramBinary keeps the shader default (unit 0) for every sampler: each
// texture lookup then reads whatever sits on unit 0. Position survived that (it comes from vertex attributes, no
// sampling) while the albedo came out black - exactly the "scope geometry present but completely black, no light changes
// it" picture of run 14, confirmed by the G-buffer readback (A0 filled, A1 empty).
void copy_sampler_units(GLuint source, GLuint destination)
{
    GLint max_length = 0;
    GLint uniform_count = 0;
    glGetProgramiv(source, GL_ACTIVE_UNIFORM_MAX_LENGTH, &max_length);
    glGetProgramiv(source, GL_ACTIVE_UNIFORMS, &uniform_count);
    if (max_length <= 0 || uniform_count <= 0)
        return;

    static xr_vector<char> s_name; // worker thread only
    s_name.resize(size_t(max_length) + 1);

    for (GLint i = 0; i < uniform_count; ++i)
    {
        GLsizei length = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(source, GLuint(i), GLsizei(max_length + 1), &length, &size, &type, s_name.data());
        if (!is_sampler_type(type))
            continue;

        const GLint location = glGetUniformLocation(source, s_name.data());
        if (location < 0)
            continue;

        GLint unit = 0;
        glGetUniformiv(source, location, &unit); // the stage the engine assigned on the primary context
        glProgramUniform1i(destination, location, unit);
    }

}

// A worker-context copy of a shared program object. Programs belong to the share group, but their uniform storage
// is part of the object, so the worker must not write into the one the main thread is drawing with. The binary
// keeps the linked interface, therefore every uniform location the constant table parsed on the primary context
// stays valid for the copy.
GLuint copy_program(GLuint primary)
{
    if (!GLAD_GL_ARB_get_program_binary)
    {
        mark_dead("the driver cannot return program binaries (GL_ARB_get_program_binary is missing)");
        return 0;
    }

    GLint length = 0;
    glGetProgramiv(primary, GL_PROGRAM_BINARY_LENGTH, &length);
    if (length <= 0)
    {
        mark_dead("a linked program returned no binary");
        return 0;
    }

    static xr_vector<u8> s_binary; // worker thread only
    s_binary.resize(size_t(length));

    GLsizei written = 0;
    GLenum format = 0;
    glGetProgramBinary(primary, length, &written, &format, s_binary.data());
    if (written <= 0)
    {
        mark_dead("a program binary could not be read back");
        return 0;
    }

    const GLuint copy = glCreateProgram();
    if (!copy)
        return 0;
    if (glObjectLabel)
        glObjectLabel(GL_PROGRAM, copy, -1, "svp_worker");
    // Separable only where the engine links separable stage programs in the first place (see GLCompileShader); on a
    // driver without ARB_separate_shader_objects the pname does not exist and the copy is a plain monolith.
    if (GLAD_GL_ARB_separate_shader_objects)
        glProgramParameteri(copy, GL_PROGRAM_SEPARABLE, GL_TRUE);
    glProgramBinary(copy, format, s_binary.data(), written);

    GLint status = GL_FALSE;
    glGetProgramiv(copy, GL_LINK_STATUS, &status);
    if (status == GL_FALSE)
    {
        glDeleteProgram(copy);
        mark_dead("a program binary did not load on the worker context");
        return 0;
    }
    // The binary carries the code, not the uniform values: samplers must be re-pointed at their stages explicitly.
    copy_sampler_units(primary, copy);
    return copy;
}

// The worker copy of one program, created on demand. 0 means "not this job" (budget) or "not possible" (dead).
GLuint worker_program(GLuint primary)
{
    const auto known = g_wprograms.find(primary);
    if (known != g_wprograms.end())
        return known->second;

    if (t_created_this_job >= svp_objects_per_job)
    {
        count_miss();
        return 0;
    }

    const GLuint copy = copy_program(primary);
    if (!copy)
    {
        if (!g_dead.load(std::memory_order_relaxed))
            count_miss();
        return 0;
    }

    ++t_created_this_job;
    g_programs.fetch_add(1, std::memory_order_relaxed);
    g_wprograms.emplace(primary, copy);
    return copy;
}

// The worker pass program: a pipeline over the worker stage programs (ARB_separate_shader_objects), or - on a
// driver without separate shader objects - a copy of the monolithic program, which then also serves as the program
// the constant upload writes into.
GLuint worker_pass(GLuint primary)
{
    const auto known = g_wpasses.find(primary);
    if (known != g_wpasses.end())
        return known->second;

    if (t_created_this_job >= svp_objects_per_job)
    {
        count_miss();
        return 0;
    }

    if (!GLAD_GL_ARB_separate_shader_objects)
    {
        const GLuint copy = worker_program(primary);
        if (copy)
        {
            g_wpasses.emplace(primary, copy);
            ++g_passes;
            return copy;
        }
        return 0;
    }

    SWorkerPassRecipe recipe{};
    {
        std::lock_guard<std::mutex> lock(g_recipe_mtx);
        const auto found = g_recipes.find(primary);
        if (found == g_recipes.end())
        {
            // Not linked (or not registered yet): a miss, but not a failure - the next job retries.
            count_miss();
            return 0;
        }
        recipe = found->second;
    }

    GLuint vs = 0;
    GLuint ps = 0;
    GLuint gs = 0;
    if (recipe.vs && !(vs = worker_program(recipe.vs)))
        return 0;
    if (recipe.ps && !(ps = worker_program(recipe.ps)))
        return 0;
    if (recipe.gs && !(gs = worker_program(recipe.gs)))
        return 0;

    GLuint pipeline = 0;
    glGenProgramPipelines(1, &pipeline);
    if (!pipeline)
        return 0;
    if (glObjectLabel)
        glObjectLabel(GL_PROGRAM_PIPELINE, pipeline, -1, "svp_worker");
    if (vs)
        glUseProgramStages(pipeline, GL_VERTEX_SHADER_BIT, vs);
    if (ps)
        glUseProgramStages(pipeline, GL_FRAGMENT_SHADER_BIT, ps);
    if (gs)
        glUseProgramStages(pipeline, GL_GEOMETRY_SHADER_BIT, gs);

    ++t_created_this_job;
    ++g_passes;
    g_wpasses.emplace(primary, pipeline);
    return pipeline;
}
} // namespace

bool SvpWorkerObjectsActive() { return t_active; }

void SvpWorkerObjectsRegisterPass(GLuint pass_program, GLuint vs, GLuint ps, GLuint gs)
{
    if (!pass_program || !GLAD_GL_ARB_separate_shader_objects)
        return;

    std::lock_guard<std::mutex> lock(g_recipe_mtx);
    g_recipes[pass_program] = { vs, ps, gs };
}

void SvpWorkerObjectsForgetPass(GLuint pass_program)
{
    std::lock_guard<std::mutex> lock(g_recipe_mtx);
    g_recipes.erase(pass_program);
    g_drop_pending.store(true, std::memory_order_relaxed);
}

GLuint SvpWorkerObjectsProgram(GLuint primary_program)
{
    if (!t_active || !primary_program)
        return primary_program;

    g_requests.fetch_add(1, std::memory_order_relaxed);

    if (primary_program == t_last_primary && t_last_worker)
        return t_last_worker;

    const GLuint worker = worker_program(primary_program);
    if (!worker)
        return 0; // Never write uniforms into the main view's shared program.

    t_last_primary = primary_program;
    t_last_worker = worker;
    return worker;
}

GLuint SvpWorkerObjectsPass(GLuint primary_pass)
{
    if (!t_active || !primary_pass)
        return primary_pass;

    g_requests.fetch_add(1, std::memory_order_relaxed);
    const GLuint worker = worker_pass(primary_pass);
    // 0 is a valid answer here: the caller binds nothing and its draws are skipped, while the main thread keeps
    // the only copy that matters. It never means "use the primary object" - that one is not shared.
    return worker;
}

GLuint SvpWorkerObjectsVertexArray(SDeclaration* decl)
{
    if (!decl)
        return 0;
    if (!t_active)
        return decl->dcl;

    g_requests.fetch_add(1, std::memory_order_relaxed);

    const auto known = g_wvaos.find(decl->dcl);
    if (known != g_wvaos.end())
        return known->second;

    if (t_created_this_job >= svp_objects_per_job)
    {
        count_miss();
        return 0;
    }

    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    if (!vao)
        return 0;
    if (glObjectLabel)
        glObjectLabel(GL_VERTEX_ARRAY, vao, -1, "svp_worker");

    // The attribute formats are VAO state, so they have to be replayed into this context's own VAO. Without
    // GL_ARB_vertex_attrib_binding they live in the pointer calls of set_Vertices instead, which run on the worker
    // anyway, and the VAO stays empty on purpose.
    GLint previous_vao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous_vao);
    glBindVertexArray(vao);
    if (GLAD_GL_ARB_vertex_attrib_binding)
        ApplyVertexDeclarationFormat(decl->dcl_code.data());
    glBindVertexArray(GLuint(previous_vao));

    ++t_created_this_job;
    g_vaos.fetch_add(1, std::memory_order_relaxed);
    g_wvaos.emplace(decl->dcl, vao);
    return vao;
}

void SvpWorkerObjectsBeginJob()
{
    t_active = true;
    t_created_this_job = 0;
    t_misses_this_job = 0;
    t_last_primary = 0;
    t_last_worker = 0;

    if (g_drop_pending.exchange(false, std::memory_order_relaxed))
        drop_worker_objects();
}

void SvpWorkerObjectsEndJob()
{

    t_active = false;
    t_created_this_job = 0;
    t_misses_this_job = 0;
    t_last_primary = 0;
    t_last_worker = 0;
}

void SvpWorkerObjectsDropOnNextJob()
{
    g_drop_pending.store(true, std::memory_order_relaxed);

    // Device reset keeps material programs alive. Their recipes are removed only with the primary pass.
}

void SvpWorkerObjectsDestroy()
{
    // The worker thread is leaving and its context is still current.
    drop_worker_objects();
    std::lock_guard<std::mutex> lock(g_recipe_mtx);
    g_recipes.clear();
}

SSvpWorkerObjectStats SvpWorkerObjectsStats()
{
    SSvpWorkerObjectStats stats;
    stats.programs = g_programs.load(std::memory_order_relaxed);
    stats.passes = g_passes.load(std::memory_order_relaxed);
    stats.vaos = g_vaos.load(std::memory_order_relaxed);
    stats.requests = g_requests.load(std::memory_order_relaxed);
    stats.misses = g_misses.load(std::memory_order_relaxed);
    stats.dead = g_dead.load(std::memory_order_relaxed);
    return stats;
}
} // namespace xray::render::RENDER_NAMESPACE
