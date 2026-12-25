#include "stdafx.h"

#include "xrCore/Threading/TaskManager.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"

#include "xrEngine/IGame_Persistent.h"
#include "xrEngine/IGame_Level.h"
#include "xrEngine/CameraManager.h"
#include "xrEngine/CustomHUD.h"
#include "xrEngine/Render.h"
#include "xrEngine/device.h"
#include "xrEngine/xr_object.h"

#include "Layers/xrRender/FBasicVisual.h"
#include "Layers/xrRender/xrRender_console.h"
#if defined(USE_OGL)
#include "Layers/xrRenderGL/glUploadContext.hpp"
#define GW_GL_CHECKPOINT(where) GlCheckpoint(where)
#else
#define GW_GL_CHECKPOINT(where) ((void)0)
#endif

#include <chrono>
#include <cmath>

#ifdef USE_OGL
// R16 stage 2c: the GL shared-context worker's join point. glSvpWorkerContext.cpp is compiled into this same
// library on the GL build (xrRender_GL), so a local declaration keeps the R2 layer free of GL headers.
// Contract: waits for the scope job armed in HW.Present() and releases the dsgraph it borrowed.
namespace xray::render::RENDER_NAMESPACE
{
bool SvpWorkerCtxWaitJob(int timeout_ms);
// R16 stage 2d: GPU-side wait for the worker's scope G-buffer recording (no CPU block). True only when a recording of the
// twins really was published - the caller then skips its own recording AND its own clear for this frame.
bool SvpWorkerCtxWaitFence();
}
#endif

extern ENGINE_API float gw_pause_blend;

namespace xray::render::RENDER_NAMESPACE
{

namespace
{
void DrawPauseQuad(u32 w, u32 h, u32 stride)
{
    const float fw = float(w), fh = float(h);
    u32 offset;
    auto* pv = static_cast<FVF::TL*>(RImplementation.Vertex.Lock(4, stride, offset));
    const u32 white = color_rgba(255, 255, 255, 255);
#if defined(USE_DX11)
    pv[0].set(EPS, fh + EPS, EPS_S, 1.f, white, 0.f, 1.f);
    pv[1].set(EPS, EPS, EPS_S, 1.f, white, 0.f, 0.f);
    pv[2].set(fw + EPS, fh + EPS, EPS_S, 1.f, white, 1.f, 1.f);
    pv[3].set(fw + EPS, EPS, EPS_S, 1.f, white, 1.f, 0.f);
#elif defined(USE_OGL)
    pv[0].set(EPS, EPS, EPS_S, 1.f, white, 0.f, 0.f);
    pv[1].set(EPS, fh + EPS, EPS_S, 1.f, white, 0.f, 1.f);
    pv[2].set(fw + EPS, EPS, EPS_S, 1.f, white, 1.f, 0.f);
    pv[3].set(fw + EPS, fh + EPS, EPS_S, 1.f, white, 1.f, 1.f);
#endif
    RImplementation.Vertex.Unlock(4, stride);
    RCache.Render(D3DPT_TRIANGLELIST, offset, 0, 4, 0, 2);
}
}

bool CRender::CapturePauseFrame()
{
    if (!Target || !Device.dwWidth || !Device.dwHeight)
        return false;

    ReleasePauseFrame();
    u32 w = Device.dwWidth, h = Device.dwHeight;
#if defined(USE_DX11)
    ID3D11Resource* source = nullptr;
    Target->get_base_rt()->GetResource(&source);
    if (!source)
        return false;
    ID3D11Texture2D* source_texture = nullptr;
    if (FAILED(source->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&source_texture))))
    {
        source->Release();
        return false;
    }
    D3D11_TEXTURE2D_DESC source_desc{};
    source_texture->GetDesc(&source_desc);
    source_texture->Release();
    w = source_desc.Width;
    h = source_desc.Height;
#elif defined(USE_OGL)
    GLint source_w = 0, source_h = 0;
    CHK_GL(glBindTexture(GL_TEXTURE_2D, Target->get_base_rt()));
    CHK_GL(glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &source_w));
    CHK_GL(glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &source_h));
    if (source_w <= 0 || source_h <= 0)
        return false;
    w = u32(source_w);
    h = u32(source_h);
#endif
    const u32 hw = _max(1u, w / 2), hh = _max(1u, h / 2);
    Target->rt_pause_frame.create("$user$gw_pause_frame", w, h, D3DFMT_A8R8G8B8, 1);
    Target->rt_pause_work.create("$user$gw_pause_work", hw, hh, D3DFMT_A8R8G8B8, 1);
    Target->rt_pause_blur.create("$user$gw_pause_blur", hw, hh, D3DFMT_A8R8G8B8, 1);
    if (!Target->rt_pause_frame || !Target->rt_pause_work || !Target->rt_pause_blur)
    {
#if defined(USE_DX11)
        source->Release();
#endif
        ReleasePauseFrame();
        return false;
    }

#if defined(USE_DX11)
    HW.get_context(CHW::IMM_CTX_ID)->CopyResource(Target->rt_pause_frame->pSurface, source);
    source->Release();
#elif defined(USE_OGL)
    GLuint read_fbo = 0, draw_fbo = 0;
    GLint old_read = 0, old_draw = 0;
    CHK_GL(glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read));
    CHK_GL(glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw));
    CHK_GL(glGenFramebuffers(1, &read_fbo));
    CHK_GL(glGenFramebuffers(1, &draw_fbo));
    CHK_GL(glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo));
    CHK_GL(glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Target->get_base_rt(), 0));
    CHK_GL(glReadBuffer(GL_COLOR_ATTACHMENT0));
    CHK_GL(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo));
    CHK_GL(glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Target->rt_pause_frame->pRT, 0));
    CHK_GL(glDrawBuffer(GL_COLOR_ATTACHMENT0));
    CHK_GL(glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST));
    CHK_GL(glBindFramebuffer(GL_READ_FRAMEBUFFER, old_read));
    CHK_GL(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw));
    CHK_GL(glDeleteFramebuffers(1, &read_fbo));
    CHK_GL(glDeleteFramebuffers(1, &draw_fbo));
#endif

    Target->s_pause_blur_h.create("gw_pause_blur_h");
    Target->s_pause_blur_v.create("gw_pause_blur_v");
    Target->s_pause_background.create("gw_pause_background");
    RCache.set_CullMode(CULL_CCW);
    RCache.set_Stencil(FALSE);
    RCache.set_ColorWriteEnable();
    RCache.set_Geometry(Target->g_menu);

    Target->u_setrt(RCache, hw, hh, Target->rt_pause_work->pRT, 0, 0, 0);
    RCache.SetViewport({ 0.f, 0.f, float(hw), float(hh), 0.f, 1.f });
    RCache.set_Shader(Target->s_pause_blur_h);
    RCache.set_c("gw_pause_axis", 2.f / float(w), 0.f, 0.f, 0.f);
    // The screen-space menu vertex shader uses Device dimensions for POSITIONT.
    // Keep a full-device quad while the viewport maps it into the half-size blur RT.
    DrawPauseQuad(Device.dwWidth, Device.dwHeight, Target->g_menu->vb_stride);

    Target->u_setrt(RCache, hw, hh, Target->rt_pause_blur->pRT, 0, 0, 0);
    RCache.set_Shader(Target->s_pause_blur_v);
    RCache.set_c("gw_pause_axis", 0.f, 1.f / float(hh), 0.f, 0.f);
    DrawPauseQuad(Device.dwWidth, Device.dwHeight, Target->g_menu->vb_stride);

    BindBackbufferForUI();
    return true;
}

void CRender::ReleasePauseFrame()
{
    if (!Target)
        return;
    Target->s_pause_blur_h.destroy();
    Target->s_pause_blur_v.destroy();
    Target->s_pause_background.destroy();
    Target->rt_pause_frame.destroy();
    Target->rt_pause_work.destroy();
    Target->rt_pause_blur.destroy();
}

void CRender::RenderMenu()
{
#if defined(USE_DX11)
    TracyD3D11Zone(HW.profiler_ctx, "render_menu");
#endif
    PIX_EVENT(render_menu);
    GW_GL_CHECKPOINT("menu begin");
    //	Globals
    RCache.set_CullMode(CULL_CCW);
    RCache.set_Stencil(FALSE);
    RCache.set_ColorWriteEnable();

    // Main Render
    {
        Target->u_setrt(RCache, Target->rt_Generic_0, nullptr, nullptr, Target->rt_Base_Depth); // LDR RT
        if (Target->rt_pause_frame && Target->rt_pause_blur && Target->s_pause_background)
        {
            RCache.SetViewport({ 0.f, 0.f, float(Device.dwWidth), float(Device.dwHeight), 0.f, 1.f });
            RCache.set_Shader(Target->s_pause_background);
            RCache.set_Geometry(Target->g_menu);
            RCache.set_c("gw_pause_blend", clampr(gw_pause_blend, 0.f, 1.f), 0.f, 0.f, 0.f);
            DrawPauseQuad(Device.dwWidth, Device.dwHeight, Target->g_menu->vb_stride);
        }
        g_pGamePersistent->OnRenderPPUI_main(); // PP-UI
    }
    // Distort
    {
        Target->u_setrt(RCache, Target->rt_Generic_1, nullptr, nullptr, Target->rt_Base_Depth); // Now RT is a distortion mask
        RCache.ClearRT(Target->rt_Generic_1, color_rgba(127, 127, 0, 127));
        g_pGamePersistent->OnRenderPPUI_PP(); // PP-UI
    }

    // Actual Display
    Target->u_setrt(RCache, Device.dwWidth, Device.dwHeight, Target->get_base_rt(), 0, 0, Target->get_base_zb());
    const bool dossier_blur = ps_r__load_dossier_blur > 0.f;
    RCache.set_Shader(dossier_blur ? Target->s_dossier_blur : Target->s_menu);
    if (dossier_blur)
    {
        // Four reference pixels, scaled with the 1440-high Dossier canvas.
        const float radius = 4.f * float(Device.dwHeight) / 1440.f * ps_r__load_dossier_blur;
        RCache.set_c("gw_load_blur", radius / float(Device.dwWidth), radius / float(Device.dwHeight), 0.f, 0.f);
    }
    RCache.set_Geometry(Target->g_menu);

    Fvector2 p0, p1;
    u32 Offset;
    u32 C = color_rgba(255, 255, 255, 255);
    float _w = float(Device.dwWidth);
    float _h = float(Device.dwHeight);
    float d_Z = EPS_S;
    float d_W = 1.f;
    p0.set(.5f / _w, .5f / _h);
    p1.set((_w + .5f) / _w, (_h + .5f) / _h);

    FVF::TL* pv = (FVF::TL*)RImplementation.Vertex.Lock(4, Target->g_menu->vb_stride, Offset);
#if defined(USE_DX11)
    pv->set(EPS, float(_h + EPS), d_Z, d_W, C, p0.x, p1.y);
    pv++;
    pv->set(EPS, EPS, d_Z, d_W, C, p0.x, p0.y);
    pv++;
    pv->set(float(_w + EPS), float(_h + EPS), d_Z, d_W, C, p1.x, p1.y);
    pv++;
    pv->set(float(_w + EPS), EPS, d_Z, d_W, C, p1.x, p0.y);
    pv++;
#elif defined(USE_OGL)
    pv->set(EPS, EPS, d_Z, d_W, C, p0.x, p0.y);
    pv++;
    pv->set(EPS, float(_h + EPS), d_Z, d_W, C, p0.x, p1.y);
    pv++;
    pv->set(float(_w + EPS), EPS, d_Z, d_W, C, p1.x, p0.y);
    pv++;
    pv->set(float(_w + EPS), float(_h + EPS), d_Z, d_W, C, p1.x, p1.y);
    pv++;
#else
#   error No graphics API selected or enabled!
#endif
    RImplementation.Vertex.Unlock(4, Target->g_menu->vb_stride);
    RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
    GW_GL_CHECKPOINT("menu end");
}

extern u32 g_r;

// Second viewport pass (m_SecondViewportPass): this runs again after a second Calculate() with scope FOV.
// Pipeline notes:
// - q_sync_point Wait/End + r_main.sync(): always run each pass — GPU/CPU ordering vs. the current dsgraph;
//   not exposed as a skip (high risk of races or corruption).
// - MSAA mark_msaa_edges: per pass; G-buffer MSAA targets are repopulated each time.
// - r_rain.sync(): optional r__svp_skip_rain_sync (rain may disagree with main pass timing).
// - r_sun / r_sun_old .sync(): refresh sun cascades for current frustum; r__svp_skip_sun_csm skips the *second*
//   pass init/run/sync (see r2_R_calculate.cpp) and reuses main-pass cascades (often wrong through scope).
// - Details / Wallmarks: r__svp_skip_details, r__svp_skip_wallmarks.
// - Z-prefill (R2FLAG_ZFILL): r__svp_skip_zfill skips only for the SVP pass.
// - Reusing shadow maps between main and SVP without re-sync is a separate optimization (not implemented).

void CRender::capture_svp_seed_targets()
{
    // Main thread only. Same selection the worker used to make itself: the scope twin when the
    // set exists, else the rt_* member (r__second_vp_render_scale == 1 before FIX-2 created it).
    const auto pick = [](const ref_rt& twin, const ref_rt& member) -> const ref_rt& { return twin ? twin : member; };
    svp_seed_rt[0] = pick(Target->svp_set.Position, Target->rt_Position);
    svp_seed_rt[1] = pick(Target->svp_set.Normal, Target->rt_Normal);
    svp_seed_rt[2] = pick(Target->svp_set.Color, Target->rt_Color);
    svp_seed_rt[3] = pick(Target->svp_set.Accumulator, Target->rt_Accumulator);
    svp_seed_rt[4] = pick(Target->svp_set.MSAADepth, Target->rt_MSAADepth);
#if defined(USE_OGL)
    // R16 stage 2d: the raw GL texture ids the scope worker attaches to its OWN framebuffer object. Copied here,
    // while the refs are alive, because the worker's arm point (HW.Present) runs after release_svp_seed_targets()
    // and its job overlaps the next frame's capture - reading svp_seed_rt in the job itself was a null dereference
    // (crash in record_second_vp_geometry_into) and a data race on top of it.
    for (u32 i = 0; i < 5; ++i)
        svp_gl_scope_tex[i] = svp_seed_rt[i] ? svp_seed_rt[i]->pRT : 0;
    svp_gl_scope_w = svp_seed_rt[0] ? svp_seed_rt[0]->dwWidth : 0;
    svp_gl_scope_h = svp_seed_rt[0] ? svp_seed_rt[0]->dwHeight : 0;
#endif
}

void CRender::release_svp_seed_targets()
{
    // Main thread only (the refcounts of these CRTs are also touched by the main-pass swap).
    for (auto& rt : svp_seed_rt)
        rt.destroy();
}

// P2.3 (worker part): seed the deferred cmd list with the FULL initial pipeline state (a deferred
// context inherits nothing) and record render_graph(0) into it. Runs on the dedicated thread right
// after the visibility build, overlapping the main render's lighting/combine tail. Deliberately
// excludes lods (shared DVB fill), Details (shared shader-constant flips) and the albedo copy
// (Vertex.Lock quad) - those stay on the main thread (see Render() Part0). No submit here: the
// main thread executes the recorded list via SubmitSVPDeferred after joining this thread.
void CRender::record_second_vp_geometry_into(R_dsgraph_structure& ds, bool worker_targets, u32 worker_w, u32 worker_h, u32 worker_fbo, const u32* worker_tex)
{
    // NOTE: never call CBackend::Invalidate() on this pooled deferred context - it re-labels
    // the backend as the immediate context (context_id = IMM_CTX_ID) and the following submit
    // then calls FinishCommandList on the IMMEDIATE context, killing the device. The pool
    // cache staleness is handled engine-side (CBackend::ResetDeferredCache at alloc/submit).

    // Targets captured on the main thread (capture_svp_seed_targets): the scope twins, with a
    // fallback to the rt_* members when the twin set does not exist yet. Only the main-thread recording may use these
    // refs - the GL worker gets raw texture ids (worker_tex) because its arm point runs after
    // release_svp_seed_targets() and its job overlaps the next frame's capture.
    const ref_rt& rtP = svp_seed_rt[0];
    const ref_rt& rtN = svp_seed_rt[1];
    const ref_rt& rtC = svp_seed_rt[2];
    const ref_rt& rtA = svp_seed_rt[3];
    const ref_rt& rtZ = svp_seed_rt[4];
    if (!worker_targets)
        VERIFY(rtP && rtZ);

    // R16: with worker_targets the caller is the GL shared-context worker: its own FBO is bound, and the CRT ids of
    // the PRIMARY context are not valid in that GL context, so the normal overloads must not run. The raw-GL one
    // binds the worker's framebuffer and, more importantly, fills the backend's target state (that is what
    // set_Stencil/set_CullMode/draw need - skipping it entirely produced GL_INVALID_OPERATION on every job).
    if (worker_targets)
    {
#if defined(USE_OGL)
        // The worker's own FBO is the attachment point. The CRT ids of the PRIMARY context are invalid in that GL
        // context, but the twin TEXTURES are shared objects, so their ids (copied on the main thread into
        // svp_gl_scope_tex) can be attached here. The selection mirrors the u_setrt overloads of the main path below
        // exactly - without it the G-buffer shaders write a single colour attachment and no depth at all, i.e. the
        // scope lighting on the main thread would read nothing.
        const auto tex = [worker_tex](u32 index) -> GLuint { return worker_tex ? GLuint(worker_tex[index]) : 0u; };
        const GLuint tex_color = o.albedo_wo ? tex(3) : tex(2); // accumulator or colour, whichever the pass writes

        GLenum buffers[3] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_NONE };
        GLsizei buffer_count = 2;

        // Bind BOTH sides explicitly: OglSvpScopeTarget::Bind() binds the draw framebuffer only, and the read side may
        // still point at the default framebuffer - attaching a texture through GL_FRAMEBUFFER would then hit FBO 0 and
        // raise GL_INVALID_OPERATION (the 0x502 of the earlier runs).
        glBindFramebuffer(GL_FRAMEBUFFER, worker_fbo);
        ds.cmd_list.set_FB(worker_fbo);
        ds.cmd_list.set_RT(tex(0), 0);
        ds.cmd_list.set_RT(o.gbuffer_opt ? tex_color : tex(1), 1);
        if (!o.gbuffer_opt)
        {
            buffers[2] = GL_COLOR_ATTACHMENT2;
            buffer_count = 3;
            ds.cmd_list.set_RT(tex_color, 2);
        }
        else
            ds.cmd_list.set_RT(GL_NONE, 2);
        ds.cmd_list.set_ZB(tex(4));

        // FORCE the attachments with raw calls. set_RT above is a no-op whenever the backend cache already holds these
        // ids, and the FBO itself may hold something else: OglSvpScopeTarget::EnsureCreated attaches the LENS texture
        // (rt_secondVP) to COLOR_ATTACHMENT0 with a raw glFramebufferTexture2D, which the cache never learns about. In
        // that state this pass cleared and drew into the lens texture instead of the G-buffer twins - the black lens
        // (no geometry, and not even the skybox, since the worker overwrote the combine image in Present).
        const auto attach = [](GLenum attachment, GLuint texture)
        {
            CHK_GL(glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, texture, 0));
        };
        attach(GL_COLOR_ATTACHMENT0, tex(0));
        attach(GL_COLOR_ATTACHMENT1, o.gbuffer_opt ? tex_color : tex(1));
        attach(GL_COLOR_ATTACHMENT2, o.gbuffer_opt ? 0 : tex_color);
        attach(GL_DEPTH_STENCIL_ATTACHMENT, tex(4));
        CHK_GL(glDrawBuffers(buffer_count, buffers));


        // One-time proof in the log that the forced attaches did what they claim, plus the G-buffer layout flags: with
        // gbuffer_opt the pass writes position + (albedo|colour) only, and which of the two textures carries the albedo
        // decides whether the combine has anything to multiply the light by.
        {
            static bool s_attach_reported = false;
            if (!s_attach_reported)
            {
                s_attach_reported = true;
                GLint attached[3] = { -1, -1, -1 };
                GLint zb = -1;
                for (u32 i = 0; i < 3; ++i)
                    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i,
                        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &attached[i]);
                glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &zb);
                Msg("* SVP worker scope: FBO %u A0=%d(want %u) A1=%d(want %u) A2=%d(want %u) depth=%d(want %u) "
                    "buffers=%d | gbuffer_opt=%d albedo_wo=%d msaa=%d",
                    worker_fbo, attached[0], tex(0), attached[1], o.gbuffer_opt ? tex_color : tex(1), attached[2],
                    o.gbuffer_opt ? 0u : tex_color, zb, tex(4), s32(buffer_count), s32(o.gbuffer_opt), s32(o.albedo_wo),
                    s32(o.msaa));
            }
        }
        // A fragment of a broken attachment set (a size or a format mismatch) is worth one line, not a silent black
        // lens: the caller's own state dump only shows the FBO id, which stays "complete" while nothing is attached.
        const GLenum scope_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (scope_status != GL_FRAMEBUFFER_COMPLETE)
        {
            static bool s_reported = false;
            if (!s_reported)
            {
                s_reported = true;
                Msg("! SVP worker scope: the scope framebuffer is incomplete (0x%x) - geometry is dropped", u32(scope_status));
            }
        }
        else
        {
            // R16 stage 2d: the job OWNS the G-buffer clear, because the main thread no longer clears the twins for the
            // scope pass (phase_scene_prepare(false)) - it would wipe what this job just recorded. Same values that phase
            // uses: black, depth 1, stencil 0 (the stencil marks are what the lighting phases test).
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glStencilMask(0xFF);
            glClearColor(0.f, 0.f, 0.f, 0.f);
            glClearDepth(1.0);
            glClearStencil(0);
            CHK_GL(glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT));
            // Keep the backend's cached color-write mask in sync with the raw glColorMask above: the next set_Pass may
            // legitimately want it disabled, and a stale cache would then skip the call.
            ds.cmd_list.set_ColorWriteEnable();
        }
#endif
    }
    else
    {
        if (!o.gbuffer_opt)
        {
            if (o.albedo_wo)
                Target->u_setrt(ds.cmd_list, rtP, rtN, rtA, rtZ);
            else
                Target->u_setrt(ds.cmd_list, rtP, rtN, rtC, rtZ);
        }
        else
        {
            if (o.albedo_wo)
                Target->u_setrt(ds.cmd_list, rtP, rtA, rtZ);
            else
                Target->u_setrt(ds.cmd_list, rtP, rtC, rtZ);
        }
    }

    // Stencil: write 0x1 at every geometry pixel (combine shades only marked pixels).
    ds.cmd_list.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0x7f, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
    ds.cmd_list.set_CullMode(CULL_CCW);
    ds.cmd_list.set_ColorWriteEnable();

    // A deferred context inherits nothing: viewport and camera transforms come from the launch
    // snapshot (narrow scope frustum transforms captured in BeginSecondVPCalculateParallel).
    // R16: the GL shared-context worker renders into the scope twins (attached to its own FBO above), so the viewport
    // is THEIR size, which worker_w/worker_h carry (svp_gl_scope_w/h at the arm point). rtP is deliberately not
    // dereferenced there: the worker path must not touch svp_seed_rt at all (see its declaration).
    const u32 vp_w = worker_targets ? worker_w : rtP->dwWidth;
    const u32 vp_h = worker_targets ? worker_h : rtP->dwHeight;
    ds.cmd_list.SetViewport({ 0.f, 0.f, float(vp_w), float(vp_h), 0.f, 1.f });
    ds.cmd_list.set_xform_world(Fidentity);
    ds.cmd_list.set_xform_view(svp_seed_view);
    ds.cmd_list.set_xform_project(svp_seed_project);

    ds.render_graph(0);
}

// P2.3: executes the recorded deferred commands on the immediate context. No-op on the legacy
// sequential path (immediate cmd list - commands were already executed inline).
void CRender::SubmitSVPDeferred(R_dsgraph_structure& ds)
{
    if (!svp_cmd_deferred)
        return;
    // The combine phase may still reference the immediate context, which is not a deferred command list.
    VERIFY(ds.cmd_list.context_id != CHW::IMM_CTX_ID);
    if (ds.cmd_list.context_id == CHW::IMM_CTX_ID)
        return;
    ds.cmd_list.submit();
    // ExecuteCommandList leaves the immediate context's CPU-side cache stale;
    // force a reset so the next pass re-emits bindings/state.
    get_imm_context().cmd_list.Invalidate();
}

void CRender::ReleaseSVPReplayLists()
{
#if defined(USE_DX11)
    for (void* list : svp_smap_replay_lists)
        static_cast<ID3D11CommandList*>(list)->Release();
#endif
    svp_smap_replay_lists.clear();
}

void CRender::Render()
{
    ZoneScoped;
#if defined(USE_DX11)
    TracyD3D11Zone(HW.profiler_ctx, "Render");
#endif
    PIX_EVENT(CRender_Render);
    GW_GL_CHECKPOINT(m_SecondViewportPass ? "scope pass begin" : "scene begin");

    g_r = 1;

    const bool svp_pass = m_SecondViewportPass;
    // R16: whole-pass cost instrumentation. The per-phase line below covers only the scope pass's own phases; this one
    // covers the entire Render() call, for the main pass and for the scope pass separately, next to the real frame time -
    // the only way to tell a CPU drop (render ms grows) from a GPU one (render ms stays, dt grows).
    CTimer t_svp_render_pass;
    t_svp_render_pass.Start();
    // R16 stage 2d: true only when the GL scope worker really writes the scope G-buffer (context on AND the geometry
    // switch on). The main thread then must not record it, must not clear it and must not add lods/details into it -
    // with the geometry switch off the scope pass falls back to the plain sequential path on this thread.
    bool svp_worker_gbuffer = svp_pass && svp_gl_worker_render && ps_r__svp_gl_worker_geometry != 0;
    // 50o (50o-gpu-frame-timing.md): render/gpu/gbuffer starts here (a no-op without XR_PERF_METRICS / perf_metrics)
    if (!svp_pass)
        HW.GpuMarkPass(CHW::GpuMark::MainBegin);

    rmNormal(RCache);

    IMainMenu* pMainMenu = g_pGamePersistent ? g_pGamePersistent->m_pMainMenu : 0;
    bool bMenu = pMainMenu ? pMainMenu->CanSkipSceneRendering() : false;

    // XXX: do we need to handle case when there is level, but HUD isn't loaded yet?
    // if (!(g_pGameLevel && g_hud) || bMenu)
    if (!g_pGameLevel || bMenu)
    {
        Target->u_setrt(RCache, Device.dwWidth, Device.dwHeight, Target->get_base_rt(), 0, 0, Target->get_base_zb());
        if (!svp_pass)
            Target->MainScaleRelease(); // no scene: don't keep a second G-buffer in VRAM in the menu
        return;
    }

    if (m_bFirstFrameAfterReset)
    {
        m_bFirstFrameAfterReset = false;
        return;
    }

    // Main render scale (r__render_scale < 1): the whole main deferred chain renders into the
    // downsized mrs_set and phase_pp stretches it into the real backbuffer (see MainScaleBegin).
    // Calculate() already ran at full Device dims, so LOD/visibility are unaffected. The scope
    // pass never scales here - it owns svp_set. There are no early returns below this point.
    bool main_scaled = false;
    if (!svp_pass)
    {
        const float msc = clampr(ps_r__render_scale, 0.2f, 1.f);
        if (msc < 1.f)
        {
            const u32 sw = _max(1u, (u32)iFloor(float(Device.dwWidth) * msc + 0.5f));
            const u32 sh = _max(1u, (u32)iFloor(float(Device.dwHeight) * msc + 0.5f));
            main_scaled = Target->MainScaleBegin(sw, sh);
            if (main_scaled)
                rmNormal(RCache); // viewport -> sw×sh (rmNormal above ran before the swap)
        }
        else
            Target->MainScaleRelease();
    }

    //.	VERIFY					(g_pGameLevel && g_pGameLevel->pHUD);
    // Stage B (SVP): the dedicated scope pass drains its own dsgraph context (see calculate_for).
    auto& dsgraph = (svp_pass && r_main_dsgraph_override) ? *r_main_dsgraph_override : get_imm_context();
    // Two CBackend frontends share one immediate device context this frame: RCache (imm) and the
    // SVP dsgraph's own cmd_list. After alloc_context() the SVP instance is Invalidate()-dirty, so
    // its FIRST draw would ApplyRTandZB its empty cached bindings (null RT/DSV) - discarding the
    // whole scope G-buffer pass (symptom: only the skybox visible in the lens). Seed it with the
    // exact output-merger setup phase_scene_begin() uses, plus the camera transforms (RCache got
    // those during frame setup; the SVP instance's caches are cold).
    if (svp_pass)
    {
        auto& c = dsgraph.cmd_list;
        if (!RImplementation.o.gbuffer_opt)
        {
            if (RImplementation.o.albedo_wo)
                Target->u_setrt(c, Target->rt_Position, Target->rt_Normal, Target->rt_Accumulator, Target->rt_MSAADepth);
            else
                Target->u_setrt(c, Target->rt_Position, Target->rt_Normal, Target->rt_Color, Target->rt_MSAADepth);
        }
        else
        {
            if (RImplementation.o.albedo_wo)
                Target->u_setrt(c, Target->rt_Position, Target->rt_Accumulator, Target->rt_MSAADepth);
            else
                Target->u_setrt(c, Target->rt_Position, Target->rt_Color, Target->rt_MSAADepth);
        }
        c.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0x7f, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
        c.set_CullMode(CULL_CCW);
        c.set_ColorWriteEnable();
        c.set_xform_world(Fidentity);
        c.set_xform_view(Device.mView);
        c.set_xform_project(Device.mProject);
    }

    // HUD overlay scope (g_3d_scopes 3): capture the scene camera while it is still intact
    // (a protective snapshot - used by RenderHudOverlayToTexture to render the HUD with the SAME
    // view/proj/FOV the world pass used, regardless of later camera edits).
    // Only capture in the MAIN pass: a second viewport pass (RenderSecondViewport)
    // re-enters Render() with the scope camera and would otherwise overwrite m_hudOvlCam with a wrong one.
    if (!svp_pass)
    {
        m_hudOvlCam.mView.set(Device.mView);
        m_hudOvlCam.mProject.set(Device.mProject);
        m_hudOvlCam.mFullTransform.set(Device.mFullTransform);
        m_hudOvlCam.mInvView.set(Device.mInvView);
        m_hudOvlCam.mInvFullTransform.set(Device.mInvFullTransform);
        m_hudOvlCam.vCameraPosition.set(Device.vCameraPosition);
        m_hudOvlCam.vCameraDirection.set(Device.vCameraDirection);
        m_hudOvlCam.vCameraTop.set(Device.vCameraTop);
        m_hudOvlCam.vCameraRight.set(Device.vCameraRight);
        m_hudOvlCam.fFOV = Device.fFOV;
        m_hudOvlCam.fASPECT = Device.fASPECT;
        m_hudOvlCam.valid = true;
    }

    //******* Z-prefill calc - DEFERRER RENDERER
    if (ps_r2_ls_flags.test(R2FLAG_ZFILL) && !(svp_pass && ps_r__svp_skip_zfill))
    {
        ZoneScopedN("Render/ZPrefill/Build");
        PERF_SCOPE_IF(!svp_pass, rpass_zprefill_build);
        // C1.0: the rest of Render() is submit (render/split/submit, from DoRender) except this, MainBuildWait, the
        // waits inside r_rain/r_sun.sync (i_render_phase::sync) and the shadowed lights' build in render_lights
        PERF_SPLIT(Build);
        PIX_EVENT(DEFER_Z_FILL);
        BasicStats.Culling.Begin();
        float z_distance = ps_r2_zfill;
        Fmatrix m_zfill, m_project;
        m_project.build_projection(deg2rad(Device.fFOV /* *Device.fASPECT*/), Device.fASPECT, VIEWPORT_NEAR,
            z_distance * g_pGamePersistent->Environment().CurrentEnv.far_plane);
        m_zfill.mul(m_project, Device.mView);

        if (last_sector_id != IRender_Sector::INVALID_SECTOR_ID)
        {
            dsgraph.o.phase = PHASE_SMAP;
            dsgraph.r_pmask(true, false); // enable priority "0"
            dsgraph.set_Recorder(nullptr);
            dsgraph.o.use_hom = true;
            dsgraph.o.is_main_pass = true;
            dsgraph.o.sector_id = last_sector_id;
            dsgraph.o.portal_traverse_flags = CPortalTraverser::VQ_HOM | CPortalTraverser::VQ_SSA | CPortalTraverser::VQ_FADE;
            dsgraph.o.spatial_traverse_flags = ISpatial_DB::O_ORDERED;
            dsgraph.o.spatial_types = STYPE_RENDERABLE | STYPE_LIGHTSOURCE;
            dsgraph.o.view_pos = Device.vCameraPosition;
            dsgraph.o.xform = m_zfill;
            dsgraph.o.view_frustum = ViewBase;
            dsgraph.o.query_box_side = VIEWPORT_NEAR + EPS_L;
            dsgraph.o.precise_portals = true;

            dsgraph.build_subspace();
        }
        BasicStats.Culling.End();
    }

    //*******
    // Sync point
    {
        ZoneScopedN("Render/SyncPoint");
        PERF_SCOPE_IF(!svp_pass, rpass_sync_point);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_sync_point); // 31-svp-scope.md (M): render/svp/pass/* - the scope pass
        BasicStats.WaitS.Begin();
        {
            // 50o: the CPU waits here for the GPU to reach the previous frame's sync point (D3D11; GL: everything
            // submitted so far) - in a GPU-bound frame this, not Present, is where main waits. Always on.
            const auto sync_t0 = std::chrono::steady_clock::now();
            q_sync_point.Wait(ps_r2_wait_sleep, ps_r2_wait_timeout);
            HW.AddGpuSyncWait(
                std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - sync_t0).count());
        }
        BasicStats.WaitS.End();
        q_sync_point.End();
    }

    // R2 (27-render-main.md, always on since 2026-10-18): with the early main build the static half (static geometry, LODs)
    // is complete since Calculate(), only the dynamic half is still running on a worker - and it fills only the dynamic
    // lists (mapMatrixPasses, mapSorted, the HUD maps...). So the G-buffer gets the static geometry, the LODs and the
    // grass now, in the time the main thread would wait in r_main.sync(); the HUD and the dynamic objects follow after
    // it. The G-buffer pass is depth-tested opaque geometry with one stencil value: the order changes only exact depth
    // ties. Not with Z-prefill (it needs the whole graph first) or the split scene; D3D11 only (the early build is).
    bool part0_static_early = false;
    if (!svp_pass)
    {
#if defined(USE_DX11)
        part0_static_early = main_build_early_used &&
            !ps_r2_ls_flags.test(R2FLAG_ZFILL) && !ps_r2_ls_flags.test(R2FLAG_EXP_SPLIT_SCENE) &&
            !D3DXRenderBase::RenderDocActive();
#endif
        main_build_early_used = false;
    }
    if (part0_static_early)
    {
        ZoneScopedN("Render/MainPart0/StaticEarly");
        PERF_SCOPE(rpart0_static_early);
        PIX_EVENT(DEFER_PART0_STATIC_EARLY);
        Target->phase_scene_prepare();
        if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufClear);
        Target->phase_scene_begin();
        {
            // The static groups' apply_lmaterial takes the object ambient the backend holds: drawn after the HUD it
            // was the HUD's - give them the last frame's one, then put back what the lods, grass and HUD expect.
            auto& cmd = dsgraph.cmd_list;
            part0_ambient saved{ true, cmd.o_hemi, cmd.o_sun };
            CopyMemory(saved.hemi_cube, cmd.o_hemi_cube, sizeof(saved.hemi_cube));
            if (part0_hud_ambient.valid)
            {
                cmd.o_hemi = part0_hud_ambient.hemi;
                cmd.o_sun = part0_hud_ambient.sun;
                CopyMemory(cmd.o_hemi_cube, part0_hud_ambient.hemi_cube, sizeof(part0_hud_ambient.hemi_cube));
            }
            dsgraph.render_graph_static(0);
            cmd.o_hemi = saved.hemi;
            cmd.o_sun = saved.sun;
            CopyMemory(cmd.o_hemi_cube, saved.hemi_cube, sizeof(saved.hemi_cube));
            if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufEarlyStatic);
        }
        {
            PERF_SCOPE(rpart0_lods);
            dsgraph.render_lods(true, true);
            if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufEarlyLods);
        }
        if (Details)
        {
            PERF_SCOPE(rpart0_details);
            Details->Render(dsgraph.cmd_list);
        }
        if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufEarlyDetails);
    }

    {
        // Main thread idles here until the main-view build (render_main::calculate_into on a worker)
        // finishes - the bubble that the render/main/build_* metrics break down.
        ZoneScopedN("Render/MainBuildWait");
        PERF_SCOPE_IF(!svp_pass, rpass_build_wait);
        PERF_SPLIT(Build);
        PERF_WAIT_SITE(xray::perf::wait_site::RMain);
        r_main.sync();
    }
    if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufWait);

    // R16 stage 2d: order the GPU behind the worker's recording BEFORE anything decides about the clear, and only then
    // trust it. A frame whose fence came from a marker-only job (first scope frame after the switch, or the geometry
    // switch just turned off) has nothing in the twins - the pass must then clear and record them itself, exactly like
    // the sequential path.
    if (svp_worker_gbuffer)
    {
#ifdef USE_OGL
        if (!SvpWorkerCtxWaitFence())
            svp_worker_gbuffer = false;
#else
        svp_worker_gbuffer = false;
#endif
    }

    // R16 stage 2d: with the GL scope worker the scope's G-buffer is already recorded (by the worker), so the z-prefill
    // flush - which re-renders the static graph on the main thread - must not run for the scope pass.
    if (ps_r2_ls_flags.test(R2FLAG_ZFILL) && !(svp_pass && (ps_r__svp_skip_zfill || svp_worker_gbuffer)))
    {
        ZoneScopedN("Render/ZPrefill/Flush");
        PERF_SCOPE_IF(!svp_pass, rpass_zprefill_flush);
        // flush
        Target->phase_scene_prepare(!svp_worker_gbuffer);
        dsgraph.cmd_list.set_ColorWriteEnable(FALSE);
        dsgraph.render_graph(0);
        dsgraph.cmd_list.set_ColorWriteEnable();
    }
    else if (!part0_static_early) // R2: prepared before the build wait
    {
        // R16 stage 2d: with the GL scope worker the scope G-buffer is NOT cleared here - the worker recorded it into the
        // twins and owns the clear (record_second_vp_geometry_into). Clearing it on the main thread is what produced the
        // "skybox only" lens: the sky is drawn later by the combine phase, the world geometry was gone.
        Target->phase_scene_prepare(!svp_worker_gbuffer);
    }
    if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufPrepare);

    BOOL split_the_scene_to_minimize_wait = FALSE;
    if (ps_r2_ls_flags.test(R2FLAG_EXP_SPLIT_SCENE))
        split_the_scene_to_minimize_wait = TRUE;
    // P2.1: the scope pass always uses the unified geometry path (the legacy split variant is a
    // memory-saving option orthogonal to the scope pipeline).
    if (svp_pass)
        split_the_scene_to_minimize_wait = FALSE;

    //******* Main render :: PART-0	-- first
#ifdef USE_OGL
    if (psDeviceFlags.test(rsWireframe))
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
#endif
    if (!split_the_scene_to_minimize_wait)
    {
        ZoneScopedN("Render/MainPart0/NoSplit");
        PERF_SCOPE_IF(!svp_pass, rpass_part0);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_part0);
        PIX_EVENT(DEFER_PART0_NO_SPLIT);
        // level, DO NOT SPLIT
        if (svp_pass)
        {
            // P2.3: parallel path — the worker already recorded render_graph(0) into the deferred
            // list (joined in EndSecondVPCalculateParallel); only lods/Details are added here,
            // then SubmitSVPDeferred executes everything. Legacy path — the cmd list is
            // immediate, so record_second_vp_geometry_into records AND executes inline.
            // Legacy: capture the scope transforms at record time (Begin is active here);
            // the parallel path captured them in BeginSecondVPCalculateParallel.
            if (svp_worker_gbuffer || !svp_cmd_deferred || svp_geom_on_main)
            {
                // On GL the worker leaves unsafe or unprepared groups in this same graph.
                // Draw them after the join, preserving the G-buffer already produced by the worker.
                svp_seed_view = Device.mView;
                svp_seed_project = Device.mProject;
                capture_svp_seed_targets();
                record_second_vp_geometry_into(dsgraph);
                release_svp_seed_targets();
            }
            dsgraph.render_lods(true, true);
            if (Details && !ps_r__svp_skip_details)
                Details->Render(dsgraph.cmd_list);
            {
                // the list the SVP worker recorded (render_graph(0)) + lods/details: Finish/ExecuteCommandList on main
                PERF_SCOPE(rsvp_pass_submit0);
                SubmitSVPDeferred(dsgraph);
            }
        }
        else
        {
            // R2: after the static early block too - the targets, stencil and cull mode the HUD starts with.
            Target->phase_scene_begin();
            {
                PERF_SCOPE(rpart0_hud); // 27-render-main.md (M)
                // HUD overlay scope (g_3d_scopes 3): HUD goes to the offscreen overlay instead of the world pass.
                const bool skip_world_hud = m_SecondViewportPass || m_HudOverlayActive;
                if (!skip_world_hud)
                    dsgraph.render_hud();
                // R2: the ambient the static groups get next frame when they go first (see part0_hud_ambient).
                const auto& cmd = dsgraph.cmd_list;
                part0_hud_ambient.valid = true;
                part0_hud_ambient.hemi = cmd.o_hemi;
                part0_hud_ambient.sun = cmd.o_sun;
                CopyMemory(part0_hud_ambient.hemi_cube, cmd.o_hemi_cube, sizeof(part0_hud_ambient.hemi_cube));
            }
            if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufHud);

            // P19 (d): recorded in parallel on deferred contexts (D3D11). R2: the static maps are empty by now - the
            // dynamic half only.
            if (!dsgraph.render_graph_main_parallel())
                dsgraph.render_graph(0);
            if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufGraph);
            if (!part0_static_early)
            {
                {
                    PERF_SCOPE(rpart0_lods); // 27-render-main.md (M)
                    dsgraph.render_lods(true, true);
                    if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufLods);
                }
                if (Details && !(svp_pass && ps_r__svp_skip_details))
                {
                    PERF_SCOPE(rpart0_details); // 27-render-main.md (M)
                    Details->Render(dsgraph.cmd_list);
                }
                if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufDetails);
            }
        }
        Target->phase_scene_end();
        if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufEnd);
    }
    else
    {
        ZoneScopedN("Render/MainPart0/Split");
        PERF_SCOPE_IF(!svp_pass, rpass_part0);
        PIX_EVENT(DEFER_PART0_SPLIT);
        // level, SPLIT
        Target->phase_scene_begin();
        dsgraph.render_graph(0);
        Target->disable_aniso();
    }
#ifdef USE_OGL
    if (psDeviceFlags.test(rsWireframe))
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
#endif

    {
        //******* Occlusion testing of volume-limited light-sources
        ZoneScopedN("Render/Occlusion/Prepare");
        PERF_SCOPE_IF(!svp_pass, rpass_occq);
        Target->phase_occq();
        LP_normal.clear();
        LP_pending.clear();
        if (o.msaa)
        {
#if defined(USE_DX11)
            dsgraph.cmd_list.set_ZB(Target->rt_MSAADepth->pZRT[dsgraph.cmd_list.context_id]);
#elif defined(USE_OGL)
            dsgraph.cmd_list.set_ZB(Target->rt_MSAADepth->pZRT);
#endif
        }
    }
    {
        ZoneScopedN("Render/Occlusion/VisPrepare");
        PERF_SCOPE_IF(!svp_pass, rpass_occq);
        PIX_EVENT(DEFER_TEST_LIGHT_VIS);
        light_Package& LP = Lights.package;

        // stats
        Stats.l_shadowed = LP.v_shadowed.size();
        Stats.l_unshadowed = LP.v_point.size() + LP.v_spot.size();
        Stats.l_total = Stats.l_shadowed + Stats.l_unshadowed;

        // perform tests
        size_t count = 0;
        count = _max(count, LP.v_point.size());
        count = _max(count, LP.v_spot.size());
        count = _max(count, LP.v_shadowed.size());
        for (size_t it = 0; it < count; it++)
        {
            if (it < LP.v_point.size())
            {
                light* L = LP.v_point[it];
                // Frame-driver stage 1b: the scope pass skips vis_prepare altogether - its
                // package is pre-filtered by the narrow lens frustum and stage C will record
                // lighting on the worker, away from occlusion queries. The MAIN pass keeps
                // running the tests for both passes (shared eye position -> same decisions).
                if (!svp_pass)
                    L->vis_prepare(dsgraph.cmd_list);
                if (L->vis.pending)
                    LP_pending.v_point.push_back(L);
                else
                    LP_normal.v_point.push_back(L);
            }
            if (it < LP.v_spot.size())
            {
                light* L = LP.v_spot[it];
                // Frame-driver stage 1b: skip vis_prepare on the scope pass (see the point branch).
                if (!svp_pass)
                    L->vis_prepare(dsgraph.cmd_list);
                if (L->vis.pending)
                    LP_pending.v_spot.push_back(L);
                else
                    LP_normal.v_spot.push_back(L);
            }
            if (it < LP.v_shadowed.size())
            {
                light* L = LP.v_shadowed[it];
                // Frame-driver stage 1b: skip vis_prepare on the scope pass (see the point branch).
                if (!svp_pass)
                    L->vis_prepare(dsgraph.cmd_list);
                if (L->vis.pending)
                    LP_pending.v_shadowed.push_back(L);
                else
                    LP_normal.v_shadowed.push_back(L);
            }
        }
    }
        if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::GbufOccq);
    LP_normal.sort();
    LP_pending.sort();

    //******* Main render :: PART-1 (second)
    if (split_the_scene_to_minimize_wait)
    {
        PIX_EVENT(DEFER_PART1_SPLIT);
        PERF_SCOPE_IF(!svp_pass, rpass_part1);
        // skybox can be drawn here
        if (false)
        {
            Target->u_setrt(dsgraph.cmd_list, Target->rt_Generic_0_r, Target->rt_Generic_1_r, nullptr, Target->rt_MSAADepth);
            dsgraph.cmd_list.set_CullMode(CULL_NONE);
            dsgraph.cmd_list.set_Stencil(FALSE);

            // draw skybox
            dsgraph.cmd_list.set_ColorWriteEnable();
            dsgraph.cmd_list.set_Z(false);
            g_pGamePersistent->Environment().RenderSky();
            dsgraph.cmd_list.set_Z(true);
        }

        // level
        Target->phase_scene_begin();
        {
            // HUD overlay scope (g_3d_scopes 3): HUD goes to the offscreen overlay instead of the world pass.
            const bool skip_world_hud = m_SecondViewportPass || m_HudOverlayActive;
            if (!skip_world_hud)
                dsgraph.render_hud();
        }
        dsgraph.render_lods(true, true);
        if (Details && !(svp_pass && ps_r__svp_skip_details))
            Details->Render(dsgraph.cmd_list);
        Target->phase_scene_end();
    }

    // Main pass: wallmarks + hud_ui; dedicated second pass: hud_ui only.
    if (g_pGameLevel->pHUD && g_pGameLevel->pHUD->RenderActiveItemUIQuery())
    {
        ZoneScopedN("Render/HUD_UI");
        PERF_SCOPE_IF(!svp_pass, rpass_hud_ui);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_hud_ui);
        if (!m_SecondViewportPass)
        {
            Target->phase_wallmarks();
            dsgraph.render_hud_ui();
        }
        else
        {
            dsgraph.render_hud_ui();
            // P2.3: flush the deferred segment before lighting reads the accumulator/albedo.
            SubmitSVPDeferred(dsgraph);
        }
    }

    // Wall marks
    if (Wallmarks && !(svp_pass && ps_r__svp_skip_wallmarks))
    {
        ZoneScopedN("Render/Wallmarks");
        PERF_SCOPE_IF(!svp_pass, rpass_wallmarks);
        PIX_EVENT(DEFER_WALLMARKS);
        Target->phase_wallmarks();
        g_r = 0;
        Wallmarks->Render(); // wallmarks has priority as normal geometry
    }

    // Update incremental shadowmap-visibility solver.
    // MAIN pass only. The scope pass re-enters Render() in the same frame: its flush found
    // testQ_frame == dwFrame + 1 for every light the main pass had just queued (flushoccq
    // returns early) and then Lights_LastFrame.clear() dropped them - the queries issued by
    // svis::end() were never fetched, smapvis stayed in state_working and re-issued a query
    // every frame. Net effect: one leaked ID3D11Query per shadowed light per SVP frame - the live
    // slot count grew by thousands per aiming session. The scope
    // pass never queues lights here itself (transfer mode returns from render_lights before the
    // smap loop, legacy mode gets an already drained v_shadowed), so it has nothing to flush.
    if (!svp_pass)
    {
        ZoneScopedN("Render/Occlusion/FlushLastFrame");
        PERF_SCOPE_IF(!svp_pass, rpass_occq_flush);
        PIX_EVENT(DEFER_FLUSH_OCCLUSION);
        u32 it = 0;
        for (it = 0; it < Lights_LastFrame.size(); it++)
        {
            if (0 == Lights_LastFrame[it])
                continue;
            try
            {
                for (int id = 0; id < R__NUM_CONTEXTS; ++id)
                    Lights_LastFrame[it]->svis[id].flushoccq();
            }
            catch (...)
            {
                Msg("! Failed to flush-OCCq on light [%d] %X", it, *(u32*)(&Lights_LastFrame[it]));
            }
        }
        Lights_LastFrame.clear();
    }

    // full screen pass to mark msaa-edge pixels in highest stencil bit
    if (o.msaa)
    {
        ZoneScopedN("Render/MSAA/MarkEdges");
        PERF_SCOPE_IF(!svp_pass, rpass_msaa);
        PIX_EVENT(MARK_MSAA_EDGES);
        Target->mark_msaa_edges();
    }

    {
        ZoneScopedN("Render/RainSync");
        PERF_SCOPE_IF(!svp_pass, rpass_rain_sync);
        if (!(svp_pass && ps_r__svp_skip_rain_sync))
        {
            PERF_WAIT_SITE(xray::perf::wait_site::RRain);
            r_rain.sync();
        }
        else
        {
            // The scope pass launches no rain build with this cvar (calculate_for / SecondVPPostCalculate); a build
            // launched anyway (the cvar flipped in between) is joined and dropped here, never left running into
            // End() -> cleanup_contexts() (50v-rain-context-race.md). No-op otherwise.
            r_rain.join_discard();
        }
    }

    // R16 stage 2b (diagnostics): where the scope pass's main-thread time really goes. The render-scale cvar does not
    // move the SVP/render zone, so the cost is NOT the fullscreen combine - it is the light-centric work (sun cascades
    // + shadow maps of the shadowed lights), which is resolution-independent. One line per 120 scope frames.
    CTimer svp_t_sun;
    CTimer svp_t_lights;
    CTimer svp_t_occq;
    CTimer svp_t_combine;
    CTimer svp_t_all;
    if (svp_pass)
        svp_t_all.Start();
    if (svp_pass)
        svp_t_sun.Start();
    // Directional light - fucking sun
    // 50o: render/gpu/gbuffer ends, render/gpu/lights (sun, its cascades, then the shadowed lights) starts
    if (!svp_pass)
        HW.GpuMarkPass(CHW::GpuMark::Lights);
    {
        ZoneScopedN("Render/Sun");
        PERF_SCOPE_IF(!svp_pass, rpass_sun);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_sun);
        PIX_EVENT(DEFER_SUN);
        Stats.l_visible++;
        const bool svp_sun_off = ps_r__svp_skip_sun_csm != 0;
#if defined(USE_DX11)
        // Capture BEFORE sync(): it deactivates the phase; the slices are final right after.
        const bool sun_was_active = !RImplementation.o.oldshadowcascades && r_sun.o.active;
#endif
        // Stage 2 (sun-reuse): the scope pass reuses the MAIN pass sun cascades from the
        // transferred atlas slices; when unavailable (no parallel/transfer this frame, or the
        // slices were not copied yet) it falls back to the legacy per-camera rebuild below.
        const bool sun_reuse = svp_pass && svp_sun_reuse_active() && svp_sun_slices_ready;
        if (!(svp_pass && svp_sun_off) && !sun_reuse)
        {
            PERF_WAIT_SITE(xray::perf::wait_site::RSun);
            if (!RImplementation.o.oldshadowcascades)
                r_sun.sync();
            else
                r_sun_old.sync();
        }
#if defined(USE_DX11)
        // DX11-only: the reuse loop swaps per-slice SRVs via CTexture::set_slice, which the GL
        // backend does not implement (and the reuse path can never activate there anyway -
        // BeginSecondVPCalculateParallel refuses the parallel mode on GL).
        if (sun_reuse)
        {
            // The cascades were rendered by the MAIN pass this frame and copied into the
            // dedicated SVP atlas (see the copy below); accumulate them against the scope view
            // with the MAIN pass cascade transforms - the lens frustum is a subset of the main
            // one, so the shadows are correct, only the texel density in the lens is lower.
            // Mirrors render_sun::accumulate_cascade with the slice index offset into the
            // atlas tail; recorded into the scope deferred list, executed together with this
            // segment's submit (same pattern as accum_direct_blend).
            if (Target->svp_publish_smap_atlas(true))
            {
                const u32 sun_base = svp_smap_pages();
                for (u32 i = 0; i < R__NUM_SUN_CASCADES; ++i)
                {
                    Target->rt_smap_depth->pTexture->set_slice(int(sun_base + i));
                    if ((i == SE_SUN_NEAR) && Target->use_minmax_sm_this_frame())
                        Target->create_minmax_SM(dsgraph.cmd_list);
                    Fmatrix& xform = r_sun.m_sun_cascades[i].xform;
                    Fmatrix& xform_prev = r_sun.m_sun_cascades[i ? i - 1 : i].xform;
                    const u32 sub_phase = (i == 0) ? SE_SUN_NEAR
                        : ((i < R__NUM_SUN_CASCADES - 1) ? SE_SUN_MIDDLE : SE_SUN_FAR);
                    Target->accum_direct_cascade(dsgraph.cmd_list, sub_phase, xform, xform_prev,
                        r_sun.m_sun_cascades[i].bias);
                }
                Target->svp_publish_smap_atlas(false);
            }
        }
#endif // USE_DX11
        if (sun_reuse || !(svp_pass && svp_sun_off))
            Target->accum_direct_blend(dsgraph.cmd_list);
#if defined(USE_DX11)
        // Stage 2 sun-reuse, MAIN pass side: copy the finished sun cascade slices into the
        // dedicated SVP atlas RIGHT HERE - after r_sun.sync() (the slices are final) and BEFORE
        // render_lights, whose first spot page clear destroys slice 0 (the NEAR cascade;
        // MIDDLE/FAR would survive in slices 1/2, but all three are copied for one uniform window).
        if (!svp_pass && svp_sun_reuse_active() && sun_was_active &&
            Target->svp_rt_smap_depth && Target->svp_rt_smap_depth->valid() &&
            Target->svp_rt_smap_depth->pSurface && Target->rt_smap_depth &&
            Target->rt_smap_depth->pSurface)
        {
            const UINT sun_base = UINT(svp_smap_pages());
            if (Target->svp_rt_smap_depth->n_slices >= sun_base + R__NUM_SUN_CASCADES)
            {
                ID3D11Texture2D* dst_tex = static_cast<ID3D11Texture2D*>(Target->svp_rt_smap_depth->pSurface);
                ID3D11Texture2D* src_tex = static_cast<ID3D11Texture2D*>(Target->rt_smap_depth->pSurface);
                // Unbind the atlas from the output-merger before the copy reads it. Done THROUGH
                // the backend so the CPU cache stays coherent (the former ClearState()+Invalidate()
                // wiped viewport/IA/sampler state that Invalidate() does not restore). The cascade
                // lists were executed with RestoreContextState=FALSE, so the depth target is not
                // bound on the device any more; the accum_direct_blend quad above only holds it as
                // an SRV, and read-side bindings do not block a copy source in D3D11.
                dsgraph.cmd_list.set_RT(nullptr, 0);
                dsgraph.cmd_list.set_RT(nullptr, 1);
                dsgraph.cmd_list.set_RT(nullptr, 2);
                dsgraph.cmd_list.set_ZB(nullptr);
                for (UINT i = 0; i < R__NUM_SUN_CASCADES; ++i)
                    HW.get_context(CHW::IMM_CTX_ID)->CopySubresourceRegion(
                        dst_tex, D3D11CalcSubresource(0, sun_base + i, 1), 0, 0, 0,
                        src_tex, D3D11CalcSubresource(0, i, 1), nullptr);
                svp_sun_slices_ready = true;
            }
        }
#endif
    }
    const float svp_ms_sun = svp_pass ? float(svp_t_sun.GetElapsed_sec() * 1000.0) : 0.f;

    {
        ZoneScopedN("Render/SelfIllum");
        PERF_SCOPE_IF(!svp_pass, rpass_selfillum);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_selfillum);
        PIX_EVENT(DEFER_SELF_ILLUM);
        Target->phase_accumulator(dsgraph.cmd_list);
        // Render emissive geometry, stencil - write 0x0 at pixel pos
        dsgraph.cmd_list.set_xform_project(Device.mProject);
        dsgraph.cmd_list.set_xform_view(Device.mView);
        // Stencil - write 0x1 at pixel pos -
        if (!o.msaa)
        {
            dsgraph.cmd_list.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0xff,
                D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
        }
        else
        {
            dsgraph.cmd_list.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0x7f,
                D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
        }
        dsgraph.cmd_list.set_CullMode(CULL_CCW);
        dsgraph.cmd_list.set_ColorWriteEnable();
        dsgraph.render_emissive();
        // P2.3: flush the deferred segment (sun blend + emissive) before the combine reads the
        // accumulator. Everything recorded into dsgraph.cmd_list so far is now executed.
        SubmitSVPDeferred(dsgraph);
    }
    if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::LightsSelfIllum);

    // Вариант A: for the scope pass, filter the light package by the NARROW scope frustum -
    // lights whose volume sphere (position + range, covering the shadow extent) misses the lens
    // view skip shadow-map building and accumulation entirely. The main package is untouched.
    // Only when the parallel path built the frustum snapshot (svp_parallel).
    // Frame driver (shadow-transfer): the filtering happens EARLIER - on the main pass, into the
    // LP_svp_* members, so the transferred shadow pages match exactly what the scope pass
    // accumulates. Without a deferred frame driver (GL) the scope pass still needs a light package
    // of its own, and its own collection went away with the second Calculate(): the same main-pass
    // snapshot is used there, only its shadow pages are built by the scope pass itself.
    const bool svp_pkg_snapshot = svp_pass && svp_parallel;
    const bool svp_use_prebuilt = svp_pass && svp_shadow_stage != 0;
    // Prebuilt pages skip the per-light occq entirely (the main pass already decided). Without them
    // the legacy per-light visibility stays on: a light the main view culled must not be
    // accumulated into the scope image.
    const bool svp_no_vis = svp_use_prebuilt || (svp_pass && svp_parallel && svp_frame_driver);

    // Snapshot into the LP_svp_* members BEFORE the main pass consumes its own packages
    // (render_lights drains them) - these light pointers are what the scope pass consumes.
    if (!svp_pass && svp_parallel)
    {
        filter_light_package_for_svp(LP_normal, LP_svp_normal);
        filter_light_package_for_svp(LP_pending, LP_svp_pending);
    }

    // Lighting, non dependant on OCCQ
    if (svp_pass)
        svp_t_lights.Start();
    {
        ZoneScopedN("Render/LightsNoOccq");
        PERF_SCOPE_IF(!svp_pass, rpass_lights_noocc);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_lights);
        PIX_EVENT(DEFER_LIGHT_NO_OCCQ);
        // Stage 1b/1c: the scope package is the main pass's snapshot, prefiltered by the narrow
        // lens frustum; with transferred shadow pages (DX11 frame driver) it also skips the
        // per-light occq - without them (GL) the legacy per-light visibility stays on.
        // One-time look at the light package the scope pass is about to accumulate: an empty package is the other way
        // the scope geometry can come out black while the sky (drawn by the combine itself) stays correct.
        {
            static bool s_svp_lp_logged = false;
            if (svp_pass && !s_svp_lp_logged)
            {
                s_svp_lp_logged = true;
                const light_Package& lpk = svp_pkg_snapshot ? LP_svp_normal : LP_normal;
                Msg("* SVP scope lights: snapshot=%d shadowed=%u point=%u spot=%u sun_off=%d no_vis=%d",
                    s32(svp_pkg_snapshot), u32(lpk.v_shadowed.size()), u32(lpk.v_point.size()), u32(lpk.v_spot.size()),
                    s32(ps_r__svp_skip_sun_csm != 0), s32(svp_no_vis));
            }
        }
        render_lights(svp_pkg_snapshot ? LP_svp_normal : LP_normal, svp_no_vis);
    }
    if (!svp_pass) HW.GpuMarkPass(CHW::GpuMark::LightsFirst);
    const float svp_ms_lights = svp_pass ? float(svp_t_lights.GetElapsed_sec() * 1000.0) : 0.f;
    if (svp_pass)
        svp_t_occq.Start();

    // Lighting, dependant on OCCQ
    {
        ZoneScopedN("Render/LightsOccq");
        PERF_SCOPE_IF(!svp_pass, rpass_lights_occ);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_lights);
        PIX_EVENT(DEFER_LIGHT_OCCQ);
        // Same as above: the pending package is the main pass's snapshot filtered by the lens
        // frustum; the per-light visibility follows the same rule as the normal package.
        render_lights(svp_pkg_snapshot ? LP_svp_pending : LP_pending, svp_no_vis);
    }
    const float svp_ms_occq = svp_pass ? float(svp_t_occq.GetElapsed_sec() * 1000.0) : 0.f;

    // Release the sealed smap lists of this pass's light tasks (executed on IMM already).
    ReleaseSVPReplayLists();

    // P2.3: execute all deferred-recorded lighting before the combine reads the
    // G-buffer/accumulator.
    SubmitSVPDeferred(dsgraph);

    // BUG-1/BUG-3: phase_combine/render_forward drain second-order geometry from
    // get_imm_context() only. The scope pass's water (mapDistort) and particles
    // (mapNormalPasses[1], mapSorted) are in ITS dsgraph. Copy them into the (now
    // empty) imm context so the combine's existing drain paths handle them through
    // RCache (correct render state). After phase_combine, render_distort/render_sorted
    // clean the imm lists; the tail VERIFY(dsgraph.mapDistort.empty()) passes because
    // we clear the scope's lists after copying.
    // NOTE: std::swap is NOT safe here — xr_fixed_map has an internal node pool tied
    // to its owning dsgraph; swapping moves the pool pointer, and release_context
    // frees the pool while the other dsgraph still references it (use-after-free).
    // A parameter approach (passing dsgraph to phase_combine) caused DEVICE_HUNG because
    // render_graph records into the dsgraph's deferred cmd_list while the render targets
    // are set on RCache (immediate context) — incompatible GPU state.
    if (svp_pass)
    {
        auto& imm = get_imm_context();
        // mapDistort (water)
        for (auto* cur = dsgraph.mapDistort.begin(); cur != dsgraph.mapDistort.end(); ++cur)
            imm.mapDistort.insert(cur->first, cur->second);
        dsgraph.mapDistort.clear();
        // mapSorted (sorted particles)
        for (auto* cur = dsgraph.mapSorted.begin(); cur != dsgraph.mapSorted.end(); ++cur)
            imm.mapSorted.insert(cur->first, cur->second);
        dsgraph.mapSorted.clear();
        // mapNormalPasses[1] and mapMatrixPasses[1] (priority-1 forward geometry)
        for (int j = 0; j < SHADER_PASSES_MAX; ++j)
        {
            for (auto* cur = dsgraph.mapNormalPasses[1][j].begin(); cur != dsgraph.mapNormalPasses[1][j].end(); ++cur)
                imm.mapNormalPasses[1][j].insert(cur->first, cur->second);
            dsgraph.mapNormalPasses[1][j].clear();
            for (auto* cur = dsgraph.mapMatrixPasses[1][j].begin(); cur != dsgraph.mapMatrixPasses[1][j].end(); ++cur)
                imm.mapMatrixPasses[1][j].insert(cur->first, cur->second);
            dsgraph.mapMatrixPasses[1][j].clear();
        }
    }

    // Postprocess
    if (svp_pass)
        svp_t_combine.Start();
    {
        ZoneScopedN("Render/Combine");
        PERF_SCOPE_IF(!svp_pass, rpass_combine);
        PERF_SCOPE_IF(svp_pass, rsvp_pass_combine);
#if XR_PERF_METRICS
        // render/combine/*: lets the combine's steps and callees time themselves for the main pass only.
        xray::perf::ScopedTag perf_combine_tag(g_perf_combine_main, (!svp_pass && xray::perf::g_perf_metrics_active) ? 1 : 0);
        [[maybe_unused]] const u32 perf_draws0 = RCache.stat.render.calls;
#endif
        PIX_EVENT(DEFER_LIGHT_COMBINE);
        // 50o: render/gpu/combine (forward, sorted, distort, postprocess)
        if (!svp_pass)
            HW.GpuMarkPass(CHW::GpuMark::Combine);
        GW_GL_CHECKPOINT(svp_pass ? "scope pass before combine" : "scene before combine");
        Target->phase_combine();
        GW_GL_CHECKPOINT(svp_pass ? "scope pass after combine" : "scene after combine");
        if (!svp_pass)
            HW.GpuMarkPass(CHW::GpuMark::CombineEnd);
        PERF_ADD_IF(!svp_pass, rcomb_draws, RCache.stat.render.calls - perf_draws0);
    }

    // One line per 120 scope frames: the split that decides the next step. If `sun` + `lights_*` dominate, the cost is the
    // light-centric work (shadow maps, sun cascades) and no render-scale change can touch it; if `combine` dominates, the
    // fullscreen post-process is the target instead.
    if (svp_pass)
    {
        static u32 s_svp_timing_reports = 0;
        if ((++s_svp_timing_reports % 120) == 0)
        {
            const float ms_combine = float(svp_t_combine.GetElapsed_sec() * 1000.0);
            const float ms_total = float(svp_t_all.GetElapsed_sec() * 1000.0);
            Msg("* SVP scope timing: sun=%.2f lights_no_occq=%.2f lights_occq=%.2f combine=%.2f | covered=%.2f "
                "total=%.2f ms (worker_gbuffer=%d scale=%.2f)",
                svp_ms_sun, svp_ms_lights, svp_ms_occq, ms_combine,
                svp_ms_sun + svp_ms_lights + svp_ms_occq + ms_combine, ms_total, s32(svp_worker_gbuffer),
                ps_r__second_vp_render_scale);
        }
    }

    // render/pass/tail: everything from here to the end of Render() (main pass only).
    PERF_SCOPE_IF(!svp_pass, rpass_tail);

    // phase_pp (inside phase_combine) has already presented the scaled scene into the real
    // backbuffer and left it bound with a full-size viewport: restore members/named textures.
    if (main_scaled)
        Target->MainScaleEnd();

#ifdef USE_OGL
    // R16 stage 2c (GL): the scope job armed in HW.Present() at the end of the previous frame borrows a pooled
    // dsgraph. Join it here - the latest point of the frame body, so the job kept a whole frame of overlap with
    // this main pass - and BEFORE D3DXRenderBase::End() -> cleanup_contexts() resets the pool under it. No-op on
    // DX11 (the deferred path has its own wait), in modes 0/1 and whenever no job is outstanding.
    if (!svp_pass)
        SvpWorkerCtxWaitJob(/*timeout_ms=*/-1);
#endif

    {
        static u32 s_pass_reports = 0;
        if ((++s_pass_reports % 240) == 0)
        {
            const float ms = float(t_svp_render_pass.GetElapsed_sec() * 1000.0);
            const float dt = Device.fTimeDelta * 1000.f;
            Msg("* SVP frame cost: %s render=%.2f ms, frame dt=%.2f ms (fps~%.0f) geom=%d scale=%.2f",
                svp_pass ? "scope" : "main ", ms, dt, dt > 0.f ? 1000.f / dt : 0.f, s32(ps_r__svp_gl_worker_geometry),
                ps_r__second_vp_render_scale);
        }
    }

    VERIFY(dsgraph.mapDistort.empty());
    GW_GL_CHECKPOINT(m_SecondViewportPass ? "scope pass end" : "scene end");
}

void CRender::BindBackbufferForUI()
{
    GW_GL_CHECKPOINT("ui begin");
    Target->u_setrt(RCache, Device.dwWidth, Device.dwHeight, Target->get_base_rt(), 0, 0, Target->get_base_zb());
    // Raw u_setrt never pushes a GPU viewport: after a scaled SVP pass it may still be sw×sh,
    // which would rasterize the UI into the top-left corner of the backbuffer.
    RCache.SetViewport({ 0.f, 0.f, float(Device.dwWidth), float(Device.dwHeight), 0.f, 1.f });
}

void CRender::svp_target_size(u32& w, u32& h) const
{
    // Read on every scope frame: whatever r__second_vp_render_scale holds now (manual or the effective auto value)
    // sizes the next (re)creation of the twins - SVPTargetsEnsure recreates them on any size change.
    const float sc = clampr(ps_r__second_vp_render_scale, 0.05f, 1.f);
    w = _max(1u, (u32)iFloor(float(Device.dwWidth) * sc + 0.5f));
    h = _max(1u, (u32)iFloor(float(Device.dwHeight) * sc + 0.5f));
}

void CRender::RenderSecondViewport()
{
    // Invoked by IGame_Level::OnRender on scope (SVP) frames.
    // 50o: render/gpu/svp - the whole scope pass (its deferred list is executed inside, by its phase_combine)
    HW.GpuMarkPass(CHW::GpuMark::SvpBegin);
    u32 sw, sh;
    svp_target_size(sw, sh);
    Target->ResizeSecondVPRT(sw, sh);

    // Реальный размер rt_secondVP -> шейдер линзы (m_svp_rt_capture.y/.w). При
    // r__second_vp_render_scale < 1 картинка в линзе растягивается, и шейдер по этому
    // размеру включает компенсирующий шарпен. Пишем ДО сохранения вектора ниже, чтобы
    // значение попало в saved_svp_capture и пережило .set(1,0,0,0) на время прохода.
    if (g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
    {
        g_pGamePersistent->m_pGShaderConstants->m_svp_rt_capture.y = float(sw);
        g_pGamePersistent->m_pGShaderConstants->m_svp_rt_capture.w = float(sh);
    }

    // Render this pass into a parallel sw×sh RT set ($user$sv_*) at ANY scale - including 1.0:
    // without the twins the scope pass renders into the MAIN G-buffer surfaces, whose
    // depth/stencil/accumulator state was already consumed by the main pass, and the lens
    // output collapses to gray. At scale 1.0 the twins are simply full-size (extra VRAM, but
    // correct); silently falls back to the main-surface chain if the target set cannot be created.
    // R12: the twins (and the atlas, on the worker path) may have been freed by the idle check; the worker path
    // recreated them already in BeginSecondVPCalculateParallel, the sequential one does it here.
    svp_vram_mark_used();
    CTimer svp_vram_timer;
    if (svp_vram_released)
        svp_vram_timer.Start();
    const bool scaled_pipeline = Target->SVPTargetsEnsure(sw, sh);
    if (svp_vram_released)
    {
        svp_vram_recreate_ms += svp_vram_timer.GetElapsed_sec() * 1000.f;
        svp_vram_released = false;
        Msg("* [hw] svp: resources recreated in %.2f ms (~%u MB)", svp_vram_recreate_ms,
            u32(Target->SVPResourcesBytes() >> 20));
        svp_vram_recreate_ms = 0.f;
    }
    if (scaled_pipeline)
        Target->SVPPipelineBegin();

    Fvector4 saved_svp_capture{};
    if (g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
    {
        saved_svp_capture = g_pGamePersistent->m_pGShaderConstants->m_svp_rt_capture;
        g_pGamePersistent->m_pGShaderConstants->m_svp_rt_capture.set(1.f, 0.f, 0.f, 0.f);
    }

    // Render scope RT without gameplay PP (NV/psy/etc.) to avoid doubled PP inside scope lens.
    SPPInfo neutral_pp = pp_identity;
    neutral_pp.cm_influence = 0.f;
    neutral_pp.cm_interpolate = 1.f;
    neutral_pp.cm_tex1 = "";
    neutral_pp.cm_tex2 = "";
    SetPostProcessParams(neutral_pp);

    m_SecondViewportPass = true;
    m_SecondViewportOutputToRT = true;
    // R16 stage 2d: the scope pass still runs here on the main thread even with the shared-context worker, because the
    // worker records only the G-buffer twins - the lighting/combine phases that turn them into rt_secondVP are the main
    // thread's. Inside Render() the geometry recording is replaced by a GPU wait for the worker's fence (part0 svp_pass
    // branch), so the expensive half (visibility build + ~1000 world draws) stays off this thread.
    Render();
    m_SecondViewportOutputToRT = false;
    m_SecondViewportPass = false;
    // 31-svp-scope.md: the sequential scope build (if any) was joined by the Render() above (r_main.sync) - the next
    // build (KickMainBuildEarly, the next main Calculate) must not take the scope's frustum or mark.
    svp_seq_build = false;
    svp_seq_frustum_valid = false;

    // Stage B: release this frame's dedicated SVP dsgraph context - its visibility maps have been
    // drained by the Render() above. Next SVP frame allocates a fresh one.
    if (svp_context_id != R_dsgraph_structure::INVALID_CONTEXT_ID)
    {
        release_context(svp_context_id);
        svp_context_id = R_dsgraph_structure::INVALID_CONTEXT_ID;
    }
    svp_dsgraph = nullptr;
    r_main_dsgraph_override = nullptr;

    // Restore before returning: bullet tracers are drawn right after this call into rt_secondVP,
    // which stays bound on purpose (SVPPipelineEnd does not touch live GPU state).
    if (scaled_pipeline)
        Target->SVPPipelineEnd();

    if (g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
        g_pGamePersistent->m_pGShaderConstants->m_svp_rt_capture = saved_svp_capture;

    // Restore main-view postprocess parameters after second viewport render.
    if (g_pGameLevel)
        g_pGameLevel->Cameras().ApplyDevice();

    HW.GpuMarkPass(CHW::GpuMark::SvpEnd);
}

void CRender::render_forward()
{
    ZoneScoped;
    auto& dsgraph = get_imm_context();

    //******* Main render - second order geometry (the one, that doesn't support deffering)
    //.todo: should be done inside "combine" with estimation of of luminance, tone-mapping, etc.
    {
        // render/combine/* (main pass only, see g_perf_combine_main)
        [[maybe_unused]] const bool perf_main = g_perf_combine_main != 0;
        //	Igor: we don't want to render old lods on next frame.
        dsgraph.mapLOD.clear();
        {
            ZoneScopedN("combine/forward");
            PERF_SCOPE_IF(perf_main, rcomb_forward);
            [[maybe_unused]] const u32 perf_draws0 = dsgraph.cmd_list.stat.render.calls;
            dsgraph.render_graph(1); // normal level, secondary priority
            dsgraph.PortalTraverser.fade_render(); // faded-portals
            if (perf_main) HW.GpuMarkPass(CHW::GpuMark::CombFwdGraph);
            PERF_ADD_IF(perf_main, rcomb_forward_draws, dsgraph.cmd_list.stat.render.calls - perf_draws0);
        }
        {
            PERF_SCOPE_IF(perf_main, rcomb_sorted);
            PERF_ADD_IF(perf_main, rcomb_sorted_items, dsgraph.mapSorted.size() + dsgraph.mapHUDSorted.size());
            [[maybe_unused]] const u32 perf_draws0 = dsgraph.cmd_list.stat.render.calls;
            dsgraph.render_sorted(true); // strict-sorted geoms (main_combine: the R1 particle batch, ps_* metrics)
            if (perf_main) HW.GpuMarkPass(CHW::GpuMark::CombFwdSorted);
            PERF_ADD_IF(perf_main, rcomb_sorted_draws, dsgraph.cmd_list.stat.render.calls - perf_draws0);
        }
        {
            ZoneScopedN("combine/rain_last");
            PERF_SCOPE_IF(perf_main, rcomb_rain);
            g_pGamePersistent->Environment().RenderLast(); // rain/thunder-bolts
        }
    }
}

// Перед началом рендера мира --#SM+#--
void CRender::BeforeWorldRender() {}

// Копия бэкбуфера (текущего экрана) в рендер-таргет второго вьюпорта.
// Используется HUD-overlay прицелом (g_3d_scopes 3).
void CRender::CopyBackbufferToSecondVPRT()
{
    if (Target->rt_secondVP && (Target->rt_secondVP->dwWidth != Device.dwWidth || Target->rt_secondVP->dwHeight != Device.dwHeight))
        Target->ResizeSecondVPRT(Device.dwWidth, Device.dwHeight);

    // На этом пути rt_secondVP всегда в размер экрана - сообщаем это шейдеру линзы,
    // иначе он унаследовал бы уменьшенный размер от предыдущего выделенного прохода
    // и включил бы ненужный шарпен.
    if (g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
    {
        g_pGamePersistent->m_pGShaderConstants->m_svp_rt_capture.y = float(Device.dwWidth);
        g_pGamePersistent->m_pGShaderConstants->m_svp_rt_capture.w = float(Device.dwHeight);
    }
#ifdef USE_DX9
    IDirect3DSurface9* pBuffer = nullptr;
    HW.pDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &pBuffer, nullptr);
    D3DXLoadSurfaceFromSurface(Target->rt_secondVP->pRT, nullptr, nullptr, pBuffer, nullptr, nullptr, D3DX_DEFAULT, 0);
    pBuffer->Release();
#endif
#ifdef USE_DX11
    // Back buffer lives on IDXGISwapChain; m_pSwapChain2 is optional (QueryInterface may fail).
    if (HW.m_pSwapChain && Target->rt_secondVP && Target->rt_secondVP->pSurface)
    {
        ID3DTexture2D* pBuffer = nullptr;
        if (SUCCEEDED(HW.m_pSwapChain->GetBuffer(0, __uuidof(ID3DTexture2D), (LPVOID*)&pBuffer)) && pBuffer)
        {
            auto pContext = HW.get_context(CHW::IMM_CTX_ID);
            pContext->CopyResource(Target->rt_secondVP->pSurface, pBuffer);
            pBuffer->Release();
        }
    }
#endif
#ifdef USE_OGL
    // HUD overlay scope (g_3d_scopes 2): copy the clean zoomed world (post-combine, no HUD) into
    // rt_secondVP so the scope lens (model_scope_lense.ps sampling s_vp2) shows a live frame.
    // Without this the lens never updates (stale first frame) — GL was missing this branch while
    // DX9/DX11 had it. GL 4.1 has no glCopyImageSubData (needs 4.3), so we blit via 2 FBOs — the
    // source is the engine's base color RT (Target->get_base_rt() = rt_Base[CurrentBackBuffer],
    // already holds the final world image after phase_combine), the dest is rt_secondVP.
    if (Target->rt_secondVP && Target->rt_secondVP->pRT)
    {
        const GLuint srcRT = Target->get_base_rt();
        const GLuint dstRT = Target->rt_secondVP->pRT;
        if (srcRT && dstRT)
        {
            static GLuint s_readFBO = 0, s_drawFBO = 0;
            if (!s_readFBO) CHK_GL(glGenFramebuffers(1, &s_readFBO));
            if (!s_drawFBO) CHK_GL(glGenFramebuffers(1, &s_drawFBO));

            GLint prevRead = 0, prevDraw = 0;
            CHK_GL(glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead));
            CHK_GL(glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw));

            CHK_GL(glBindFramebuffer(GL_READ_FRAMEBUFFER, s_readFBO));
            CHK_GL(glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, srcRT, 0));
            CHK_GL(glReadBuffer(GL_COLOR_ATTACHMENT0));

            CHK_GL(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_drawFBO));
            CHK_GL(glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dstRT, 0));
            CHK_GL(glDrawBuffer(GL_COLOR_ATTACHMENT0));

            // rt_secondVP was resized above to match Device.dwWidth/Height, so blit is 1:1 (GL_NEAREST).
            // Y-flip the source region. rt_secondVP must end up in the SAME orientation as the PiP path
            // (g_3d_scopes 1) leaves it, because model_scope_lense.ps samples s_vp2 the same way for both
            // modes (no per-mode V-flip in the lens shader — it mirrors DX r3/r4 which never flip).
            //   - PiP path:   rt_secondVP is filled by phase_pp through the GL-reordered postprocess VB,
            //                 which stores the frame screen-aligned for gl_FragCoord sampling.
            //   - Overlay:    get_base_rt() is written by phase_combine through a DIFFERENT VB layout, so
            //                 its rows run the opposite way. An identity copy would hand the lens an
            //                 upside-down frame (observed); flipping the source Y here lands the world
            //                 upright in the lens, matching the PiP orientation.
            CHK_GL(glBlitFramebuffer(
                0, Device.dwHeight, Device.dwWidth, 0,
                0, 0, Target->rt_secondVP->dwWidth, Target->rt_secondVP->dwHeight,
                GL_COLOR_BUFFER_BIT, GL_NEAREST));

            // Restore the FBO bindings the rest of the frame expects (the engine keeps HW.pFB bound
            // as both read/draw outside of blit helpers — see R_Backend_Runtime.h set_FB).
            CHK_GL(glBindFramebuffer(GL_READ_FRAMEBUFFER, prevRead));
            CHK_GL(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDraw));
        }
    }
#endif
}

// После рендера мира и пост-эффектов --#SM+#-- +SecondVP+
void CRender::AfterWorldRender()
{
    // HUD overlay scope (g_3d_scopes 3): clean zoomed frame (no HUD) for the scope lens.
    if (m_HudOverlayActive)
        CopyBackbufferToSecondVPRT();
}
} // namespace xray::render::RENDER_NAMESPACE
