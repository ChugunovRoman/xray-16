#pragma once

extern ENGINE_API int ps_r__Supersample;

namespace xray::render::RENDER_NAMESPACE
{
extern float ps_r__load_dossier_blur; // Transient modal backdrop strength.
extern int ps_r__bodycam; // Session-owned, never saved to user.ltx.

// Common
extern ECORE_API u32 ps_r_sun_shafts; //=	0;
extern ECORE_API const xr_token qsun_shafts_token[];

extern ECORE_API u32 ps_r2_smapsize;
extern ECORE_API const xr_token qsmapsize_token[];

extern ECORE_API u32 ps_r_ssao; //	=	0;
extern ECORE_API const xr_token qssao_token[];

extern ECORE_API u32 ps_r_ssao_mode;
extern ECORE_API const xr_token qssao_mode_token[];

enum
{
    ssao_mode_off,
    ssao_mode_default,
    ssao_mode_hdao,
    ssao_mode_hbao,
};

extern ECORE_API u32 ps_r_sun_quality; //	=	0;
extern ECORE_API u32 ps_r_water_reflection; //	=	0;
extern ECORE_API const xr_token qsun_quality_token[];
extern ECORE_API const xr_token qwater_reflection_quality_token[];

extern ECORE_API u32 ps_r3_msaa; //	=	0;
extern ECORE_API const xr_token qmsaa_token[];

extern ECORE_API u32 ps_r3_msaa_atest; //=	0;
extern ECORE_API const xr_token qmsaa__atest_token[];

extern ECORE_API u32 ps_r3_minmax_sm; //	=	0;
extern ECORE_API const xr_token qminmax_sm_token[];

extern ECORE_API int ps_r__LightSleepFrames;
extern ECORE_API float ps_r2_smapvis_move_eps; // relative move tolerance to keep smapvis caster cache, 0 = always invalidate

extern ECORE_API float ps_r__Detail_l_ambient;
extern ECORE_API float ps_r__Detail_l_aniso;
extern ECORE_API float ps_r__Detail_density;
extern ECORE_API float ps_r__Detail_height;

extern ECORE_API float ps_r__Tree_SBC; // scale bias correct

extern ECORE_API float ps_r__WallmarkTTL;
extern ECORE_API float ps_r__WallmarkSHIFT;
extern ECORE_API float ps_r__WallmarkSHIFT_V;

extern ECORE_API float ps_r__GLOD_ssa_start;
extern ECORE_API float ps_r__GLOD_ssa_end;
extern ECORE_API float ps_r__LOD;
// Second viewport: rt_secondVP size = main resolution * this factor. Console: r__second_vp_render_scale.
extern ECORE_API float ps_r__second_vp_render_scale;
// Main render scale: the main deferred chain renders at Device size * this factor and phase_pp
// stretches it to the backbuffer (UI stays native). 1 = off (path fully bypassed). Console: r__render_scale.
extern ECORE_API float ps_r__render_scale;
// Unsharp strength of the r__render_scale upscale (0 = plain bilinear). Console: r__render_scale_sharpen.
extern ECORE_API float ps_r__render_scale_sharpen;
// Render-phase task scheduling (i_render_phase): bit0 = async calculate task, bit1 = async draw task. Console: r__phase_mt 0..3.
extern ECORE_API int ps_r__phase_mt;
//.extern ECORE_API	float		ps_r__LOD_Power		;
extern ECORE_API float ps_r__ssaDISCARD;
extern ECORE_API float ps_r__ssaDONTSORT;
extern ECORE_API float ps_r__ssaHZBvsTEX;
extern ECORE_API int ps_r__tf_Anisotropic;
extern ECORE_API float ps_r__tf_Mipbias;

extern ECORE_API int ps_r__clear_models_on_unload;

enum
{
    RFLAG_ACTOR_SHADOW = 1 << 0,
};

extern ECORE_API Flags32 ps_r__common_flags;

// R1
extern ECORE_API float ps_r1_ssaLOD_A;
extern ECORE_API float ps_r1_ssaLOD_B;
extern ECORE_API float ps_r1_lmodel_lerp;
extern ECORE_API float ps_r1_dlights_clip;
extern ECORE_API float ps_r1_pps_u;
extern ECORE_API float ps_r1_pps_v;
extern ECORE_API int ps_r1_force_geomx;

// R1-specific
extern ECORE_API int ps_r1_GlowsPerFrame; // r1-only
extern ECORE_API Flags32 ps_r1_flags; // r1-only

extern ECORE_API float ps_r1_fog_luminance; // 1.f r1-only
extern ECORE_API int ps_r1_SoftwareSkinning; // r1-only

enum
{
    R1FLAG_DLIGHTS = (1 << 0),
    R1FLAG_FFP = (1 << 1), // don't use shaders, only fixed-function pipeline or software processing
    R1FLAG_FFP_LIGHTMAPS = (1 << 2),
};

// R2
extern ECORE_API bool ps_r2_sun_static;
extern ECORE_API bool ps_r2_advanced_pp; // advanced post process and effects

extern ECORE_API float ps_r2_ssaLOD_A;
extern ECORE_API float ps_r2_ssaLOD_B;
extern ECORE_API float ps_r2_ssaLOD_CHAR_A;
extern ECORE_API float ps_r2_ssaLOD_CHAR_B;

// R2-specific
extern ECORE_API Flags32 ps_r2_ls_flags; // r2-only
extern ECORE_API Flags32 ps_r2_ls_flags_ext;
extern ECORE_API float ps_r2_df_parallax_h; // r2-only
extern ECORE_API float ps_r2_df_parallax_range; // r2-only
extern ECORE_API float ps_r2_gmaterial; // r2-only
extern ECORE_API float ps_r2_tonemap_middlegray; // r2-only
extern ECORE_API float ps_r2_tonemap_adaptation; // r2-only
extern ECORE_API float ps_r2_tonemap_low_lum; // r2-only
extern ECORE_API float ps_r2_tonemap_amount; // r2-only
extern ECORE_API float ps_r2_ls_bloom_kernel_scale; // r2-only	// gauss
extern ECORE_API float ps_r2_ls_bloom_kernel_g; // r2-only	// gauss
extern ECORE_API float ps_r2_ls_bloom_kernel_b; // r2-only	// bilinear
extern ECORE_API float ps_r2_ls_bloom_threshold; // r2-only
extern ECORE_API float ps_r2_ls_bloom_speed; // r2-only
extern ECORE_API float ps_r2_ls_dsm_kernel; // r2-only
extern ECORE_API float ps_r2_ls_psm_kernel; // r2-only
extern ECORE_API float ps_r2_ls_ssm_kernel; // r2-only
extern ECORE_API Fvector ps_r2_aa_barier; // r2-only
extern ECORE_API Fvector ps_r2_aa_weight; // r2-only
extern ECORE_API float ps_r2_aa_kernel; // r2-only
extern ECORE_API float ps_r2_mblur; // .5f
extern ECORE_API int ps_r2_GI_depth; // 1..5
extern ECORE_API int ps_r2_GI_photons; // 8..256
extern ECORE_API float ps_r2_GI_clip; // EPS
extern ECORE_API float ps_r2_GI_refl; // .9f
extern ECORE_API float ps_r2_ls_depth_scale; // 1.0f
extern ECORE_API float ps_r2_ls_depth_bias; // -0.0001f
extern ECORE_API float ps_r2_ls_squality; // 1.0f
extern ECORE_API float ps_r2_sun_near; // 10.0f
extern ECORE_API float ps_r2_sun_near_border; // 1.0f
extern ECORE_API float ps_r2_sun_far;
extern ECORE_API float ps_r2_sun_tsm_projection; // 0.2f
extern ECORE_API float ps_r2_sun_tsm_bias; // 0.0001f
extern ECORE_API float ps_r2_sun_depth_far_scale; // 1.00001f
extern ECORE_API float ps_r2_sun_depth_far_bias; // -0.0001f
extern ECORE_API float ps_r2_sun_depth_near_scale; // 1.00001f
extern ECORE_API float ps_r2_sun_depth_near_bias; // -0.0001f
extern ECORE_API float ps_r2_sun_lumscale; // 0.5f
extern ECORE_API float ps_r2_sun_lumscale_hemi; // 1.0f
extern ECORE_API float ps_r2_sun_lumscale_amb; // 1.0f
extern ECORE_API float ps_r2_zfill; // .1f

extern ECORE_API float ps_r2_dhemi_sky_scale; // 1.5f
extern ECORE_API float ps_r2_dhemi_light_scale; // 1.f
extern ECORE_API float ps_r2_dhemi_light_flow; // .1f
extern ECORE_API int ps_r2_dhemi_count; // 5
extern ECORE_API float ps_r2_slight_fade; // 1.f
extern ECORE_API int ps_r2_light_shadow_budget; // max shadow-casting lights per call (NOTE: point shadow light = 6 omniparts = 6 slots), 0 = unlimited
extern ECORE_API float ps_r2_light_budget_hysteresis; // distance bonus for lights rendered on the previous frame, 1.0 = off
extern ECORE_API int ps_r2_light_vis_refresh; // re-test occq visibility of budget lights every N frames, 0 = default 10-20
extern ECORE_API int ps_r2_static_light_mode; // 0=off, 1=convert big static POINTs to down-facing SPOT, 2=strip their shadow
extern ECORE_API int ps_r2_lamp_light_mode; // 0=off, 1=convert shadowed lamp (CHangingLamp) POINTs to SPOT along the light bone, 2=strip their shadow
extern ECORE_API float ps_r2_static_light_cone; // cone (degrees) for r2_static_light_mode 1; engine hard limit is 120
extern ECORE_API float ps_r2_static_light_range; // affect only lights with range greater than this, 0 = all
extern ECORE_API int ps_r2_light_editor_spot; // 1 = honor Flight::Type::Spot from level data (direction + phi)
extern ECORE_API float ps_r2_light_degrade_lod; // skip shadowed lights below this LOD entirely, 0 = off
extern ECORE_API float ps_r2_light_shadow_dist; // max distance from camera to light volume edge for shadow rendering, 0 = off
extern ECORE_API int ps_r2_smap_npc_blob; // shadow-map NPC blob: 0=off, 1=when no LOD model, 2=always, 3=skip entirely
extern ECORE_API int ps_r2_wait_sleep;
extern ECORE_API int ps_r2_wait_timeout;

//	x - min (0), y - focus (1.4), z - max (100)
extern ECORE_API Fvector3 ps_r2_dof;
extern ECORE_API float ps_r2_dof_sky; //	distance to sky
extern ECORE_API float ps_r2_dof_kernel_size; //	7.0f

extern ECORE_API float ps_r3_dyn_wet_surf_near; // 10.0f
extern ECORE_API float ps_r3_dyn_wet_surf_far; // 30.0f
extern ECORE_API int ps_r3_dyn_wet_surf_sm_res; // 256

enum
{
    R2FLAG_SUN = (1 << 0),
    R2FLAG_SUN_FOCUS = (1 << 1),
    R2FLAG_SUN_TSM = (1 << 2),
    R2FLAG_SUN_DETAILS = (1 << 3),
    R2FLAG_TONEMAP = (1 << 4),
    R2FLAG_AA = (1 << 5),
    R2FLAG_GI = (1 << 6),
    R2FLAG_FASTBLOOM = (1 << 7),
    R2FLAG_GLOBALMATERIAL = (1 << 8),
    R2FLAG_ZFILL = (1 << 9),
    R2FLAG_R1LIGHTS = (1 << 10),
    R2FLAG_SUN_IGNORE_PORTALS = (1 << 11),

    //	R2FLAG_SUN_STATIC			= (1<<12),

    R2FLAG_EXP_SPLIT_SCENE = (1 << 13),
    R2FLAG_EXP_DONT_TEST_UNSHADOWED = (1 << 14),
    R2FLAG_EXP_DONT_TEST_SHADOWED = (1 << 15),

    R2FLAG_USE_NVDBT = (1 << 16),
    R2FLAG_USE_NVSTENCIL = (1 << 17),

    R2FLAG_EXP_MT_CALC = (1 << 18),

    R2FLAG_SOFT_WATER = (1 << 19), //	Igor: need restart
    R2FLAG_SOFT_PARTICLES = (1 << 20), //	Igor: need restart
    R2FLAG_VOLUMETRIC_LIGHTS = (1 << 21),
    R2FLAG_STEEP_PARALLAX = (1 << 22),
    R2FLAG_DOF = (1 << 23),

    R1FLAG_DETAIL_TEXTURES = (1 << 24),

    R2FLAG_DETAIL_BUMP = (1 << 25),

    R3FLAG_DYN_WET_SURF = (1 << 26),
    R3FLAG_VOLUMETRIC_SMOKE = (1 << 27),

    // R3FLAG_MSAA					= (1<<28),
    R3FLAG_MSAA_HYBRID = (1 << 28),
    R3FLAG_MSAA_OPT = (1 << 29),
    R3FLAG_GBUFFER_OPT = (1 << 30),
    R3FLAG_USE_DX10_1 = (1 << 31),
    // R3FLAG_MSAA_ALPHATEST		= (1<<31),
};

enum
{
    R2FLAGEXT_SSAO_BLUR = (1 << 0),
    R2FLAGEXT_SSAO_OPT_DATA = (1 << 1),
    R2FLAGEXT_SSAO_HALF_DATA = (1 << 2),
    R2FLAGEXT_SSAO_HBAO = (1 << 3),
    R2FLAGEXT_SSAO_HDAO = (1 << 4),
    R2FLAGEXT_ENABLE_TESSELLATION = (1 << 5),
    R2FLAGEXT_WIREFRAME = (1 << 6),
    R_FLAGEXT_HOM_DEPTH_DRAW = (1 << 7),
    R2FLAGEXT_SUN_ZCULLING = (1 << 8),
    R2FLAGEXT_SUN_OLD = (1 << 9),
    R3FLAGEXT_SSR_HALF_DEPTH = (1 << 10),
    R3FLAGEXT_SSR_JITTER = (1 << 11),
};

extern ECORE_API int r__parallel_skeleton_visbox;
extern ECORE_API int r__parallel_skeleton_visbox_min_bones;
// Parallel main build (plans/optimization_mt/08-parallel-main-build.md): dynamic part of the main-view build split
// over task workers. grain - spatial entries per part, min - fewer entries -> sequential loop.
extern ECORE_API int r__parallel_main_build_grain;
extern ECORE_API int r__parallel_main_build_min;
// P19 (d): parallel recording of the main view's render_graph(0) on D3D11 deferred contexts (R4 only, temporary).
extern ECORE_API int ps_r__main_parallel_parts;
extern ECORE_API int ps_r__main_parallel_submit_min;
// 36-spawn-model-load.md: CModelPool finds a base model by name through a hash index (Instance_Find);
// 40-parallel-prefetch.md: CModelPool::Prefetch loads the models of the list on several threads (D3D11 only). Both
// always on since 2026-10-18 (r__model_pool_index, r__prefetch_mt removed, see plan 41).
// 31-svp-scope.md (a tunable, not saved): the circle radius of the L0 lens crop of the scope build's frustum in % of the
// screen height.
extern ECORE_API int ps_r__svp_lens_margin_pct;
// GPU instancing of rigid models (plans/render_instancing/plan.md): 1 (default) - on, 0 - the emergency switch.
extern ECORE_API int ps_r__instancing;

extern void xrRender_initconsole();
extern BOOL xrRender_test_hw();
} // namespace xray::render::RENDER_NAMESPACE
