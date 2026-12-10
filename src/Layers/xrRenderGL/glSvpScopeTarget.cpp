#include "stdafx.h"

#include "Layers/xrRenderGL/glSvpScopeTarget.hpp"

namespace xray::render::RENDER_NAMESPACE
{
void SvpScopeSnapshotFill(SSvpScopeSnapshot& snapshot, const Fmatrix& scope_project)
{
    // Snapshot the camera once, on the main thread, BEFORE the worker is armed: from here on the worker reads
    // this copy and never Device, because the main thread renders its own camera through the same frame.
    snapshot.view = Device.mView;
    snapshot.project = scope_project;
    snapshot.full_transform.mul(scope_project, Device.mView);
    snapshot.view_pos = Device.vCameraPosition;
    snapshot.width = Device.dwWidth;
    snapshot.height = Device.dwHeight;
    snapshot.sector_id = RImplementation.last_sector_id;
}

void OglSvpScopeTarget::AttachColorTexture(u32 width, u32 height, GLuint color_tex)
{
    // Main thread. Only the id is remembered: the texture lives in the shared namespace and is owned by the
    // primary context, so nothing is deleted or created here. A CHANGED attachment forces the worker to re-check
    // its own FBO on the next job; an identical one is a no-op (this is called every frame).
    if (m_color_tex == color_tex && m_width == width && m_height == height)
        return;
    m_color_tex = color_tex;
    m_width = width;
    m_height = height;
    m_fbo_valid = false;
}

void OglSvpScopeTarget::AttachTwinTargets(u32 width, u32 height, const u32* textures)
{
    // Main thread, ids only (see the header): the twins are shared objects owned by the primary context, so nothing is
    // created or deleted here. A changed set invalidates the worker's own FBO, which re-attaches on the next job.
    bool changed = (m_twin_w != width || m_twin_h != height);
    for (u32 i = 0; i < 5 && !changed; ++i)
        changed = (m_twin_tex[i] != (textures ? textures[i] : 0u));
    if (!changed)
        return;

    m_twin_w = width;
    m_twin_h = height;
    for (u32 i = 0; i < 5; ++i)
        m_twin_tex[i] = textures ? textures[i] : 0u;
    m_fbo_valid = false;
}

bool OglSvpScopeTarget::EnsureCreated()
{
    if (!HasAttachment())
        return false;

    // FBOs and VAOs are context-local: they must be created with the WORKER context current, which is exactly
    // why this is called from the worker job and not from AttachColorTexture().
    if (!m_fbo)
        glGenFramebuffers(1, &m_fbo);
    if (!m_vao)
        glGenVertexArrays(1, &m_vao);

    // Only the diagnostic marker path owns the attachment: it draws into the lens texture. When the twin set is handed
    // over (scope geometry on the worker), the recording attaches the G-buffer twins itself - and this raw attach would
    // leave the lens texture on COLOR_ATTACHMENT0 behind the backend's back, i.e. the geometry job would clear and draw
    // into the lens (the black lens of run 12).
    if (!m_fbo_valid && !HasTwinTargets())
    {
        GLint prev_draw = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_draw);

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_color_tex, 0);
        const GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(prev_draw));

        m_fbo_valid = (status == GL_FRAMEBUFFER_COMPLETE);
        if (!m_fbo_valid)
            Msg("! SVP scope target: FBO incomplete (0x%x) - the scope pass cannot run on the worker", u32(status));
    }
    // With twins the FBO's real completeness is checked by record_second_vp_geometry_into, after it attaches them.
    return HasTwinTargets() || m_fbo_valid;
}

void OglSvpScopeTarget::Bind() const
{
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo);
    glViewport(0, 0, GLsizei(m_width), GLsizei(m_height));
    glBindVertexArray(m_vao);
}

void OglSvpScopeTarget::Unbind() const
{
    glBindVertexArray(0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
}

void OglSvpScopeTarget::DestroyWorkerObjects()
{
    // Worker thread with the worker context current, or after the worker thread has been joined.
    DestroyDrawObjects();
    if (m_fbo)
    {
        glDeleteFramebuffers(1, &m_fbo);
        m_fbo = 0;
    }
    if (m_vao)
    {
        glDeleteVertexArrays(1, &m_vao);
        m_vao = 0;
    }
    m_fbo_valid = false;
}

void OglSvpScopeTarget::EnsureDrawObjects()
{
    if (m_draw_ready)
        return;

    // Compiled HERE, in the worker context: the program belongs to the context that draws with it.
    static pcstr vs_src =
        "#version 330 core\n"
        "layout(location = 0) in vec2 a_pos;\n"
        "layout(location = 1) in vec3 a_col;\n"
        "out vec3 v_col;\n"
        "void main() { v_col = a_col; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
    static pcstr fs_src =
        "#version 330 core\n"
        "in vec3 v_col;\n"
        "out vec4 o_col;\n"
        "void main() { o_col = vec4(v_col, 1.0); }\n";

    const auto compile = [](GLenum type, pcstr src) -> GLuint
    {
        const GLuint sh = glCreateShader(type);
        glShaderSource(sh, 1, &src, nullptr);
        glCompileShader(sh);
        GLint ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok)
        {
            char log[512]{};
            glGetShaderInfoLog(sh, GLsizei(sizeof(log) - 1), nullptr, log);
            Msg("! SVP scope target: shader compile failed: %s", log);
            glDeleteShader(sh);
            return 0;
        }
        return sh;
    };

    const GLuint vs = compile(GL_VERTEX_SHADER, vs_src);
    const GLuint fs = compile(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs)
    {
        if (vs)
            glDeleteShader(vs);
        if (fs)
            glDeleteShader(fs);
        return; // m_draw_ready stays false: the job skips the draw
    }

    m_program = glCreateProgram();
    glAttachShader(m_program, vs);
    glAttachShader(m_program, fs);
    glLinkProgram(m_program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
    if (!linked)
    {
        char log[512]{};
        glGetProgramInfoLog(m_program, GLsizei(sizeof(log) - 1), nullptr, log);
        Msg("! SVP scope target: program link failed: %s", log);
        glDeleteProgram(m_program);
        m_program = 0;
        return;
    }

    if (!m_vao)
        glGenVertexArrays(1, &m_vao);
    glBindVertexArray(m_vao);
    glGenBuffers(1, &m_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    // pos.xy + colour.rgb per vertex
    const float verts[] = {
        -0.8f, -0.6f, 1.0f, 0.2f, 0.2f, 0.8f, -0.6f, 0.2f, 1.0f, 0.2f,
        0.0f, 0.9f, 0.2f, 0.2f, 1.0f,
    };
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (const void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (const void*)(2 * sizeof(float)));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);

    m_draw_ready = true;
    Msg("* SVP scope target: worker draw program ready (diagnostic triangle)");
}

void OglSvpScopeTarget::DrawDiagnosticTriangle(float phase)
{
    if (!m_draw_ready)
        return;

    // A phase-dependent clear makes consecutive frames distinguishable in a capture.
    glClearColor(0.05f, 0.15f + 0.1f * phase, 0.05f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(m_program);
    glBindVertexArray(m_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glUseProgram(0);
}

void OglSvpScopeTarget::DestroyDrawObjects()
{
    if (m_vbo)
    {
        glDeleteBuffers(1, &m_vbo);
        m_vbo = 0;
    }
    if (m_program)
    {
        glDeleteProgram(m_program);
        m_program = 0;
    }
    m_draw_ready = false;
}
} // namespace xray::render::RENDER_NAMESPACE
