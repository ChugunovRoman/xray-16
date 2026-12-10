#pragma once

namespace xray::render::RENDER_NAMESPACE
{
// R16 stage 2a: the immutable inputs the scope view needs. Filled on the MAIN thread from Device BEFORE the
// worker job is armed, then read-only for the whole job: the worker must never read Device, because the main
// thread keeps rendering its own camera through the very same frame.
struct SSvpScopeSnapshot
{
    Fmatrix view;            // Device.mView at snapshot time
    Fmatrix project;         // the scope projection (BuildSecondVPProjection)
    Fmatrix full_transform;  // project * view
    Fvector view_pos;        // Device.vCameraPosition
    u32 width{};             // Device.dwWidth
    u32 height{};            // Device.dwHeight
    u32 sector_id{};         // RImplementation.last_sector_id at snapshot time
};

// Fills the snapshot from Device. Main thread only, primary context not required.
void SvpScopeSnapshotFill(SSvpScopeSnapshot& snapshot, const Fmatrix& scope_project);

// R16 stage 2a: the worker-side render target for the scope pass.
//
// Framebuffer objects are NOT shared between GL contexts, so the FBO here is created lazily on the WORKER
// thread, in the worker context. The colour attachment is a texture created on the primary context: textures
// (and buffers) live in the shared namespace, so the worker can attach that id to its own FBO.
//
// The class does no rendering itself - it only owns the worker-local FBO/VAO and the viewport state, so the
// existing render code can bind it instead of the singleton CRenderTarget.
class OglSvpScopeTarget
{
public:
    // Main thread, primary context: remember the shared colour texture the scope pass must render into.
    // The id is not touched by GL here - the object already exists on the primary context.
    void AttachColorTexture(u32 width, u32 height, GLuint color_tex);
    bool HasAttachment() const { return m_color_tex != 0 && m_width != 0 && m_height != 0; }
    GLuint ColorTexture() const { return m_color_tex; }
    u32 Width() const { return m_width; }
    u32 Height() const { return m_height; }
    // R16 stage 2d: the scope TWIN set (position, normal, colour, accumulator, depth) as raw GL texture ids, copied on
    // the MAIN thread from CRender::svp_gl_scope_tex while its refs are alive. The worker attaches them to its own
    // framebuffer object, so it must not read svp_seed_rt: the arm point runs after release_svp_seed_targets() and the
    // job overlaps the next frame's capture (null dereference + data race, see the plan).
    void AttachTwinTargets(u32 width, u32 height, const u32* textures);
    bool HasTwinTargets() const { return m_twin_tex[0] != 0 && m_twin_tex[4] != 0; }
    const u32* TwinTextures() const { return m_twin_tex; }
    u32 TwinWidth() const { return m_twin_w; }
    u32 TwinHeight() const { return m_twin_h; }

    // Worker thread, worker context: create the FBO/VAO there (which is why this must not be called from the
    // main thread) and attach the shared texture. Returns false if the attachment is incomplete.
    bool EnsureCreated();
    // Worker thread, worker context: only binds our FBO and sets the viewport - the diagnostic draw lives in
    // DrawDiagnosticTriangle(), so this stays usable once the real scope pass is moved here.
    void Bind() const;
    // Worker thread: leave nothing of ours bound (the caller re-binds what it needs next).
    void Unbind() const;

    // R16 stage 2a proof that the worker context can actually DRAW into the shared texture: clears our target
    // and draws one coloured triangle with a program compiled in the worker context. The game image is not
    // touched - the outcome is visible in rt_secondVP only, which is what a later step will feed to the lens.
    void DrawDiagnosticTriangle(float phase);
    void EnsureDrawObjects();
    void DestroyDrawObjects();

    // Deletes the worker-local objects. Worker thread + worker context, or after the worker has stopped.
    void DestroyWorkerObjects();

    bool FboValid() const { return m_fbo_valid; }
    bool VaoValid() const { return m_vao != 0; }
    // The worker-context FBO id. Valid only with the worker context current - that is what the raw-GL u_setrt needs.
    GLuint Fbo() const { return m_fbo; }

private:
    u32 m_twin_tex[5]{};    // shared twin textures, ids only (owned by the PRIMARY context)
    u32 m_twin_w{};
    u32 m_twin_h{};

private:
    GLuint m_color_tex{};   // shared, owned by the primary context (not deleted here)
    u32 m_width{};
    u32 m_height{};
    GLuint m_fbo{};         // worker-local
    GLuint m_vao{};         // worker-local (VAOs are not shared either)
    bool m_fbo_valid{};
    GLuint m_program{};     // worker-local: compiled from inline GLSL in the worker context
    GLuint m_vbo{};         // worker-local: the diagnostic triangle
    bool m_draw_ready{};
};
} // namespace xray::render::RENDER_NAMESPACE
