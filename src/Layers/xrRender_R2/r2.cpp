#include "stdafx.h"

#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrCore/PostProcess/PPInfo.hpp"

#include "xrEngine/device.h"
#include "xrEngine/IGame_Persistent.h"
#include "xrEngine/IGame_Level.h"
#include "xrEngine/XR_IOConsole.h"
#include "xrEngine/GameFont.h"
#include "xrEngine/PerformanceAlert.hpp"

#include "Layers/xrRender/FBasicVisual.h"
#include "Layers/xrRender/FVF.h"
#include "Include/xrRender/KinematicsAnimated.h"
#include "Layers/xrRender/SkeletonCustom.h"
#include "Layers/xrRender/SkeletonX.h" // CSkeletonX::ShaderSkinningMode (model_MakeGhost)
#include "Layers/xrRender/dxWallMarkArray.h"
#include "Layers/xrRender/dxUIShader.h"
#include "xrCore/_std_extensions.h"

#include "PreviewSceneRenderer.h"

#include <algorithm>
#if defined(USE_DX11)
#include "Layers/xrRenderDX11/3DFluid/dx113DFluidManager.h"
#endif

#ifdef USE_OGL
namespace xray::render::RENDER_NAMESPACE
{
// R16 stage 2d: the GL scope-worker's teardown hooks (glSvpWorkerContext.cpp / glSvpWorkerObjects.cpp are compiled
// into this same library on the GL build, so local declarations keep the R2 layer free of GL headers).
// WaitJob: the level is going away - a job still in flight must be joined before the world it walks is freed.
// DropOnNextJob: the passes and declarations of this level are destroyed now, so the worker must delete its copies.
bool SvpWorkerCtxWaitJob(int timeout_ms);
void SvpWorkerCtxFrameEnd();
void SvpWorkerObjectsDropOnNextJob();
}
#endif

namespace xray::render::RENDER_NAMESPACE
{
CRender RImplementation;

//////////////////////////////////////////////////////////////////////////
class CGlow final : public IRender_Glow
{
public:
    CGlow()
    {
        color.set(1.f, 1.f, 1.f, 1.f);
    }
    ~CGlow() override { set_active(false); }

    void set_active(bool b) override
    {
        if (m_active == b)
            return;

        m_active = b;
        if (RImplementation.Glows)
        {
            if (m_active)
                RImplementation.Glows->Register(this);
            else
                RImplementation.Glows->Unregister(this);
        }
    }

    bool get_active() override { return m_active; }
    void set_ignore_occlusion(bool b) override { m_ignore_occlusion = b; }
    bool get_ignore_occlusion() const override { return m_ignore_occlusion; }
    void set_render_in_second_viewport(bool b) override { m_render_in_second_viewport = b; }
    bool get_render_in_second_viewport() const override { return m_render_in_second_viewport; }
    void set_world_glow(bool b) override { m_world_glow = b; }
    bool get_world_glow() const override { return m_world_glow; }

    void set_position(const Fvector& P) override
    {
        position.set(P);
    }

    void set_direction(const Fvector& D) override
    {
        direction.normalize_safe(D);
    }

    void set_radius(float R) override
    {
        radius = R;
    }

    void set_texture(LPCSTR name) override
    {
        // B2.6: called by the game code - on an overlap frame from the Game logic thread while CGlowManager::Render
        // takes its references to the shaders of the registered glows. Create the new shaders outside any lock,
        // publish them under the manager's leaf lock (the one Render snapshots under) and release the old ones
        // after it: the last reference destroys a shader, which must not happen under the leaf lock nor while
        // Render is about to add a reference to it.
        ref_shader new_shader, new_shader_occlusion;
        if (name && name[0])
        {
            // Reuse the existing flare additive shader for world-space glow sprites.
            new_shader.create("effects\\flare", name);
            // CGlowManager::Render already tests occlusion itself. effects\gw_glow is not in shaders.xr, and a
            // missing shader is replaced by the opaque stub_default (a black quad round the glow), so the flare
            // shader serves the occluded glows too.
            new_shader_occlusion = new_shader;
        }

        std::unique_lock<std::mutex> guard;
        if (RImplementation.Glows)
            guard = RImplementation.Glows->LockActive();
        shader.swap(new_shader);
        shader_occlusion.swap(new_shader_occlusion);
        guard = {}; // unlock before the old shaders (now in new_*) are released at the end of the scope
    }

    void set_color(const Fcolor& C) override
    {
        color.set(C);
    }

    void set_color(float r, float g, float b) override
    {
        color.set(r, g, b, 1.f);
    }

public:
    bool m_active{ false };
    bool m_ignore_occlusion{ false };
    bool m_render_in_second_viewport{ true };
    bool m_world_glow{ false };
    Fvector position{ 0.f, 0.f, 0.f };
    Fvector direction{ 0.f, 0.f, 0.f };
    float radius{ 0.1f };
    Fcolor color;
    // shader: no depth test, for ignore_occlusion glows (the laser dot lies
    // right on the picked surface and would z-fight with a Z-test).
    // shader_occlusion: depth-tested sprite for world glows.
    ref_shader shader;
    ref_shader shader_occlusion;
};

namespace
{
// The glow sprite is shifted along the beam by up to this distance (capped by
// the glow radius) to keep its quad plane out of the owner's geometry: torch
// guide bones sit inside the NPC's body and would self-occlude a depth-tested
// glow sprite.
constexpr float MAX_GLOW_LENS_OFFSET = 0.3f;

IC void FillGlowSprite(FVF::LIT*& pv, const Fvector& pos, float radius, u32 color)
{
    const Fvector& top = Device.vCameraTop;
    const Fvector& right = Device.vCameraRight;

    Fvector vr, vt;
    vr.mul(right, radius);
    vt.mul(top, radius);

    Fvector a, b, c, d;
    a.sub(vt, vr);
    b.add(vt, vr);
    c.invert(a);
    d.invert(b);

    pv->set(d.x + pos.x, d.y + pos.y, d.z + pos.z, color, 0.f, 1.f);
    ++pv;
    pv->set(a.x + pos.x, a.y + pos.y, a.z + pos.z, color, 0.f, 0.f);
    ++pv;
    pv->set(c.x + pos.x, c.y + pos.y, c.z + pos.z, color, 1.f, 1.f);
    ++pv;
    pv->set(b.x + pos.x, b.y + pos.y, b.z + pos.z, color, 1.f, 0.f);
    ++pv;
}

IC bool IsGlowSampleVisible(const Fvector& camera_pos, const Fvector& sample_pos)
{
    if (!g_pGameLevel)
        return true;

    Fvector to_sample;
    to_sample.sub(sample_pos, camera_pos);

    const float dist_sq = to_sample.square_magnitude();
    if (dist_sq <= EPS_S)
        return true;

    const float dist = _sqrt(dist_sq);
    Fvector ray_dir;
    ray_dir.div(to_sample, dist);

    const float test_range = dist - 0.03f;
    if (test_range <= EPS_S)
        return true;

    return !g_pGameLevel->ObjectSpace.RayTest(camera_pos, ray_dir, test_range, collide::rqtBoth, nullptr, nullptr);
}
} // namespace

void CGlowManager::Initialize()
{
    if (m_hGeom)
        return;

    m_hGeom.create(FVF::F_LIT, RImplementation.Vertex.Buffer(), RImplementation.QuadIB);
}

void CGlowManager::Destroy()
{
    {
        std::lock_guard<std::mutex> guard(m_active_lock);
        m_active.clear();
    }
    m_hGeom.destroy();
}

void CGlowManager::Register(IRender_Glow* glow)
{
    GW_OVERLAP_HAZARD("CGlowManager::Register");
    if (!glow)
        return;

    std::lock_guard<std::mutex> guard(m_active_lock);
    if (std::find(m_active.begin(), m_active.end(), glow) == m_active.end())
        m_active.push_back(glow);
}

void CGlowManager::Unregister(IRender_Glow* glow)
{
    GW_OVERLAP_HAZARD("CGlowManager::Unregister");
    if (!glow)
        return;

    std::lock_guard<std::mutex> guard(m_active_lock);
    m_active.erase(std::remove(m_active.begin(), m_active.end(), glow), m_active.end());
}

void CGlowManager::Render()
{
    // A drawable glow and its own reference to the shader to draw it with (B2.6, see CGlow::set_texture).
    struct glow_item
    {
        CGlow* glow;
        ref_shader shader;
    };
    xr_vector<glow_item> glows;
    {
        // B2.1: the game code (Game logic thread on an overlap frame) registers/unregisters glows while this runs in
        // the combine phase - copy the drawable ones under the lock and draw from the copy. The copied glows stay
        // alive until the end of the frame: their last ref_glow released on the Game thread is deferred to PostJoin.
        // B2.6: the shader references are taken here too, under the lock set_texture swaps the shaders under.
        std::lock_guard<std::mutex> guard(m_active_lock);
        if (m_active.empty())
            return;

        glows.reserve(m_active.size());
        for (IRender_Glow* glow_itf : m_active)
        {
            auto* glow = static_cast<CGlow*>(glow_itf);
            if (!glow->m_active || !glow->shader || glow->radius <= EPS_L)
                continue;
            if (RImplementation.IsSecondViewportRenderPass() && !glow->m_render_in_second_viewport)
                continue;

            // Depth-tested sprite for world glows; the plain flare shader stays
            // only for ignore_occlusion glows (they lie on the picked surface).
            glows.push_back({ glow, glow->m_ignore_occlusion ? glow->shader : glow->shader_occlusion });
        }
    }

    Initialize();

    // render/combine/glows_* (main pass combine only, see g_perf_combine_main)
    [[maybe_unused]] const bool perf_main = g_perf_combine_main != 0;
    PERF_ADD_IF(perf_main, rcomb_glows_active, glows.size());

    if (glows.empty())
        return;

    std::sort(glows.begin(), glows.end(), [](const glow_item& left, const glow_item& right)
    {
        return left.shader._get() < right.shader._get();
    });

    const Fvector camera_pos = Device.vCameraPosition;
    const float far_plane = g_pGamePersistent ? g_pGamePersistent->Environment().CurrentEnv.far_plane : 300.f;
    const float inv_far_plane_sq = far_plane > EPS_L ? 1.f / _sqr(far_plane) : 0.f;

    u32 v_offset = 0;
    const u32 vb_stride = m_hGeom.stride();
    FVF::LIT* const start = static_cast<FVF::LIT*>(RImplementation.Vertex.Lock(glows.size() * 4, vb_stride, v_offset));
    FVF::LIT* cursor = start;

    xr_vector<u32> vertex_offsets;
    vertex_offsets.reserve(glows.size());
    xr_vector<ref_shader> shaders;
    shaders.reserve(glows.size());
    u32 draw_count = 0;

    for (glow_item& item : glows)
    {
        CGlow* const glow = item.glow;
        // Lens position: shift the sprite out of the owner's geometry along
        // the beam, so the occlusion tests below don't always cull the glow
        // with the owner itself (torch guide bones sit inside the NPC's body).
        const bool has_direction = glow->direction.square_magnitude() > EPS_S;
        Fvector lens_pos = glow->position;
        if (has_direction)
            lens_pos.mad(glow->direction, _min(glow->radius, MAX_GLOW_LENS_OFFSET));

        Fvector to_glow;
        to_glow.sub(lens_pos, camera_pos);
        const float dist_sq = to_glow.square_magnitude();
        if (dist_sq <= EPS_S)
            continue;

        const float dist = _sqrt(dist_sq);
        // The occlusion ray must go camera -> glow; the old code normalized
        // glow -> camera and shot from the camera, testing only the space
        // behind the camera, so obstacles between camera and glow were
        // never sampled.
        Fvector ray_dir;
        ray_dir.div(to_glow, dist);

        if (!glow->m_ignore_occlusion && g_pGameLevel && dist > 0.05f)
        {
            PERF_SCOPE_IF(perf_main, rcomb_glows_occ);
            PERF_ADD_IF(perf_main && glow->m_world_glow, rcomb_glows_world, 1);
            bool is_visible = true;

            if (glow->m_world_glow)
            {
                u32 visible_samples = 0;

                if (IsGlowSampleVisible(camera_pos, lens_pos))
                    ++visible_samples;

                const float sample_radius = glow->radius * 0.75f;
                if (sample_radius > EPS_S)
                {
                    Fvector right_offset, top_offset;
                    right_offset.mul(Device.vCameraRight, sample_radius);
                    top_offset.mul(Device.vCameraTop, sample_radius);

                    Fvector sample_pos;

                    sample_pos.add(lens_pos, right_offset);
                    if (IsGlowSampleVisible(camera_pos, sample_pos))
                        ++visible_samples;

                    sample_pos.sub(lens_pos, right_offset);
                    if (IsGlowSampleVisible(camera_pos, sample_pos))
                        ++visible_samples;

                    sample_pos.add(lens_pos, top_offset);
                    if (IsGlowSampleVisible(camera_pos, sample_pos))
                        ++visible_samples;

                    sample_pos.sub(lens_pos, top_offset);
                    if (IsGlowSampleVisible(camera_pos, sample_pos))
                        ++visible_samples;
                }

                if (visible_samples < 3)
                    is_visible = false;
            }
            else
            {
                const float test_range = dist - 0.05f;
                if (test_range > EPS_S &&
                    g_pGameLevel->ObjectSpace.RayTest(camera_pos, ray_dir, test_range, collide::rqtBoth, nullptr,
                        nullptr))
                {
                    is_visible = false;
                }
            }

            if (!is_visible)
                continue;
        }

        float alpha_scale = glow->color.a;
        const float distance_fade = 1.f - dist_sq * inv_far_plane_sq;
        alpha_scale *= clampr(distance_fade, 0.f, 1.f);

        if (has_direction)
        {
            // Lens-flare fade: brightest when the beam faces the viewer
            // (the old dot product had the sign inverted).
            Fvector glow_to_camera;
            glow_to_camera.invert(ray_dir);
            alpha_scale *= clampr(glow_to_camera.dotproduct(glow->direction), 0.f, 1.f);
        }

        if (alpha_scale <= EPS_S)
            continue;

        Fcolor draw_color = glow->color;
        draw_color.a = alpha_scale;
        const u32 packed_color = draw_color.get();
        Fvector draw_position;
        draw_position.mad(lens_pos, Device.vCameraDirection, -0.001f);

        vertex_offsets.push_back(v_offset + draw_count * 4);
        shaders.push_back(item.shader);
        FillGlowSprite(cursor, draw_position, glow->radius, packed_color);
        ++draw_count;
    }

    const u32 vertices_count = draw_count * 4;
    RImplementation.Vertex.Unlock(vertices_count, vb_stride);
    PERF_ADD_IF(perf_main, rcomb_glows_drawn, draw_count);
    if (!draw_count)
        return;

    RCache.set_xform_world(Fidentity);
    RCache.set_CullMode(CULL_NONE);
    RCache.set_Stencil(FALSE);
    RCache.set_ColorWriteEnable();
    RCache.set_Z(TRUE);
    RCache.set_Geometry(m_hGeom);

    for (u32 i = 0; i < draw_count; ++i)
    {
        if (!shaders[i])
            continue;

        RCache.set_Shader(shaders[i]);
        RCache.Render(D3DPT_TRIANGLELIST, vertex_offsets[i], 0, 4, 0, 2);
    }
}

float r_dtex_range = 50.f;
//////////////////////////////////////////////////////////////////////////
ShaderElement* CRender::rimp_select_sh_dynamic(dxRender_Visual* pVisual, float cdist_sq, u32 phase, float dtex_range)
{
    int id = SE_R2_SHADOW;
    if (CRender::PHASE_NORMAL == phase)
    {
        id = ((_sqrt(cdist_sq) - pVisual->vis.sphere.R) < dtex_range) ? SE_R2_NORMAL_HQ : SE_R2_NORMAL_LQ;
    }
    return pVisual->shader->E[id]._get();
}
//////////////////////////////////////////////////////////////////////////
ShaderElement* CRender::rimp_select_sh_static(dxRender_Visual* pVisual, float cdist_sq, u32 phase, float dtex_range)
{
    if (!pVisual->shader)
        return nullptr;
    int id = SE_R2_SHADOW;
    if (CRender::PHASE_NORMAL == phase)
    {
        id = ((_sqrt(cdist_sq) - pVisual->vis.sphere.R) < dtex_range) ? SE_R2_NORMAL_HQ : SE_R2_NORMAL_LQ;
    }
    return pVisual->shader->E[id]._get();
}
static class cl_parallax : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
        float h = ps_r2_df_parallax_h;
        float dtex_range = r_dtex_range;
#if defined(USE_DX11)
        // 31-svp-scope.md: the scope geometry is recorded on the SVP worker (pooled deferred context) while
        // r_dtex_range still holds the main view's value - take the range the scope build picked HQ/LQ with.
        if (cmd_list.context_id != CHW::IMM_CTX_ID)
        {
            const auto& ds = RImplementation.get_context(cmd_list.context_id);
            if (ds.o.lod_own)
                dtex_range = ds.o.lod.dtex_range;
        }
#endif
        cmd_list.set_c(C, h, -h / 2.f, 1.f / dtex_range, 1.f / dtex_range);
    }
} binder_parallax;

#if defined(USE_DX11)
static class cl_LOD : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override { cmd_list.LOD.set_LOD(C); }
} binder_LOD;
#endif

static class cl_pos_decompress_params : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
#if defined(USE_DX11)
        const float VertTan = -1.0f * tanf(deg2rad(Device.fFOV / 2.0f));
        const float HorzTan = -VertTan / Device.fASPECT;
#elif defined(USE_OGL)
        const float VertTan = tanf(deg2rad(Device.fFOV / 2.0f));
        const float HorzTan = VertTan / Device.fASPECT;
#else
#   error No graphics API selected or enabled!
#endif
        // Per-context target dims, NOT Device.dwWidth/Height: the scaled SVP pipeline renders
        // the scope pass into sw x sh twins while Device.dwWidth/Height stay at the full screen
        // size. The shader reconstructs view-space xy as P.z*(pos2d*zw - xy) with pos2d being
        // SV_Position pixels of THIS pass's target - normalizing by the full-screen size
        // displaces every reconstructed G-buffer position by tan(fov)*depth*(1-scale), which
        // the directional-sun shadow test turns into shadows crawling across terrain while the
        // scope zoom animates (and proportional to (1-scale) - worse the lower the render scale).
        const float w = (float)RImplementation.Target->get_width(cmd_list);
        const float h = (float)RImplementation.Target->get_height(cmd_list);
        cmd_list.set_c(C, HorzTan, VertTan, (2.0f * HorzTan) / w, (2.0f * VertTan) / h);
    }
} binder_pos_decompress_params;

static class cl_pos_decompress_params2 : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
        // Per-context target dims (see binder_pos_decompress_params for why the Device dims
        // break the scaled SVP scope pass).
        const float w = (float)RImplementation.Target->get_width(cmd_list);
        const float h = (float)RImplementation.Target->get_height(cmd_list);
        cmd_list.set_c(C, w, h, 1.0f / w, 1.0f / h);
    }
} binder_pos_decompress_params2;

// Bodycam postprocess (r__bodycam): x = 1 while the bodycam look is on (main viewport, a level, no menu PP),
// y = global time. Read by gw_bodycam.h in postprocess*.ps.
static class cl_bodycam_params : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
        const bool enabled = ps_r__bodycam && !RImplementation.IsSecondViewportRenderPass() &&
            g_pGameLevel && !(g_pGamePersistent && g_pGamePersistent->OnRenderPPUI_query());
        cmd_list.set_c(C, enabled ? 1.f : 0.f, Device.fTimeGlobal, 0.f, 0.f);
    }
} binder_bodycam_params;

// Main render scale (r__render_scale): x,y = size of the downsized scene the upscale reads,
// z = unsharp amount already weighted by the stretch (r__render_scale_sharpen * (Device/scene - 1),
// saturated), w = 1 while the main pass renders scaled (0 otherwise; x,y are then Device, z = 0).
// Read by the postprocess upscale in phase_pp.
static class cl_render_scale_params : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
        const auto* T = RImplementation.Target;
        if (T && T->MainScaleActive())
        {
            const float stretch = float(Device.dwHeight) / float(_max(1u, T->mrs_set.h)) - 1.f;
            cmd_list.set_c(C, float(T->mrs_set.w), float(T->mrs_set.h), ps_r__render_scale_sharpen * clampr(stretch, 0.f, 1.f), 1.f);
            return;
        }
        cmd_list.set_c(C, float(Device.dwWidth), float(Device.dwHeight), 0.f, 0.f);
    }
} binder_render_scale_params;

static class cl_water_intensity : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
        const auto& env = g_pGamePersistent->Environment().CurrentEnv;
        const float fValue = env.m_fWaterIntensity;
        cmd_list.set_c(C, fValue, fValue, fValue, 0.f);
    }
} binder_water_intensity;

static class cl_sun_shafts_intensity : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
        const auto& env = g_pGamePersistent->Environment().CurrentEnv;
        const float fValue = env.m_fSunShaftsIntensity;
        cmd_list.set_c(C, fValue, fValue, fValue, 0.f);
    }
} binder_sun_shafts_intensity;

static class cl_alpha_ref : public R_constant_setup
{
    void setup(CBackend& cmd_list, R_constant* C) override
    {
        // TODO: OGL: Implement AlphaRef.
#   if defined(USE_DX11)
        cmd_list.StateManager.BindAlphaRef(C);
#   endif
    }
} binder_alpha_ref;

// Defined in ResourceManager.cpp
IReader* open_shader(pcstr shader);

// Check shadow cascades type (old SOC/CS or new COP)
static bool must_enable_old_cascades()
{
    bool oldCascades = false;
#if RENDER != R_R1
    {
        IReader* accumSunNear = open_shader("accum_sun_near.ps");
        R_ASSERT3(accumSunNear, "Can't open shader", "accum_sun_near.ps");
        do
        {
            xr_string str(static_cast<cpcstr>(accumSunNear->pointer()), accumSunNear->length());

            pcstr begin = strstr(str.c_str(), "float4");
            if (!begin)
                break;

            begin = strstr(begin, "main");
            if (!begin)
                break;

            cpcstr end = strstr(begin, "SV_Target");
            if (!end)
                break;

            str.assign(begin, end);
            cpcstr ptr = str.data();

            if (strstr(ptr, "v2p_TL2uv"))
            {
                oldCascades = true;
            }
            else if (strstr(ptr, "v2p_volume"))
            {
                oldCascades = false;
            }
        } while (false);
        FS.r_close(accumSunNear);
    }
#endif
    return oldCascades;
}

// Returns true if compute shaders for HDAO Ultra exist
[[maybe_unused]] static bool ssao_hdao_cs_shaders_exist()
{
    IReader* hdao_cs      = open_shader("ssao_hdao.cs");
    IReader* hdao_cs_msaa = open_shader("ssao_hdao_msaa.cs");

    const bool exist      = hdao_cs && hdao_cs_msaa;

    FS.r_close(hdao_cs);
    FS.r_close(hdao_cs_msaa);

    return exist;
}

//////////////////////////////////////////////////////////////////////////
// Just two static storage
void CRender::create()
{
    ZoneScoped;

    Device.seqFrame.Add(this, REG_PRIORITY_HIGH + 0x12345678);

    m_skinning = -1;
    m_MSAASample = -1;

    // hardware
    o.mrt = (HW.Caps.raster.dwMRT_count >= 3);
    o.mrtmixdepth = (HW.Caps.raster.b_MRT_mixdepth);

    // Check for NULL render target support
    o.nullrt = false;

    /*
    if (o.nullrt)		{
    Msg				("* NULLRT supported and used");
    };
    */
    if (o.nullrt)
    {
        Msg("* NULLRT supported");

        //.	    _tzset			();
        //.		??? _strdate	( date, 128 );	???
        //.		??? if (date < 22-march-07)
        if (0)
        {
            u32 device_id = HW.Caps.id_device;
            bool disable_nullrt = false;
            switch (device_id)
            {
            case 0x190:
            case 0x191:
            case 0x192:
            case 0x193:
            case 0x194:
            case 0x197:
            case 0x19D:
            case 0x19E:
            {
                disable_nullrt = true; // G80
                break;
            }
            case 0x400:
            case 0x401:
            case 0x402:
            case 0x403:
            case 0x404:
            case 0x405:
            case 0x40E:
            case 0x40F:
            {
                disable_nullrt = true; // G84
                break;
            }
            case 0x420:
            case 0x421:
            case 0x422:
            case 0x423:
            case 0x424:
            case 0x42D:
            case 0x42E:
            case 0x42F:
            {
                disable_nullrt = true; // G86
                break;
            }
            }
            if (disable_nullrt)
                o.nullrt = false;
        }
        if (o.nullrt)
            Msg("* ...and used");
    }

    // SMAP / DST
    o.HW_smap_FETCH4 = FALSE;
    o.HW_smap = true;
    o.HW_smap_PCF = o.HW_smap;

    if (o.HW_smap)
    {
#if defined(USE_DX11)
        //	For ATI it's much faster on DX11 to use D32F format
        if (HW.Caps.id_vendor == 0x1002)
            o.HW_smap_FORMAT = D3DFMT_D32F_LOCKABLE;
        else
#endif
        {
            o.HW_smap_FORMAT = D3DFMT_D24X8;
        }
        Msg("* HWDST/PCF supported and used");
    }

    o.fp16_filter = true;
    o.fp16_blend = true;

    // emulate ATI-R4xx series
    if (strstr(Core.Params, "-r4xx"))
    {
        o.mrtmixdepth = FALSE;
        o.HW_smap = FALSE;
        o.HW_smap_PCF = FALSE;
        o.fp16_filter = FALSE;
        o.fp16_blend = FALSE;
    }

    VERIFY2(o.mrt && (HW.Caps.raster.dwInstructions >= 256), "Hardware doesn't meet minimum feature-level");
    if (o.mrtmixdepth)
        o.albedo_wo = FALSE;
    else if (o.fp16_blend)
        o.albedo_wo = FALSE;
    else
        o.albedo_wo = TRUE;

    // nvstencil on NV40 and up
    // nvstencil should be enabled only for GF 6xxx and GF 7xxx
    // if hardware support early stencil (>= GF 8xxx) stencil reset trick only
    // slows down.
    o.nvstencil = FALSE;
    if (strstr(Core.Params, "-nonvs"))
        o.nvstencil = FALSE;

    // nv-dbt
    o.nvdbt = false;

    if (o.nvdbt)
        Msg("* NV-DBT supported and used");

    o.ffp = false;

    // options (smap-pool-size)
    if (strstr(Core.Params, "-smap1024"))
        o.smapsize = 1024;
    else if (strstr(Core.Params, "-smap1536"))
        o.smapsize = 1536;
    else if (strstr(Core.Params, "-smap2048"))
        o.smapsize = 2048;
    else if (strstr(Core.Params, "-smap2560"))
        o.smapsize = 2560;
    else if (strstr(Core.Params, "-smap3072"))
        o.smapsize = 3072;
    else if (strstr(Core.Params, "-smap4096"))
        o.smapsize = 4096;
    else if (strstr(Core.Params, "-smap8192"))
        o.smapsize = 8192;
    else
        o.smapsize = ps_r2_smapsize;

    // gloss
    cpcstr g = strstr(Core.Params, "-gloss ");
    o.forcegloss = g ? TRUE : FALSE;
    if (g)
    {
        o.forcegloss_v = float(atoi(g + xr_strlen("-gloss "))) / 255.f;
    }

    // options
    o.bug = (strstr(Core.Params, "-bug")) ? TRUE : FALSE;
    o.sunfilter = (strstr(Core.Params, "-sunfilter")) ? TRUE : FALSE;
    //.	o.sunstatic			= (strstr(Core.Params,"-sunstatic"))?	TRUE	:FALSE	;
    o.sunstatic = ps_r2_sun_static;
    o.advancedpp = ps_r2_advanced_pp;
#if defined(USE_DX11)
    o.volumetricfog = ps_r2_ls_flags.test(R3FLAG_VOLUMETRIC_SMOKE);
#elif defined(USE_OGL)
    // TODO: OGL: temporary disabled, need to fix it
    o.volumetricfog = false;
#endif
    o.sjitter = (strstr(Core.Params, "-sjitter")) ? TRUE : FALSE;
    o.depth16 = (strstr(Core.Params, "-depth16")) ? TRUE : FALSE;
    o.noshadows = (strstr(Core.Params, "-noshadows")) ? TRUE : FALSE;
    o.Tshadows = (strstr(Core.Params, "-tsh")) ? TRUE : FALSE;
    o.oldshadowcascades = must_enable_old_cascades() || ps_r2_ls_flags_ext.test(R2FLAGEXT_SUN_OLD);
    o.mblur = (strstr(Core.Params, "-mblur")) ? TRUE : FALSE;
    o.distortion_enabled = (strstr(Core.Params, "-nodistort")) ? FALSE : TRUE;
    o.distortion = o.distortion_enabled;
    o.disasm = (strstr(Core.Params, "-disasm")) ? TRUE : FALSE;
    o.forceskinw = (strstr(Core.Params, "-skinw")) ? TRUE : FALSE;

    o.ssao_blur_on = ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_BLUR) && (ps_r_ssao != 0);
    o.ssao_opt_data = ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_OPT_DATA) && (ps_r_ssao != 0);
    o.ssao_half_data = ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_HALF_DATA) && o.ssao_opt_data && (ps_r_ssao != 0);
#if defined(USE_DX11)
    o.ssao_hdao = ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_HDAO) && (ps_r_ssao != 0);
    o.ssao_ultra = HW.ComputeShadersSupported && ssao_hdao_cs_shaders_exist();
    o.ssao_hbao = !o.ssao_hdao && ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_HBAO) && (ps_r_ssao != 0);
#elif defined(USE_OGL)
    // TODO: OGL: temporary disabled HBAO/HDAO, need to fix it
    o.ssao_hbao = false;
    o.ssao_hdao = false;
#else
#   error No graphics API selected or enabled!
#endif

    //	TODO: fix hbao shader to allow to perform per-subsample effect!
    if (o.ssao_hbao && HW.Caps.id_vendor == 0x1002)
        o.hbao_vectorized = true;
    else
        o.hbao_vectorized = false;

#if defined(USE_DX11)
    o.dx11_sm4_1 = ps_r2_ls_flags.test((u32)R3FLAG_USE_DX10_1);
    o.dx11_sm4_1 = o.dx11_sm4_1 && (HW.FeatureLevel >= D3D_FEATURE_LEVEL_10_1);
#elif defined(USE_OGL)
    o.dx11_sm4_1 = true;
#else
#   error No graphics API selected or enabled!
#endif

    //	MSAA option dependencies
#if defined(USE_DX11)
    o.msaa = !!ps_r3_msaa;
    o.msaa_samples = (1 << ps_r3_msaa);

    o.msaa_opt = ps_r2_ls_flags.test(R3FLAG_MSAA_OPT);
    o.msaa_opt = o.msaa_opt && o.msaa && (HW.FeatureLevel >= D3D_FEATURE_LEVEL_10_1) ||
        o.msaa && (HW.FeatureLevel >= D3D_FEATURE_LEVEL_11_0);

    // o.msaa_hybrid	= ps_r2_ls_flags.test(R3FLAG_MSAA_HYBRID);
    o.msaa_hybrid = ps_r2_ls_flags.test((u32)R3FLAG_USE_DX10_1);
    o.msaa_hybrid &= !o.msaa_opt && o.msaa && (HW.FeatureLevel >= D3D_FEATURE_LEVEL_10_1);
#elif defined(USE_OGL)
    // TODO: OGL: temporary disabled, need to fix it
    o.msaa = false;
    o.msaa_samples = 0;
    o.msaa_opt = o.msaa;
    o.msaa_hybrid = false;
#else
#   error No graphics API selected or enabled!
#endif
    //	Allow alpha test MSAA for DX10.0

    // o.msaa_alphatest= ps_r2_ls_flags.test((u32)R3FLAG_MSAA_ALPHATEST);
    // o.msaa_alphatest= o.msaa_alphatest && o.msaa;

    // o.msaa_alphatest_atoc= (o.msaa_alphatest && !o.msaa_opt && !o.msaa_hybrid);

    o.msaa_alphatest = 0;
    if (o.msaa)
    {
        if (o.msaa_opt || o.msaa_hybrid)
        {
            if (ps_r3_msaa_atest == 1)
                o.msaa_alphatest = MSAA_ATEST_DX10_1_ATOC;
            else if (ps_r3_msaa_atest == 2)
                o.msaa_alphatest = MSAA_ATEST_DX10_1_NATIVE;
        }
        else
        {
            if (ps_r3_msaa_atest)
                o.msaa_alphatest = MSAA_ATEST_DX10_0_ATOC;
        }
    }

    o.gbuffer_opt = ps_r2_ls_flags.test(R3FLAG_GBUFFER_OPT);

    o.minmax_sm = ps_r3_minmax_sm;
    o.minmax_sm_screenarea_threshold = 1600 * 1200;

#if defined(USE_DX11)
    o.tessellation =
        HW.FeatureLevel >= D3D_FEATURE_LEVEL_11_0 && ps_r2_ls_flags_ext.test(R2FLAGEXT_ENABLE_TESSELLATION);
    o.support_rt_arrays = true;
#else
    o.support_rt_arrays = false;
#endif

    if (o.minmax_sm == MMSM_AUTODETECT)
    {
        o.minmax_sm = MMSM_OFF;

        //	AMD device
        if (HW.Caps.id_vendor == 0x1002)
        {
            if (ps_r_sun_quality >= 3)
                o.minmax_sm = MMSM_AUTO;
            else if (ps_r_sun_shafts >= 2)
            {
                o.minmax_sm = MMSM_AUTODETECT;
                //	Check resolution in runtime in use_minmax_sm_this_frame
                o.minmax_sm_screenarea_threshold = 1600 * 1200;
            }
        }

        //	NVidia boards
        if (HW.Caps.id_vendor == 0x10DE)
        {
            if (ps_r_sun_shafts >= 2)
            {
                o.minmax_sm = MMSM_AUTODETECT;
                //	Check resolution in runtime in use_minmax_sm_this_frame
                o.minmax_sm_screenarea_threshold = 1280 * 1024;
            }
        }
    }

    // constants
    Resources->RegisterConstantSetup("parallax", &binder_parallax);
    Resources->RegisterConstantSetup("water_intensity", &binder_water_intensity);
    Resources->RegisterConstantSetup("sun_shafts_intensity", &binder_sun_shafts_intensity);
    Resources->RegisterConstantSetup("pos_decompression_params", &binder_pos_decompress_params);
    Resources->RegisterConstantSetup("pos_decompression_params2", &binder_pos_decompress_params2);
    Resources->RegisterConstantSetup("bodycam_params", &binder_bodycam_params);
    Resources->RegisterConstantSetup("render_scale_params", &binder_render_scale_params);
    Resources->RegisterConstantSetup("m_AlphaRef", &binder_alpha_ref);
#if defined(USE_DX11)
    Resources->RegisterConstantSetup("triLOD", &binder_LOD);
#endif

    Target = xr_new<CRenderTarget>(); // Main target

    Models = xr_new<CModelPool>();
    Device.ModelDeferredClear = [this]()
    {
        if (Models)
            Models->DeleteQueue();
    };
    PSLibrary.OnCreate();
    HWOCC.occq_create(occq_size);
    PreviewScene_Initialize();

    rmNormal(RCache);
    q_sync_point.Create();

    //	TODO: OGL: Implement FluidManager.
#if defined(USE_DX11)
    FluidManager.Initialize(70, 70, 70);
    //	FluidManager.Initialize( 100, 100, 100 );
    FluidManager.SetScreenSize(Device.dwWidth, Device.dwHeight);
#endif
}

void CRender::destroy()
{
    Device.ModelDeferredClear = nullptr;
    PreviewScene_Shutdown();
#if defined(USE_DX11)
    FluidManager.Destroy();
#endif
    q_sync_point.Destroy();
    HWOCC.occq_destroy();
    if (Glows)
        Glows->Destroy();
    JoinSecondVPBuildThread(); // scope build thread must not outlive the dsgraph/Target it touches
    if (Target)
        Target->SVPSmapAtlasRelease(); // frame-driver shadow atlas: explicit release before Target teardown
    ReleaseHudOverlayRT(); // HUD overlay scope: release static $user$ RTs before resource manager teardown
    xr_delete(Models);
    xr_delete(Target);
    PSLibrary.OnDestroy();
    Device.seqFrame.Remove(this);
}

void CRender::reset_begin()
{
    ZoneScoped;
    PreviewScene_ResetBegin();
    // Wait for tasks to be done
    r_main.sync();
    JoinSecondVPBuildThread(); // scope build thread touches Target/dsgraphs - join before teardown
    r_sun.sync();
#ifdef USE_OGL
    // R16 stage 2d: a scope job armed on the last SVP frame may still be walking the world (spatial nodes, visuals)
    // when the level is unloaded right after the player lowers the scope - the crash in build_subspace that has no
    // join point on the load/teardown paths. Join it here, then let the worker delete the per-context copies of the
    // passes and declarations that are about to be destroyed.
    SvpWorkerCtxWaitJob(/*timeout_ms=*/-1);
    SvpWorkerCtxFrameEnd();
    SvpWorkerObjectsDropOnNextJob();
#endif
    r_sun_old.sync();
#if RENDER != R_R2
    r_rain.sync();
#endif
    // 50l-weak-cpu-spawn-models.md: no background model load (it creates buffers, shaders, textures) across the reset
    if (Models)
        Models->BackgroundLoadPause(true);

    Resources->reset_begin();

    // Update incremental shadowmap-visibility solver
    // BUG-ID: 10646
    {
        u32 it = 0;
        for (it = 0; it < Lights_LastFrame.size(); it++)
        {
            if (0 == Lights_LastFrame[it])
                continue;
            try
            {
                // All pooled contexts, not the historical 3: svis[] is sized R__NUM_CONTEXTS and
                // alloc_context hands out every pooled id (same fix as the per-frame flush in Render()).
                for (int id = 0; id < R__NUM_CONTEXTS; ++id)
                    Lights_LastFrame[it]->svis[id].resetoccq();
                // occq_destroy runs below; drop frustum occlusion query state (same stale-ID class as svis).
                Lights_LastFrame[it]->vis.pending = false;
                Lights_LastFrame[it]->vis.query_id = 0;
            }
            catch (...)
            {
                Msg("! Failed to flush-OCCq on light [%d] %X", it, *(u32*)(&Lights_LastFrame[it]));
            }
        }
        Lights_LastFrame.clear();
    }

    //AVO: let's reload details while changed details options on vid_restart
    if (b_loaded && (dm_current_size != dm_size ||
        !fsimilar(ps_r__Detail_density, ps_current_detail_density) ||
        !fsimilar(ps_r__Detail_height, ps_current_detail_height)))
    {
        Details->Unload();
        xr_delete(Details);
    }
    //-AVO

    xr_delete(Target);
    HWOCC.occq_destroy();
    q_sync_point.Destroy();
}

void CRender::reset_end()
{
    ZoneScoped;
    q_sync_point.Create();
    HWOCC.occq_create(occq_size);

    Target = xr_new<CRenderTarget>();

    //AVO: let's reload details while changed details options on vid_restart
    if (b_loaded && (dm_current_size != dm_size ||
        !fsimilar(ps_r__Detail_density, ps_current_detail_density) ||
        !fsimilar(ps_r__Detail_height, ps_current_detail_height)))
    {
        Details = xr_new<CDetailManager>();
        Details->Load();
    }
    //-AVO

#if defined(USE_DX11)
    FluidManager.SetScreenSize(Device.dwWidth, Device.dwHeight);
#endif

    PreviewScene_ResetEnd();

    cleanup_contexts();

    // Set this flag true to skip the first render frame,
    // that some data is not ready in the first frame (for example device camera position)
    m_bFirstFrameAfterReset = true;
    if (Models)
        Models->BackgroundLoadPause(false); // 50l: see reset_begin
}

void CRender::OnCameraUpdated()
{
    ZoneScoped;

    // Frustum
    ViewBase.CreateFromMatrix(Device.mFullTransform, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);

    if (g_pGamePersistent->MainMenuActiveOrLevelNotExist())
        return;

    ProcessHOMTask = &HOM.DispatchMTRender();
    if (Details)
        Details->DispatchMTCalc();
}

void CRender::OnFrame()
{
    ZoneScoped;
    // `Models->DeleteQueue()` runs from `Device.ModelDeferredClear` in `ProcessFrame` before `PreRenderThread`.

    if (m_preview_scene)
        m_preview_scene->ProcessQueue();

    if (g_pGamePersistent->MainMenuActiveOrLevelNotExist())
    {
        // Background warm-up of disk-cached preview textures while in menu.
        if (m_preview_scene)
            m_preview_scene->WarmDiskCacheTextures();
        return;
    }
}

void CRender::PreviewScene_Initialize()
{
    if (!m_preview_scene)
        return;
    m_preview_scene->Initialize();
}

void CRender::PreviewScene_Shutdown()
{
    if (!m_preview_scene)
        return;
    m_preview_scene->Shutdown();
}

void CRender::PreviewScene_ResetBegin()
{
    if (!m_preview_scene)
        return;
    m_preview_scene->ResetBegin();
}

void CRender::PreviewScene_ResetEnd()
{
    if (!m_preview_scene)
        return;
    m_preview_scene->ResetEnd();
}

bool CRender::PreviewScene_RenderRenderable(IRenderable* subject, const Fmatrix& view, const Fmatrix& proj)
{
    if (!m_preview_scene)
        return false;
    return m_preview_scene->RenderRenderable(subject, view, proj);
}

bool CRender::PreviewScene_RenderModel(pcstr model_path, const Fmatrix& view, const Fmatrix& proj)
{
    if (!m_preview_scene)
        return false;
    return m_preview_scene->RenderModel(model_path, view, proj);
}

bool CRender::PreviewScene_RenderModelNoCache(pcstr model_path, shared_str& out_texture_name)
{
    out_texture_name = shared_str();
    if (!m_preview_scene)
        return false;
    return m_preview_scene->RenderModelNoCache(model_path, out_texture_name);
}

void CRender::PreviewScene_ScheduleModel(pcstr model_path, u32 priority)
{
    if (!m_preview_scene)
        return;
    m_preview_scene->ScheduleModel(model_path, priority);
}

bool CRender::PreviewScene_IsCached(pcstr model_path) const
{
    return m_preview_scene && m_preview_scene->IsCached(model_path);
}

bool CRender::PreviewScene_IsDirty(pcstr model_path) const
{
    return m_preview_scene && m_preview_scene->IsDirty(model_path);
}

shared_str CRender::PreviewScene_TextureName(pcstr model_path) const
{
    if (!m_preview_scene)
        return shared_str();
    return m_preview_scene->TextureName(model_path);
}

shared_str CRender::PreviewScene_ResolvedPoseName(pcstr model_path) const
{
    if (!m_preview_scene)
        return shared_str();
    return m_preview_scene->ResolvedPoseName(model_path);
}

void CRender::PreviewScene_CollectCycleNames(pcstr model_path, xr_vector<shared_str>& out_cycles)
{
    out_cycles.clear();
    if (!m_preview_scene)
        return;

    m_preview_scene->CollectCycleNames(model_path, out_cycles);
}

void CRender::PreviewScene_ReleaseEphemeralTexture(pcstr texture_name)
{
    if (!m_preview_scene)
        return;

    m_preview_scene->ReleaseEphemeralTexture(texture_name);
}

void CRender::PreviewScene_SetSettings(const SPreviewSceneSettings& settings)
{
    if (!m_preview_scene)
        return;
    m_preview_scene->SetSettings(settings);
}

SPreviewSceneSettings CRender::PreviewScene_GetSettings() const
{
    if (!m_preview_scene)
        return {};

    return m_preview_scene->GetSettings();
}

void CRender::PreviewScene_ResetDiskCache()
{
    if (m_preview_scene)
        m_preview_scene->WipeDiskCache();
}

void CRender::PreviewScene_LiveSet(u32 slot, pcstr model_path, const SPreviewSceneSettings& settings)
{
    if (m_preview_scene)
        m_preview_scene->LiveSet(slot, model_path, settings);
}

bool CRender::PreviewScene_LiveReady(u32 slot) const
{
    return m_preview_scene && m_preview_scene->LiveReady(slot);
}

shared_str CRender::PreviewScene_LiveTextureName(u32 slot) const
{
    return m_preview_scene ? m_preview_scene->LiveTextureName(slot) : shared_str();
}

void CRender::PreviewScene_LiveClear(u32 slot)
{
    if (m_preview_scene)
        m_preview_scene->LiveClear(slot);
}

void CRender::PreviewScene_ProcessQueue()
{
    if (!m_preview_scene)
        return;
    m_preview_scene->ProcessQueue();
}

bool CRender::PreviewScene_IsReady() const
{
    return m_preview_scene && m_preview_scene->IsReady();
}

const ref_rt& CRender::PreviewScene_ColorRT() const
{
    static ref_rt empty_rt;
    return m_preview_scene ? m_preview_scene->ColorRT() : empty_rt;
}

const ref_rt& CRender::PreviewScene_DepthRT() const
{
    static ref_rt empty_rt;
    return m_preview_scene ? m_preview_scene->DepthRT() : empty_rt;
}

#ifdef USE_OGL
IRender::RenderContext CRender::GetCurrentContext() const
{
    return HW.GetCurrentContext();
}

void CRender::MakeContextCurrent(RenderContext context)
{
    R_ASSERT3(HW.MakeContextCurrent(context) == 0,
        "Failed to switch OpenGL context", SDL_GetError());
}
#endif

// Implementation
IRender_ObjectSpecific* CRender::ros_create(IRenderable* parent) { return xr_new<CROS_impl>(); }
void CRender::ros_destroy(IRender_ObjectSpecific*& p) { xr_delete(p); }
void CRender::emplace_texture_replacements(shared_str material_key, shared_str dds_path)
{
    TextureReplacementsScopeLock scope(texture_replacements_lock);
    texture_replacements.emplace(material_key, dds_path);
}
IRenderVisual* CRender::model_Create(LPCSTR name, IReader* data) { return Models->Create(name, data); }
IRenderVisual* CRender::model_Create(LPCSTR name, LPCSTR suffix, IReader* data) { return Models->Create(name, suffix, data); }
IRenderVisual* CRender::model_CreateChild(LPCSTR name, IReader* data) { return Models->CreateChild(name, data); }
IRenderVisual* CRender::model_CreateChild(LPCSTR name, LPCSTR suffix, IReader* data) { return Models->CreateChild(name, suffix, data); }
IRenderVisual* CRender::model_Duplicate(IRenderVisual* V) { return Models->Instance_Duplicate((dxRender_Visual*)V); }

void CRender::model_Delete(IRenderVisual*& V, bool bDiscard)
{
    dxRender_Visual* pVisual = (dxRender_Visual*)V;
    Models->Delete(pVisual, bDiscard);
    V = nullptr;
}

// Ghost models (IRender::model_MakeGhost, level.preview_model_* of xrGame\level_preview_model.cpp)
namespace
{
// The Lua shader script (shaders\r3\gw_preview_ghost.s, shaders\gl\gw_preview_ghost.s): element "normal" only - the
// sorted forward pass (sorting 2, strict back to front), no depth write, no shadow (no l_point element)
constexpr pcstr ghost_shader_script = "gw_preview_ghost";

// The base texture of a mesh shader: the texture bound to "s_base" in the first pass of the normal element (the stage
// of a texture in SPass::T is the register index of its constant, CBlender_Compile::r_dx11Texture / r_Sampler), else
// the first texture of that pass. Empty - no texture.
shared_str ghost_base_texture(const Shader* shader)
{
    if (!shader)
        return {};
    for (u32 e = SE_R2_NORMAL_HQ; e <= SE_R2_NORMAL_LQ; ++e)
    {
        const ShaderElement* element = shader->E[e]._get();
        if (!element || element->passes.empty())
            continue;
        const SPass* pass = element->passes[0]._get();
        if (!pass || !pass->T._get())
            continue;
        ref_constant base;
        if (pass->constants._get())
        {
#if defined(USE_DX11)
            base = pass->constants->get("s_base", RC_dx11texture);
#endif
            if (!base)
                base = pass->constants->get("s_base");
        }
        if (base)
        {
            for (const auto& [stage, texture] : *pass->T)
            {
                if (stage == base->samp.index && texture._get() && texture->cName.size())
                    return texture->cName;
            }
        }
        for (const auto& [stage, texture] : *pass->T)
        {
            if (texture._get() && texture->cName.size())
                return texture->cName;
        }
    }
    return {};
}

// Calls `fn` for every mesh of the visual: the children of a hierarchy / skeleton and its LOD model (all duplicated
// per instance by Copy, so the instance owns them). Particles are left alone.
template <typename F>
void ghost_for_each_mesh(dxRender_Visual* visual, F& fn)
{
    if (!visual)
        return;
    switch (visual->Type)
    {
    case MT_PARTICLE_EFFECT:
    case MT_PARTICLE_GROUP: return;
    default: break;
    }
    if (auto* hierarchy = dynamic_cast<FHierrarhyVisual*>(visual))
    {
        for (dxRender_Visual* child : hierarchy->children)
            ghost_for_each_mesh(child, fn);
        if (auto* kinematics = dynamic_cast<CKinematics*>(visual))
            ghost_for_each_mesh(kinematics->m_lod, fn);
        return;
    }
    fn(visual);
}
} // namespace

bool CRender::model_MakeGhost(IRenderVisual* V)
{
    if (!V)
        return false;
    // The script is looked for as LS_Load found the shader scripts at the device creation: by the file of the
    // render's shader folder. Without it Resources->Create would take the name for a C++ blender and fail
    string_path script;
    strconcat(sizeof(script), script, getShaderPath(), ghost_shader_script, ".s");
    if (!FS.exist("$game_shaders$", script))
    {
        Msg("! [preview_model] no shader script %s: the ghost is drawn opaque", script);
        return false;
    }
    bool changed = false;
    const s32 skinning_before = shader_skinning();
    auto make = [&](dxRender_Visual* mesh)
    {
        // The tint goes into the own shader data of the mesh (vis_data::own_obj_data): the copy shares it with the
        // pool model otherwise
        mesh->vis.own_obj_data();
        const shared_str texture = ghost_base_texture(mesh->shader._get());
        if (!texture.size())
            return;
        // The vertex shader of the ghost must be of the skinning variant of the mesh vertices (as at its load)
        const auto* skeleton = dynamic_cast<CSkeletonX*>(mesh);
        shader_option_skinning(skeleton ? skeleton->ShaderSkinningMode() : -1);
        ref_shader ghost;
        ghost.create(ghost_shader_script, texture.c_str());
        shader_option_skinning(skinning_before);
        if (!ghost._get())
            return;
        mesh->shader = ghost;
        changed = true;
    };
    ghost_for_each_mesh(static_cast<dxRender_Visual*>(V), make);
    return changed;
}

void CRender::model_SetGhostTint(IRenderVisual* V, const Fvector4& tint)
{
    auto set = [&](dxRender_Visual* mesh)
    {
        mesh->vis.own_obj_data();
        mesh->vis.obj_data->sh_custom_data.set(tint);
    };
    ghost_for_each_mesh(static_cast<dxRender_Visual*>(V), set);
}

IRender_DetailModel* CRender::model_CreateDM(IReader* F)
{
    if (!F)
        return nullptr;
    CDetail* D = xr_new<CDetail>();
    D->Load(F);
    return D;
}

void CRender::model_Delete(IRender_DetailModel*& F)
{
    if (F)
    {
        CDetail* D = (CDetail*)F;
        D->Unload();
        xr_delete(D);
        F = nullptr;
    }
}

IRenderVisual* CRender::model_CreatePE(LPCSTR name)
{
    PS::CPEDef* SE = PSLibrary.FindPED(name);
    R_ASSERT3(SE, "Particle effect doesn't exist", name);
    return Models->CreatePE(SE);
}

IRenderVisual* CRender::model_CreateParticles(LPCSTR name)
{
    PS::CPEDef* SE = PSLibrary.FindPED(name);
    if (SE)
        return Models->CreatePE(SE);

    PS::CPGDef* SG = PSLibrary.FindPGD(name);
    R_ASSERT3(SG, "Particle effect or group doesn't exist", name);
    return Models->CreatePG(SG);
}
bool CRender::model_ParticlesExist(LPCSTR name)
{
    return name && name[0] && (PSLibrary.FindPED(name) || PSLibrary.FindPGD(name));
}
void CRender::models_Prefetch() { Models->Prefetch(); }
void CRender::models_Clear(bool b_complete) { Models->ClearPool(b_complete); }

// 10-location-packs.md (plans/addons_api_support): see IRender
void CRender::AssetsSwitchBegin()
{
    if (Models)
        Models->BackgroundLoadPause(true); // waits for the model being loaded
    Resources->_AsyncTexturesShutdown("location pack switch");
    Resources->_AsyncTexturesBlock(true);
}

void CRender::AssetsSwitchEnd()
{
    if (Models)
    {
        Models->ClearPool(TRUE); // the bases nothing uses go: a model of the same name loads from the new files
        Models->ClearMotions();
    }
    OnAssetsChanged(); // the texture descriptions (.thm) of the new files
    PreviewScene_ResetDiskCache(); // its cache keys on the size and time of the ogf
    Resources->_AsyncTexturesBlock(false);
    if (Models)
        Models->BackgroundLoadPause(false);
}

// plans/ui_appearance_options/plan.md: only UI files changed (a live slot during a game) - the models and motions of
// the level stay in their pools, the texture descriptions are read again, the background loads go on
void CRender::AssetsSwitchUiEnd()
{
    OnAssetsChanged();
    Resources->_AsyncTexturesBlock(false);
    if (Models)
        Models->BackgroundLoadPause(false);
}
bool CRender::model_Preload(LPCSTR name) { return Models->Preload(name); }
void CRender::model_PrefetchFiles(LPCSTR name, u32 source) { Models->PrefetchFiles(name, source); }
bool CRender::model_PrefetchPending(LPCSTR name) { return Models->PrefetchPending(name); } // 50i
void CRender::models_PrefetchList(const xr_vector<PrefetchModel>& visuals)
{
    Models->PrefetchList(visuals); // 40-parallel-prefetch.md
}
// 50k-slow-disk-early-prefetch.md
bool CRender::models_EarlyWarmStart(const xr_vector<PrefetchModel>& models, const PrefetchEarlyWarmParams& params)
{
    return Models && Models->EarlyWarmStart(models, params);
}
bool CRender::models_EarlyWarmStop(PrefetchEarlyWarmStats& stats, bool release)
{
    if (!Models)
    {
        stats = {};
        return false;
    }
    return Models->EarlyWarmStop(stats, release);
}
ref_shader CRender::getShader(int id)
{
    VERIFY(id < int(Shaders.size()));
    return Shaders[id];
}
IRenderVisual* CRender::getVisual(int id)
{
    VERIFY(id < int(Visuals.size()));
    return Visuals[id];
}

VertexElement* CRender::getVB_Format(int id, bool alternative)
{
    if (alternative)
    {
        VERIFY(id < int(xDC.size()));
        return xDC[id].begin();
    }
    VERIFY(id < int(nDC.size()));
    return nDC[id].begin();
}

VertexStagingBuffer* CRender::getVB(int id, bool alternative)
{
    if (alternative)
    {
        VERIFY(id<int(xVB.size()));
        return &xVB[id];
    }
    VERIFY(id < int(nVB.size()));
    return &nVB[id];
}

IndexStagingBuffer* CRender::getIB(int id, bool alternative)
{
    if (alternative)
    {
        VERIFY(id < int(xIB.size()));
        return &xIB[id];
    }
    VERIFY(id < int(nIB.size()));
    return &nIB[id];
}

FSlideWindowItem* CRender::getSWI(int id)
{
    VERIFY(id < int(SWIs.size()));
    return &SWIs[id];
}

IRender_Light* CRender::light_create() { return Lights.Create(); }
IRender_Glow* CRender::glow_create() { return xr_new<CGlow>(); }
bool CRender::occ_visible(vis_data& P) { return HOM.visible(P); }
bool CRender::occ_visible(sPoly& P) { return HOM.visible(P); }
bool CRender::occ_visible(Fbox& P) { return HOM.visible(P); }
void CRender::add_Visual(u32 context_id, IRenderable* root, IRenderVisual* V, Fmatrix& m)
{
    // TODO: this whole function should be replaced by a list of renderables+xforms returned from `renderable_Render` call
    // Inside a part of the parallel main-view build this is the part's own shard.
    auto& dsgraph = get_context(context_id).insert_target();
    dsgraph.add_leafs_dynamic(root, (dxRender_Visual*)V, m);
}
void CRender::add_StaticWallmark(ref_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* verts)
{
    VERIFY2(T, "Invalid static wallmark triangle");
    if (T->suppress_wm)
        return;
    VERIFY2(_valid(P) && _valid(s) && verts && (s > EPS_L), "Invalid static wallmark params");
    Wallmarks->AddStaticWallmark(T, verts, P, &*S, s);
}

void CRender::add_StaticWallmark(IWallMarkArray* pArray, const Fvector& P, float s, CDB::TRI* T, Fvector* V)
{
    dxWallMarkArray* pWMA = (dxWallMarkArray*)pArray;
    ref_shader* pShader = pWMA->dxGenerateWallmark();
    if (pShader)
        add_StaticWallmark(*pShader, P, s, T, V);
}

void CRender::add_StaticWallmark(const wm_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* V)
{
    dxUIShader* pShader = (dxUIShader*)&*S;
    add_StaticWallmark(pShader->hShader, P, s, T, V);
}

void CRender::clear_static_wallmarks() { Wallmarks->clear(); }
void CRender::add_SkeletonWallmark(intrusive_ptr<CSkeletonWallmark> wm) { Wallmarks->AddSkeletonWallmark(wm); }
void CRender::add_SkeletonWallmark(
    const Fmatrix* xf, CKinematics* obj, ref_shader& sh, const Fvector& start, const Fvector& dir, float size)
{
    Wallmarks->AddSkeletonWallmark(xf, obj, sh, start, dir, size);
}
void CRender::add_SkeletonWallmark(
    const Fmatrix* xf, IKinematics* obj, IWallMarkArray* pArray, const Fvector& start, const Fvector& dir, float size)
{
    dxWallMarkArray* pWMA = (dxWallMarkArray*)pArray;
    ref_shader* pShader = pWMA->dxGenerateWallmark();
    if (pShader)
        add_SkeletonWallmark(xf, (CKinematics*)obj, *pShader, start, dir, size);
}

void CRender::rmNear(CBackend& cmd_list)
{
    const D3D_VIEWPORT viewport = { 0, 0, Target->get_width(cmd_list), Target->get_height(cmd_list), 0.f, 0.02f };
    cmd_list.SetViewport(viewport);
}

void CRender::rmFar(CBackend& cmd_list)
{
    const D3D_VIEWPORT viewport = { 0, 0, Target->get_width(cmd_list), Target->get_height(cmd_list), 0.99999f, 1.f };
    cmd_list.SetViewport(viewport);
}

void CRender::rmNormal(CBackend& cmd_list)
{
    const D3D_VIEWPORT viewport = { 0, 0, Target->get_width(cmd_list), Target->get_height(cmd_list), 0.f, 1.f };
    cmd_list.SetViewport(viewport);
}

void CRender::SetPostProcessParams(const SPPInfo& ppi)
{
    Target->set_blur(ppi.blur);
    Target->set_gray(ppi.gray);

    Target->set_duality_h(ppi.duality.h);
    Target->set_duality_v(ppi.duality.v);

    Target->set_noise(ppi.noise.intensity);
    Target->set_noise_scale(ppi.noise.grain);
    Target->set_noise_fps(ppi.noise.fps);

    Target->set_color_base(ppi.color_base);
    Target->set_color_gray(ppi.color_gray);
    Target->set_color_add(ppi.color_add);

    Target->set_cm_imfluence(ppi.cm_influence);
    Target->set_cm_interpolate(ppi.cm_interpolate);
    Target->set_cm_textures(ppi.cm_tex1, ppi.cm_tex2);
}

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////
CRender::CRender()
    : Sectors_xrc("render")
{
    Glows = xr_new<CGlowManager>();
    m_preview_scene = xr_new<CPreviewSceneRenderer>(*this);
}

CRender::~CRender()
{
    CPreviewSceneRenderer* preview_scene = m_preview_scene;
    m_preview_scene = nullptr;
    xr_delete(preview_scene);

    CGlowManager* glows = Glows;
    Glows = nullptr;
    xr_delete(glows);
}

void CRender::DumpStatistics(IGameFont& font, IPerformanceAlert* alert)
{
    D3DXRenderBase::DumpStatistics(font, alert);
    Stats.FrameEnd();
    font.OutNext("Lights:");
    font.OutNext("- total:      %u", Stats.l_total);
    font.OutNext("- visible:    %u", Stats.l_visible);
    font.OutNext("- shadowed:   %u", Stats.l_shadowed);
    font.OutNext("- unshadowed: %u", Stats.l_unshadowed);
    font.OutNext("Shadow maps:");
    font.OutNext("- used:       %d", Stats.s_used);
    font.OutNext("- merged:     %d", Stats.s_merged - Stats.s_used);
    font.OutNext("- finalclip:  %d", Stats.s_finalclip);
    u32 ict = Stats.ic_total + Stats.ic_culled;
    font.OutNext("ICULL:        %03.1f", 100.f * f32(Stats.ic_culled) / f32(ict ? ict : 1));
    font.OutNext("- visible:    %u", Stats.ic_total);
    font.OutNext("- culled:     %u", Stats.ic_culled);
    Stats.FrameStart();
    HOM.DumpStatistics(font, alert);
    Sectors_xrc.DumpStatistics(font, alert);
}
} // namespace xray::render::RENDER_NAMESPACE
