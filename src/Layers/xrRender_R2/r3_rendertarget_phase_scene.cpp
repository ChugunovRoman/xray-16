#include "stdafx.h"

namespace xray::render::RENDER_NAMESPACE
{
// startup
void CRenderTarget::phase_scene_prepare(bool clear_gbuffer)
{
    PIX_EVENT(phase_scene_prepare);
    // Clear depth & stencil
    // u_setrt	( Device.dwWidth,Device.dwHeight, get_base_rt(), nullptr, nullptr, get_base_zb() );
    // CHK_DX	( HW.pDevice->Clear	( 0L, NULL, D3DCLEAR_ZBUFFER|D3DCLEAR_STENCIL, 0x0, 1.0f, 0L) );
    //	Igor: soft particles

    const auto& env = g_pGamePersistent->Environment().CurrentEnv;
    const float fValue = env.m_fSunShaftsIntensity;
    //	TODO: add multiplication by sun color here
    // if (fValue<0.0001) FlagSunShafts = 0;

    //	TODO: DX11: Check if complete clear of _ALL_ rendertargets will increase
    //	FPS. Make check for SLI configuration.
    // clear_gbuffer = false: the scope G-buffer was recorded by the GL shared-context worker; clearing it here (the twin
    // targets ARE rt_Position / rt_Color / rt_Accumulator / rt_MSAADepth during the scope pass) wiped that geometry, which
    // is exactly the "only the skybox in the lens" symptom - the combine phase still draws the sky, the world is gone.
    if (clear_gbuffer && RImplementation.o.advancedpp && (ps_r2_ls_flags.test(R2FLAG_SOFT_PARTICLES | R2FLAG_DOF) ||
                                            ((ps_r_sun_shafts > 0) && (fValue >= 0.0001)) || (ps_r_ssao > 0)))
    {
        //	TODO: DX11: Check if we need to set RT here.
        // Dimensions follow the bound RT, not the screen: the scaled second-viewport pass binds
        // downsized twins into these members (see CRenderTarget::SVPPipelineBegin).
        u_setrt(RCache, rt_Position->dwWidth, rt_Position->dwHeight, rt_Position->pRT, 0, 0, rt_MSAADepth);

        const Fcolor color{}; // black
        RCache.ClearRT(rt_Position, color);
        // RCache.ClearRT(rt_Normal, color);
        // RCache.ClearRT(rt_Color, color);
        if (!RImplementation.o.msaa)
            RCache.ClearZB(get_base_zb(), 1.0f, 0);
        else
        {
            RCache.ClearRT(rt_Color, color);
            RCache.ClearRT(rt_Accumulator, color);
            RCache.ClearZB(rt_MSAADepth, 1.0f, 0);
            RCache.ClearZB(get_base_zb(), 1.0f, 0);
        }
    }
    else if (clear_gbuffer)
    {
        //	TODO: DX11: Check if we need to set RT here.
        // Dimensions follow the bound RT (may be a downsized svp twin during the scope pass).
        const ref_rt& base_rt = rt_Base[HW.CurrentBackBuffer];
        u_setrt(RCache, base_rt->dwWidth, base_rt->dwHeight, get_base_rt(), 0, 0, rt_MSAADepth);
        RCache.ClearZB(rt_MSAADepth, 1.0f, 0);
    }

    //	Igor: for volumetric lights
    m_bHasActiveVolumetric = false;
    //	Clear later if try to draw volumetric
}

// begin
void CRenderTarget::phase_scene_begin()
{
    // Targets, use accumulator for temporary storage
    if (!RImplementation.o.gbuffer_opt)
    {
        if (RImplementation.o.albedo_wo)
            u_setrt(RCache, rt_Position, rt_Normal, rt_Accumulator, rt_MSAADepth);
        else
            u_setrt(RCache, rt_Position, rt_Normal, rt_Color, rt_MSAADepth);
    }
    else
    {
        if (RImplementation.o.albedo_wo)
            u_setrt(RCache, rt_Position, rt_Accumulator, rt_MSAADepth);
        else
            u_setrt(RCache, rt_Position, rt_Color, rt_MSAADepth);
        // else								u_setrt		(rt_Position,	rt_Color, rt_Normal,		rt_MSAADepth);
    }

    // Stencil - write 0x1 at pixel pos
    RCache.set_Stencil(
        TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0x7f, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);

    // Misc		- draw only front-faces
    //	TODO: DX11: siable two-sided stencil here
    // CHK_DX(HW.pDevice->SetRenderState	( D3DRS_TWOSIDEDSTENCILMODE,FALSE				));
    RCache.set_CullMode(CULL_CCW);
    RCache.set_ColorWriteEnable();
}

void CRenderTarget::disable_aniso()
{
    // Disable ANISO
    //	TODO: DX11: disable aniso here
    // for (u32 i=0; i<HW.Caps.raster.dwStages; i++)
    //	CHK_DX(HW.pDevice->SetSamplerState( i, D3DSAMP_MAXANISOTROPY, 1	));
}

// end
void CRenderTarget::phase_scene_end()
{
    disable_aniso();

    if (!RImplementation.o.albedo_wo)
        return;

    // transfer from "rt_Accumulator" into "rt_Color"
    u_setrt(RCache, rt_Color, nullptr, nullptr, rt_MSAADepth);
    RCache.set_CullMode(CULL_NONE);
    RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00); // stencil should be >= 1
    if (RImplementation.o.nvstencil)
        u_stencil_optimize(RCache, CRenderTarget::SO_Combine);
    RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00); // stencil should be >= 1
    RCache.set_ColorWriteEnable();

    // common calc for quad-rendering
    // Vertex positions stay in FULL Device pixel units on purpose: the mask VS converts pixels->NDC
    // via screen_res (=Device dims), and the active viewport (downsized during the scaled scope
    // pass) maps the unit cube across the whole bound target. Target-relative sizes here would
    // compress the quad into a scale² corner of the twin rt_Color.
    u32 Offset;
    u32 C = color_rgba(255, 255, 255, 255);
    float _w = float(Device.dwWidth);
    float _h = float(Device.dwHeight);
    Fvector2 p0, p1;
    // Half-texel offsets of the SCENE targets being sampled (downsized under r__render_scale < 1);
    // the quad corners stay in Device pixels (screen_res VS mapping + viewport).
    const float _tw = float(scene_width());
    const float _th = float(scene_height());
    p0.set(.5f / _tw, .5f / _th);
    p1.set((_tw + .5f) / _tw, (_th + .5f) / _th);
    float d_Z = EPS_S, d_W = 1.f;

    // Fill vertex buffer
    FVF::TL* pv = (FVF::TL*)RImplementation.Vertex.Lock(4, g_combine->vb_stride, Offset);
    pv->set(EPS, float(_h + EPS), d_Z, d_W, C, p0.x, p1.y);
    pv++;
    pv->set(EPS, EPS, d_Z, d_W, C, p0.x, p0.y);
    pv++;
    pv->set(float(_w + EPS), float(_h + EPS), d_Z, d_W, C, p1.x, p1.y);
    pv++;
    pv->set(float(_w + EPS), EPS, d_Z, d_W, C, p1.x, p0.y);
    pv++;
    RImplementation.Vertex.Unlock(4, g_combine->vb_stride);

    // if (stencil>=1 && aref_pass)	stencil = light_id
    RCache.set_Element(s_accum_mask->E[SE_MASK_ALBEDO]); // masker
    RCache.set_Geometry(g_combine);
    RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
}
} // namespace xray::render::RENDER_NAMESPACE
