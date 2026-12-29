#include "StdAfx.h"
#include "WorldCommandBuffer.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "Weapon.h"
#include "bodycam_motion.h"
#include "ParticlesObject.h"
#include "entity_alive.h"
#include "inventory_item_impl.h"
#include "Inventory.h"
#include "xrServer_Objects_ALife_Items.h"
#include "Actor.h"
#include "ActorCondition.h"
#include "MutantEvolution.h"
#include "ActorEffector.h"
#include "Level.h"
#include "npc_cpp_profile.h"
#include "xrEngine/xr_level_controller.h"
#include "game_cl_base.h"
#include "Include/xrRender/Kinematics.h"
#include "Include/xrRender/KinematicsAnimated.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "xrPhysics/MathUtils.h"
#include "Common/object_broker.h"
#include "player_hud.h"
#include "HUDManager.h"
#include "UIGameCustom.h"
#include "xrEngine/xr_input.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "GamePersistent.h"
#include "xrEngine/ShadersExternalData.h"
#include "EffectorFall.h"
#include "debug_renderer.h"
#include "static_cast_checked.hpp"
#include "clsid_game.h"
#include "WeaponKnife.h"
#include "WeaponBinocularsVision.h"
#include "WeaponBinoculars.h"
#include "xrUICore/Windows/UIWindow.h"
#include "ui/UIXmlInit.h"
#include "Torch.h"
#include "xrNetServer/NET_Messages.h"
#include "xrCore/xr_token.h"
#include "GamePersistent.h"
#include "xrCommon/xr_map.h"
#include "weapon_inv_icon.h"
#include "xrEngine/Render.h"
#include "xrScriptEngine/script_engine.hpp"
#include "script_game_object.h"

#define WEAPON_REMOVE_TIME 60000
#define ROTATION_TIME 0.25f
#define ADDON_ID_NONE (u32(-1))

ENGINE_API extern float psHUD_FOV_def;
ENGINE_API extern float g_fov;
extern float g_aim_z_offset_coff;
extern float g_second_aim_z_offset_coff;
extern int g_3d_scope_type;
extern int g_hud_aim_transition_mode;
extern Fvector g_hud_aim_arc_offset;
extern float g_hud_aim_arc_roll;
extern float g_hud_aim_arc_pitch;
extern float g_hud_aim_settle_pitch;
extern float g_hud_aim_settle_roll;
extern float g_hud_aim_settle_time;
extern float g_hud_aim_settle_freq;
extern float g_hud_aim_lerp_speed;
extern int g_hud_nearwall_pose; // A27
extern int g_hud_sprint_lower; // A27
extern int g_wpn_input_buffer; // A27
extern int g_wpn_input_buffer_ms; // A27
extern float g_hud_aim_curve_lead;
extern float g_hud_aim_curve_lag;
extern float g_hud_aim_settle_yaw;
extern float g_hud_aim_settle_offset_x;
extern float g_hud_aim_settle_damping;
// Персональные пресеты HUD FOV в прицеливании для сочетаний "оружие+прицел"
// Ключ формата "<weapon_section>;<scope_section>"
extern xr_map<shared_str, float> g_scope_hud_fov_presets;
extern xr_map<shared_str, float> g_weapon_hud_fov_presets;

constexpr float kWeaponHudFovMin = 0.1f;
constexpr float kWeaponHudFovMax = 1.0f;

constexpr pcstr WPN_MAIN_SLOT = "slot_1";
constexpr pcstr DOT = "dot";
constexpr pcstr WPN_BODY = "wpn_body";
constexpr pcstr WPN_SCOPE = "wpn_scope";
constexpr pcstr WPN_SCOPE_2 = "wpn_scope_2";
constexpr pcstr WPN_SILENCER = "wpn_silencer";
constexpr pcstr WPN_GRENADE_LAUNCHER = "wpn_launcher";
constexpr pcstr WPN_GRENADE_LAUNCHER_SOC = "wpn_grenade_launcher";

BOOL b_toggle_weapon_aim = FALSE;

static class CUIWpnScopeXmlManager : public pureUIReset, public pureAppEnd
{
    CUIXml m_xml;
    bool m_loaded{};

    void Load()
    {
        m_loaded = m_xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "scopes.xml");
    }

    void Clear()
    {
        m_xml.ClearInternal();
        m_loaded = false;
    }

public:
    void Init()
    {
        if (m_loaded)
            return;

        Load();
        Device.seqUIReset.Add(this);
    }

    void OnAppEnd() override
    {
        Clear();
        Device.seqUIReset.Remove(this);
    }

    void OnUIReset() override
    {
        Clear();
        if (g_pGameLevel)
            Load();
    }

    CUIXml& operator*()
    {
        return m_xml;
    }
} pWpnScopeXml;

CWeapon::CWeapon()
{
    SetState(eHidden);
    SetNextState(eHidden);
    m_sub_state = eSubstateReloadBegin;
    m_bTriStateReload = false;
    SetDefaults();

    m_Offset.identity();
    m_StrapOffset.identity();

    m_iAmmoCurrentTotal = 0;
    m_BriefInfo_CalcFrame = 0;

    iAmmoElapsed = -1;
    iMagazineSize = -1;
    m_ammoType = 0;

    bHasBulletsToHide = false;
    bullet_cnt = 0;
    bClearJamOnly = false;

    eHandDependence = hdNone;

    m_zoom_params.m_fCurrentZoomFactor = g_fov;
    m_zoom_params.m_fZoomRotationFactor = 0.f;
    m_zoom_params.m_pVision = nullptr;
    m_zoom_params.m_pNight_vision = nullptr;

    m_pCurrentAmmo = nullptr;

    m_pFlameParticles2 = nullptr;
    m_sFlameParticles2 = nullptr;

    m_fCurrentCartirdgeDisp = 1.f;

    m_strap_bone0 = nullptr;
    m_strap_bone1 = nullptr;
    m_StrapOffset.identity();
    m_strapped_mode = false;
    m_can_be_strapped = false;
    m_ef_main_weapon_type = u32(-1);
    m_ef_weapon_type = u32(-1);
    m_UIScope = nullptr;
    m_set_next_ammoType_on_reload = undefined_ammo_type;
    m_crosshair_inertion = 0.f;
    m_activation_speed_is_overriden = false;
    m_cur_scope = 0;
    m_bRememberActorNVisnStatus = false;

    // Mortan: new params
    bUseAltScope = false;
    bScopeIsHasTexture = false;
    bNVsecondVPavaible = false;
    bNVsecondVPstatus = false;

    m_nearwall_last_hud_fov = psHUD_FOV_def;
    m_weapon_hud_config = 0.f;
    m_weapon_hud_config_valid = false;
    m_weapon_hud_adjust_smoothed = psHUD_FOV_def;
    m_fZoomStepCount = 3.0f;
    m_fZoomMinKoeff = 0.3f;
    m_fLR_MovingFactor = 0.f;
    m_fLR_CameraFactor = 0.f;
    m_fLR_InertiaFactor = 0.f;
    m_fUD_InertiaFactor = 0.f;

    m_zoom_params.m_f3dZoomFactor = 0.0f;
    m_zoom_params.m_fSecondVPFovFactor = 0.0f;
    m_fSecondRTZoomFactor = 0.0f;
    m_fScopeLenseZoomSmoothed = ShadersExternalData::SCOPE_LENSE_ZOOM_DEFAULT;
    m_bScopeReticleSFP = false;
    m_hud_fov_before_zoom = psHUD_FOV_def;
}

shared_str CWeapon::GetScopeHudFovKey() const
{
    string128 key;
    const shared_str& wpn_sect = m_section_id;
    const shared_str& scope_sect = GetScopeName();
    xr_sprintf(key, "%s;%s", wpn_sect.c_str(), scope_sect.c_str());
    return shared_str(key);
}

bool CWeapon::GetScopeHudFovPreset(float& outValue) const
{
    if (g_scope_hud_fov_presets.empty())
        return false;

    shared_str key = GetScopeHudFovKey();
    auto it = g_scope_hud_fov_presets.find(key);
    if (it == g_scope_hud_fov_presets.end())
        return false;

    outValue = it->second;
    return true;
}

void CWeapon::SetScopeHudFovPreset(float value)
{
    float v = value;
    clamp(v, 0.05f, 2.0f);
    shared_str key = GetScopeHudFovKey();
    g_scope_hud_fov_presets[key] = v;
}

bool CWeapon::GetWeaponHudFovPreset(float& outValue) const
{
    if (g_weapon_hud_fov_presets.empty())
        return false;
    auto it = g_weapon_hud_fov_presets.find(m_section_id);
    if (it == g_weapon_hud_fov_presets.end())
        return false;
    outValue = it->second;
    return true;
}

void CWeapon::SetWeaponHudFovPreset(float value)
{
    float v = value;
    clamp(v, kWeaponHudFovMin, kWeaponHudFovMax);
    g_weapon_hud_fov_presets[m_section_id] = v;
}

float CWeapon::GetWeaponHudBase() const
{
    float preset = 0.f;
    if (GetWeaponHudFovPreset(preset))
    {
        clamp(preset, kWeaponHudFovMin, kWeaponHudFovMax);
        return preset;
    }
    if (m_weapon_hud_config_valid)
    {
        float v = m_weapon_hud_config;
        clamp(v, kWeaponHudFovMin, kWeaponHudFovMax);
        return v;
    }
    return psHUD_FOV_def;
}

void CWeapon::AdjustWeaponHudFov(float wheel_delta)
{
    if (wheel_delta == 0.f)
        return;
    float base = GetWeaponHudBase();
    const float step = 0.02f;
    base += (wheel_delta > 0.f ? step : -step);
    clamp(base, kWeaponHudFovMin, kWeaponHudFovMax);
    SetWeaponHudFovPreset(base);
}

const shared_str CWeapon::GetScopeName() const
{
    if (bUseAttachmentSystem)
    {
        auto addon = GetAddonMainScope();
        if (!addon.second)
            return "wpn_addon_scope";
        return addon.second->addon_item_name;
    }

    if (bUseAltScope)
        return m_scopes[m_cur_scope];
    else if (m_cur_scope)
        return READ_IF_EXISTS(pSettings, r_string, m_scopes[m_cur_scope], "scope_name", "wpn_addon_scope");
    else
        return READ_IF_EXISTS(pSettings, r_string, m_section_id, "scope_name", "wpn_addon_scope");
}

void CWeapon::UpdateAltScope()
{
    if (m_eScopeStatus != ALife::eAddonAttachable || !bUseAltScope)
        return;

    shared_str sectionNeedLoad;

    sectionNeedLoad = IsScopePermament() ? m_section_id : IsScopeAttached() ? GetNameWithAttachment() : m_section_id;

    if (!pSettings->section_exist(sectionNeedLoad))
        return;

    shared_str vis = pSettings->r_string(sectionNeedLoad, "visual");

    if (vis != cNameVisual())
    {
        // A weapon on the ground already has its physics shell here (CPhysicItem::net_Spawn builds it before the
        // net_Spawn of the weapon calls this), built on the bones of the model it has now: CPHShell::m_pKinematics and
        // the bone callbacks. cNameVisual_set gives that model back to the model pool and the shell would keep it: a
        // preview (PreviewSceneRenderer of the UI, level.preview_model_*) may take it from the pool and discard it, and
        // ZeroCallbacks of the shell then reads freed memory at net_Destroy (plans/addon_base_building/plan.md 17.25).
        // The shell goes while its model is alive and is built again on the new one.
        const bool rebuild_shell = PPhysicsShell() && !H_Parent();
        if (rebuild_shell)
            deactivate_physics_shell();
        cNameVisual_set(vis);
        if (rebuild_shell && smart_cast<IKinematics*>(Visual()))
            setup_physic_shell();
        // The new model comes with every bone visible (a fresh copy, or a pooled one after Depart): hide the addon
        // bones (silencer, grenade launcher, scope) again, otherwise the world model and the inventory icon rendered
        // from it show addons that are not attached. reload() runs this with no UpdateAddonsVisibility after it
        // (Detach of the attachment system, upgrades).
        if (smart_cast<IKinematics*>(Visual()))
            UpdateAddonsVisibility();
    }

    shared_str new_hud = pSettings->r_string(sectionNeedLoad, "hud");
    if (new_hud != hud_sect)
    {
        hud_sect = new_hud;
    }
}

bool CWeapon::bChangeNVSecondVPStatus()
{
    if (!bNVsecondVPavaible || (!IsZoomed() && !IsSecondZoomed()))
        return false;

    bNVsecondVPstatus = !bNVsecondVPstatus;

    return true;
}

shared_str CWeapon::GetNameWithAttachment()
{
    string64 str;
    if (pSettings->line_exist(m_section_id.c_str(), "parent_section"))
    {
        shared_str parent = pSettings->r_string(m_section_id.c_str(), "parent_section");
        xr_sprintf(str, "%s_%s", parent.c_str(), GetScopeName().c_str());
    }
    else
    {
        xr_sprintf(str, "%s_%s", m_section_id.c_str(), GetScopeName().c_str());
    }
    return (shared_str)str;
}

CWeapon::~CWeapon()
{
    weapon_inv_icon::OnWeaponDestroyed(this);
    xr_delete(m_UIScope);
    delete_data(m_scopes);
    delete_data(m_addons);
}

void CWeapon::Hit(SHit* pHDS) { inherited::Hit(pHDS); }
#if XR_PERF_METRICS
namespace
{
// 24-critical-path.md, M4: the caller tag of CWeapon::XFormSourceScope (bones/caller/weapon/*)
thread_local u8 s_weapon_xform_source = CWeapon::xfsOther;
} // namespace

CWeapon::XFormSourceScope::XFormSourceScope(u8 source) : m_prev(s_weapon_xform_source)
{
    s_weapon_xform_source = source;
}

CWeapon::XFormSourceScope::~XFormSourceScope() { s_weapon_xform_source = m_prev; }
#endif

void CWeapon::UpdateXForm()
{
    if (Device.dwFrame == dwXF_Frame)
    {
        if (m_xf_lazy_frame != Device.dwFrame)
            return;
        // F3: the XFORM of this frame was built from the owner's bones as they were - an exact request recomputes it
        PERF_INC(wpn_xform_lazy_upgraded);
    }

    dwXF_Frame = Device.dwFrame;
    m_xf_lazy_frame = 0;
    UpdateXFormFromOwner(EOwnerBones::Calculate);
}

void CWeapon::UpdateXFormFromOwner(EOwnerBones bones)
{
    if (!H_Parent())
        return;

    // Get access to entity and its visual
    CEntityAlive* E = smart_cast<CEntityAlive*>(H_Parent());
    if (const auto* actor = smart_cast<CActor*>(E))
    {
        if (auto* host = mutant_evolution::weapon_body(*actor); host && actor->inventory().ActiveItem() == this)
            E = host;
    }

    if (!E)
    {
        if (!IsGameTypeSingle())
            UpdatePosition(H_Parent()->XFORM());

        return;
    }

    const CInventoryOwner* parent = smart_cast<const CInventoryOwner*>(E);
    if (!parent || parent->attached(this))
        return;

    IKinematics* V = smart_cast<IKinematics*>(E->Visual());
    VERIFY(V);

    // Get matrices
    int boneL = -1, boneR = -1, boneR2 = -1;

    // this ugly case is possible in case of a CustomMonster, not a Stalker, nor an Actor
    E->g_WeaponBones(boneL, boneR, boneR2);

    if (boneR == -1)
        return;

    if ((HandDependence() == hd1Hand) || (GetState() == eReload) || (!E->g_Alive()))
        boneL = boneR2;

    switch (bones)
    {
    case EOwnerBones::Calculate:
    {
        PERF_BONE_CALLER(xray::perf::bone::Weapon);
#if XR_PERF_METRICS
        // 24-critical-path.md, M4: the whole call (UpdateTracks + the bone math when due) by the caller
        const u8 source = s_weapon_xform_source;
        PERF_SCOPE_IF(source == xfsSounds, wpn_bones_sounds);
        PERF_SCOPE_IF(source == xfsFire, wpn_bones_fire);
        PERF_SCOPE_IF(source == xfsFlame, wpn_bones_flame);
        PERF_SCOPE_IF(source != xfsSounds && source != xfsFire && source != xfsFlame, wpn_bones_other);
#endif
        V->CalculateBones();
        m_xf_exact_owner_id = E->ID();
        break;
    }
    case EOwnerBones::TracksOnly:
        // F3, an owner nobody draws: what CalculateBones(FALSE) does below its 100 ms interval - the animation time and
        // the blend callbacks go on every frame as before; the bone math is left to whoever needs the bones (vision,
        // the collision form, IK, the render once the owner is seen)
        if (IKinematicsAnimated* animated = V->dcast_PKinematicsAnimated())
            animated->UpdateTracks();
        break;
    case EOwnerBones::AsTheyAre:
        // F3: the bones prepass computes this owner later this frame (phase A on main, the bone math on the workers)
        break;
    }
    Fmatrix& mL = V->LL_GetTransform(u16(boneL));
    Fmatrix& mR = V->LL_GetTransform(u16(boneR));
    // Calculate
    Fmatrix mRes;
    Fvector R, D, N;
    D.sub(mL.c, mR.c);

    if (fis_zero(D.magnitude()))
    {
        mRes.set(E->XFORM());
        mRes.c.set(mR.c);
    }
    else
    {
        D.normalize();
        R.crossproduct(mR.j, D);

        N.crossproduct(D, R);
        N.normalize();

        mRes.set(R, N, D, mR.c);
        mRes.mulA_43(E->XFORM());
    }

    UpdatePosition(mRes);
}

void CWeapon::UpdateFireDependencies_internal()
{
    if (Device.dwFrame != dwFP_Frame)
    {
        dwFP_Frame = Device.dwFrame;

        UpdateXForm();

        if (GetHUDmode())
        {
            HudItemData()->setup_firedeps(m_current_firedeps);
            VERIFY(_valid(m_current_firedeps.m_FireParticlesXForm));
        }
        else
        {
            // 3rd person or no parent
            Fmatrix& parent = XFORM();
            Fvector& fp = vLoadedFirePoint;
            Fvector& fp2 = vLoadedFirePoint2;
            Fvector& sp = vLoadedShellPoint;

            parent.transform_tiny(m_current_firedeps.vLastFP, fp);
            parent.transform_tiny(m_current_firedeps.vLastFP2, fp2);
            parent.transform_tiny(m_current_firedeps.vLastSP, sp);

            m_current_firedeps.vLastFD.set(0.f, 0.f, 1.f);
            parent.transform_dir(m_current_firedeps.vLastFD);

            m_current_firedeps.m_FireParticlesXForm.set(parent);
            VERIFY(_valid(m_current_firedeps.m_FireParticlesXForm));
        }
    }
}

// F3 of plans/optimization_mt/24-critical-path.md (always on, the former wpn_xform_lazy_owner_bones 2). Measured
// (a session with ~1000 NPCs): ucl/weapon 3.7 ms a frame, ~0.9 ms of it the bones of the owners computed on main by
// UpdateSounds (get_LastFP -> UpdateXForm -> CalculateBones), ~200 a frame - the call is unconditional, while the
// sounds it places play rarely. The bone math of an owner the render draws is done anyway by the bones prepass right
// after FrameMove (on the workers), and an owner nobody draws needs no exact hands for a sound position.
// The fire point of the shots (state_Fire, OnShot, the flame) stays exact: it stamps dwFP_Frame, this one does not.
const Fvector& CWeapon::sounds_fire_point()
{
    const u32 frame = Device.dwFrame;
    // The fire point of this frame is known (a shot, the flame) or the XFORM is exact already: no bones are computed
    if (dwFP_Frame == frame || (dwXF_Frame == frame && m_xf_lazy_frame != frame))
        return get_LastFP();
    if (m_xf_lazy_frame == frame)
    {
        // the overrides of UpdateSounds ask again in the same frame
        PERF_INC(wpn_xform_lazy_reused);
        XFORM().transform_tiny(m_lazy_fp, vLoadedFirePoint);
        return m_lazy_fp;
    }
    const EOwnerBones bones = SoundsOwnerBones();
    if (bones == EOwnerBones::Calculate)
        return get_LastFP();
    // dwXF_Frame is stamped as UpdateXForm does (use_parent_ai_locations: a spatial_move later in this frame must not
    // put the weapon to the feet of the owner again), m_xf_lazy_frame tells an exact request of this frame to recompute
    UpdateXFormFromOwner(bones);
    dwXF_Frame = frame;
    m_xf_lazy_frame = frame;
    // the 3rd-person fire point, as UpdateFireDependencies_internal computes it (GetHUDmode() is false here)
    XFORM().transform_tiny(m_lazy_fp, vLoadedFirePoint);
    return m_lazy_fp;
}

CWeapon::EOwnerBones CWeapon::SoundsOwnerBones()
{
    // The same filters as the bones prepass (CLevel::BonesPrepass) and the torch (F4 of 20-framemove-reduction.md):
    // the actor, the view entity and a frozen corpse pose are computed as before; a second viewport draws far NPCs
    // close - exact too; and the first XFORM in these hands is exact (the bones have been computed at least once)
    CEntityAlive* owner = smart_cast<CEntityAlive*>(H_Parent());
    IKinematics* kinematics = owner ? smart_cast<IKinematics*>(owner->Visual()) : nullptr;
    if (!owner || !kinematics || !owner->g_Alive() || GetHUDmode() || owner->cast_actor() ||
        owner == Level().CurrentEntity() || owner == Level().CurrentViewEntity() ||
        owner->renderable_CorpsePoseFrozen() || Device.m_SecondViewport.IsSVPActive() ||
        m_xf_exact_owner_id != owner->ID())
    {
        PERF_INC(wpn_bones_sounds_exact);
#if XR_PERF_METRICS
        // 28-updatecl-main.md: weapon/xform_exact/* - why (the first that applies, in this order)
        if (xray::perf::g_perf_metrics_active)
        {
            if (!owner || !kinematics || GetHUDmode() || owner->cast_actor() || owner == Level().CurrentEntity() ||
                owner == Level().CurrentViewEntity())
                PERF_INC(wpn_xform_exact_other);
            else if (owner->renderable_CorpsePoseFrozen())
                PERF_INC(wpn_xform_exact_frozen);
            else if (!owner->g_Alive())
                PERF_INC(wpn_xform_exact_dead);
            else if (Device.m_SecondViewport.IsSVPActive())
                PERF_INC(wpn_xform_exact_svp);
            else
                PERF_INC(wpn_xform_exact_first);
        }
#endif
        return EOwnerBones::Calculate;
    }
    // Drawn last frame and its bones were computed by the render: the bones prepass computes them after FrameMove
    if (kinematics->BonesPrepass_Wanted())
    {
        PERF_INC(wpn_bones_sounds_prepass);
        PERF_INC(wpn_xform_lazy_prepass);
        return EOwnerBones::AsTheyAre;
    }
    // Drawn in no pass last frame
    if (!owner->rendered_in_any_pass())
    {
        PERF_INC(wpn_bones_sounds_unseen);
        PERF_INC(wpn_xform_lazy_offscreen);
        return EOwnerBones::TracksOnly;
    }
    // Drawn, but not by the prepass (its recent miss, a LOD shadow caster): as before
    PERF_INC(wpn_bones_sounds_seen);
    return EOwnerBones::Calculate;
}

void CWeapon::ForceUpdateFireParticles()
{
    if (!GetHUDmode())
    { // update particlesXFORM real bullet direction

        if (!H_Parent())
            return;

        Fvector p, d;
        smart_cast<CEntity*>(H_Parent())->g_fireParams(this, p, d);

        Fmatrix _pxf;
        _pxf.k = d;
        _pxf.i.crossproduct(Fvector().set(0.0f, 1.0f, 0.0f), _pxf.k);
        _pxf.j.crossproduct(_pxf.k, _pxf.i);
        _pxf.c = XFORM().c;

        m_current_firedeps.m_FireParticlesXForm.set(_pxf);
    }
}

void CWeapon::Load(LPCSTR section)
{
    inherited::Load(section);
    CShootingObject::Load(section);

    if (pSettings->line_exist(section, "flame_particles_2"))
        m_sFlameParticles2 = pSettings->r_string(section, "flame_particles_2");

    // load ammo classes
    m_ammoTypes.clear();
    LPCSTR S = READ_IF_EXISTS(pSettings, r_string, section, "ammo_class", nullptr);
    if (S && S[0])
    {
        string128 _ammoItem;
        int count = _GetItemCount(S);
        for (int it = 0; it < count; ++it)
        {
            _GetItem(S, it, _ammoItem);
            if (_ammoItem[0])
                m_ammoTypes.push_back(_ammoItem);
        }
    }

    iAmmoElapsed = pSettings->r_s32(section, "ammo_elapsed");
    iMagazineSize = pSettings->r_s32(section, "ammo_mag_size");
    bUseAttachmentSystem = pSettings->read_if_exists<bool>(section, "use_attachment_system", false);
    if (pSettings->line_exist(section, "dont_detachable_slots"))
        sDontDetachableSlots = pSettings->r_string_wb(section, "dont_detachable_slots");
    else
        sDontDetachableSlots = nullptr;

    if (bUseAttachmentSystem)
    {
        Fvector4 w_pos = pSettings->read_if_exists<Fvector4>(m_section_id.c_str(), "attachment_system_offset_on_world_model", Fvector4().set(0.f, 0.f, 0.f, 0.f));
        bAttachmentSystemOffsetOnWorldModel.identity();
        bAttachmentSystemOffsetOnWorldModel.setHPB(0.0f, 0.0f, w_pos.w);
        bAttachmentSystemOffsetOnWorldModel.translate_over(w_pos.x, w_pos.y, w_pos.z);
        bApplyAncorTransform = pSettings->read_if_exists<bool>(section, "apply_anchor_transform", false);
    }

    ////////////////////////////////////////////////////
    // дисперсия стрельбы

    // подбрасывание камеры во время отдачи
    u8 rm = READ_IF_EXISTS(pSettings, r_u8, section, "cam_return", 1);
    cam_recoil.ReturnMode = (rm == 1);

    rm = READ_IF_EXISTS(pSettings, r_u8, section, "cam_return_stop", 0);
    cam_recoil.StopReturn = (rm == 1);

    float temp_f = 0.0f;
    temp_f = pSettings->r_float(section, "cam_relax_speed");
    cam_recoil.RelaxSpeed = _abs(deg2rad(temp_f));
    VERIFY2(!fis_zero(cam_recoil.RelaxSpeed), section);
    if (fis_zero(cam_recoil.RelaxSpeed))
    {
        cam_recoil.RelaxSpeed = EPS_L;
    }

    cam_recoil.RelaxSpeed_AI = cam_recoil.RelaxSpeed;
    if (pSettings->line_exist(section, "cam_relax_speed_ai"))
    {
        temp_f = pSettings->r_float(section, "cam_relax_speed_ai");
        cam_recoil.RelaxSpeed_AI = _abs(deg2rad(temp_f));
        VERIFY2(!fis_zero(cam_recoil.RelaxSpeed_AI), section);
        if (fis_zero(cam_recoil.RelaxSpeed_AI))
        {
            cam_recoil.RelaxSpeed_AI = EPS_L;
        }
    }
    temp_f = pSettings->r_float(section, "cam_max_angle");
    cam_recoil.MaxAngleVert = _abs(deg2rad(temp_f));
    VERIFY2(!fis_zero(cam_recoil.MaxAngleVert), section);
    if (fis_zero(cam_recoil.MaxAngleVert))
    {
        cam_recoil.MaxAngleVert = EPS;
    }

    temp_f = pSettings->r_float(section, "cam_max_angle_horz");
    cam_recoil.MaxAngleHorz = _abs(deg2rad(temp_f));
    VERIFY2(!fis_zero(cam_recoil.MaxAngleHorz), section);
    if (fis_zero(cam_recoil.MaxAngleHorz))
    {
        cam_recoil.MaxAngleHorz = EPS;
    }

    temp_f = pSettings->r_float(section, "cam_step_angle_horz");
    cam_recoil.StepAngleHorz = deg2rad(temp_f);

    cam_recoil.DispersionFrac = _abs(READ_IF_EXISTS(pSettings, r_float, section, "cam_dispersion_frac", 0.7f));

    // подбрасывание камеры во время отдачи в режиме zoom ==> ironsight or scope
    // zoom_cam_recoil.Clone( cam_recoil ); ==== нельзя !!!!!!!!!!
    zoom_cam_recoil.RelaxSpeed = cam_recoil.RelaxSpeed;
    zoom_cam_recoil.RelaxSpeed_AI = cam_recoil.RelaxSpeed_AI;
    zoom_cam_recoil.DispersionFrac = cam_recoil.DispersionFrac;
    zoom_cam_recoil.MaxAngleVert = cam_recoil.MaxAngleVert;
    zoom_cam_recoil.MaxAngleHorz = cam_recoil.MaxAngleHorz;
    zoom_cam_recoil.StepAngleHorz = cam_recoil.StepAngleHorz;

    zoom_cam_recoil.ReturnMode = cam_recoil.ReturnMode;
    zoom_cam_recoil.StopReturn = cam_recoil.StopReturn;

    if (pSettings->line_exist(section, "zoom_cam_relax_speed"))
    {
        zoom_cam_recoil.RelaxSpeed = _abs(deg2rad(pSettings->r_float(section, "zoom_cam_relax_speed")));
        VERIFY2(!fis_zero(zoom_cam_recoil.RelaxSpeed), section);
        if (fis_zero(zoom_cam_recoil.RelaxSpeed))
        {
            zoom_cam_recoil.RelaxSpeed = EPS_L;
        }
    }
    if (pSettings->line_exist(section, "zoom_cam_relax_speed_ai"))
    {
        zoom_cam_recoil.RelaxSpeed_AI = _abs(deg2rad(pSettings->r_float(section, "zoom_cam_relax_speed_ai")));
        VERIFY2(!fis_zero(zoom_cam_recoil.RelaxSpeed_AI), section);
        if (fis_zero(zoom_cam_recoil.RelaxSpeed_AI))
        {
            zoom_cam_recoil.RelaxSpeed_AI = EPS_L;
        }
    }
    if (pSettings->line_exist(section, "zoom_cam_max_angle"))
    {
        zoom_cam_recoil.MaxAngleVert = _abs(deg2rad(pSettings->r_float(section, "zoom_cam_max_angle")));
        VERIFY2(!fis_zero(zoom_cam_recoil.MaxAngleVert), section);
        if (fis_zero(zoom_cam_recoil.MaxAngleVert))
        {
            zoom_cam_recoil.MaxAngleVert = EPS;
        }
    }
    if (pSettings->line_exist(section, "zoom_cam_max_angle_horz"))
    {
        zoom_cam_recoil.MaxAngleHorz = _abs(deg2rad(pSettings->r_float(section, "zoom_cam_max_angle_horz")));
        VERIFY2(!fis_zero(zoom_cam_recoil.MaxAngleHorz), section);
        if (fis_zero(zoom_cam_recoil.MaxAngleHorz))
        {
            zoom_cam_recoil.MaxAngleHorz = EPS;
        }
    }
    if (pSettings->line_exist(section, "zoom_cam_step_angle_horz"))
    {
        zoom_cam_recoil.StepAngleHorz = deg2rad(pSettings->r_float(section, "zoom_cam_step_angle_horz"));
    }
    if (pSettings->line_exist(section, "zoom_cam_dispersion_frac"))
    {
        zoom_cam_recoil.DispersionFrac = _abs(pSettings->r_float(section, "zoom_cam_dispersion_frac"));
    }

    m_pdm.m_fPDM_disp_base = READ_IF_EXISTS(pSettings, r_float, section, "PDM_disp_base", 1.0f);
    m_pdm.m_fPDM_disp_vel_factor = READ_IF_EXISTS(pSettings, r_float, section, "PDM_disp_vel_factor", 1.0f);
    m_pdm.m_fPDM_disp_accel_factor = READ_IF_EXISTS(pSettings, r_float, section, "PDM_disp_accel_factor", 1.0f);
    m_pdm.m_fPDM_disp_crouch = READ_IF_EXISTS(pSettings, r_float, section, "PDM_disp_crouch", 1.0f);
    m_pdm.m_fPDM_disp_crouch_no_acc = READ_IF_EXISTS(pSettings, r_float, section, "PDM_disp_crouch_no_acc", 1.0f);

    m_crosshair_inertion = READ_IF_EXISTS(pSettings, r_float, section, "crosshair_inertion", 5.91f);
    m_first_bullet_controller.load(section);
    fireDispersionConditionFactor = pSettings->r_float(section, "fire_dispersion_condition_factor");

    // modified by Peacemaker [17.10.08]
    if (pSettings->line_exist(section, "misfire_start_condition") ||
        pSettings->line_exist(section, "misfire_end_condition") ||
        pSettings->line_exist(section, "misfire_start_prob") ||
        pSettings->line_exist(section, "misfire_end_prob"))
    {
        misfireStartCondition   = pSettings->r_float(section, "misfire_start_condition");
        misfireEndCondition     = pSettings->r_float(section, "misfire_end_condition");
        misfireStartProbability = pSettings->r_float(section, "misfire_start_prob");
        misfireEndProbability   = pSettings->r_float(section, "misfire_end_prob");
    }
    else
    {
        misfireUseOldFormula    = true;

        misfireProbability      = pSettings->r_float(section, "misfire_probability");
        misfireConditionK       = pSettings->read_if_exists<float>(section, "misfire_condition_k", 1.0f);

        // For UI indicators to work correctly, rough estimate values
        misfireStartCondition   = 0.95f;
        misfireEndCondition     = 0.0f;
        misfireStartProbability = misfireProbability;
        misfireEndProbability   = (misfireProbability + misfireConditionK) * 0.25f;
    }
    conditionDecreasePerShot = pSettings->r_float(section, "condition_shot_dec");
    conditionDecreasePerQueueShot = pSettings->read_if_exists<float>(section, "condition_queue_shot_dec", conditionDecreasePerShot);

    vLoadedFirePoint = pSettings->r_fvector3(section, "fire_point");
    vLoadedFirePoint2 = pSettings->read_if_exists<Fvector3>(section, "fire_point2", vLoadedFirePoint);

    // hands
    eHandDependence = EHandDependence(pSettings->r_s32(section, "hand_dependence"));

    m_bIsSingleHanded = pSettings->read_if_exists<bool>(section, "single_handed", true);

    // информация о возможных апгрейдах и их визуализации в инвентаре
    m_eScopeStatus = (ALife::EWeaponAddonStatus)pSettings->r_s32(section, "scope_status");
    m_eSilencerStatus = (ALife::EWeaponAddonStatus)pSettings->r_s32(section, "silencer_status");
    m_eGrenadeLauncherStatus = (ALife::EWeaponAddonStatus)pSettings->r_s32(section, "grenade_launcher_status");

    if (!bUseAttachmentSystem && pSettings->line_exist(section, "scopes"))
    {
        pcstr scopes = pSettings->r_string(section, "scopes");
        if (scopes && xr_strcmp(scopes, "") != 0 && xr_strcmp(scopes, "none") != 0)
            m_eScopeStatus = ALife::EWeaponAddonStatus::eAddonAttachable;
    }

    m_zoom_params.m_bZoomEnabled = !!pSettings->r_bool(section, "zoom_enabled");
    m_zoom_params.m_bZoomSecondEnabled = READ_IF_EXISTS(pSettings, r_bool, section, "use_alt_aim_hud", false);
    m_zoom_params.m_fZoomRotateTime = READ_IF_EXISTS(pSettings, r_float, section, "zoom_rotate_time", ROTATION_TIME);

    m_zoom_params.m_bUseDynamicZoom = FALSE;
    m_zoom_params.m_sUseZoomPostprocess = "";
    m_zoom_params.m_sUseBinocularVision = "";

    LoadAddonSlosts(section);
    LoadModParams(section);
    bUseAltScope = !!bLoadAltScopesParams(section);
    bLoadzCollimatorScopesParams(section);

    if (!bUseAltScope)
        LoadOriginalScopesParams(section);

    if (m_eSilencerStatus == ALife::eAddonAttachable)
    {
        m_sSilencerName = pSettings->r_string(section, "silencer_name");
        m_iSilencerX = pSettings->r_s32(section, "silencer_x");
        m_iSilencerY = pSettings->r_s32(section, "silencer_y");
    }

    if (m_eGrenadeLauncherStatus == ALife::eAddonAttachable)
    {
        m_sGrenadeLauncherName = pSettings->r_string(section, "grenade_launcher_name");
        m_iGrenadeLauncherX = pSettings->r_s32(section, "grenade_launcher_x");
        m_iGrenadeLauncherY = pSettings->r_s32(section, "grenade_launcher_y");
    }

    UpdateAltScope();
    InitAddons();

    const bool is_16x9 = UICore::is_widescreen();

    string64 base_hud_sect;
    string128 val_name;
    string64 _prefix;

    xr_sprintf(_prefix, "%s", is_16x9 ? "_16x9" : "");
    xr_sprintf(base_hud_sect, "%s_hud", section);
    
    if (pSettings->line_exist(section, "hud"))
        xr_sprintf(base_hud_sect, "%s", pSettings->r_string(section, "hud"));

    m_hands_offset[0][0].set(0, 0, 0);
    m_hands_offset[1][0].set(0, 0, 0);

    if (!bUseAttachmentSystem)
    {
        strconcat(sizeof(val_name), val_name, "aim_hud_offset_alt_pos", _prefix);
        if (pSettings->line_exist(hud_sect, val_name))
            m_hands_offset[0][1] = pSettings->r_fvector3(hud_sect, val_name);
        else if (pSettings->line_exist(base_hud_sect, val_name))
            m_hands_offset[0][1] = pSettings->r_fvector3(base_hud_sect, val_name);
        strconcat(sizeof(val_name), val_name, "aim_hud_offset_alt_rot", _prefix);
        if (pSettings->line_exist(hud_sect, val_name))
            m_hands_offset[1][1] = pSettings->r_fvector3(hud_sect, val_name);
        else if (pSettings->line_exist(base_hud_sect, val_name))
            m_hands_offset[1][1] = pSettings->r_fvector3(base_hud_sect, val_name);
    }

    if (pSettings->line_exist(section, "weapon_remove_time"))
        m_dwWeaponRemoveTime = pSettings->r_u32(section, "weapon_remove_time");
    else
        m_dwWeaponRemoveTime = WEAPON_REMOVE_TIME;

    if (pSettings->line_exist(section, "auto_spawn_ammo"))
        m_bAutoSpawnAmmo = pSettings->r_bool(section, "auto_spawn_ammo");
    else
        m_bAutoSpawnAmmo = TRUE;

    m_zoom_params.m_bHideCrosshairInZoom = true;

    if (pSettings->line_exist(hud_sect, "zoom_hide_crosshair"))
        m_zoom_params.m_bHideCrosshairInZoom = !!pSettings->r_bool(hud_sect, "zoom_hide_crosshair");

    Fvector def_dof;
    def_dof.set(-1, -1, -1);
    m_zoom_params.m_ZoomDof = READ_IF_EXISTS(pSettings, r_fvector3, section, "zoom_dof",Fvector().set(-1, -1, -1));
    m_zoom_params.m_bZoomDofEnabled = !def_dof.similar(m_zoom_params.m_ZoomDof);

    m_zoom_params.m_ReloadDof = READ_IF_EXISTS(pSettings, r_fvector4, section, "reload_dof",Fvector4().set(-1, -1, -1, -1));
    m_zoom_params.m_ReloadEmptyDof = READ_IF_EXISTS(pSettings, r_fvector4, section, "reload_empty_dof", Fvector4().set(-1, -1, -1, -1));

    m_bHasTracers = !!READ_IF_EXISTS(pSettings, r_bool, section, "tracers", true);
    m_u8TracerColorID = READ_IF_EXISTS(pSettings, r_u8, section, "tracers_color_ID", u8(-1));

    string256 temp;
    for (u32 i = egdNovice; i < egdCount; ++i)
    {
        strconcat(temp, "hit_probability_", get_token_name(difficulty_type_token, static_cast<int>(i)));
        m_hit_probability[i] = READ_IF_EXISTS(pSettings, r_float, section, temp, 1.f);
    }

    // Added by Axel, to enable optional condition use on any item
    m_flags.set(FUsingCondition, READ_IF_EXISTS(pSettings, r_bool, section, "use_condition", true));
}
void CWeapon::LoadScope(const shared_str& section)
{
    if (ShadowOfChernobylMode) // XXX: temporary check for SOC mode, to be removed
        return;
    pWpnScopeXml.Init();
    R_ASSERT(m_UIScope);
    CUIXmlInit::InitWindow(*pWpnScopeXml, section.c_str(), 0, m_UIScope);
}

void CWeapon::LoadFireParams(LPCSTR section)
{
    cam_recoil.Dispersion = deg2rad(pSettings->r_float(section, "cam_dispersion"));
    cam_recoil.DispersionInc = 0.0f;

    if (pSettings->line_exist(section, "cam_dispersion_inc"))
    {
        cam_recoil.DispersionInc = deg2rad(pSettings->r_float(section, "cam_dispersion_inc"));
    }

    zoom_cam_recoil.Dispersion = cam_recoil.Dispersion;
    zoom_cam_recoil.DispersionInc = cam_recoil.DispersionInc;

    if (pSettings->line_exist(section, "zoom_cam_dispersion"))
    {
        zoom_cam_recoil.Dispersion = deg2rad(pSettings->r_float(section, "zoom_cam_dispersion"));
    }
    if (pSettings->line_exist(section, "zoom_cam_dispersion_inc"))
    {
        zoom_cam_recoil.DispersionInc = deg2rad(pSettings->r_float(section, "zoom_cam_dispersion_inc"));
    }

    CShootingObject::LoadFireParams(section);
};

void CWeapon::LoadModParams(LPCSTR section)
{
    // Modifier for HUD FOV from the hip
    m_hud_fov_add_mod = READ_IF_EXISTS(pSettings, r_float, section, "hud_fov_addition_modifier", 0.f);

    if (pSettings->line_exist(section, "weapon_hud"))
    {
        m_weapon_hud_config = pSettings->r_float(section, "weapon_hud");
        clamp(m_weapon_hud_config, kWeaponHudFovMin, kWeaponHudFovMax);
        m_weapon_hud_config_valid = true;
    }
    else
    {
        m_weapon_hud_config = 0.f;
        m_weapon_hud_config_valid = false;
    }
    m_weapon_hud_adjust_smoothed = GetWeaponHudBase();

    // Parameters for changing the HUD FOV when the player is standing close to the wall
    m_nearwall_dist_min = READ_IF_EXISTS(pSettings, r_float, section, "nearwall_dist_min", 0.5f);
    m_nearwall_dist_max = READ_IF_EXISTS(pSettings, r_float, section, "nearwall_dist_max", 1.f);
    m_nearwall_target_hud_fov = READ_IF_EXISTS(pSettings, r_float, section, "nearwall_target_hud_fov", 0.27f);
    m_nearwall_speed_mod = READ_IF_EXISTS(pSettings, r_float, section, "nearwall_speed_mod", 10.f);

    // A27: HUD pose near a wall - the barrel is raised (the common preset of OGSR, from SWM 3.0; tune per weapon) - and
    // a lowered weapon on sprint for weapons that have no anm_idle_sprint. Values: HUD space, metres / radians
    // The default preset is the rifle one of OGSR: off by default for the knife and the binoculars, other kinds tune
    // nearwall_target_hud_offset / _rotate in their sections
    const bool nearwall_pose_default = !smart_cast<CWeaponKnife*>(this) && !smart_cast<CWeaponBinoculars*>(this);
    m_nearwall_pose_on = READ_IF_EXISTS(pSettings, r_bool, section, "nearwall_pose_on", nearwall_pose_default);
    m_nearwall_target_hud_offset = READ_IF_EXISTS(
        pSettings, r_fvector3, section, "nearwall_target_hud_offset", Fvector().set(-0.0615f, -0.4380f, 0.1235f));
    m_nearwall_target_hud_rotate = READ_IF_EXISTS(
        pSettings, r_fvector3, section, "nearwall_target_hud_rotate", Fvector().set(-0.9219f, -0.0972f, 0.2525f));
    m_nearwall_pose_time = READ_IF_EXISTS(pSettings, r_float, section, "nearwall_hud_offset_speed", 0.1f);
    m_sprint_lower_hud_offset = READ_IF_EXISTS(
        pSettings, r_fvector3, section, "sprint_lower_hud_offset_pos", Fvector().set(0.02f, -0.04f, 0.f));
    m_sprint_lower_hud_rotate = READ_IF_EXISTS(
        pSettings, r_fvector3, section, "sprint_lower_hud_offset_rot", Fvector().set(0.35f, 0.1f, 0.15f));
    m_sprint_lower_time = READ_IF_EXISTS(pSettings, r_float, section, "sprint_lower_time", 0.2f);

    // Настройки стрейфа (боковая ходьба)
    const Fvector vZero = { 0.f, 0.f, 0.f };
    Fvector vDefStrafeValue;
    vDefStrafeValue.set(vZero);

    //--> Смещение в стрейфе
    m_strafe_offset[0][0] = READ_IF_EXISTS(pSettings, r_fvector3, section, "strafe_hud_offset_pos", vDefStrafeValue);
    m_strafe_offset[1][0] = READ_IF_EXISTS(pSettings, r_fvector3, section, "strafe_hud_offset_rot", vDefStrafeValue);

    //--> Поворот в стрейфе
    m_strafe_offset[0][1] = READ_IF_EXISTS(pSettings, r_fvector3, section, "strafe_aim_hud_offset_pos", vDefStrafeValue);
    m_strafe_offset[1][1] = READ_IF_EXISTS(pSettings, r_fvector3, section, "strafe_aim_hud_offset_rot", vDefStrafeValue);

    // Параметры стрейфа
    bool  bStrafeEnabled = READ_IF_EXISTS(pSettings, r_bool, section, "strafe_enabled", false);
    bool  bStrafeEnabled_aim = READ_IF_EXISTS(pSettings, r_bool, section, "strafe_aim_enabled", false);
    float fFullStrafeTime = READ_IF_EXISTS(pSettings, r_float, section, "strafe_transition_time", 0.01f);
    float fFullStrafeTime_aim = READ_IF_EXISTS(pSettings, r_float, section, "strafe_aim_transition_time", 0.01f);
    float fStrafeCamLFactor = READ_IF_EXISTS(pSettings, r_float, section, "strafe_cam_limit_factor", 0.5f);
    float fStrafeCamLFactor_aim = READ_IF_EXISTS(pSettings, r_float, section, "strafe_cam_limit_aim_factor", 1.0f);
    float fStrafeMinAngle = READ_IF_EXISTS(pSettings, r_float, section, "strafe_cam_min_angle", 0.0f);
    float fStrafeMinAngle_aim = READ_IF_EXISTS(pSettings, r_float, section, "strafe_cam_aim_min_angle", 7.0f);

    //--> (Data 1)
    m_strafe_offset[2][0].set((bStrafeEnabled ? 1.0f : 0.0f), fFullStrafeTime, 0.0f);         // normal
    m_strafe_offset[2][1].set((bStrafeEnabled_aim ? 1.0f : 0.0f), fFullStrafeTime_aim, 0.0f); // aim-GL

    //--> (Data 2)
    m_strafe_offset[3][0].set(fStrafeCamLFactor, fStrafeMinAngle, 0.0f); // normal
    m_strafe_offset[3][1].set(fStrafeCamLFactor_aim, fStrafeMinAngle_aim, 0.0f); // aim-GL
}

bool CWeapon::bLoadAltScopesParams(LPCSTR section)
{
    if (!pSettings->line_exist(section, "scopes"))
        return false;

    pcstr scopes = pSettings->r_string(section, "scopes");
    if (!scopes || !xr_strcmp(scopes, "none"))
        return false;

    if (m_eScopeStatus == ALife::eAddonAttachable && m_scopes.size() == 0)
    {
        for (int i = 0, count = _GetItemCount(scopes); i < count; ++i)
        {
            string128 scope_section;
            _GetItem(scopes, i, scope_section);
            m_scopes.push_back(scope_section);
            if (pSettings->line_exist(section, "scope_name"))
            {
                pcstr cfg_scope_name = pSettings->r_string(section, "scope_name");
                if (cfg_scope_name && xr_strcmp(cfg_scope_name, scope_section) == 0)
                {
                    m_cur_scope = u8(i);
                    m_flagsAddOnState |= CSE_ALifeItemWeapon::eWeaponAddonScope;
                    b_forceIconUpdate = true;
                    UpdateAddonsOffset();
                }
            }
        }
    }

    LoadCurrentScopeParams(section);

    return true;
}
bool CWeapon::bLoadzCollimatorScopesParams(LPCSTR section)
{
    if (!bUseAttachmentSystem)
        return false;

    if (m_eScopeStatus == ALife::eAddonAttachable && m_addons.size() == 0)
    {
        for (const auto& name : Dbg.GetSections(ESectionTypeName::scopes))
        {
            if (pSettings->line_exist(name, "slot_type"))
            {
                EWeaponAddonSlotType slot_type = (EWeaponAddonSlotType)pSettings->r_u16(name, "slot_type");
                if (slot_type == m_addon_slot_type)
                    m_addons.push_back(name);
            }
        }
    }

    return true;
}

void CWeapon::LoadOriginalScopesParams(LPCSTR section)
{
    if (pSettings->line_exist(section, "scopes_sect"))
    {
        LPCSTR str = pSettings->r_string(section, "scopes_sect");
        for (int i = 0, count = _GetItemCount(str); i < count; ++i)
        {
            string128 scope_section;
            _GetItem(str, i, scope_section);
            m_scopes.push_back(scope_section);
        }
    }
    else
    {
        m_scopes.push_back(section);
    }

    LoadCurrentScopeParams(section);
}

void CWeapon::LoadCurrentScopeParams(LPCSTR section)
{
    shared_str scope_tex_name = "none";
    shared_str scope_name = section;
    bScopeIsHasTexture = false;

    if(bUseAttachmentSystem)
    {
        auto addon = GetAddonMainScope();
        if (addon.second && addon.second->addon_type.size() &&
            xr_strcmp(addon.second->addon_type.c_str(), "silencer") != 0 &&
            xr_strcmp(addon.second->addon_type.c_str(), "attachment") != 0)
            scope_name = addon.second->addon_item_name;
    }
    else if (IsScopeAttached())
        scope_name = GetScopeName();

    if (pSettings->line_exist(scope_name, "scope_texture"))
    {
        pcstr cfg_scope_tex = pSettings->r_string(scope_name.c_str(), "scope_texture");
        if (cfg_scope_tex && xr_strcmp(cfg_scope_tex, "none") != 0)
        {
            scope_tex_name = cfg_scope_tex;
            bScopeIsHasTexture = true;
        }
    }

    if(bUseAttachmentSystem)
        Load3DScopeParams(scope_name.c_str());
    else
        Load3DScopeParams(section);

    m_zoom_params.m_fScopeZoomFactor = pSettings->read_if_exists<float>(scope_name.c_str(), "scope_zoom_factor", 83.3f);
    m_zoom_params.m_fSecondScopeZoomFactor = pSettings->read_if_exists<float>(scope_name.c_str(), "scope_zoom_factor_alt", 73.0f);

    if (bScopeIsHasTexture || bIsSecondVPZoomPresent())
    {
        if (bIsSecondVPZoomPresent())
            bNVsecondVPavaible = !!pSettings->line_exist(scope_name.c_str(), "scope_nightvision");

        if (!m_zoom_params.m_sUseZoomPostprocess.size() || bUseAttachmentSystem)
        {
            if(bUseAttachmentSystem)
            {
                m_zoom_params.m_sUseZoomPostprocess = READ_IF_EXISTS(pSettings, r_string, scope_name.c_str(), "scope_nightvision", 0);
                m_zoom_params.m_bUseDynamicZoom = READ_IF_EXISTS(pSettings, r_bool, scope_name.c_str(), "scope_dynamic_zoom", FALSE);
            }
            else
            {
                m_zoom_params.m_sUseZoomPostprocess = READ_IF_EXISTS(pSettings, r_string, section, "scope_nightvision", 0);
                m_zoom_params.m_bUseDynamicZoom = READ_IF_EXISTS(pSettings, r_bool, section, "scope_dynamic_zoom", FALSE);
            }
        }


        if (m_zoom_params.m_bUseDynamicZoom)
        {
            if(bUseAttachmentSystem)
            {
                m_fZoomStepCount = READ_IF_EXISTS(pSettings, r_u8, scope_name.c_str(), "scope_zoom_steps", 3.0f);
                m_fZoomMinKoeff = READ_IF_EXISTS(pSettings, r_u8, scope_name.c_str(), "min_zoom_k", 0.3f);
            }
            else
            {
                m_fZoomStepCount = READ_IF_EXISTS(pSettings, r_u8, section, "scope_zoom_steps", 3.0f);
                m_fZoomMinKoeff = READ_IF_EXISTS(pSettings, r_u8, section, "min_zoom_k", 0.3f);
            }
        }

        if (!m_zoom_params.m_sUseBinocularVision.size() || bUseAttachmentSystem)
        {
            if(bUseAttachmentSystem)
                m_zoom_params.m_sUseBinocularVision = READ_IF_EXISTS(pSettings, r_string, scope_name.c_str(), "scope_alive_detector", 0);
            else
                m_zoom_params.m_sUseBinocularVision = READ_IF_EXISTS(pSettings, r_string, section, "scope_alive_detector", 0);
        }
    }
    else
    {
        bNVsecondVPavaible = false;
        bNVsecondVPstatus = false;
    }

    if(bUseAttachmentSystem)
        m_fScopeInertionFactor = READ_IF_EXISTS(pSettings, r_float, scope_name.c_str(), "scope_inertion_factor", m_fControlInertionFactor);
    else
        m_fScopeInertionFactor = READ_IF_EXISTS(pSettings, r_float, section, "scope_inertion_factor", m_fControlInertionFactor);

    m_fRTZoomFactor = m_zoom_params.m_fScopeZoomFactor;

    if (m_UIScope)
        xr_delete(m_UIScope);

    if (bScopeIsHasTexture)
    {
        m_UIScope = xr_new<CUIWindow>("Scope UI");
        LoadScope(scope_tex_name);
        CUIXmlInit::InitWindow(*pWpnScopeXml, scope_tex_name.c_str(), 0, m_UIScope);
    }
}

void CWeapon::Load3DScopeParams(LPCSTR section)
{
    m_zoom_params.m_fSecondVPFovFactor = READ_IF_EXISTS(pSettings, r_float, section, "3d_fov", 0.0f);
    m_zoom_params.m_f3dZoomFactor	   = READ_IF_EXISTS(pSettings, r_float, section, "3d_zoom_factor", 100.0f);
    // Фокальная плоскость сетки: SFP — экранный размер сетки не зависит от кратности,
    // FFP (по умолчанию) — сетка растёт вместе с увеличением. Уходит в шейдер линзы через hud_params_2.w.
    m_bScopeReticleSFP = READ_IF_EXISTS(pSettings, r_bool, section, "scope_reticle_sfp", FALSE);

    if (fis_zero(m_fSecondRTZoomFactor))
        m_fSecondRTZoomFactor = m_zoom_params.m_f3dZoomFactor;
    // Нижняя граница зума прицела (из этой же секции; m_fScopeZoomFactor в структуре выставится позже в LoadCurrentScopeParams)
    float scope_zoom = pSettings->read_if_exists<float>(section, "scope_zoom_factor", 83.3f);
    m_fSecondRTZoomFactor = _max(m_fSecondRTZoomFactor, scope_zoom);
}

bool CWeapon::net_Spawn(CSE_Abstract* DC)
{
    const bool bResult = inherited::net_Spawn(DC);
    // Spawn stage 0 (plans/spawn_optimization/SPEC.md): own part of the class net_Spawn
    PERF_STEP("cls_spawn/weapon", spawn_cls_weapon);
    CSE_Abstract* e = (CSE_Abstract*)(DC);
    CSE_ALifeItemWeapon* E = smart_cast<CSE_ALifeItemWeapon*>(e);

    iAmmoElapsed = E->a_elapsed;

    if (iAmmoElapsed == (u16)-1)
        iAmmoElapsed = 0;

    m_flagsAddOnState = E->m_addon_flags.get();
    m_ammoType = E->ammo_type;
    // A save made with an addon that is gone (a DLTX patch of the base weapon: >ammo_class, scopes): the indexes of
    // the save may point past the lists of the config of now - the first ammo type, the scope goes (decision 6 of
    // 00-roadmap.md 5a skips an unknown section, an item of the base stays)
    if (m_ammoType >= m_ammoTypes.size() && !m_ammoTypes.empty())
    {
        Msg("~ [save] %s [%s] (id %u): its ammo type %u is not in ammo_class of now (%u types) - dropped, the first "
            "one is loaded", cName().c_str(), m_section_id.c_str(), ID(), u32(m_ammoType), u32(m_ammoTypes.size()));
        m_ammoType = 0;
        E->ammo_type = 0;
    }
    if (E->cur_scope != 0 && E->cur_scope >= m_scopes.size())
    {
        Msg("~ [save] %s [%s] (id %u): its scope %u is not in scopes of now (%u) - dropped", cName().c_str(),
            m_section_id.c_str(), ID(), u32(E->cur_scope), u32(m_scopes.size()));
        E->cur_scope = 0;
        m_cur_scope = 0; // load() has reset it already
        m_flagsAddOnState &= ~CSE_ALifeItemWeapon::eWeaponAddonScope;
        E->m_addon_flags.set(CSE_ALifeItemWeapon::eWeaponAddonScope, false);
    }
    if (pSettings->line_exist(m_section_id.c_str(), "scope_zoom_factor"))
        m_zoom_params.m_fScopeZoomFactor = pSettings->r_float(m_section_id.c_str(), "scope_zoom_factor");

    m_fRTZoomFactor = m_zoom_params.m_fScopeZoomFactor;
    SetState(E->wpn_state);
    SetNextState(E->wpn_state);

    {
        PERF_STEP("cls_spawn/weapon_addons", spawn_cls_weapon_addons);
        SpawnDefaultAddons();
    }

    if (!m_ammoTypes.empty())
    {
        if (m_ammoType >= m_ammoTypes.size())
            m_ammoType = 0;
        m_DefaultCartridge.Load(m_ammoTypes[m_ammoType].c_str(), m_ammoType);
        if (iAmmoElapsed)
        {
            m_fCurrentCartirdgeDisp = m_DefaultCartridge.param_s.kDisp;
            for (int i = 0; i < iAmmoElapsed; ++i)
                m_magazine.push_back(m_DefaultCartridge);
        }
    }
    else
    {
        m_ammoType = 0;
        iAmmoElapsed = 0;
        m_magazine.clear();
    }

    UpdateAltScope();
    UpdateAddonsVisibility();
    InitAddons();

    // SpawnDefaultAddons() ставит m_defer_inv_icon_invalidate_after_reload, но CWeapon::reload() к этому моменту
    // уже отработал при спавне объекта — инвалидация в конце reload не выполняется. Сбрасываем флаг здесь,
    // когда IKinematics аддонов уже созданы (addAddon в SpawnDefaultAddons).
    if (m_defer_inv_icon_invalidate_after_reload)
    {
        m_defer_inv_icon_invalidate_after_reload = false;
        InvalidateDynamicInventoryIcons();
    }
    // use_attachment_system: мировая модель из m_addon_items + при необходимости флаги прицел/ПГ/глушитель с сервера.
    // Без инвалидации общий RT по секции мог остаться от «голого» ствола.
    else if (weapon_inv_icon::IsEnabledForSection(m_section_id.c_str()) && bUseAttachmentSystem)
    {
        const u32 kSpawnAddonMask = CSE_ALifeItemWeapon::eWeaponAddonScope | CSE_ALifeItemWeapon::eWeaponAddonSilencer |
            CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher;
        if (!m_addon_items.empty() || (m_flagsAddOnState & kSpawnAddonMask) != 0)
            InvalidateDynamicInventoryIcons();
    }

    m_dwWeaponIndependencyTime = 0;

    VERIFY((u32)iAmmoElapsed == m_magazine.size());
    m_bAmmoWasSpawned = false;

    if (m_bLightShotEnabled)
        Light_Create();

    return bResult;
}

void CWeapon::net_Destroy()
{
    inherited::net_Destroy();

    //удалить объекты партиклов
    StopFlameParticles();
    StopFlameParticles2();
    StopLight();
    Light_Destroy();

    while (m_magazine.size())
        m_magazine.pop_back();
}

BOOL CWeapon::IsUpdating()
{
    bool bIsActiveItem = m_pInventory && m_pInventory->ActiveItem() == this;
    return bIsActiveItem || bWorking; // || IsPending() || getVisible();
}

void CWeapon::net_Export(NET_Packet& P)
{
    inherited::net_Export(P);

    P.w_float_q8(GetCondition(), 0.0f, 1.0f);

    u8 need_upd = IsUpdating() ? 1 : 0;
    P.w_u8(need_upd);
    P.w_u16(u16(iAmmoElapsed));
    P.w_u8(m_flagsAddOnState);
    P.w_u8(m_ammoType);
    P.w_u8((u8)GetState());
    P.w_u8((u8)IsZoomed());
    P.w_u8((u8)m_cur_scope);
}

void CWeapon::net_Import(NET_Packet& P)
{
    inherited::net_Import(P);

    float _cond;
    P.r_float_q8(_cond, 0.0f, 1.0f);
    SetCondition(_cond);

    u8 flags = 0;
    P.r_u8(flags);

    u16 ammo_elapsed = 0;
    P.r_u16(ammo_elapsed);

    u8 NewAddonState;
    P.r_u8(NewAddonState);

    const bool addons_changed = m_flagsAddOnState != NewAddonState;
    m_flagsAddOnState = NewAddonState;
    UpdateAddonsVisibility();
    if (addons_changed)
        InvalidateDynamicInventoryIcons();

    u8 ammoType, wstate;
    P.r_u8(ammoType);
    P.r_u8(wstate);

    u8 Zoom;
    P.r_u8(Zoom);

    u8 scope;
    P.r_u8(scope);

    m_cur_scope = scope;

    if (H_Parent() && H_Parent()->Remote())
    {
        if (Zoom)
            OnZoomIn();
        else
            OnZoomOut();
    };
    switch (wstate)
    {
    case eFire:
    case eFire2:
    case eSwitch:
    case eReload: {
    }
    break;
    default:
    {
        if (ammoType >= m_ammoTypes.size())
            Msg("!! Weapon [%d], State - [%d]", ID(), wstate);
        else
        {
            m_ammoType = ammoType;
            SetAmmoElapsed((ammo_elapsed));
        }
    }
    break;
    }

    VERIFY((u32)iAmmoElapsed == m_magazine.size());
}

void CWeapon::save(NET_Packet& output_packet)
{
    inherited::save(output_packet);

    output_packet.w_u16(iAmmoElapsed);
    output_packet.w_u8(m_cur_scope);
    output_packet.w_u8(m_flagsAddOnState);
    output_packet.w_u8(m_ammoType);
    output_packet.w_u8(m_zoom_params.m_bIsZoomModeNow ? 1 : 0);
    output_packet.w_u8(m_zoom_params.m_bIsZoomSecondModeNow ? 1 : 0);
    output_packet.w_u8(m_bRememberActorNVisnStatus ? 1 : 0);
    output_packet.w_u8(bNVsecondVPstatus ? 1 : 0);
    output_packet.w_float(m_fSecondRTZoomFactor);
    output_packet.w_stringZ(m_section_id);
    output_packet.w_u8(default_addons_was_loaded ? 1 : 0);
    output_packet.w_u32(m_addon_id);
    output_packet.w_u16(m_addon_items.size());

    for (auto [addon_id, addon]: m_addon_items)
    {
        output_packet.w_stringZ(addon->addon_item_name);
        output_packet.w_stringZ(addon->addon_type);
        output_packet.w_stringZ(addon->slot);
        output_packet.w_u8((u8)addon->ort);
        output_packet.w_u32(addon_id);
        output_packet.w_u32(addon->parent_id);
        output_packet.w_u8(addon->has_scope_texture ? 1 : 0);
        output_packet.w_u16(addon->provided_slot_type);
        output_packet.w_u8(addon->ort != 0 ? 1 : 0);
        output_packet.w_u8(addon->scope_dynamic_zoom != 0 ? 1 : 0);
        output_packet.w_u8(addon->has_mag_size != 0 ? 1 : 0);
        output_packet.w_u8(addon->was_inited_in_default_slots != 0 ? 1 : 0);
    }
}

// A save can outlive the configs: the addon section, its slot or its parent may be gone.
// addAddon() dereferences all of them, so such an addon (and its children, whose parent is then missing) is dropped.
bool CWeapon::CanRestoreSavedAddon(const AddAddonData& data) const
{
    pcstr reason = nullptr;
    if (!data.item_section_id.size() || !pSettings->section_exist(data.item_section_id.c_str()))
        reason = "addon section does not exist";
    else if (data.parent_id == 0)
    {
        auto slot_it = m_addon_slots.find(data.slot_name);
        if (slot_it == m_addon_slots.end() || !slot_it->second)
            reason = "weapon has no such slot";
    }
    else
    {
        auto parent_it = m_addon_items.find(data.parent_id);
        if (parent_it == m_addon_items.end() || !parent_it->second)
            reason = "parent addon was not restored";
        else if (parent_it->second->addon_slots.find(data.slot_name) == parent_it->second->addon_slots.end())
            reason = "parent addon has no such slot";
    }

    if (!reason)
        return true;

    Msg("! [AttachmentSystem] [%s]: saved addon [%s] in slot [%s] is dropped: %s",
        m_section_id.c_str(), data.item_section_id.c_str(), data.slot_name.c_str(), reason);
    return false;
}

void CWeapon::load(IReader& input_packet)
{
    inherited::load(input_packet);
    iAmmoElapsed = input_packet.r_u16();
    m_cur_scope = input_packet.r_u8();
    m_flagsAddOnState = input_packet.r_u8();
    // A scope of an addon that is gone (the save of the scopes of then): net_Spawn logs it and drops the scope flag,
    // here only the index for UpdateAddonsVisibility (m_scopes[m_cur_scope])
    if (m_cur_scope >= m_scopes.size())
        m_cur_scope = 0;
    UpdateAddonsVisibility();
    m_ammoType = input_packet.r_u8();
    if (m_ammoType >= m_ammoTypes.size())
        m_ammoType = 0;
    if (m_ammoTypes.empty())
    {
        iAmmoElapsed = 0;
        m_magazine.clear();
    }
    m_zoom_params.m_bIsZoomModeNow = input_packet.r_u8() == 1 ? true : false;
    m_zoom_params.m_bIsZoomSecondModeNow = input_packet.r_u8() == 1 ? true : false;

    if (m_zoom_params.m_bIsZoomModeNow)
        OnZoomIn();
    else
        OnZoomOut();
    if (m_zoom_params.m_bIsZoomSecondModeNow)
        OnZoomSecondIn();
    else
        OnZoomOut();

    m_bRememberActorNVisnStatus = input_packet.r_u8() == 1 ? true : false;
    bNVsecondVPstatus = input_packet.r_u8() == 1 ? true : false;
    m_fSecondRTZoomFactor = input_packet.r_float();
    input_packet.r_stringZ(m_section_id);
    
    default_addons_was_loaded = input_packet.r_u8() == 1 ? true : false;
    m_addon_id = input_packet.r_u32();
    u16 const addonCount = input_packet.r_u16();

    for (int i = 0; i < addonCount; i++)
    {
        AddAddonData data;

        input_packet.r_stringZ(data.item_section_id);
        input_packet.r_stringZ(data.addon_type);
        input_packet.r_stringZ(data.slot_name);
        data.ort = (CInventoryItem::EIIAddonOrt)input_packet.r_u8();
        data.addon_id = input_packet.r_u32();
        data.parent_id = input_packet.r_u32();
        data.has_scope_texture = input_packet.r_u8() == 1 ? true : false;
        data.provided_slot_type = (EWeaponAddonSlotType)input_packet.r_u16();
        data.has_ort = input_packet.r_u8() == 1 ? true : false;
        data.scope_dynamic_zoom = input_packet.r_u8() == 1 ? true : false;
        data.has_mag_size = input_packet.r_u8() == 1 ? true : false;
        data.was_inited_in_default_slots = input_packet.r_u8() == 1 ? true : false;

        if (!CanRestoreSavedAddon(data))
            continue;

        addAddon(data);
    }

    reload(m_section_id.c_str());

    if (iAmmoElapsed == (u16)-1)
        iAmmoElapsed = 0;       
}

void CWeapon::OnEvent(NET_Packet& P, u16 type)
{
    switch (type)
    {
    case GE_ADDON_CHANGE:
    {
        P.r_u8(m_flagsAddOnState);
        InitAddons();
        UpdateAddonsVisibility();
        m_defer_inv_icon_invalidate_after_reload = true;
        reload(m_section_id.c_str());
    }
    break;

    case GE_WPN_STATE_CHANGE:
    {
        u8 state;
        P.r_u8(state);
        P.r_u8(m_sub_state);
        //          u8 NewAmmoType =
        P.r_u8();
        u8 AmmoElapsed = P.r_u8();
        u8 NextAmmo = P.r_u8();
        if (NextAmmo == undefined_ammo_type || NextAmmo >= m_ammoTypes.size())
            m_set_next_ammoType_on_reload = undefined_ammo_type;
        else
            m_set_next_ammoType_on_reload = NextAmmo;

        if (OnClient())
            SetAmmoElapsed(int(AmmoElapsed));
        OnStateSwitch(u32(state), GetState());
    }
    break;
    default: { inherited::OnEvent(P, type);
    }
    break;
    }
};

void CWeapon::shedule_Update(u32 dT)
{
    // Queue shrink
    //  u32 dwTimeCL        = Level().timeServer()-NET_Latency;
    //  while ((NET.size()>2) && (NET[1].dwTimeStamp<dwTimeCL)) NET.pop_front();

    // Inherited
    inherited::shedule_Update(dT);
}

void CWeapon::OnH_B_Independent(bool just_before_destroy)
{
    RemoveShotEffector();

    inherited::OnH_B_Independent(just_before_destroy);

    m_input_buffered = false; // A27: a dropped weapon replays nothing
    FireEnd();
    SetPending(FALSE);
    SwitchState(eHidden);

    m_strapped_mode = false;
    m_zoom_params.m_bIsZoomModeNow = false;
    m_zoom_params.m_bIsZoomSecondModeNow = false;
    UpdateXForm();
    const float whBase = GetWeaponHudBase();
    m_nearwall_last_hud_fov = whBase;
    m_weapon_hud_adjust_smoothed = whBase;
}

void CWeapon::OnH_A_Independent()
{
    m_dwWeaponIndependencyTime = Level().timeServer();
    m_fLR_MovingFactor = 0.f;
    m_fLR_CameraFactor = 0.f;
    m_fLR_InertiaFactor = 0.f;
    m_fUD_InertiaFactor = 0.f;
    inherited::OnH_A_Independent();
    Light_Destroy();
    UpdateAddonsVisibility();
};

void CWeapon::OnH_A_Chield()
{
    inherited::OnH_A_Chield();
    UpdateAddonsVisibility();
};

void CWeapon::OnActiveItem()
{
    //. from Activate
    UpdateAddonsVisibility();
    m_BriefInfo_CalcFrame = 0;

    //. Show
    SwitchState(eShowing);
    //-

    inherited::OnActiveItem();
    {
        const float whBase = GetWeaponHudBase();
        m_nearwall_last_hud_fov = whBase;
        m_weapon_hud_adjust_smoothed = whBase;
        // A27: a weapon put away at a wall or on sprint comes back in the normal pose
        m_nearwall_pose_k = 0.f;
        m_sprint_lower_k = 0.f;
    }
    //если мы занружаемся и оружие было в руках
    //. SetState                    (eIdle);
    //. SetNextState                (eIdle);
}

void CWeapon::OnHiddenItem()
{
    m_BriefInfo_CalcFrame = 0;
    m_input_buffered = false; // A27: the press must not come back with the next draw

    if (IsGameTypeSingle())
        SwitchState(eHiding);
    else
        SwitchState(eHidden);

    OnZoomOut();
    inherited::OnHiddenItem();

    m_set_next_ammoType_on_reload = undefined_ammo_type;
}

void CWeapon::SendHiddenItem()
{
    if (!CHudItem::object().getDestroy() && m_pInventory)
    {
        // !!! Just single entry for given state !!!
        NET_Packet P;
        CHudItem::object().u_EventGen(P, GE_WPN_STATE_CHANGE, CHudItem::object().ID());
        P.w_u8(u8(eHiding));
        P.w_u8(u8(m_sub_state));
        P.w_u8(m_ammoType);
        P.w_u8(u8(iAmmoElapsed & 0xff));
        P.w_u8(m_set_next_ammoType_on_reload);
        CHudItem::object().u_EventSend(P, net_flags(TRUE, TRUE, FALSE, TRUE));
        SetPending(TRUE);
    }
}

void CWeapon::OnH_B_Chield()
{
    m_dwWeaponIndependencyTime = 0;
    inherited::OnH_B_Chield();

    OnZoomOut();
    m_set_next_ammoType_on_reload = undefined_ammo_type;
    {
        const float whBase = GetWeaponHudBase();
        m_nearwall_last_hud_fov = whBase;
        m_weapon_hud_adjust_smoothed = whBase;
    }
}

bool CWeapon::AllowBore() { return true; }
// What the UpdateCL chain of a weapon does for a hidden one in a slot of an NPC, and why each of them can wait:
//  CPhysicItem - only without a parent; CInventoryItem, make_Interpolation - multiplayer only;
//  CHudItem - the motion marks and the end callback of a running motion (checked: none runs);
//  CWeapon - HUD addons, laser dots, zoom vision, night vision: the actor's weapon only; the shot light and the
//      flame particles: checked to be off;
//  CWeaponMagazined - in eHidden the state switch does nothing; UpdateSounds moves the show / hide / reload sounds
//      to the fire point, which recomputes the bones of the owner (UpdateXForm) - checked: none of them plays.
// The XFORM of the weapon is not refreshed meanwhile; the drop (OnH_B_Independent) and the activation of the
// physics shell call UpdateXForm themselves, and the first UpdateCL after the hidden state ends refreshes it.
//
// The UpdateCL LOD (stage 3 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md) and the dead owner skip
// (W1 of plans/optimization_mt/28-updatecl-main.md) rest on the same reasoning for an idle (or hidden) weapon whose
// shot timer is at 0: the owner stalker skipped its UpdateCL this frame by the distance LOD (CAI_Stalker::
// TrySkipUpdateCLLod; a child is updated after its parent), or the owner is dead (until the corpse drops the weapon or
// is removed). An idle weapon in its hands only runs down the shot timer (0 here), moves its sounds to the fire point
// (none of them plays) and refreshes its XFORM through the bones of the owner - and the render does that one itself
// (CWeapon::renderable_Render -> UpdateXForm, or CHudItem::render_prepare before the render), so the weapon on screen
// stays in the hands. The owner never skips in a fight or while the weapon fires, switches or reloads, so neither does
// the weapon; a shot at the death keeps the full UpdateCL (eFire, then the shot timer running down) and
// weapon/ucl/dead_owner counts the dead owner skips
//
// A1 of plans/world_simulation/28-s6c-weapon-fast.md: the three skips are one predicate now - one game type test per
// frame, one parent lookup, one NpcUpdateCLNothingInFlight and one UpdateCLSkippedChild per weapon and frame instead
// of up to three of each. The conditions, the priority (hidden > owner LOD > dead owner) and the bookkeeping of each
// skip are the ones of the three separate checks
u32 CWeapon::NpcSkipReasons()
{
    const u32 state = GetState();
    const u32 next = GetNextState();
    // hidden: the state test of the hidden skip. The shot timer is not asked - it does not run down while hidden
    const bool hidden = state == eHidden && next == eHidden;
    if (hidden && fShotTimeCounter > 0.f && npc_combat_stats::enabled())
        npc_combat_stats::sample(npc_combat_stats::Event::HiddenCooldown);
    // idle: the state test of the owner LOD and dead owner skips - in eIdle the shot timer runs down, and a shot in
    // flight or a queued one keeps the weapon on its full UpdateCL
    const bool idle = (state == eIdle || state == eHidden) && next == state && fShotTimeCounter <= 0.f;
    if (!hidden && !idle)
        return 0;

    // A4: the game type does not change inside a frame - one test per frame for all weapons
    static u32 single_frame = 0;
    static bool single = false;
    if (single_frame != Device.dwFrame)
    {
        single_frame = Device.dwFrame;
        single = IsGameTypeSingle();
    }

    IGameObject* parent = Parent;
    // not in the actor's hands: the parent test of the hidden and dead owner skips, ParentIsActor() included (the
    // parent is the actor exactly when its cast_actor() answers). The owner LOD skip does not ask it: the object of
    // the actor is never LOD-skipped
    const bool npc = parent && parent != Level().CurrentEntity() && parent != Level().CurrentViewEntity() &&
        !parent->cast_actor();

    u32 reasons = 0;
    if (hidden && single && npc)
        reasons |= skip_hidden;
    if (idle)
    {
        if (const CGameObject* owner = smart_cast<CGameObject*>(parent)) // a static downcast, the null check is all
        {
            if (owner->ucl_lod_skipped_this_frame())
                reasons |= skip_owner_lod;
        }
        if (single && npc)
        {
            const CEntityAlive* owner = parent->cast_entity_alive();
            if (owner && !owner->g_Alive())
                reasons |= skip_dead_owner;
        }
    }
    if (!reasons || !NpcUpdateCLNothingInFlight())
        return 0;
    return reasons;
}

bool CWeapon::TrySkipNpcUpdateCL()
{
    static const bool buffered = strstr(Core.Params, "-job_equipment") != nullptr;
    // the skips the buffered command leaves open (-job_equipment only)
    u32 allowed = skip_hidden | skip_owner_lod | skip_dead_owner;
    if (buffered)
    {
        world_commands::WeaponUpdate command;
        if (world_commands::StalkerUpdateJob::takeWeapon(*this, command))
        {
            // Sounds, particles, parent LOD and callbacks remain live until application.
            if (command == world_commands::WeaponUpdate::Full)
                return false;
            if (command != world_commands::WeaponUpdate::Hidden)
                allowed = skip_owner_lod | skip_dead_owner;
        }
    }
    const u32 reasons = NpcSkipReasons() & allowed;
    if (!reasons)
        return false;
    if (reasons & skip_hidden)
    {
        if (npc_cpp_profile::enabled())
        {
            npc_cpp_profile::count(ENpcCppProfileStage::WeaponUclNpcHidden);
            npc_cpp_profile::count(ENpcCppProfileStage::WeaponUclNpcHiddenSkipped);
        }
    }
    else if (reasons & skip_owner_lod)
    {
        if (npc_cpp_profile::enabled())
            npc_cpp_profile::count(ENpcCppProfileStage::UclLodWeaponSkip);
    }
    else
        PERF_INC(wpn_ucl_dead_owner);
    // A1: the crow rules by the position of the root of this weapon (its parent - every reason above needs one), not
    // by a second H_Root() walk
    IGameObject* parent = Parent;
    UpdateCLSkippedChild(parent->H_Root());
    return true;
}

// Shared by all three skips of NpcSkipReasons: nothing of the weapon runs on the UpdateCL now - no pending action, no
// motion with an end stop, no shot light or flame particles, no zoom vision or night vision, no laser dot, no show /
// hide / reload sound playing
bool CWeapon::NpcUpdateCLNothingInFlight()
{
    if (IsPending() || m_bStopAtEndAnimIsRunning)
        return false;
    if (light_time > 0 || m_pFlameParticles || m_pFlameParticles2)
        return false;
    // particles attached to the bones of the weapon (CParticlesPlayer, e.g. start_particles from Lua): only the
    // UpdateCL of CPhysicsShellHolder moves them with the weapon and runs down their life time
    if (CParticlesPlayer::IsPlaying())
        return false;
    if (m_zoom_params.m_pVision || m_bRememberActorNVisnStatus)
        return false;
    // A2 of plans/world_simulation/28-s6c-weapon-fast.md: only CWeapon::UpdateLaserDots activates a dot, and it sets
    // m_laser_dots_maybe_active before that (UpdateCLChecked clears the flag once the dots were deactivated out of the
    // actor's hands) - while the flag is clear no addon of this weapon has an active dot and the addon map is left
    // alone
    if (m_laser_dots_maybe_active)
    {
        for (const auto& [addon_id, item] : m_addon_items)
        {
            if (item && item->laser_glow && item->laser_glow->get_active())
                return false;
        }
    }
    // K5: without four xr_stricmp lookups over the whole collection; A3: and without walking the collection while it
    // was not touched since the last "none of these four plays" (the same answer as
    // m_sounds.AnyPlaying({"sndShow", "sndHide", "sndReload", "sndReloadEmpty"}))
    if (!m_sounds_quiet_named || m_sounds_quiet_serial != m_sounds.m_play_serial)
        RefreshSoundsQuiet();
    return m_sounds_quiet_named;
}

// K5 of plans/optimization_mt/26-framemove-game-next.md. Not the actor's: GetHUDmode() is false (it needs a CActor
// parent), LaserDotsAllowed() too, its sounds are never 2D HUD ones. The actor's weapon always takes the old path
bool CWeapon::NpcUclLite()
{
    IGameObject* parent = Parent; // A1: what CGameObject::H_Parent() returns, without the virtual call
    return !parent || !parent->cast_actor();
}

// A3 of plans/world_simulation/28-s6c-weapon-fast.md: the two questions about m_sounds - does anything play
// (AnyPlaying(), NpcSoundsQuiet) and do the four show / hide / reload sounds play (NpcUpdateCLNothingInFlight) - are
// asked for every weapon on every frame, over a collection of 5 to 10 items. A sound starts playing only through
// HUD_SOUND_COLLECTION::PlaySound, which moves the serial of the collection, and a sound that has finished only turns
// "playing" into "not playing": an answer "nothing plays" stays valid until the serial moves. The answers are exactly
// HUD_SOUND_COLLECTION::AnyPlaying() and AnyPlaying({sndShow, sndHide, sndReload, sndReloadEmpty})
void CWeapon::RefreshSoundsQuiet()
{
    m_sounds_quiet_serial = m_sounds.m_play_serial;
    m_sounds_quiet_any = !m_sounds.AnyPlaying();
    m_sounds_quiet_named = m_sounds_quiet_any ||
        !m_sounds.AnyPlaying({"sndShow", "sndHide", "sndReload", "sndReloadEmpty"});
}

bool CWeapon::NpcSoundsQuiet()
{
    if (!NpcUclLite())
        return false;
    if (!m_sounds_quiet_any || m_sounds_quiet_serial != m_sounds.m_play_serial)
        RefreshSoundsQuiet();
    return m_sounds_quiet_any;
}

bool CWeapon::AlwaysTheCrow()
{
    if (inherited::AlwaysTheCrow())
        return true;
    if (!H_Parent())
        return false;

    const u32 state = GetState();
    return state == eFire || state == eFire2 || state == eReload ||
        state == eShowing || state == eHiding ||
        state == eMisfire || state == eUnMisfire || state == eMagEmpty || state == eSwitch ||
        GetNextState() != state || bWorking || (state == eIdle && fShotTimeCounter > 0.f) ||
        m_bStopAtEndAnimIsRunning;
}

void CWeapon::UpdateCL()
{
    bool skip_ucl;
    {
        PERF_SCOPE(wpn_ucl_skip_check); // 26-framemove-game-next.md, metrics 1-A
        skip_ucl = TrySkipNpcUpdateCL();
    }
    if (skip_ucl)
    {
        PERF_INC(wpn_ucl_skipped);
        return;
    }
    UpdateCLChecked();
}

void CWeapon::UpdateCLChecked()
{
    ZoneScopedN("ucl_CWeapon");
    if (m_input_buffered) // A27
        ReplayBufferedInput();
    // -npc_cpp_profile only (stage 0 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md): what the
    // UpdateCL of weapons of NPCs consists of - the one in the hands or hidden ones in the slots
    if (npc_cpp_profile::enabled() && H_Parent() && H_Parent() != Level().CurrentEntity())
        npc_cpp_profile::count(GetState() == eHidden ? ENpcCppProfileStage::WeaponUclNpcHidden :
                                                        ENpcCppProfileStage::WeaponUclNpcActive);
    {
        PERF_SCOPE(wpn_ucl_inherited); // 24-critical-path.md, M4: weapon/ucl/*
        inherited::UpdateCL();
    }
    {
        PERF_SCOPE(wpn_ucl_addons_vis);
        if (NpcUclLite())
        {
            // K5: not in the actor's hands - UpdateHUDAddonsVisibility returns at !GetHUDmode() (after a copy of
            // CHudTuner: GetHudTuner() returns it by value) and LaserDotsAllowed() is false; the laser dots are
            // switched off once
            PERF_INC(wpn_lite_addons_npc);
            if (m_laser_dots_maybe_active)
            {
                DeactivateLaserDots();
                m_laser_dots_maybe_active = false;
            }
        }
        else
        {
            UpdateHUDAddonsVisibility();
            // Позиционирование точек ЛЦУ живёт в player_hud::update(), где трансформации худа уже
            // посчитаны для текущего кадра. Здесь только гасим их, пока оружие не в руках.
            if (!LaserDotsAllowed())
                DeactivateLaserDots();
        }
    }
    {
        PERF_SCOPE(wpn_ucl_light_flame);
        // B2 of plans/world_simulation/28-s6c-weapon-fast.md: all three calls are exact no-ops while the weapon has no
        // shot light running and no flame particles attached - CShootingObject::UpdateLight needs light_time > 0 (and
        // its light), CShootingObject::UpdateFlameParticles returns at m_pFlameParticles (before it reads the
        // shared_str of the current particles) and CWeapon::UpdateFlameParticles2 at m_pFlameParticles2. The same
        // three fields NpcUpdateCLNothingInFlight tests
        if (light_time > 0 || m_pFlameParticles || m_pFlameParticles2)
        {
            WEAPON_XFORM_SOURCE(xfsFlame);
            //подсветка от выстрела
            UpdateLight();

            //нарисовать партиклы
            UpdateFlameParticles();
            UpdateFlameParticles2();
        }
    }

    if (!IsGameTypeSingle())
        make_Interpolation();

    if ((GetNextState() == GetState()) && IsGameTypeSingle() && H_Parent() == Level().CurrentEntity())
    {
        CActor* pActor = smart_cast<CActor*>(H_Parent());
        if (pActor && this == pActor->inventory().ActiveItem())
        {
            // Bore with looping fallback (anm_bore -> idle motion) never fires OnAnimationEnd(eBore)
            if (GetState() == eBore && pActor->AnyMove())
            {
                SwitchState(eIdle);
                ResetSubStateTime();
            }
            else if (!pActor->AnyMove())
            {
                if (!GamePersistent().GetHudTuner().is_active() && GetState() == eIdle && (Device.dwTimeGlobal - m_dw_curr_substate_time > 20000) &&
                    (!IsZoomed() && !IsSecondZoomed()) && g_player_hud[1]->attached_item() == nullptr)
                {
                    if (AllowBore())
                        SwitchState(eBore);

                    ResetSubStateTime();
                }
            }
        }
    }

    if (m_zoom_params.m_pNight_vision && !need_renderable())
    {
        if (!m_zoom_params.m_pNight_vision->IsActive())
        {
            CActor* pA = smart_cast<CActor*>(H_Parent());
            R_ASSERT(pA);
            CTorch* pTorch = smart_cast<CTorch*>(pA->inventory().ItemFromSlot(TORCH_SLOT));
            if (pTorch && pTorch->GetNightVisionStatus())
            {
                m_bRememberActorNVisnStatus = pTorch->GetNightVisionStatus();
                pTorch->SwitchNightVision(false, false);
            }
            m_zoom_params.m_pNight_vision->Start(m_zoom_params.m_sUseZoomPostprocess, pA, false);
        }
    }
    else if (m_bRememberActorNVisnStatus)
    {
        m_bRememberActorNVisnStatus = false;
        EnableActorNVisnAfterZoom();
    }

    if (m_zoom_params.m_pVision)
        m_zoom_params.m_pVision->Update();
}
void CWeapon::EnableActorNVisnAfterZoom()
{
    CActor* pA = smart_cast<CActor*>(H_Parent());
    if (IsGameTypeSingle() && !pA)
        pA = g_actor;

    if (pA)
    {
        CTorch* pTorch = smart_cast<CTorch*>(pA->inventory().ItemFromSlot(TORCH_SLOT));
        if (pTorch)
        {
            pTorch->SwitchNightVision(true, false);
            pTorch->GetNightVision()->PlaySounds(CNightVisionEffector::eIdleSound);
        }
    }
}

bool CWeapon::need_renderable()
{
    // НИ ЗА ЧТО сюда не добавляем условие !Device.m_SecondViewport.IsSVPFrame()
    // Т.к. оружие начнет мерцать на худе!
    return !(IsZoomed() && ZoomTexture() && !IsRotatingToZoom());
}

// Render prepare of held items (always, plans/optimization_mt/05-render-prepare-weapons.md): main thread, CLevel::BonesPrepass
// phase C (after the bones prepass, before the render). XFORM (CHudItem::render_prepare), then what renderable_Render
// did in every pass: the shot light and the render-hud flag. The weapon's own bones and those of its addon models
// were computed by the bones prepass (render_prepare_models).
void CWeapon::render_prepare()
{
    inherited::render_prepare();

    if (light_render && light_time > 0)
    {
        PERF_INC(prepare_light);
        if (GetHUDmode() || dwFP_Frame == Device.dwFrame)
            RenderLight(); // the fire point is fresh (or it's the HUD path): exactly as the render did it
        else
        {
            // The 3rd-person fire point (UpdateFireDependencies_internal) from the XFORM just prepared, without
            // stamping dwFP_Frame: same reason as dwXF_Frame in CHudItem::render_prepare - in
            // a game/render overlap frame the logic of this frame computes its own fire point for its shots later.
            Fvector fire_point;
            XFORM().transform_tiny(fire_point, vLoadedFirePoint);
            Light_Render(fire_point);
        }
    }

    if (IsZoomed() && !IsRotatingToZoom() && ZoomTexture())
        RenderHud(FALSE);
    else
        RenderHud(TRUE);
}

// Render prepare: main thread, CLevel::BonesPrepass collect step. The addon models of the attachment system
// are drawn by renderable_Render (add_Visual) - the render computed their bones once per frame; the prepass does that
// now, together with the weapon's own visual (a regular candidate, as the render no longer invalidates it).
void CWeapon::render_prepare_models(xr_vector<IKinematics*>& models)
{
    if (!bUseAttachmentSystem)
        return;
    for (const auto& [addon_id, item] : m_addon_items)
    {
        if (item && item->addon_item_model && item->addon_item_model->BonesPrepass_Wanted())
            models.push_back(item->addon_item_model);
    }
}

void CWeapon::renderable_Render(u32 context_id, IRenderable* root)
{
    ScopeLock lock{ &render_lock };

    // Render prepare: render_prepare() set XFORM, the shot light and the render-hud flag this frame, the
    // bones prepass computed the bones of the weapon and its addons - this pass only reads (false for the icon render)
    const bool prepared = render_prepared();

    if (!m_bWeaponIconSnapshot && !prepared)
        UpdateXForm();

    if (!m_bWeaponIconSnapshot && !prepared)
    {
        //нарисовать подсветку
        RenderLight();

        //если мы в режиме снайперки, то сам HUD рисовать не надо
        if (IsZoomed() && !IsRotatingToZoom() && ZoomTexture())
            RenderHud(FALSE);
        else
            RenderHud(TRUE);
    }

    if (bUseAttachmentSystem)
    {
        IKinematics* wpn_k = Visual() ? Visual()->dcast_PKinematics() : nullptr;
        if (wpn_k && prepared)
        {
            // Fast-out: the bones prepass computed them this frame. Only if something invalidated them after it (a
            // bone visibility change, the icon render) are they computed here - once, as add_leafs_dynamic would.
            wpn_k->CalculateBones(TRUE);
        }
        else if (wpn_k)
        {
            PERF_INC(prepare_render_weapon_bones);
            if (IKinematicsAnimated* ka = wpn_k->dcast_PKinematicsAnimated())
            {
                ka->UpdateTracks();
                wpn_k->CalculateBones_Invalidate();
                wpn_k->CalculateBones(TRUE);
            }
            else
            {
                wpn_k->CalculateBones_Invalidate();
                wpn_k->CalculateBones(TRUE);
            }
        }

        Fmatrix m_item_transform = XFORM();
        for (auto [addon_id, item]: m_addon_items)
        {
            // prepared: into a local matrix - the render writes nothing to the weapon (add_Visual copies the matrix)
            Fmatrix addon_local;
            Fmatrix& addon_xform = prepared ? addon_local : item->addon_item_transform;
            addon_xform.set(m_item_transform);

            if (wpn_k && !item->bone_name.empty())
            {
                const u16 bone_id = wpn_k->LL_BoneID(item->bone_name.c_str());
                if (bone_id != BI_NONE)
                    addon_xform.mulB_43(wpn_k->LL_GetTransform(bone_id));
            }

            addon_xform.mulB_43(item->addon_item_pos_world);

            GEnv.Render->add_Visual(context_id, root, item->addon_item_model->dcast_RenderVisual(), addon_xform);
        }
    }

    inherited::renderable_Render(context_id, root);
}

void CWeapon::signal_HideComplete()
{
    if (H_Parent())
        setVisible(FALSE);
    SetPending(FALSE);

    m_fLR_MovingFactor = 0.f;
    m_fLR_CameraFactor = 0.f;
    m_fLR_InertiaFactor = 0.f;
    m_fUD_InertiaFactor = 0.f;
}

void CWeapon::SetDefaults()
{
    SetPending(FALSE);

    m_flags.set(FUsingCondition, TRUE);
    bMisfire = false;
    m_flagsAddOnState = 0;
    m_zoom_params.m_bIsZoomModeNow = false;
    m_zoom_params.m_bIsZoomSecondModeNow = false;
}

void CWeapon::UpdatePosition(const Fmatrix& trans)
{
    Position().set(trans.c);
    XFORM().mul(trans, m_strapped_mode ? m_StrapOffset : m_Offset);
    VERIFY(!fis_zero(DET(renderable.xform)));
}

// A27: is any key bound to the action down right now (keyboard, mouse or gamepad bind)
static bool game_action_key_down(EGameActions action)
{
    bool down = false;
    ForAllActionKeys(action, [&](size_t, int key) {
        down = pInput->iGetAsyncKeyState(key);
        return down;
    });
    return down;
}

// A27: a fire / aim press while the weapon is busy is kept for ReplayBufferedInput instead of being lost. Only the
// weapon of the actor, only presses (a release of the same key drops the kept press: hold aim / fire are over), not
// while the weapon is going away (eHiding / eHidden): the press must not leak to the next weapon
bool CWeapon::BufferInput(u16 cmd, u32 flags)
{
    if (cmd != kWPN_FIRE && cmd != kWPN_ZOOM && cmd != kWPN_ZOOM_SECOND)
        return false;
    if (!(flags & CMD_START))
    {
        // the aim in toggle mode works by presses only: its release means nothing
        if (m_input_buffered && m_input_buffer_cmd == cmd && (cmd == kWPN_FIRE || !b_toggle_weapon_aim))
            m_input_buffered = false;
        return false;
    }
    if (!g_wpn_input_buffer || !IsPending() || !ParentIsActor() || OnClient())
        return false;
    const u32 state = GetState();
    if (state == eHiding || state == eHidden)
        return false;
    if ((cmd == kWPN_ZOOM && !IsZoomEnabled()) || (cmd == kWPN_ZOOM_SECOND && !IsZoomSecondEnabled()))
        return false;
    // leaving the sight is never delayed (toggle aim works at once while busy, as before)
    if (cmd != kWPN_FIRE && (IsZoomed() || IsSecondZoomed()))
        return false;
    if (cmd == kWPN_FIRE && smart_cast<CWeaponKnife*>(this)) // the knife handles its attacks itself
        return false;
    // a shell-by-shell reload is stopped by fire (CWeaponShotgun::Action): the press must reach it
    if (cmd == kWPN_FIRE && state == eReload && IsTriStateReload())
        return false;
    m_input_buffered = true;
    m_input_buffer_cmd = cmd;
    m_input_buffer_time = Device.dwTimeGlobal;
    return true;
}

// A27: called from UpdateCL of the actor's weapon; the kept press is sent once the weapon is idle again
void CWeapon::ReplayBufferedInput()
{
    if (!g_wpn_input_buffer || Device.dwTimeGlobal - m_input_buffer_time > u32(g_wpn_input_buffer_ms))
    {
        m_input_buffered = false; // too old: a late shot or aim would feel like a bug
        return;
    }
    if (IsPending() || GetState() != eIdle)
        return;
    CActor* actor = smart_cast<CActor*>(H_Parent());
    if (!actor || actor->inventory().ActiveItem() != static_cast<CInventoryItem*>(this))
    {
        m_input_buffered = false;
        return;
    }
    m_input_buffered = false;
    // A window took the input (its release may never reach the weapon): drop the press
    if (!CurrentGameUI() || CurrentGameUI()->TopInputReceiver())
        return;
    // Hold actions (fire, hold aim) are replayed only while the key is still down: a lost release must not start
    // an endless burst
    const bool hold_action = m_input_buffer_cmd == kWPN_FIRE || !b_toggle_weapon_aim;
    if (hold_action && !game_action_key_down(static_cast<EGameActions>(m_input_buffer_cmd)))
        return;
    Action(m_input_buffer_cmd, CMD_START);
}

bool CWeapon::Action(u16 cmd, u32 flags)
{
    if (inherited::Action(cmd, flags))
        return true;

    if (BufferInput(cmd, flags))
        return true;

    switch (cmd)
    {
    case kWPN_NV_CHANGE:
    {
        return bChangeNVSecondVPStatus();
    }
    case kWPN_FIRE:
    {
        //если оружие чем-то занято, то ничего не делать
        {
            if (IsPending())
                return false;

            if (flags & CMD_START)
            {
                if (ParentIsActor() && !smart_cast<CWeaponKnife*>(this)) // for knife it is handled differently
                {
                    const bool left = IsBinded(kWPN_FIRE, XR_CONTROLLER_AXIS_TRIGGER_LEFT);
                    const bool right = IsBinded(kWPN_FIRE, XR_CONTROLLER_AXIS_TRIGGER_RIGHT);
                    pInput->Feedback(CInput::FeedbackTriggers, left ? 0.5f : 0.0f, right ? 0.5f : 0.0f, 0.1f);
                }
                FireStart();
            }
            else
            {
                FireEnd();
            }
            return true;
        };
        return false;
    }

    case kWPN_NEXT: { return SwitchAmmoType(flags); }

    case kWPN_ZOOM_SECOND:
        if (IsZoomSecondEnabled())
        {
            if (b_toggle_weapon_aim)
            {
                if (flags & CMD_START)
                {
                    if (!IsSecondZoomed())
                    {
                        if (!IsPending())
                        {
                            if (GetState() != eAimStart && isHUDAnimationExist("anm_idle_aim_start"))
                                SwitchState(eAimStart);
                            else if (GetState() != eIdle)
                                SwitchState(eIdle);

                            OnZoomSecondIn();
                        }
                    }
                    else
                    {
                        if (GetState() != eAimEnd && isHUDAnimationExist("anm_idle_aim_end"))
                            SwitchState(eAimEnd);

                        OnZoomSecondOut();
                    }
                }
            }
            else
            {
                if (flags & CMD_START)
                {
                    if (!IsSecondZoomed() && !IsPending())
                    {
                        if (GetState() != eAimStart && isHUDAnimationExist("anm_idle_aim_start"))
                            SwitchState(eAimStart);
                        else if (GetState() != eIdle)
                            SwitchState(eIdle);

                        OnZoomSecondIn();
                    }
                }
                else if (IsSecondZoomed())
                {
                    if (GetState() != eAimEnd && isHUDAnimationExist("anm_idle_aim_end"))
                        SwitchState(eAimEnd);

                    OnZoomSecondOut();
                }
            }
            return true;
        }
        else
            return false;
    case kWPN_ZOOM:
        if (IsZoomEnabled())
        {
            if (b_toggle_weapon_aim)
            {
                if (flags & CMD_START)
                {
                    if (!IsZoomed())
                    {
                        if (!IsPending())
                        {
                            if (GetState() != eAimStart && isHUDAnimationExist("anm_idle_aim_start"))
                                SwitchState(eAimStart);
                            else if (GetState() != eIdle)
                                SwitchState(eIdle);

                            OnZoomIn();
                        }
                    }
                    else
                    {
                        if (GetState() != eAimEnd && isHUDAnimationExist("anm_idle_aim_end"))
                            SwitchState(eAimEnd);

                        OnZoomFirstOut();
                    }
                }
            }
            else
            {
                if (flags & CMD_START)
                {
                    if (!IsZoomed() && !IsPending())
                    {
                        if (GetState() != eAimStart && isHUDAnimationExist("anm_idle_aim_start"))
                            SwitchState(eAimStart);
                        else if (GetState() != eIdle)
                            SwitchState(eIdle);

                        OnZoomIn();
                    }
                }
                else if (IsZoomed())
                {
                    if (GetState() != eAimEnd && isHUDAnimationExist("anm_idle_aim_end"))
                        SwitchState(eAimEnd);

                    OnZoomFirstOut();
                }
            }
            return true;
        }
        else
            return false;

    case kWPN_ZOOM_INC:
    case kWPN_ZOOM_DEC:
        if (((IsZoomEnabled() && IsZoomed()) || (IsZoomSecondEnabled() && IsSecondZoomed())) && (flags&CMD_START) )
        {
            if (cmd == kWPN_ZOOM_INC)
                ZoomInc();
            else
                ZoomDec();
            return true;
        }
        else
            return false;
    }
    return false;
}

bool CWeapon::SwitchAmmoType(u32 flags)
{
    if (IsPending() || OnClient())
        return false;

    if (!(flags & CMD_START))
        return false;

    if (!m_pInventory || m_ammoTypes.empty())
        return false;
    if (m_ammoType >= m_ammoTypes.size())
        m_ammoType = 0;
    u8 l_newType = m_ammoType;
    bool b1, b2;
    do
    {
        l_newType = u8((u32(l_newType + 1)) % m_ammoTypes.size());
        b1 = (l_newType != m_ammoType);
        b2 = unlimited_ammo() ? false : (!m_pInventory->GetAny(m_ammoTypes[l_newType].c_str()));
    } while (b1 && b2);

    if (l_newType != m_ammoType)
    {
        m_set_next_ammoType_on_reload = l_newType;
        if (OnServer())
        {
            Reload();
        }
    }
    return true;
}

void CWeapon::SpawnAmmo(u32 boxCurr, LPCSTR ammoSect, u32 ParentID)
{
    if (!m_ammoTypes.size())
        return;
    if (OnClient())
        return;
    m_bAmmoWasSpawned = true;

    int l_type = 0;
    l_type %= m_ammoTypes.size();

    if (!ammoSect)
        ammoSect = m_ammoTypes[l_type].c_str();

    ++l_type;
    l_type %= m_ammoTypes.size();

    CSE_Abstract* D = F_entity_Create(ammoSect);

    {
        CSE_ALifeItemAmmo* l_pA = smart_cast<CSE_ALifeItemAmmo*>(D);
        R_ASSERT(l_pA);
        l_pA->m_boxSize = (u16)pSettings->r_s32(ammoSect, "box_size");
        D->s_name = ammoSect;
        D->set_name_replace("");
        //.     D->s_gameid                 = u8(GameID());
        D->s_RP = 0xff;
        D->ID = 0xffff;
        if (ParentID == 0xffffffff)
            D->ID_Parent = (u16)H_Parent()->ID();
        else
            D->ID_Parent = (u16)ParentID;

        D->ID_Phantom = 0xffff;
        D->s_flags.assign(M_SPAWN_OBJECT_LOCAL);
        D->RespawnTime = 0;
        l_pA->m_tNodeID = GEnv.isDedicatedServer ? u32(-1) : ai_location().level_vertex_id();

        if (boxCurr == 0xffffffff)
            boxCurr = l_pA->m_boxSize;

        while (boxCurr)
        {
            l_pA->a_elapsed = (u16)(boxCurr > l_pA->m_boxSize ? l_pA->m_boxSize : boxCurr);
            NET_Packet P;
            D->Spawn_Write(P, TRUE);
            Level().Send(P, net_flags(TRUE));

            if (boxCurr > l_pA->m_boxSize)
                boxCurr -= l_pA->m_boxSize;
            else
                boxCurr = 0;
        }
    }
    F_entity_Destroy(D);
}

int CWeapon::GetSuitableAmmoTotal(bool use_item_to_spawn) const
{
    int ae_count = iAmmoElapsed;
    if (!m_pInventory)
    {
        return ae_count;
    }

    //чтоб не делать лишних пересчетов
    if (m_pInventory->ModifyFrame() <= m_BriefInfo_CalcFrame)
    {
        return ae_count + m_iAmmoCurrentTotal;
    }
    m_BriefInfo_CalcFrame = Device.dwFrame;

    m_iAmmoCurrentTotal = 0;
    for (u8 i = 0; i < u8(m_ammoTypes.size()); ++i)
    {
        m_iAmmoCurrentTotal += GetAmmoCount_forType(m_ammoTypes[i]);

        if (!use_item_to_spawn)
        {
            continue;
        }
        if (!inventory_owner().item_to_spawn())
        {
            continue;
        }
        m_iAmmoCurrentTotal += inventory_owner().ammo_in_box_to_spawn();
    }
    return ae_count + m_iAmmoCurrentTotal;
}

int CWeapon::GetAmmoCount(u8 ammo_type) const
{
    if (!m_pInventory || ammo_type >= m_ammoTypes.size())
        return 0;

    return GetAmmoCount_forType(m_ammoTypes[ammo_type]);
}

int CWeapon::GetAmmoCount_forType(shared_str const& ammo_type) const
{
    int res = 0;

    TIItemContainer::iterator itb = m_pInventory->m_belt.begin();
    TIItemContainer::iterator ite = m_pInventory->m_belt.end();
    for (; itb != ite; ++itb)
    {
        CWeaponAmmo* pAmmo = smart_cast<CWeaponAmmo*>(*itb);
        if (pAmmo && (pAmmo->cNameSect() == ammo_type))
        {
            res += pAmmo->m_boxCurr;
        }
    }

    itb = m_pInventory->m_ruck.begin();
    ite = m_pInventory->m_ruck.end();
    for (; itb != ite; ++itb)
    {
        CWeaponAmmo* pAmmo = smart_cast<CWeaponAmmo*>(*itb);
        if (pAmmo && (pAmmo->cNameSect() == ammo_type))
        {
            res += pAmmo->m_boxCurr;
        }
    }
    return res;
}

void CWeapon::OnMoveToRuck(const SInvItemPlace& previous_place)
{
    inherited::OnMoveToRuck(previous_place);
    b_forceIconUpdate = false;
}

float CWeapon::GetConditionMisfireProbability() const
{
    float mis;
    if (misfireUseOldFormula)
    {
        if (GetCondition() > 0.95f)
            return 0.0f;
        mis = misfireProbability + powf(1.f - GetCondition(), 3.f) * misfireConditionK;
    }
    else // modified by Peacemaker [17.10.08]
    {
        if (GetCondition() > misfireStartCondition)
            return 0.0f;
        if (GetCondition() < misfireEndCondition)
            return misfireEndProbability;
        mis = misfireStartProbability +
            ((misfireStartCondition - GetCondition()) * // condition goes from 1.f to 0.f
                (misfireEndProbability - misfireStartProbability) / // probability goes from 0.f to 1.f
                ((misfireStartCondition == misfireEndCondition) ? // !!!say "No" to devision by zero
                    misfireStartCondition :
                    (misfireStartCondition - misfireEndCondition)));
    }
    clamp(mis, 0.0f, 0.99f);
    return mis;
}

BOOL CWeapon::CheckForMisfire()
{
    if (OnClient())
        return FALSE;

    float rnd = ::Random.randF(0.f, 1.f);
    float mp = GetConditionMisfireProbability();
    if (rnd < mp)
    {
        FireEnd();

        bMisfire = true;
        SwitchState(eMisfire);
        if (auto* actor = smart_cast<CActor*>(H_Parent()); actor && actor->conditions().SurvivalPanic())
        {
            // Only the transition into a real misfire, not every trigger pull on a jammed gun.
            luabind::functor<bool> panic;
            if (GEnv.ScriptEngine->functor("gw_survival_traits.on_jam", panic)) panic(lua_game_object());
        }

        return TRUE;
    }
    else
    {
        return FALSE;
    }
}

void CWeapon::HUD_VisualBulletUpdate(bool force, int force_idx)
{
    if (!bHasBulletsToHide)
        return;

    if (!GetHUDmode())
        return;

    bool hide = true;

    if (last_hide_bullet == bullet_cnt || force) hide = false;

    for (u8 b = 0; b < bullet_cnt; b++)
    {
        u16 bone_id = HudItemData()->m_model->LL_BoneID(bullets_bones[b]);

        if (bone_id != BI_NONE)
            HudItemData()->set_bone_visible(bullets_bones[b], !hide);

        if (b == last_hide_bullet) hide = false;
    }
}

BOOL CWeapon::IsMisfire() const { return bMisfire; }
void CWeapon::Reload()
{
    if (IsZoomed())
        OnZoomFirstOut();
    else if (IsSecondZoomed())
        OnZoomSecondOut();
}
bool CWeapon::IsGrenadeLauncherAttached() const
{
    return (ALife::eAddonAttachable == m_eGrenadeLauncherStatus &&
               0 != (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher)) ||
        ALife::eAddonPermanent == m_eGrenadeLauncherStatus;
}

ALife::EWeaponAddonStatus CWeapon::GetScopeStatusParent() const
{
    pcstr section = pSettings->read_if_exists<pcstr>(m_section_id.c_str(), "parent_section", m_section_id.c_str());
    return (ALife::EWeaponAddonStatus)pSettings->r_s32(section, "scope_status");
}
bool CWeapon::IsScopePermament() const
{
    return pSettings->r_s32(m_section_id, "scope_status") == ALife::eAddonPermanent;
}
bool CWeapon::IsScopeAttached() const
{
    if (bUseAttachmentSystem && mainScopeSlotIsBusy())
        return true;
    if (ALife::eAddonAttachable == m_eScopeStatus)
    {
        if (0 != (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonScope))
            return true;
    }
    if (ALife::eAddonPermanent == m_eScopeStatus)
        return true;
    if (IsScopePermament())
        return true;

    return false;
}

bool CWeapon::IsSilencerAttached() const
{
    return (ALife::eAddonAttachable == m_eSilencerStatus &&
               0 != (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonSilencer)) ||
        ALife::eAddonPermanent == m_eSilencerStatus;
}

bool CWeapon::IsAddonCanBeDetached(addon_item* addon) const
{
    if (!bUseAttachmentSystem)
        return false;

    if (addon->parent_id != 0 || !sDontDetachableSlots.size() || !addon->slot.size())
        return true;

    // Whole-name match: a substring search made "slot_10" protect "slot_1"
    string128 slot_name;
    const int count = _GetItemCount(sDontDetachableSlots.c_str(), ',');
    for (int i = 0; i < count; ++i)
    {
        _GetItem(sDontDetachableSlots.c_str(), i, slot_name, ',');
        if (xr_strcmp(addon->slot, slot_name) == 0)
            return false;
    }

    return true;
}

bool CWeapon::mainScopeSlotIsBusy() const
{
    for (auto [addon_id, addon]: m_addon_items)
    {
        if (addon->has_scope_texture)
            return true;

        if (addon->parent_id == 0)
        {
            Fvector hpb;
            m_addon_slots[addon->slot]->transform.getHPB(hpb.x, hpb.y, hpb.z);
            if (fis_zero(hpb.z) && xr_strcmp(addon->addon_type.c_str(), "silencer") != 0)
            {

                if (xr_strcmp(addon->addon_type.c_str(), "attachment") == 0)
                {
                    for (auto [addon_id2, addon2]: m_addon_items)
                        if (addon2->parent_id == addon_id && (xr_strcmp(addon2->addon_type.c_str(), "attachment") != 0 && xr_strcmp(addon2->addon_type.c_str(), "silencer") != 0))
                            return true;
                }
                else
                    return true;
            }
        }
    }

    return false;
}

bool CWeapon::GrenadeLauncherAttachable() { return (ALife::eAddonAttachable == m_eGrenadeLauncherStatus); }
bool CWeapon::ScopeAttachable()
{
    if (ALife::eAddonAttachable == m_eScopeStatus)
        return true;
    if (pSettings->line_exist(m_section_id.c_str(), "parent_section"))
    {
        shared_str parent = pSettings->r_string(m_section_id.c_str(), "parent_section");
        if (pSettings->line_exist(parent.c_str(), "scope_status"))
        {
            if (pSettings->r_s32(parent.c_str(), "scope_status") == ALife::EWeaponAddonStatus::eAddonAttachable)
                return true;
        }
    }
    return false;
}
bool CWeapon::SilencerAttachable() { return (ALife::eAddonAttachable == m_eSilencerStatus); }


void CWeapon::UpdateHUDAddonsVisibility()
{
    if (GamePersistent().GetHudTuner().is_active())
        return;
    static shared_str wpn_scope = WPN_SCOPE;
    static shared_str wpn_silencer = WPN_SILENCER;
    static shared_str wpn_grenade_launcher = WPN_GRENADE_LAUNCHER;
    static shared_str wpn_grenade_launcher_soc = WPN_GRENADE_LAUNCHER_SOC;

    // actor only
    if (!GetHUDmode())
        return;

    //. return;

    u16 bone_id = HudItemData()->m_model->LL_BoneID(wpn_scope);

    if (bone_id != BI_NONE)
    {
        if (ScopeAttachable())
        {
            HudItemData()->set_bone_visible(wpn_scope, IsScopeAttached());
        }

        if (m_eScopeStatus == ALife::eAddonDisabled)
        {
            HudItemData()->set_bone_visible(wpn_scope, FALSE, TRUE);
        }
        else if (IsScopePermament())
            HudItemData()->set_bone_visible(wpn_scope, TRUE, TRUE);

        if (bUseAttachmentSystem)
        {
            if (mainScopeSlotIsBusy())
                HudItemData()->set_bone_visible(wpn_scope, FALSE, TRUE);
            else
                HudItemData()->set_bone_visible(wpn_scope, TRUE, TRUE);
        }
    }

    if (SilencerAttachable())
    {
        HudItemData()->set_bone_visible(wpn_silencer, IsSilencerAttached());
    }
    if (m_eSilencerStatus == ALife::eAddonDisabled)
    {
        HudItemData()->set_bone_visible(wpn_silencer, FALSE, TRUE);
    }
    else if (m_eSilencerStatus == ALife::eAddonPermanent)
        HudItemData()->set_bone_visible(wpn_silencer, TRUE, TRUE);

    bool use_soc_name{};
    if (HudItemData()->m_model->LL_BoneID(wpn_grenade_launcher) == BI_NONE)
        use_soc_name = HudItemData()->m_model->LL_BoneID(wpn_grenade_launcher_soc) != BI_NONE;

    if (GrenadeLauncherAttachable())
    {
        HudItemData()->set_bone_visible((use_soc_name ? wpn_grenade_launcher_soc : wpn_grenade_launcher), IsGrenadeLauncherAttached());
    }
    if (m_eGrenadeLauncherStatus == ALife::eAddonDisabled)
    {
        HudItemData()->set_bone_visible((use_soc_name ? wpn_grenade_launcher_soc : wpn_grenade_launcher), FALSE, TRUE);
    }
    else if (m_eGrenadeLauncherStatus == ALife::eAddonPermanent)
        HudItemData()->set_bone_visible((use_soc_name ? wpn_grenade_launcher_soc : wpn_grenade_launcher), TRUE, TRUE);
}

void CWeapon::UpdateAddonsOffset()
{
    if (m_eScopeStatus == ALife::eAddonAttachable || mainScopeSlotIsBusy())
    {
        if (pSettings->line_exist(m_section_id, "scope_name"))
            m_sScopeName = pSettings->r_string(m_section_id, "scope_name");
        if (pSettings->line_exist(m_section_id, "scope_x"))
            m_iScopeX = pSettings->r_s32(m_section_id, "scope_x");
        if (pSettings->line_exist(m_section_id, "scope_y"))
            m_iScopeY = pSettings->r_s32(m_section_id, "scope_y");
    }

    if (m_eSilencerStatus == ALife::eAddonAttachable)
    {
        if (pSettings->line_exist(m_section_id, "silencer_name"))
            m_sSilencerName = pSettings->r_string(m_section_id, "silencer_name");
        if (pSettings->line_exist(m_section_id, "silencer_x"))
            m_iSilencerX = pSettings->r_s32(m_section_id, "silencer_x");
        if (pSettings->line_exist(m_section_id, "silencer_y"))
            m_iSilencerY = pSettings->r_s32(m_section_id, "silencer_y");
    }

    if (m_eGrenadeLauncherStatus == ALife::eAddonAttachable)
    {
        if (pSettings->line_exist(m_section_id, "grenade_launcher_name"))
            m_sGrenadeLauncherName = pSettings->r_string(m_section_id, "grenade_launcher_name");
        if (pSettings->line_exist(m_section_id, "grenade_launcher_x"))
            m_iGrenadeLauncherX = pSettings->r_s32(m_section_id, "grenade_launcher_x");
        if (pSettings->line_exist(m_section_id, "grenade_launcher_y"))
            m_iGrenadeLauncherY = pSettings->r_s32(m_section_id, "grenade_launcher_y");
    }
}
void CWeapon::LoadAltHudAim()
{
    auto sectionNeedLoad = IsScopePermament() ? m_section_id : IsScopeAttached() ? GetNameWithAttachment() : m_section_id;

    if (bUseAttachmentSystem)
        sectionNeedLoad = m_section_id;

    R_ASSERT3(pSettings->section_exist(sectionNeedLoad), "Section doesn't exist", sectionNeedLoad.c_str());

    if (!bUseAttachmentSystem)
        m_zoom_params.m_bZoomSecondEnabled = READ_IF_EXISTS(pSettings, r_bool, sectionNeedLoad, "use_alt_aim_hud", false);

    if (m_zoom_params.m_bZoomSecondEnabled && !bUseAttachmentSystem)
    {
        const bool is_16x9 = UICore::is_widescreen();

        string64 hud_sect;
        string64 base_hud_sect;
        string128 val_name;
        string64 _prefix;

        xr_sprintf(_prefix, "%s", is_16x9 ? "_16x9" : "");
        xr_sprintf(hud_sect, "%s_hud", sectionNeedLoad.c_str());
        xr_sprintf(base_hud_sect, "%s_hud", m_section_id.c_str());

        strconcat(sizeof(val_name), val_name, "aim_hud_offset_alt_pos", _prefix);
        if (pSettings->line_exist(hud_sect, val_name))
            m_hands_offset[0][1] = pSettings->r_fvector3(hud_sect, val_name);
        else if (pSettings->line_exist(base_hud_sect, val_name))
            m_hands_offset[0][1] = pSettings->r_fvector3(base_hud_sect, val_name);
        strconcat(sizeof(val_name), val_name, "aim_hud_offset_alt_rot", _prefix);
        if (pSettings->line_exist(hud_sect, val_name))
            m_hands_offset[1][1] = pSettings->r_fvector3(hud_sect, val_name);
        else if (pSettings->line_exist(base_hud_sect, val_name))
            m_hands_offset[1][1] = pSettings->r_fvector3(base_hud_sect, val_name);
    }
}

// Slot lines often live in [parent_section] while the weapon instance uses a derived [section].
shared_str CWeapon::SectionForAddonSlotLines(pcstr weapon_section)
{
    if (!weapon_section || !weapon_section[0] || !pSettings->section_exist(weapon_section))
        return shared_str(weapon_section ? weapon_section : "");
    if (pSettings->line_exist(weapon_section, "addon_slot_1_offset"))
        return shared_str(weapon_section);
    if (pSettings->line_exist(weapon_section, "parent_section"))
    {
        shared_str parent = pSettings->r_string(weapon_section, "parent_section");
        if (parent.size() && pSettings->section_exist(parent.c_str()) &&
            pSettings->line_exist(parent.c_str(), "addon_slot_1_offset"))
            return parent;
    }
    return shared_str(weapon_section);
}

void CWeapon::GetAddonSlotLines(pcstr slot_lines_section, xr_vector<std::pair<shared_str, shared_str>>& out)
{
    out.clear();
    if (!slot_lines_section || !slot_lines_section[0] || !pSettings->section_exist(slot_lines_section))
        return;

    // Numbered slots are read in a row: the first missing index ends the list
    for (u16 index = 1;; ++index)
    {
        shared_str line_name = make_string("addon_slot_%d_offset", index).c_str();
        if (!pSettings->line_exist(slot_lines_section, line_name.c_str()))
            break;

        out.emplace_back(line_name, make_string("slot_%d", index).c_str());
    }

    static constexpr pcstr named_slots[] = {
        "bh", "mag", "dtk", "grip", "sight", "tac_grip", "cover", "cev_up", "cev_down" };

    for (pcstr name : named_slots)
    {
        shared_str line_name = make_string("addon_slot_%s_offset", name).c_str();
        if (pSettings->line_exist(slot_lines_section, line_name.c_str()))
            out.emplace_back(line_name, make_string("slot_%s", name).c_str());
    }
}

void CWeapon::LoadAddonSlosts(LPCSTR section)
{
    if (!bUseAttachmentSystem)
        return;

    m_addon_section_offsets.clear();

    const shared_str slot_sect = SectionForAddonSlotLines(section);
    pcstr S = slot_sect.c_str();

    auto load_slot = [&](shared_str line_name, shared_str slot_key) {
        if (!pSettings->line_exist(S, line_name.c_str()))
            return;

        // An empty line reads as null: no slot, like any line with less than 7 fields
        pcstr str = pSettings->r_string(S, line_name.c_str());
        if (!str)
            return;

        addon_slot* slot = xr_new<addon_slot>();
        shared_str line_name_world = make_string("%s_world", line_name.c_str()).c_str();
        string256 bone_work{};
        string128 bone_name = "";
        string128 bone_2_name = "";
        u16 slot_type;
        Fvector3 pos = {0.f, 0.f, 0.f};
        Fvector3 rot = {0.f, 0.f, 0.f};
        const int n = sscanf(str, "%hu,%f,%f,%f,%f,%f,%f,%255s", &slot_type, &pos.x, &pos.y, &pos.z, &rot.x, &rot.y, &rot.z, bone_work);
        if (n < 7)
        {
            xr_delete(slot);
            return;
        }
        if (n < 8)
            bone_work[0] = '\0';

        slot->transform_2 = Fmatrix().identity();
        xr_strcpy(bone_name, bone_work);
        if (strstr(bone_work, ","))
        {
            _GetItem(bone_work, 1, bone_2_name);
            _GetItem(bone_work, 0, bone_name);

            shared_str line_name_pos_2 = make_string("%s_2", line_name.c_str()).c_str();
            if (pSettings->line_exist(S, line_name_pos_2.c_str()))
            {
                Fvector3 pos_2 = {0.f, 0.f, 0.f};
                Fvector3 rot_2 = {0.f, 0.f, 0.f};
                str = pSettings->r_string(S, line_name_pos_2.c_str());
                sscanf(str, "%f,%f,%f,%f,%f,%f", &pos_2.x, &pos_2.y, &pos_2.z, &rot_2.x, &rot_2.y, &rot_2.z);

                Fmatrix trans_2;
                trans_2.setHPB(rot_2.x, rot_2.y, rot_2.z);
                trans_2.translate_over(pos_2.x, pos_2.y, pos_2.z);

                slot->transform_2 = trans_2;
            }
        }
        Fvector3 pos_w = pos;
        Fvector3 rot_w = rot;
        if (pSettings->line_exist(S, line_name_world.c_str()))
        {
            str = pSettings->r_string(S, line_name_world.c_str());
            sscanf(str, "%f,%f,%f,%f,%f,%f", &pos_w.x, &pos_w.y, &pos_w.z, &rot_w.x, &rot_w.y, &rot_w.z);
        }
        Fmatrix trans;
        trans.setHPB(rot.x, rot.y, rot.z);
        trans.translate_over(pos.x, pos.y, pos.z);

        Fmatrix trans_w;
        trans_w.setHPB(rot_w.x, rot_w.y, rot_w.z);
        trans_w.translate_over(pos_w.x, pos_w.y, pos_w.z);

        slot->slot_name = slot_key;
        slot->transform = trans;
        slot->transform_world = trans_w;
        slot->parent = 0;
        slot->slot_type = slot_type;
        slot->bone_name = bone_name;
        slot->bone_2_name = bone_2_name;

        string64 prop_name;
        xr_sprintf(prop_name, "%s_addons", slot_key.c_str());

        pcstr src_section = nullptr;
        if (pSettings->line_exist(section, prop_name))
            src_section = section;
        else if (slot_sect != section && pSettings->line_exist(slot_sect.c_str(), prop_name))
            src_section = slot_sect.c_str();

        if (src_section)
        {
            shared_str list_str = pSettings->r_string(src_section, prop_name);
            if (list_str.size())
            {
                string256 item_name;
                const u32 count = _GetItemCount(list_str.c_str(), ',');
                for (u32 i = 0; i < count; ++i)
                {
                    _GetItem(list_str.c_str(), i, item_name, ',');
                    if (!item_name[0])
                        continue;

                    slot->allowed_addons.push_back(item_name);

                    string256 offset_prop;
                    xr_sprintf(offset_prop, "%s_offset", item_name);

                    pcstr offset_src = nullptr;
                    if (pSettings->line_exist(section, offset_prop))
                        offset_src = section;
                    else if (slot_sect != section && pSettings->line_exist(slot_sect.c_str(), offset_prop))
                        offset_src = slot_sect.c_str();

                    if (offset_src)
                        m_addon_section_offsets[item_name] = pSettings->r_fvector3(offset_src, offset_prop);
                }
            }
        }

        // The HUD tuner reloads slots of a live weapon: free the previous slot instead of leaking it
        auto old_slot = m_addon_slots.find(slot_key);
        if (old_slot != m_addon_slots.end())
            xr_delete(old_slot->second);

        m_addon_slots[slot_key] = slot;
    };

    xr_vector<std::pair<shared_str, shared_str>> slot_lines;
    GetAddonSlotLines(S, slot_lines);
    for (const auto& [line_name, slot_key] : slot_lines)
        load_slot(line_name, slot_key);
}

bool CWeapon::IsAddonAllowedInSlot(const shared_str& slot_key, shared_str addon_section) const
{
    auto it = m_addon_slots.find(slot_key);
    if (it == m_addon_slots.end() || !it->second)
        return true;

    const xr_vector<shared_str>& allowed = it->second->allowed_addons;
    if (allowed.empty())
        return true;

    for (const shared_str& name : allowed)
    {
        if (name == addon_section)
            return true;
    }
    return false;
}

shared_str CWeapon::GetSlotKey(shared_str slot_name, u32 addon_parent_id, u32 addon_id)
{
    if (m_addon_items[addon_parent_id]->parent_id == 0)
    {
        return make_string("%s.%s.%s", m_addon_items[addon_parent_id]->slot.c_str(), m_addon_items[addon_parent_id]->addon_item_name.c_str(), slot_name.c_str()).c_str();
    }
    else
    {
        shared_str key = make_string("%s.%s.%s", m_addon_items[addon_parent_id]->slot.c_str(), m_addon_items[addon_parent_id]->addon_item_name.c_str(), slot_name.c_str()).c_str();
        return GetSlotKey(key, m_addon_items[addon_parent_id]->parent_id, addon_parent_id).c_str();
    }
}

// Default addons skip the slot type check that the attach path applies, so a mistyped default spawns anyway
// and the player can never put it back after a detach. Report it for the content author.
void CWeapon::WarnDefaultAddonSlotTypeMismatch(pcstr addon_section, pcstr slot_key, u16 slot_type) const
{
    const u16 addon_slot_type = pSettings->read_if_exists<u16>(addon_section, "slot_type", u16(eNone));
    if (addon_slot_type == slot_type)
        return;

    // Every spawned instance (NPC weapons included) runs this: report each weapon/slot pair once
    static xr_set<shared_str> reported;
    if (!reported.insert(make_string("%s|%s", m_section_id.c_str(), slot_key).c_str()).second)
        return;

    Msg("! [AttachmentSystem] [%s]: default addon [%s] has slot_type %u, but slot [%s] has type %u",
        m_section_id.c_str(), addon_section, addon_slot_type, slot_key, slot_type);
}

void CWeapon::SpawnDefaultAddons()
{
    if (default_addons_was_loaded)
        return;

    u32 spawned_default_addon_count = 0;

    for (auto [slot_key, slot] : m_addon_slots)
    {
        shared_str default_addon = "";
        if (pSettings->line_exist(m_section_id.c_str(), slot_key.c_str()))
            default_addon = pSettings->r_string(m_section_id.c_str(), slot_key.c_str());
        // An empty "slot_X =" reads as null, and section_exist(nullptr) crashed
        if (default_addon.size() && pSettings->section_exist(default_addon.c_str()))
        {
            auto addon = GetAddonFromSlot(0, slot_key);
            if (addon.second)
                continue;

            if (!IsAddonAllowedInSlot(slot_key, default_addon))
                continue;

            WarnDefaultAddonSlotTypeMismatch(default_addon.c_str(), slot_key.c_str(), slot ? slot->slot_type : u16(eNone));

            AddAddonData data;
            data.item_section_id = default_addon;
            data.addon_type = pSettings->r_string(default_addon.c_str(), "addon_type");
            data.slot_name = slot_key;
            data.ort = CInventoryItem::EIIAddonOrt::FOrtNone;
            data.addon_id = ADDON_ID_NONE;
            data.parent_id = 0;
            if (pSettings->line_exist(default_addon.c_str(), "provided_slot_type"))
                data.provided_slot_type = (CWeapon::EWeaponAddonSlotType)pSettings->r_u16(default_addon.c_str(), "provided_slot_type");
            else
                data.provided_slot_type = CWeapon::EWeaponAddonSlotType::eNone;

            if (pSettings->line_exist(default_addon.c_str(), "ammo_mag_size"))
            {
                iAmmoElapsed = pSettings->r_s32(default_addon.c_str(), "ammo_mag_size");
                iMagazineSize = pSettings->r_s32(default_addon.c_str(), "ammo_mag_size");
            }

            // Mirror addAddon(PIItem)/CScope so IsOpticalScope works for default-spawned optics
            data.has_scope_texture = pSettings->line_exist(default_addon.c_str(), "scope_texture");
            data.scope_dynamic_zoom = pSettings->read_if_exists<bool>(default_addon.c_str(), "scope_dynamic_zoom", false);

            addAddon(data);
            ++spawned_default_addon_count;
        }
    }

    auto load_attachment = [&](const char* slot_name, u32 parent, const char* key) {
        shared_str addon_str = pSettings->r_string(m_section_id.c_str(), key);
        string128 addon_section;
        string128 addon_ort = "";
        u16 count = _GetItemCount(addon_str.c_str(), '|');
        _GetItem(addon_str.c_str(), 0, addon_section, '|');
        if (count > 1)
            _GetItem(addon_str.c_str(), 1, addon_ort, '|');

        R_ASSERT2(pSettings->section_exist(addon_section), make_string("Section of addon: %s doesn't exist", addon_section).c_str());

        const auto& parent_slots = m_addon_items[parent]->addon_slots;
        const auto parent_slot = parent_slots.find(slot_name);
        WarnDefaultAddonSlotTypeMismatch(addon_section, key, parent_slot != parent_slots.end() ? parent_slot->second.slot_type : u16(eNone));

        AddAddonData data;
        data.item_section_id = addon_section;
        data.addon_type = pSettings->r_string(addon_section, "addon_type");
        data.slot_name = slot_name;
        data.ort = xr_strcmp(addon_ort, "") == 0 ? CInventoryItem::EIIAddonOrt::FOrtNone : xr_strcmp(addon_ort, "left") == 0 ? CInventoryItem::EIIAddonOrt::FOrtLeft : CInventoryItem::EIIAddonOrt::FOrtRight;
        data.addon_id = ADDON_ID_NONE;
        data.parent_id = parent;
        if (pSettings->line_exist(addon_section, "provided_slot_type"))
            data.provided_slot_type = (CWeapon::EWeaponAddonSlotType)pSettings->r_u16(addon_section, "provided_slot_type");
        else
            data.provided_slot_type = CWeapon::EWeaponAddonSlotType::eNone;
        
        if (data.ort != CInventoryItem::EIIAddonOrt::FOrtNone)
            data.has_ort = true;

        data.has_scope_texture = pSettings->line_exist(addon_section, "scope_texture");
        data.scope_dynamic_zoom = pSettings->read_if_exists<bool>(addon_section, "scope_dynamic_zoom", false);

        addAddon(data);
        ++spawned_default_addon_count;
    };

    bool addon_with_slot_has_been_added = false;

    while (true)
    {
        addon_with_slot_has_been_added = false;

        for (auto [addon_id, addon] : m_addon_items)
        {
            if (addon->addon_slots.size() == 0)
                continue;
            if (addon->was_inited_in_default_slots)
                continue;
            
            for (auto [slot_name, slot] : addon->addon_slots)
            {
                shared_str key = make_string("%s.%s.%s", addon->slot.c_str(), addon->addon_item_name.c_str(), slot_name.c_str()).c_str();
                if (addon->parent_id != 0)
                    key = GetSlotKey(key.c_str(), addon->parent_id, addon_id);

                if (pSettings->line_exist(m_section_id.c_str(), key.c_str()))
                {
                    shared_str addon_str = pSettings->r_string(m_section_id.c_str(), key.c_str());
                    string128 addon_section;
                    _GetItem(addon_str.c_str(), 0, addon_section, '|');

                    load_attachment(slot.slot_name.c_str(), addon_id, key.c_str());

                    addon_with_slot_has_been_added = true;
                }
            }

            addon->was_inited_in_default_slots = true;
        }

        if (!addon_with_slot_has_been_added)
            break;
    }

    default_addons_was_loaded = true;

    // Динамическая иконка рендерит мировую модель; дефолтные аддоны добавляются здесь, после reload().
    // Любой заспавненный дефолтный аддон меняет состав мешей относительно «голого» ствола после reload().
    if (weapon_inv_icon::IsEnabledForSection(m_section_id.c_str()) && spawned_default_addon_count > 0)
        m_defer_inv_icon_invalidate_after_reload = true;
}

void CWeapon::UpdateAddonsVisibility()
{
    if (GamePersistent().GetHudTuner().is_active())
        return;

    static shared_str wpn_scope = WPN_SCOPE;
    static shared_str wpn_silencer = WPN_SILENCER;
    static shared_str wpn_grenade_launcher = WPN_GRENADE_LAUNCHER;
    static shared_str wpn_grenade_launcher_soc = WPN_GRENADE_LAUNCHER_SOC;

    UpdateHUDAddonsVisibility();

    IKinematics* pWeaponVisual = smart_cast<IKinematics*>(Visual());
    R_ASSERT1_CURE(pWeaponVisual, { return; });

    pWeaponVisual->CalculateBones_Invalidate();

    // Scope uses globalwar-specific logic: ScopeAttachable() respects parent_section,
    // permanent scopes are always visible, and the attachment system can override visibility.
    auto bone_id = pWeaponVisual->LL_BoneID(wpn_scope);
    if (ScopeAttachable() && bone_id != BI_NONE)
    {
        if (IsScopeAttached() || IsScopePermament())
        {
            if (!pWeaponVisual->LL_GetBoneVisible(bone_id))
                pWeaponVisual->LL_SetBoneVisible(bone_id, TRUE, TRUE);
        }
        else
        {
            if (pWeaponVisual->LL_GetBoneVisible(bone_id))
                pWeaponVisual->LL_SetBoneVisible(bone_id, FALSE, TRUE);
        }

        if (bUseAttachmentSystem)
        {
            if (mainScopeSlotIsBusy() && pWeaponVisual->LL_GetBoneVisible(bone_id))
                pWeaponVisual->LL_SetBoneVisible(bone_id, FALSE, TRUE);
            else if (!pWeaponVisual->LL_GetBoneVisible(bone_id)) // only on change, like the calls above
                pWeaponVisual->LL_SetBoneVisible(bone_id, TRUE, TRUE);
        }
    }
    if (m_eScopeStatus == ALife::eAddonDisabled && bone_id != BI_NONE && pWeaponVisual->LL_GetBoneVisible(bone_id))
    {
        pWeaponVisual->LL_SetBoneVisible(bone_id, FALSE, TRUE);
        //      Log("scope", pWeaponVisual->LL_GetBoneVisible       (bone_id));
    }

    // Silencer and grenade launcher use the incoming lambda-based helper.
    const auto checkBone = [this, pWeaponVisual](const shared_str& bone,
        const ALife::EWeaponAddonStatus status, const CSE_ALifeItemWeapon::EWeaponAddonState flag)
    {
        auto bone_id = pWeaponVisual->LL_BoneID(bone);
        if (bone_id == BI_NONE)
            return;

        switch (status)
        {
        case ALife::eAddonAttachable:
            if (0 != (m_flagsAddOnState & flag))
            {
                if (!pWeaponVisual->LL_GetBoneVisible(bone_id))
                    pWeaponVisual->LL_SetBoneVisible(bone_id, TRUE, TRUE);
                break;
            }
            [[fallthrough]];

        case ALife::eAddonDisabled:
            if (pWeaponVisual->LL_GetBoneVisible(bone_id))
                pWeaponVisual->LL_SetBoneVisible(bone_id, FALSE, TRUE);
            break;
        }
    };

    checkBone(wpn_silencer, m_eSilencerStatus, CSE_ALifeItemWeapon::eWeaponAddonSilencer);
    checkBone(wpn_grenade_launcher, m_eGrenadeLauncherStatus, CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher);
    checkBone(wpn_grenade_launcher_soc, m_eGrenadeLauncherStatus, CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher);

    pWeaponVisual->CalculateBones_Invalidate();
    pWeaponVisual->CalculateBones(TRUE);
}

void CWeapon::InitAddons() {}
float CWeapon::CurrentZoomFactor()
{
    // g_3d_scopes 1 (PiP): camera carries 3d_zoom_factor (entry FOV); lens zoom is separate via SVP.
    // g_3d_scopes 2 (overlay): main FOV uses normal scope_zoom_factor — same image feeds the lens.
    if (g_3d_scope_type == 1 && (IsScopeAttached() || IsScopePermament()))
        return m_zoom_params.m_f3dZoomFactor;

    if (IsScopePermament())
        return m_zoom_params.m_fScopeZoomFactor;

    return IsScopeAttached() ? m_zoom_params.m_fScopeZoomFactor : m_zoom_params.m_fIronSightZoomFactor;
};

// Чувствительность мышкии с оружием в руках
float CWeapon::GetControlInertionFactor() const
{
    float fInertionFactor = inherited::GetControlInertionFactor();
    if (IsScopeAttached() && (IsZoomed() || IsSecondZoomed()))
        return m_fScopeInertionFactor;

    return fInertionFactor;
}

void CWeapon::GetZoomData(const float scope_factor, float& delta, float& min_zoom_factor) const
{
    float def_fov = bIsSecondVPZoomPresent() ? 75.0f : g_fov;//float(g_fov);
    float delta_factor_total = def_fov - scope_factor;
    VERIFY(delta_factor_total > 0);
    min_zoom_factor = def_fov - delta_factor_total * m_fZoomMinKoeff;
    delta = (delta_factor_total * (1 - m_fZoomMinKoeff)) / m_fZoomStepCount;
}

void CWeapon::OnZoomSecondIn()
{
    if (IsZoomed())
        m_zoom_params.m_iLatestZoomType = EWeaponLatestZoom::eMainZoom;
    m_zoom_params.m_bIsZoomModeNow = false;
    m_zoom_params.m_bIsZoomSecondModeNow = true;

    m_zoom_params.m_fSecondZoomRotationFactor = 0.f;
    if (m_zoom_params.m_fZoomRotationFactor == 1.f)
        m_zoom_params.m_fZoomRotationFactor = 0.f;

    SetZoomFactor(m_zoom_params.m_fSecondScopeZoomFactor);

    if (m_zoom_params.m_bZoomDofEnabled && !IsScopeAttached())
        GamePersistent().SetEffectorDOF(m_zoom_params.m_ZoomDof);

    if (GetHUDmode())
        GamePersistent().SetPickableEffectorDOF(true);

    PlayCamAnim("cam_anm_aim_in");
    g_player_hud[1]->set_detector_state(EHudStates::eWpnZoomStart);
}

void CWeapon::OnZoomIn()
{
    if (IsSecondZoomed())
        m_zoom_params.m_iLatestZoomType = EWeaponLatestZoom::eSecondZoom;
    m_zoom_params.m_bIsZoomModeNow = true;
    m_zoom_params.m_bIsZoomSecondModeNow = false;

    attachable_hud_item* hi = HudItemData();
    if (m_zoom_params.m_fZoomRotationFactor == 1.f)
        m_zoom_params.m_fZoomRotationFactor = 0.f;

    if (!IsScopeAttached())
        SetZoomFactor(m_fRTZoomFactor);
    else if (!m_zoom_params.m_bUseDynamicZoom)
        SetZoomFactor(CurrentZoomFactor());
    else
    {
        // g_3d_scopes 1 (PiP): the camera FOV is fixed at 3d_zoom_factor; dynamic zoom is driven
        // separately by m_fSecondRTZoomFactor (second VP) and never resets, so always (re)apply 3d_zoom_factor here.
        // g_3d_scopes 2 (overlay) and other modes: main FOV uses scope_zoom_factor via m_fRTZoomFactor.
        // OnZoomOut() saves the last wheel-adjusted value there, so restore it on re-aim.
        if (g_3d_scope_type == 1)
            SetZoomFactor(m_zoom_params.m_f3dZoomFactor);
        else
            SetZoomFactor(m_fRTZoomFactor);
    }

    // Отключаем инерцию (Заменено GetInertionFactor())
    // EnableHudInertion(FALSE);

    if (m_zoom_params.m_bZoomDofEnabled && !IsScopeAttached())
        GamePersistent().SetEffectorDOF(m_zoom_params.m_ZoomDof);

    if (GetHUDmode())
        GamePersistent().SetPickableEffectorDOF(true);

    if (m_zoom_params.m_sUseBinocularVision.size() && (IsScopeAttached() || IsScopePermament()) && nullptr == m_zoom_params.m_pVision)
        m_zoom_params.m_pVision = xr_new<CBinocularsVision>(m_zoom_params.m_sUseBinocularVision /*"wpn_binoc"*/);

    CActor* pA = smart_cast<CActor*>(H_Parent());

    if (pA && (IsScopeAttached() || IsScopePermament()))
    {
        if (psActorFlags.test(AF_PNV_W_SCOPE_DIS) && UseScopeTexture())
        {
            CTorch* pTorch = smart_cast<CTorch*>(pA->inventory().ItemFromSlot(TORCH_SLOT));
            if (pTorch && pTorch->GetNightVisionStatus())
                OnZoomOut();
        }
        else if (m_zoom_params.m_sUseZoomPostprocess.size() && g_3d_scope_type != 1)
        {
            if (NULL == m_zoom_params.m_pNight_vision)
                m_zoom_params.m_pNight_vision = xr_new<CNightVisionEffector>(m_zoom_params.m_sUseZoomPostprocess/*"device_torch"*/);
        }
    }

    PlayCamAnim("cam_anm_aim_in");
    g_player_hud[1]->set_detector_state(EHudStates::eWpnZoomStart);
}

void CWeapon::OnZoomFirstOut()
{
    m_zoom_params.m_iLatestZoomType = EWeaponLatestZoom::eMainZoom;
    OnZoomOut();
}
void CWeapon::OnZoomSecondOut()
{
    m_zoom_params.m_iLatestZoomType = EWeaponLatestZoom::eSecondZoom;
    OnZoomOut();
}
void CWeapon::OnZoomOut()
{
    if (!IsSecondZoomed() || g_3d_scope_type != 1)
        m_fRTZoomFactor = GetZoomFactor(); // Сохраняем текущий динамический зум (для режима 0 и 2 — всегда; для 1 — только при не втором зуме)
    m_zoom_params.m_bIsZoomModeNow = false;
    m_zoom_params.m_bIsZoomSecondModeNow = false;
    m_zoom_params.m_bSwitchBetweenSecondsZooms = false;

    SetZoomFactor(g_fov);
    // Включаем инерцию (также заменено  GetInertionFactor())
    // EnableHudInertion(TRUE);

    GamePersistent().RestoreEffectorDOF();

    if (GetHUDmode())
        GamePersistent().SetPickableEffectorDOF(false);

    ResetSubStateTime();

    xr_delete(m_zoom_params.m_pVision);
    if (m_zoom_params.m_pNight_vision)
    {
        m_zoom_params.m_pNight_vision->Stop(100000.0f, false);
        xr_delete(m_zoom_params.m_pNight_vision);
    }

    PlayCamAnim("cam_anm_aim_out");
    g_player_hud[1]->set_detector_state(EHudStates::eWpnZoomEnd);
}

CUIWindow* CWeapon::ZoomTexture()
{
    CWeaponBinoculars* binoc = smart_cast<CWeaponBinoculars*>(this); 
    if (UseScopeTexture() && binoc)
        return m_UIScope;

    // 2D прицельная сетка только при выключенных 3D прицелах (режим 0); в режимах 1 и 2 — PiP, сетку не показываем
    if (UseScopeTexture() && g_3d_scope_type == 0)
        return m_UIScope;
    return nullptr;
}

void CWeapon::SwitchState(u32 S)
{
    if (OnClient())
        return;

#ifndef MASTER_GOLD
    if (bDebug)
    {
        Msg("---Server is going to send GE_WPN_STATE_CHANGE to [%d], weapon_section[%s], parent[%s]", S,
            cNameSect().c_str(), H_Parent() ? H_Parent()->cName().c_str() : "NULL Parent");
    }
#endif // #ifndef MASTER_GOLD

    SetNextState(S);
    if (AlwaysTheCrow())
        MakeMeCrow();
    if (CHudItem::object().Local() && !CHudItem::object().getDestroy() && m_pInventory && OnServer())
    {
        // !!! Just single entry for given state !!!
        NET_Packet P;
        CHudItem::object().u_EventGen(P, GE_WPN_STATE_CHANGE, CHudItem::object().ID());
        P.w_u8(u8(S));
        P.w_u8(u8(m_sub_state));
        P.w_u8(m_ammoType);
        P.w_u8(u8(iAmmoElapsed & 0xff));
        P.w_u8(m_set_next_ammoType_on_reload);
        CHudItem::object().u_EventSend(P, net_flags(TRUE, TRUE, FALSE, TRUE));
    }
}

void CWeapon::OnMagazineEmpty() { VERIFY((u32)iAmmoElapsed == m_magazine.size()); }
void CWeapon::reinit()
{
    CShootingObject::reinit();
    CHudItemObject::reinit();
}

void CWeapon::reload(LPCSTR section)
{
    CShootingObject::reload(section);
    CHudItemObject::reload(section);

    m_can_be_strapped = true;
    m_strapped_mode = false;
    b_forceIconUpdate = true;

    if (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonScope)
        UpdateAddonsOffset();

    if (pSettings->line_exist(section, "strap_bone0"))
        m_strap_bone0 = pSettings->r_string(section, "strap_bone0");
    else
        m_can_be_strapped = false;

    if (pSettings->line_exist(section, "strap_bone1"))
        m_strap_bone1 = pSettings->r_string(section, "strap_bone1");
    else
        m_can_be_strapped = false;

    m_eScopeStatus = (ALife::EWeaponAddonStatus)pSettings->r_s32(section, "scope_status");
    m_eSilencerStatus = (ALife::EWeaponAddonStatus)pSettings->r_s32(section, "silencer_status");
    m_eGrenadeLauncherStatus = (ALife::EWeaponAddonStatus)pSettings->r_s32(section, "grenade_launcher_status");

    if (pSettings->line_exist(section, "scopes"))
    {
        pcstr scopes = pSettings->r_string(section, "scopes");
        if (scopes && xr_strcmp(scopes, "") != 0 && xr_strcmp(scopes, "none") != 0)
            m_eScopeStatus = ALife::EWeaponAddonStatus::eAddonAttachable;
    }

    if (!bUseAttachmentSystem)
        m_zoom_params.m_bZoomSecondEnabled = READ_IF_EXISTS(pSettings, r_bool, section, "use_alt_aim_hud", false);
    m_zoom_params.m_fZoomRotateTime = READ_IF_EXISTS(pSettings, r_float, section, "zoom_rotate_time", ROTATION_TIME);

    bUseAltScope = !!bLoadAltScopesParams(section);
    bLoadzCollimatorScopesParams(section);

    if (!bUseAltScope)
        LoadOriginalScopesParams(section);

    if (m_eSilencerStatus == ALife::eAddonAttachable)
    {
        m_sSilencerName = pSettings->r_string(section, "silencer_name");
        m_iSilencerX = pSettings->r_s32(section, "silencer_x");
        m_iSilencerY = pSettings->r_s32(section, "silencer_y");
    }

    if (m_eGrenadeLauncherStatus == ALife::eAddonAttachable)
    {
        m_sGrenadeLauncherName = pSettings->r_string(section, "grenade_launcher_name");
        m_iGrenadeLauncherX = pSettings->r_s32(section, "grenade_launcher_x");
        m_iGrenadeLauncherY = pSettings->r_s32(section, "grenade_launcher_y");
    }

    UpdateAltScope();

    if (m_eScopeStatus == ALife::eAddonAttachable)
    {
        m_addon_holder_range_modifier =
            READ_IF_EXISTS(pSettings, r_float, GetScopeName(), "holder_range_modifier", m_holder_range_modifier);
        m_addon_holder_fov_modifier =
            READ_IF_EXISTS(pSettings, r_float, GetScopeName(), "holder_fov_modifier", m_holder_fov_modifier);
    }
    else
    {
        m_addon_holder_range_modifier = m_holder_range_modifier;
        m_addon_holder_fov_modifier = m_holder_fov_modifier;
    }

    {
        Fvector pos, ypr;
        pos = pSettings->r_fvector3(section, "position");
        ypr = pSettings->r_fvector3(section, "orientation");
        ypr.mul(PI / 180.f);

        m_Offset.setHPB(ypr.x, ypr.y, ypr.z);
        m_Offset.translate_over(pos);
    }

    m_StrapOffset = m_Offset;
    if (pSettings->line_exist(section, "strap_position") && pSettings->line_exist(section, "strap_orientation"))
    {
        Fvector pos, ypr;
        pos = pSettings->r_fvector3(section, "strap_position");
        ypr = pSettings->r_fvector3(section, "strap_orientation");
        ypr.mul(PI / 180.f);

        m_StrapOffset.setHPB(ypr.x, ypr.y, ypr.z);
        m_StrapOffset.translate_over(pos);
    }
    else
        m_can_be_strapped = false;

    m_ef_main_weapon_type = READ_IF_EXISTS(pSettings, r_u32, section, "ef_main_weapon_type", u32(-1));
    m_ef_weapon_type = READ_IF_EXISTS(pSettings, r_u32, section, "ef_weapon_type", u32(-1));

    string64 base_hud_sect;
    string128 val_name;
    string64 _prefix;

    const bool is_16x9 = UICore::is_widescreen();
    xr_sprintf(_prefix, "%s", is_16x9 ? "_16x9" : "");
    xr_sprintf(base_hud_sect, "%s_hud", section);

    if (pSettings->line_exist(section, "hud"))
        xr_sprintf(base_hud_sect, "%s", pSettings->r_string(section, "hud"));

    m_hands_offset[0][0].set(0, 0, 0);
    m_hands_offset[1][0].set(0, 0, 0);

    if (!bUseAttachmentSystem)
    {
        strconcat(sizeof(val_name), val_name, "aim_hud_offset_alt_pos", _prefix);
        if (pSettings->line_exist(hud_sect, val_name))
            m_hands_offset[0][1] = pSettings->r_fvector3(hud_sect, val_name);
        else if (pSettings->line_exist(base_hud_sect, val_name))
            m_hands_offset[0][1] = pSettings->r_fvector3(base_hud_sect, val_name);
        strconcat(sizeof(val_name), val_name, "aim_hud_offset_alt_rot", _prefix);
        if (pSettings->line_exist(hud_sect, val_name))
            m_hands_offset[1][1] = pSettings->r_fvector3(hud_sect, val_name);
        else if (pSettings->line_exist(base_hud_sect, val_name))
            m_hands_offset[1][1] = pSettings->r_fvector3(base_hud_sect, val_name);
    }

    LoadCurrentScopeParams(m_section_id.c_str());

    if (m_defer_inv_icon_invalidate_after_reload)
    {
        m_defer_inv_icon_invalidate_after_reload = false;
        InvalidateDynamicInventoryIcons();
    }
}

void CWeapon::create_physic_shell() { CPhysicsShellHolder::create_physic_shell(); }
bool CWeapon::ActivationSpeedOverriden(Fvector& dest, bool clear_override)
{
    if (m_activation_speed_is_overriden)
    {
        if (clear_override)
        {
            m_activation_speed_is_overriden = false;
        }

        dest = m_overriden_activation_speed;
        return true;
    }

    return false;
}

void CWeapon::SetActivationSpeedOverride(Fvector const& speed)
{
    m_overriden_activation_speed = speed;
    m_activation_speed_is_overriden = true;
}

void CWeapon::activate_physic_shell()
{
    UpdateXForm();
    CPhysicsShellHolder::activate_physic_shell();
}

void CWeapon::setup_physic_shell() { CPhysicsShellHolder::setup_physic_shell(); }
int g_iWeaponRemove = 1;

bool CWeapon::NeedToDestroyObject() const
{
    if (GameID() == eGameIDSingle)
        return false;
    if (Remote())
        return false;
    if (H_Parent())
        return false;
    if (g_iWeaponRemove == -1)
        return false;
    if (g_iWeaponRemove == 0)
        return true;
    if (TimePassedAfterIndependant() > m_dwWeaponRemoveTime)
        return true;

    return false;
}

ALife::_TIME_ID CWeapon::TimePassedAfterIndependant() const
{
    if (!H_Parent() && m_dwWeaponIndependencyTime != 0)
        return Level().timeServer() - m_dwWeaponIndependencyTime;
    else
        return 0;
}

bool CWeapon::can_kill() const
{
    if (GetSuitableAmmoTotal(true) || m_ammoTypes.empty())
        return (true);

    return (false);
}

CInventoryItem* CWeapon::can_kill(CInventory* inventory) const
{
    if (GetAmmoElapsed() || m_ammoTypes.empty())
        return (const_cast<CWeapon*>(this));

    TIItemContainer::iterator I = inventory->m_all.begin();
    TIItemContainer::iterator E = inventory->m_all.end();
    for (; I != E; ++I)
    {
        CInventoryItem* inventory_item = smart_cast<CInventoryItem*>(*I);
        if (!inventory_item)
            continue;

        xr_vector<shared_str>::const_iterator i =
            std::find(m_ammoTypes.begin(), m_ammoTypes.end(), inventory_item->object().cNameSect());
        if (i != m_ammoTypes.end())
            return (inventory_item);
    }

    return (nullptr);
}

const CInventoryItem* CWeapon::can_kill(const xr_vector<const CGameObject*>& items) const
{
    if (m_ammoTypes.empty())
        return (this);

    xr_vector<const CGameObject*>::const_iterator I = items.begin();
    xr_vector<const CGameObject*>::const_iterator E = items.end();
    for (; I != E; ++I)
    {
        const CInventoryItem* inventory_item = smart_cast<const CInventoryItem*>(*I);
        if (!inventory_item)
            continue;

        xr_vector<shared_str>::const_iterator i =
            std::find(m_ammoTypes.begin(), m_ammoTypes.end(), inventory_item->object().cNameSect());
        if (i != m_ammoTypes.end())
            return (inventory_item);
    }

    return (nullptr);
}

bool CWeapon::ready_to_kill() const
{
	//Alundaio
    const auto io = smart_cast<const CInventoryOwner*>(H_Parent());
	if (!io)
		return false;

	if (!io->inventory().ActiveItem() || io->inventory().ActiveItem()->object().ID() != ID())
		return false;
	//-Alundaio
    return (
        !IsMisfire() && ((GetState() == eIdle) || (GetState() == eFire) || (GetState() == eFire2)) && GetAmmoElapsed());
}

void _inertion(float& _val_cur, const float& _val_trgt, const float& _friction)
{
    float friction_i = 1.f - _friction;
    _val_cur = _val_cur * _friction + _val_trgt * friction_i;
}

float _lerp(const float& _val_a, const float& _val_b, const float& _factor)
{
    return (_val_a * (1.0 - _factor)) + (_val_b * _factor);
}

// Smootherstep: zero velocity at both ends, no start jerk and no end snap.
static float aim_ease(float t)
{
    clamp(t, 0.f, 1.f);
    return t * t * t * (t * (t * 6.f - 15.f) + 10.f);
}

// Same rotation order as the hands offset in UpdateHudAdditional: X, then Y, then Z, then translation.
static void make_hud_offset_matrix(Fmatrix& m, const Fvector& rot, const Fvector& offs)
{
    Fmatrix r;
    m.identity();
    m.rotateX(rot.x);
    r.identity();
    r.rotateY(rot.y);
    m.mulA_43(r);
    r.identity();
    r.rotateZ(rot.z);
    m.mulA_43(r);
    m.translate_over(offs);
}

// A27: what the camera ray hit must not raise the barrel: a living creature (no raise in front of an NPC), a passable
// static material (bushes, nets: the HUD ray stops on them, the OGSR near-wall ray passes them) or nothing at all
static bool nearwall_pose_ignores(const collide::rq_result& RQ)
{
    if (RQ.O)
    {
        CEntityAlive* alive = smart_cast<CEntityAlive*>(RQ.O);
        return alive && alive->g_Alive();
    }
    if (RQ.element < 0)
        return true;
    const CDB::TRI* T = Level().ObjectSpace.GetStaticTris() + RQ.element;
    const SGameMtl* mtl = GMLib.GetMaterialByIdx(T->material);
    return mtl && mtl->Flags.is(SGameMtl::flPassable);
}

// A27 (plans/addons_gwd_wave/engine_a27_weapon_handling.md). Two HUD poses blended on top of the aim pose:
// - near a wall: the barrel goes up as the camera ray (the same one GetHudFov uses) gets shorter than nearwall_dist_max;
//   living creatures and passable materials do not count, nor the floor when looking steeply down (crouch);
//   while the pose is on, GetHudFov does not shrink the HUD FOV (one "raise" only);
// - on sprint: the weapon is lowered when it has no anm_idle_sprint of its own (with the animation it stays as before).
// Both fade out while aiming and are off while the HUD tuner is open (it edits the raw hands offsets).
bool CWeapon::NearWallPoseActive() const { return g_hud_nearwall_pose && m_nearwall_pose_on; }

void CWeapon::UpdateHandlingPose(CActor* actor, Fmatrix& trans)
{
    // The factors move once per frame: the HUD may be updated more than once in a frame
    const float dt = m_handling_pose_frame == Device.dwFrame ? 0.f : Device.fTimeDelta;
    m_handling_pose_frame = Device.dwFrame;

    const auto move_toward = [](float& value, float target, float step) {
        if (value < target)
            value = _min(value + step, target);
        else if (value > target)
            value = _max(value - step, target);
    };

    const bool view_owner = Level().CurrentViewEntity() == H_Parent();
    const bool tuner = GamePersistent().GetHudTuner().is_active();
    const bool aiming = IsZoomed() || IsSecondZoomed();

    float sprint_target = 0.f;
    if (g_hud_sprint_lower && view_owner && !tuner && !aiming && GetState() == eIdle &&
        (actor->MovingState() & mcSprint) && !isHUDAnimationExist("anm_idle_sprint", true))
        sprint_target = 1.f;
    move_toward(m_sprint_lower_k, sprint_target, dt / _max(m_sprint_lower_time, EPS));

    float wall_target = 0.f;
    // looking steeply down (about 37 degrees and more) the ray meets the floor under the feet, not a wall
    if (NearWallPoseActive() && view_owner && !tuner && m_nearwall_dist_max > m_nearwall_dist_min + EPS &&
        Device.vCameraDirection.y > -0.6f)
    {
        const collide::rq_result& RQ = HUD().GetCurrentRayQuery();
        if (RQ.range < m_nearwall_dist_max && !nearwall_pose_ignores(RQ))
        {
            const float dist = _max(RQ.range, m_nearwall_dist_min);
            wall_target = 1.f - (dist - m_nearwall_dist_min) / (m_nearwall_dist_max - m_nearwall_dist_min);
            clamp(wall_target, 0.f, 1.f);
        }
    }
    // Ease-out: exponential approach, frame-rate independent. Starts as fast as the old linear move (1 / time per
    // second) and slows down near the target, so the end of the raise / drop settles softly instead of snapping.
    // ~95% of the way in 3 * m_nearwall_pose_time, snapped to the target once the rest is invisible.
    if (dt > 0.f)
    {
        const float follow = 1.f - std::exp(-dt / _max(m_nearwall_pose_time, EPS));
        m_nearwall_pose_k += (wall_target - m_nearwall_pose_k) * follow;
        if (_abs(wall_target - m_nearwall_pose_k) < 0.001f)
            m_nearwall_pose_k = wall_target;
    }

    // Aiming wins: both poses fade with the hip -> sight transition
    const float aim = _max(m_zoom_params.m_fZoomRotationFactor, m_zoom_params.m_fSecondZoomRotationFactor);
    const float free_k = 1.f - clampr(aim, 0.f, 1.f);
    const float ks = m_sprint_lower_k * free_k;
    const float kw = m_nearwall_pose_k * free_k;
    if (ks <= EPS && kw <= EPS)
        return;

    Fvector offs, rot;
    offs.mul(m_sprint_lower_hud_offset, ks).mad(m_nearwall_target_hud_offset, kw);
    rot.mul(m_sprint_lower_hud_rotate, ks).mad(m_nearwall_target_hud_rotate, kw);

    Fmatrix pose;
    make_hud_offset_matrix(pose, rot, offs);
    trans.mulB_43(pose);
}

void CWeapon::UpdateHudAdditional(Fmatrix& trans)
{
    // Сбрасываем до любого из выходов ниже: поза покоя ЛЦУ читает это поле каждый кадр
    // и не должна получить значение прошлого кадра.
    m_hud_zoom_offset.identity();

    CActor* pActor = smart_cast<CActor*>(H_Parent());
    if (!pActor)
        return;

    attachable_hud_item* hi = HudItemData();
    R_ASSERT(hi);

    u8 idx = GetCurrentHudOffsetIdx();
    float m_fZoomRotateTime = m_zoom_params.m_fZoomRotateTime;
    float t = m_zoom_params.m_fZoomRotationFactor;
    bool not_calc_z_offset = false;

    if (IsZoomSecondEnabled() && IsSecondZoomed())
    {
        t = m_zoom_params.m_fSecondZoomRotationFactor;
        not_calc_z_offset = true;
    }

    //============= Поворот ствола во время аима =============//
    // Progress of the hip -> sight transition, used to trigger the settle wobble (mode 1).
    const float aim_progress = _max(m_zoom_params.m_fZoomRotationFactor, m_zoom_params.m_fSecondZoomRotationFactor);

    if (g_hud_aim_transition_mode == 2)
    {
        // Port of xray-monolith CWeapon::InterpolateOffset / InterpolateHudRotation: every frame the HUD
        // covers a fixed fraction of the remaining way to the target pose (position - lerp, rotation -
        // quaternion slerp). Fast start, long soft deceleration near the target, a changed target (aim
        // cancelled mid-way, sight switched) is simply chased from the current pose. No arc, no settle.
        const bool second_aim = IsZoomSecondEnabled() && IsSecondZoomed();
        const bool aiming = IsZoomed() || second_aim;
        const bool use_second = second_aim ||
            (!IsZoomed() && m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eSecondZoom);

        Fvector target_offs = { 0.f, 0.f, 0.f };
        Fvector target_rot = { 0.f, 0.f, 0.f };
        if (aiming)
        {
            target_offs = use_second ? m_hands_offset[0][1] : hi->m_measures.m_hands_offset[0][1];
            target_rot = use_second ? m_hands_offset[1][1] : hi->m_measures.m_hands_offset[1][1];
        }

        // Same X, Y, Z composition as the legacy path; rotation is interpolated as an orientation.
        Fmatrix target_m;
        make_hud_offset_matrix(target_m, target_rot, Fvector().set(0.f, 0.f, 0.f));
        Fquaternion target_q;
        target_q.set(target_m);
        target_q.normalize();

        float factor = Device.fTimeDelta / _max(m_fZoomRotateTime, EPS);
        if (m_aim_lerp_frame == Device.dwFrame)
            factor = 0.f; // already interpolated this frame
        else if (!m_aim_lerp_valid || Device.dwFrame - m_aim_lerp_frame > 1)
        {
            // HUD was not updated last frame (weapon hidden, etc.): do not animate from a stale pose.
            m_aim_lerp_offs = target_offs;
            m_aim_lerp_rot.set(target_q);
            m_aim_lerp_valid = true;
        }
        m_aim_lerp_frame = Device.dwFrame;

        // monolith: clampr(factor * 2.5f, 0.f, 1.f)
        const float k = clampr(factor * g_hud_aim_lerp_speed, 0.f, 1.f);

        // Curved path: X (towards the screen center) and Y (up to the eye) get different rates, so the
        // HUD first moves sideways and rises later. On the way back the rates are swapped: the HUD first
        // drops and then moves aside, so it returns along the same bent path instead of a loop.
        // Both multipliers 1.0 - straight line as in xray-monolith.
        const float lead = aiming ? g_hud_aim_curve_lead : g_hud_aim_curve_lag;
        const float lag = aiming ? g_hud_aim_curve_lag : g_hud_aim_curve_lead;
        const Fvector axis_k = {
            clampr(factor * g_hud_aim_lerp_speed * lead, 0.f, 1.f),
            clampr(factor * g_hud_aim_lerp_speed * lag, 0.f, 1.f),
            k };

        if (target_offs.similar(m_aim_lerp_offs, EPS))
            m_aim_lerp_offs.set(target_offs);
        else
        {
            for (int i = 0; i < 3; ++i)
                m_aim_lerp_offs[i] += (target_offs[i] - m_aim_lerp_offs[i]) * axis_k[i];
        }

        Fquaternion blended;
        blended.slerp(m_aim_lerp_rot, target_q, k);
        blended.normalize();
        if (blended.cmp(target_q, EPS))
            m_aim_lerp_rot.set(target_q);
        else
            m_aim_lerp_rot.set(blended);

        // Keep the legacy intermediate position in sync (used by the sight switch branches of mode 0/1).
        m_tmp_offs = m_aim_lerp_offs;

        Fmatrix hud_rotation;
        hud_rotation.rotation(m_aim_lerp_rot);
        hud_rotation.translate_over(m_aim_lerp_offs);
        trans.mulB_43(hud_rotation);

        // Laser designator rest pose follows the real (smoothed) aim offset, see the comment in the
        // legacy branch below.
        m_hud_zoom_offset.set(hud_rotation);

        // Gameplay factors (FOV, inertia, strafe, SVP) stay linear in time as before (same as monolith).
        if (pActor->IsZoomAimingMode())
            m_zoom_params.m_fZoomRotationFactor += Device.fTimeDelta / m_fZoomRotateTime;
        else
            m_zoom_params.m_fZoomRotationFactor -= Device.fTimeDelta / m_fZoomRotateTime;

        if (pActor->IsZoomAimingMode() && IsSecondZoomed())
            m_zoom_params.m_fSecondZoomRotationFactor += Device.fTimeDelta / m_fZoomRotateTime;
        else
            m_zoom_params.m_fSecondZoomRotationFactor -= Device.fTimeDelta / m_fZoomRotateTime;

        clamp(m_zoom_params.m_fZoomRotationFactor, 0.f, 1.f);
        clamp(m_zoom_params.m_fSecondZoomRotationFactor, 0.f, 1.f);
    }
    else if (((IsZoomed() || IsSecondZoomed()) && t <= 1.f) || ((!IsZoomed() || !IsSecondZoomed()) && t > 0.f))
    {
        Fvector curr_offs;
        Fvector curr_rot;

        float curve;
        if (g_hud_aim_transition_mode != 0)
        {
            // One symmetric curve for both directions: the value depends only on t, so cancelling
            // the aim mid-transition continues from the same pose instead of jumping between curves.
            curve = aim_ease(t);
        }
        else
        {
            float out = 1.f - powf(1.f - t, 0.5f);
            float in = 1.f - powf(1.f - t, 3.0f);
            if (in > 1.f)
                in = 1.f;
            curve = out;
            if ((IsZoomed() || IsSecondZoomed()))
                curve = in;
        }

        // True for hip <-> sight branches (the arc is skipped when switching between sights).
        bool hip_aim_transition = true;

        // Из дефолтного состояния в первичный зум
        if ((IsZoomed() || (!IsSecondZoomed() && m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eMainZoom)) && (m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::noZoom || m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eMainZoom))
        {
            curr_offs = hi->m_measures.m_hands_offset[0][idx]; //pos,aim
            curr_rot = hi->m_measures.m_hands_offset[1][idx]; //rot,aim

            curr_offs.mul(curve);
            curr_rot.mul(curve);
        }
        // Из дефолтного состояния во вторичный зум
        else if (IsZoomSecondEnabled() && !IsZoomed() && (IsSecondZoomed() || m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eSecondZoom) && (m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::noZoom || m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eSecondZoom) && !m_zoom_params.m_bSwitchBetweenSecondsZooms)
        {
            curr_offs = m_hands_offset[0][idx]; //pos,aim
            curr_rot = m_hands_offset[1][idx]; //rot,aim

            curr_offs.mul(curve);
            curr_rot.mul(curve);
        }
        // Из первичного зума во вторичный зум
        else if (IsZoomSecondEnabled() && IsSecondZoomed() && (m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eMainZoom || m_zoom_params.m_bSwitchBetweenSecondsZooms))
        {
            hip_aim_transition = false;
            Fvector curr_offs1, curr_rot1;
            curr_offs1 = curr_offs = m_tmp_offs;
            curr_rot1 = curr_rot = m_tmp_rot;

            curr_offs1.sub(m_hands_offset[0][idx]);
            curr_rot1.sub(m_hands_offset[1][idx]);

            curr_offs1.mul(curve);
            curr_rot1.mul(curve);

            curr_offs.sub(curr_offs1);
            curr_rot.sub(curr_rot1);
        }
        // Из вторичного зума в первичный зум
        else if (IsZoomed() && m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eSecondZoom)
        {
            hip_aim_transition = false;
            Fvector curr_offs1, curr_rot1;
            curr_offs1 = curr_offs = m_tmp_offs;
            curr_rot1 = curr_rot = m_tmp_rot;

            curr_offs1.sub(hi->m_measures.m_hands_offset[0][idx]);
            curr_rot1.sub(hi->m_measures.m_hands_offset[1][idx]);

            curr_offs1.mul(curve);
            curr_rot1.mul(curve);

            curr_offs.sub(curr_offs1);
            curr_rot.sub(curr_rot1);
        }
        // Из зума в дефолтное состояние
        else
        {
            if (m_zoom_params.m_iLatestZoomType == EWeaponLatestZoom::eSecondZoom)
            {
                curr_offs = m_hands_offset[0][idx]; //pos,aim
                curr_rot = m_hands_offset[1][idx]; //rot,aim
            }
            else
            {
                curr_offs = hi->m_measures.m_hands_offset[0][idx];
                curr_rot = hi->m_measures.m_hands_offset[1][idx];
            }

            curr_offs.mul(curve);
            curr_rot.mul(curve);
        }

        // Сохраняем промежуточные значения для плавного перехода из промежуточной позиции худа в другой зум
        m_tmp_offs = curr_offs; //pos,aim
        m_tmp_rot = curr_rot; //rot,aim

        Fmatrix hud_rotation;
        hud_rotation.identity();
        hud_rotation.rotateX(curr_rot.x);

        Fmatrix hud_rotation_y;
        hud_rotation_y.identity();
        hud_rotation_y.rotateY(curr_rot.y);
        hud_rotation.mulA_43(hud_rotation_y);

        hud_rotation_y.identity();
        hud_rotation_y.rotateZ(curr_rot.z);
        hud_rotation.mulA_43(hud_rotation_y);

        hud_rotation.translate_over(curr_offs);
        trans.mulB_43(hud_rotation);

        // Смещение прицеливания входит в позу покоя ЛЦУ: точка должна оставаться в центре
        // экрана и от бедра, и в прицеле, и во время перехода между ними. Здесь это именно
        // aim-оффсет худа (m_hands_offset[..][idx] с учётом кривой перехода) - стрейф и
        // инерция ниже по функции в позу покоя НЕ входят, это анимация.
        m_hud_zoom_offset.set(hud_rotation);

        // Arc of the hip <-> sight transition: bump is 0 at both ends, so rest and aim poses stay intact.
        // Applied after m_hud_zoom_offset was captured: it is animation (like strafe), not part of the
        // rest pose, otherwise the laser designator rest point would wobble with it.
        if (g_hud_aim_transition_mode != 0 && hip_aim_transition && !gw_bodycam_motion::active())
        {
            const float bump = _sin(PI * clampr(curve, 0.f, 1.f));
            if (bump > EPS)
            {
                Fvector arc_offs = g_hud_aim_arc_offset;
                arc_offs.mul(bump);
                Fvector arc_rot = { deg2rad(g_hud_aim_arc_pitch), 0.f, deg2rad(g_hud_aim_arc_roll) };
                arc_rot.mul(bump);

                Fmatrix arc_m;
                make_hud_offset_matrix(arc_m, arc_rot, arc_offs);
                trans.mulB_43(arc_m);
            }
        }

        if (pActor->IsZoomAimingMode())
            m_zoom_params.m_fZoomRotationFactor += Device.fTimeDelta / m_fZoomRotateTime;
        else
            m_zoom_params.m_fZoomRotationFactor -= Device.fTimeDelta / m_fZoomRotateTime;

        if (pActor->IsZoomAimingMode() && IsSecondZoomed())
            m_zoom_params.m_fSecondZoomRotationFactor += Device.fTimeDelta / m_fZoomRotateTime;
        else
            m_zoom_params.m_fSecondZoomRotationFactor -= Device.fTimeDelta / m_fZoomRotateTime;

        clamp(m_zoom_params.m_fZoomRotationFactor, 0.f, 1.f);
        clamp(m_zoom_params.m_fSecondZoomRotationFactor, 0.f, 1.f);
    }

    // Settle wobble: a short damped nod right after the HUD reaches the sight (gives the weapon weight).
    // Like the arc it is cosmetic and is not included into m_hud_zoom_offset.
    {
        // Mode 1 only: mode 2 is a pure port of xray-monolith, which has no settle wobble.
        constexpr float settle_trigger = 0.98f;
        const bool settle_enabled = g_hud_aim_transition_mode == 1 && g_hud_aim_settle_time > EPS;
        if (settle_enabled && pActor->IsZoomAimingMode())
        {
            if (aim_progress >= settle_trigger && m_fPrevAimProgress < settle_trigger)
                m_fAimSettleTimer = 0.f;
        }
        else
            m_fAimSettleTimer = -1.f;
        m_fPrevAimProgress = aim_progress;

        if (m_fAimSettleTimer >= 0.f && !gw_bodycam_motion::active())
        {
            const float u = m_fAimSettleTimer / g_hud_aim_settle_time; // 0..1 over the settle window
            // Envelope: soft attack (no kick on the first frame), exponential decay and a (1-u)^2 tail,
            // so the wobble reaches exactly zero with zero velocity at the end of the window (no pop).
            const float attack = aim_ease(u / 0.15f);
            const float tail = (1.f - u) * (1.f - u);
            const float env = attack * expf(-g_hud_aim_settle_damping * u) * tail;
            const float k = env * _sin(PI_MUL_2 * g_hud_aim_settle_freq * m_fAimSettleTimer);

            // Mostly sideways sway: yaw + roll + lateral shift; pitch is optional (0 by default).
            const Fvector settle_rot = { deg2rad(g_hud_aim_settle_pitch) * k, deg2rad(g_hud_aim_settle_yaw) * k,
                deg2rad(g_hud_aim_settle_roll) * k };
            const Fvector settle_offs = { g_hud_aim_settle_offset_x * k, 0.f, 0.f };

            Fmatrix settle_m;
            make_hud_offset_matrix(settle_m, settle_rot, settle_offs);
            trans.mulB_43(settle_m);

            m_fAimSettleTimer += Device.fTimeDelta;
            if (m_fAimSettleTimer >= g_hud_aim_settle_time)
                m_fAimSettleTimer = -1.f;
        }
    }

    if (!IsZoomed() && !IsSecondZoomed() && m_zoom_params.m_fZoomRotationFactor == 0.f)
        m_zoom_params.m_iLatestZoomType = EWeaponLatestZoom::noZoom;

    if (gw_bodycam_motion::active())
    {
        gw_bodycam_motion::hud(pActor,this,trans);
        return;
    }

    // A27: near-wall pose and sprint lowering, on top of the aim pose (they fade out while aiming)
    UpdateHandlingPose(pActor, trans);

    //============= Подготавливаем общие переменные =============//

    clamp(idx, u8(0), u8(1));
    bool bForAim = (idx == 1);

    float fInertiaPower = GetInertionPowerFactor();

    float fYMag = pActor->fFPCamYawMagnitude;
    float fPMag = pActor->fFPCamPitchMagnitude;

    static float fAvgTimeDelta = Device.fTimeDelta;
    _inertion(fAvgTimeDelta, Device.fTimeDelta, 0.8f);

    //======== Проверяем доступность инерции и стрейфа ========//
    if (!g_player_hud[0]->inertion_allowed())
        return;

    //============= Боковой стрейф с оружием =============//
    float fStrafeMaxTime = m_strafe_offset[2][idx].y; // Макс. время в секундах, за которое мы наклонимся из центрального положения
    if (fStrafeMaxTime <= EPS)
        fStrafeMaxTime = 0.01f;

    float fStepPerUpd = fAvgTimeDelta / fStrafeMaxTime; // Величина изменение фактора поворота

    // Добавляем боковой наклон от движения камеры
    float fCamReturnSpeedMod = 1.5f; // Восколько ускоряем нормализацию наклона, полученного от движения камеры (только от бедра)
    // Высчитываем минимальную скорость поворота камеры для начала инерции
    float fStrafeMinAngle = _lerp(
        m_strafe_offset[3][0].y,
        m_strafe_offset[3][1].y,
        m_zoom_params.m_fZoomRotationFactor);

    // Высчитываем мксимальный наклон от поворота камеры
    float fCamLimitBlend = _lerp(
        m_strafe_offset[3][0].x,
        m_strafe_offset[3][1].x,
        m_zoom_params.m_fZoomRotationFactor);

    // Считаем стрейф от поворота камеры
    if (abs(fYMag) > (m_fLR_CameraFactor == 0.0f ? fStrafeMinAngle : 0.0f))
    { //--> Камера крутится по оси Y
        m_fLR_CameraFactor -= (fYMag * 0.025f);

        clamp(m_fLR_CameraFactor, -fCamLimitBlend, fCamLimitBlend);
    }
    else
    { //--> Камера не поворачивается - убираем наклон
        if (m_fLR_CameraFactor < 0.0f)
        {
            m_fLR_CameraFactor += fStepPerUpd * (bForAim ? 1.0f : fCamReturnSpeedMod);
            clamp(m_fLR_CameraFactor, -fCamLimitBlend, 0.0f);
        }
        else
        {
            m_fLR_CameraFactor -= fStepPerUpd * (bForAim ? 1.0f : fCamReturnSpeedMod);
            clamp(m_fLR_CameraFactor, 0.0f, fCamLimitBlend);
        }
    }
    // Добавляем боковой наклон от ходьбы вбок
    float fChangeDirSpeedMod = 3; // Восколько быстро меняем направление направление наклона, если оно в другую сторону от текущего

    u32 iMovingState = pActor->MovingState();
    if ((iMovingState & mcLStrafe) != 0)
    { // Движемся влево
        float fVal = (m_fLR_MovingFactor > 0.f ? fStepPerUpd * fChangeDirSpeedMod : fStepPerUpd);
        m_fLR_MovingFactor -= fVal;
    }
    else if ((iMovingState & mcRStrafe) != 0)
    { // Движемся вправо
        float fVal = (m_fLR_MovingFactor < 0.f ? fStepPerUpd * fChangeDirSpeedMod : fStepPerUpd);
        m_fLR_MovingFactor += fVal;
    }
    else
    { // Двигаемся в любом другом направлении - плавно убираем наклон
        if (m_fLR_MovingFactor < 0.0f)
        {
            m_fLR_MovingFactor += fStepPerUpd;
            clamp(m_fLR_MovingFactor, -1.0f, 0.0f);
        }
        else
        {
            m_fLR_MovingFactor -= fStepPerUpd;
            clamp(m_fLR_MovingFactor, 0.0f, 1.0f);
        }
    }

    clamp(m_fLR_MovingFactor, -1.0f, 1.0f); // Фактор боковой ходьбы не должен превышать эти лимиты

    // Вычисляем и нормализируем итоговый фактор наклона
    float fLR_Factor = m_fLR_MovingFactor + (m_fLR_CameraFactor * fInertiaPower);
    clamp(fLR_Factor, -1.0f, 1.0f); // Фактор боковой ходьбы не должен превышать эти лимиты

    // Производим наклон ствола для нормального режима и аима
    for (int _idx = 0; _idx <= 1; _idx++)//<-- Для плавного перехода
    {
        bool bEnabled = (m_strafe_offset[2][_idx].x != 0.0f);
        if (!bEnabled)
            continue;

        Fvector curr_offs, curr_rot;

        // Смещение позиции худа в стрейфе
        curr_offs = m_strafe_offset[0][_idx]; //pos
        curr_offs.mul(fLR_Factor);                   // Умножаем на фактор стрейфа

        // Поворот худа в стрейфе
        curr_rot = m_strafe_offset[1][_idx]; //rot
        curr_rot.mul(-PI / 180.f);                          // Преобразуем углы в радианы
        curr_rot.mul(fLR_Factor);                   // Умножаем на фактор стрейфа

        // Мягкий переход между бедром \ прицелом
        if (_idx == 0)
        { // От бедра
            curr_offs.mul(1.f - m_zoom_params.m_fZoomRotationFactor);
            curr_rot.mul(1.f - m_zoom_params.m_fZoomRotationFactor);
        }
        else
        { // Во время аима
            curr_offs.mul(m_zoom_params.m_fZoomRotationFactor);
            curr_rot.mul(m_zoom_params.m_fZoomRotationFactor);
        }

        Fmatrix hud_rotation;
        Fmatrix hud_rotation_y;

        hud_rotation.identity();
        hud_rotation.rotateX(curr_rot.x);

        hud_rotation_y.identity();
        hud_rotation_y.rotateY(curr_rot.y);
        hud_rotation.mulA_43(hud_rotation_y);

        hud_rotation_y.identity();
        hud_rotation_y.rotateZ(curr_rot.z);
        hud_rotation.mulA_43(hud_rotation_y);

        hud_rotation.translate_over(curr_offs);
        trans.mulB_43(hud_rotation);
    }

    //============= Инерция оружия =============//
   // Параметры инерции
    float fInertiaSpeedMod = _lerp(
        hi->m_measures.m_inertion_params.m_tendto_speed,
        hi->m_measures.m_inertion_params.m_tendto_speed_aim,
        m_zoom_params.m_fZoomRotationFactor);

    float fInertiaReturnSpeedMod = _lerp(
        hi->m_measures.m_inertion_params.m_tendto_ret_speed,
        hi->m_measures.m_inertion_params.m_tendto_ret_speed_aim,
        m_zoom_params.m_fZoomRotationFactor);

    float fInertiaMinAngle = _lerp(
        hi->m_measures.m_inertion_params.m_min_angle,
        hi->m_measures.m_inertion_params.m_min_angle_aim,
        m_zoom_params.m_fZoomRotationFactor);

    Fvector4 vIOffsets; // x = L, y = R, z = U, w = D
    vIOffsets.x = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.x,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.x,
        m_zoom_params.m_fZoomRotationFactor) * fInertiaPower;
    vIOffsets.y = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.y,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.y,
        m_zoom_params.m_fZoomRotationFactor) * fInertiaPower;
    vIOffsets.z = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.z,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.z,
        m_zoom_params.m_fZoomRotationFactor) * fInertiaPower;
    vIOffsets.w = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.w,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.w,
        m_zoom_params.m_fZoomRotationFactor) * fInertiaPower;

    // Высчитываем инерцию из поворотов камеры
    bool bIsInertionPresent = m_fLR_InertiaFactor != 0.0f || m_fUD_InertiaFactor != 0.0f;
    if (abs(fYMag) > fInertiaMinAngle || bIsInertionPresent)
    {
        float fSpeed = fInertiaSpeedMod;
        if (fYMag > 0.0f && m_fLR_InertiaFactor > 0.0f ||
            fYMag < 0.0f && m_fLR_InertiaFactor < 0.0f)
        {
            fSpeed *= 2.f; //--> Ускоряем инерцию при движении в противоположную сторону
        }

        m_fLR_InertiaFactor -= (fYMag * fAvgTimeDelta * fSpeed); // Горизонталь (м.б. > |1.0|)
    }

    if (abs(fPMag) > fInertiaMinAngle || bIsInertionPresent)
    {
        float fSpeed = fInertiaSpeedMod;
        if (fPMag > 0.0f && m_fUD_InertiaFactor > 0.0f ||
            fPMag < 0.0f && m_fUD_InertiaFactor < 0.0f)
        {
            fSpeed *= 2.f; //--> Ускоряем инерцию при движении в противоположную сторону
        }

        m_fUD_InertiaFactor -= (fPMag * fAvgTimeDelta * fSpeed); // Вертикаль (м.б. > |1.0|)
    }

    clamp(m_fLR_InertiaFactor, -1.0f, 1.0f);
    clamp(m_fUD_InertiaFactor, -1.0f, 1.0f);

    // Плавное затухание инерции (основное, но без линейной никогда не опустит инерцию до полного 0.0f)
    m_fLR_InertiaFactor *= clampr(1.f - fAvgTimeDelta * fInertiaReturnSpeedMod, 0.0f, 1.0f);
    m_fUD_InertiaFactor *= clampr(1.f - fAvgTimeDelta * fInertiaReturnSpeedMod, 0.0f, 1.0f);

    // Минимальное линейное затухание инерции при покое (горизонталь)
    if (fYMag == 0.0f)
    {
        float fRetSpeedMod = (fYMag == 0.0f ? 1.0f : 0.75f) * (fInertiaReturnSpeedMod * 0.075f);
        if (m_fLR_InertiaFactor < 0.0f)
        {
            m_fLR_InertiaFactor += fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fLR_InertiaFactor, -1.0f, 0.0f);
        }
        else
        {
            m_fLR_InertiaFactor -= fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fLR_InertiaFactor, 0.0f, 1.0f);
        }
    }

    // Минимальное линейное затухание инерции при покое (вертикаль)
    if (fPMag == 0.0f)
    {
        float fRetSpeedMod = (fPMag == 0.0f ? 1.0f : 0.75f) * (fInertiaReturnSpeedMod * 0.075f);
        if (m_fUD_InertiaFactor < 0.0f)
        {
            m_fUD_InertiaFactor += fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fUD_InertiaFactor, -1.0f, 0.0f);
        }
        else
        {
            m_fUD_InertiaFactor -= fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fUD_InertiaFactor, 0.0f, 1.0f);
        }
    }

    // Применяем инерцию к худу
    float fLR_lim = (m_fLR_InertiaFactor < 0.0f ? vIOffsets.x : vIOffsets.y);
    float fUD_lim = (m_fUD_InertiaFactor < 0.0f ? vIOffsets.z : vIOffsets.w);

    Fvector curr_offs;
    curr_offs = { fLR_lim * -1.f * m_fLR_InertiaFactor, fUD_lim * m_fUD_InertiaFactor, 0.0f };

    Fmatrix hud_rotation;
    hud_rotation.identity();
    hud_rotation.translate_over(curr_offs);
    trans.mulB_43(hud_rotation);
}

void CWeapon::SetAmmoElapsed(int ammo_count)
{
    iAmmoElapsed = _max(0, ammo_count);

    u32 uAmmo = u32(iAmmoElapsed);

    if (uAmmo != m_magazine.size())
    {
        if (uAmmo > m_magazine.size())
        {
            if (m_ammoTypes.empty())
            {
                iAmmoElapsed = (int)m_magazine.size();
                return;
            }
            if (m_ammoType >= m_ammoTypes.size())
                m_ammoType = 0;
            CCartridge l_cartridge;
            l_cartridge.Load(m_ammoTypes[m_ammoType].c_str(), m_ammoType);
            while (uAmmo > m_magazine.size())
                m_magazine.push_back(l_cartridge);
        }
        else
        {
            while (uAmmo < m_magazine.size())
                m_magazine.pop_back();
        };
    };
}

u32 CWeapon::ef_main_weapon_type() const
{
    VERIFY(m_ef_main_weapon_type != u32(-1));
    return (m_ef_main_weapon_type);
}

u32 CWeapon::ef_weapon_type() const
{
    VERIFY(m_ef_weapon_type != u32(-1));
    return (m_ef_weapon_type);
}

bool CWeapon::IsNecessaryItem(const shared_str& item_sect)
{
    return (std::find(m_ammoTypes.begin(), m_ammoTypes.end(), item_sect) != m_ammoTypes.end());
}

void CWeapon::modify_holder_params(float& range, float& fov) const
{
    if (!IsScopeAttached())
    {
        inherited::modify_holder_params(range, fov);
        return;
    }
    range *= m_addon_holder_range_modifier;
    fov *= m_addon_holder_fov_modifier;
}

bool CWeapon::render_item_ui_query()
{
    bool b_is_active_item = (m_pInventory->ActiveItem() == this);
    bool res = b_is_active_item && IsZoomed() && ZoomHideCrosshair() && ZoomTexture() && !IsRotatingToZoom();
    return res;
}

void CWeapon::render_item_ui()
{
    if (m_zoom_params.m_pVision)
        m_zoom_params.m_pVision->Draw();

    // render_hud_ui runs for main + dedicated second pass; Update() must be once per frame or scope UI flickers.
    if (!GEnv.Render->IsSecondViewportRenderPass())
        ZoomTexture()->Update();
    ZoomTexture()->Draw();
}

bool CWeapon::unlimited_ammo()
{
    if (IsGameTypeSingle())
    {
        if (m_pInventory)
        {
            return inventory_owner().unlimited_ammo() && m_DefaultCartridge.m_flags.test(CCartridge::cfCanBeUnlimited);
        }
        else
            return false;
    }

    return ((GameID() == eGameIDDeathmatch) && m_DefaultCartridge.m_flags.test(CCartridge::cfCanBeUnlimited));
};

float CWeapon::GetMagazineWeight(const decltype(CWeapon::m_magazine)& mag) const
{
    float res = 0;
    const char* last_type = nullptr;
    float last_ammo_weight = 0;
    for (auto& c : mag)
    {
        // Usually ammos in mag have same type, use this fact to improve performance
        if (last_type != c.m_ammoSect.c_str())
        {
            last_type = c.m_ammoSect.c_str();
            last_ammo_weight = c.Weight();
        }
        res += last_ammo_weight;
    }
    return res;
}

float CWeapon::Weight() const
{
    float res = CInventoryItemObject::Weight();

    if (bUseAttachmentSystem)
    {
        for (auto [addon_id, addon]: m_addon_items)
            res += pSettings->r_float(addon->addon_item_name.c_str(), "inv_weight");
    }

    if (IsGrenadeLauncherAttached() && GetGrenadeLauncherName().size())
    {
        res += pSettings->r_float(GetGrenadeLauncherName(), "inv_weight");
    }
    if (!bUseAttachmentSystem && IsScopeAttached() && m_scopes.size())
    {
        res += pSettings->r_float(GetScopeName(), "inv_weight");
    }
    // A silencer of the attachment system is an addon item and was already counted above
    if (IsSilencerAttached() && GetSilencerName().size() && !(bUseAttachmentSystem && HasAddonByName(GetSilencerName())))
    {
        res += pSettings->r_float(GetSilencerName(), "inv_weight");
    }
    res += GetMagazineWeight(m_magazine);

    return res;
}

bool CWeapon::show_crosshair() { return !IsPending() && ((!IsZoomed() && !IsSecondZoomed()) || !ZoomHideCrosshair()); }
bool CWeapon::show_indicators() { return !(IsZoomed() && ZoomTexture()); }
float CWeapon::GetConditionToShow() const
{
    return (GetCondition());
}

BOOL CWeapon::ParentMayHaveAimBullet()
{
    IGameObject* O = H_Parent();
    CEntityAlive* EA = smart_cast<CEntityAlive*>(O);
    return EA->cast_actor() != nullptr;
}

BOOL CWeapon::ParentIsActor()
{
    IGameObject* O = H_Parent();
    if (!O)
        return FALSE;

    CEntityAlive* EA = smart_cast<CEntityAlive*>(O);
    if (!EA)
        return FALSE;

    return EA->cast_actor() != nullptr;
}

bool CWeapon::ZoomHideCrosshair()
{
    CActor* pA = smart_cast<CActor*>(H_Parent());
    if (pA && pA->active_cam() == eacLookAt || GamePersistent().GetHudTuner().is_active())
        return false;
    return m_zoom_params.m_bHideCrosshairInZoom || ZoomTexture();
}

const float& CWeapon::hit_probability() const
{
    VERIFY((g_SingleGameDifficulty >= egdNovice) && (g_SingleGameDifficulty <= egdMaster));
    return (m_hit_probability[egdNovice]);
}

void CWeapon::OnStateSwitch(u32 S, u32 oldState)
{
    inherited::OnStateSwitch(S, oldState);
    m_BriefInfo_CalcFrame = 0;
    if (AlwaysTheCrow())
        MakeMeCrow();

    if (S == eReload)
    {
        CActor* current_actor = smart_cast<CActor*>(H_Parent());
        if (current_actor && H_Parent() == Level().CurrentEntity())
        {
            const Fvector4& reloadDof = iAmmoElapsed == 0 ? m_zoom_params.m_ReloadEmptyDof : m_zoom_params.m_ReloadDof;
            if (!fsimilar(reloadDof.w, -1.0f))
                current_actor->Cameras().AddCamEffector(xr_new<CEffectorDOF>(reloadDof));
        }
    }
}

void CWeapon::OnAnimationEnd(u32 state) { inherited::OnAnimationEnd(state); }
u8 CWeapon::GetCurrentHudOffsetIdx()
{
    CActor* pActor = smart_cast<CActor*>(H_Parent());
    if (!pActor)
        return 0;

    bool b_aiming = (((IsZoomed() || IsSecondZoomed()) && m_zoom_params.m_fZoomRotationFactor <= 1.f) ||
        ((!IsZoomed() && !IsSecondZoomed()) && m_zoom_params.m_fZoomRotationFactor > 0.f));

    if (!b_aiming)
        return 0;
    else
        return 1;
}

void CWeapon::render_hud_mode() { RenderLight(); }
bool CWeapon::MovingAnimAllowedNow() { return !IsZoomed() && !IsSecondZoomed(); }
bool CWeapon::IsHudModeNow() { return (HudItemData() != nullptr); }

void CWeapon::ZoomDynamicMod(bool bIncrement, bool bForceLimit)
{
    if (IsSecondZoomed())
    {
        if (getCountInstalledSecondAimAddons() > 1 && m_zoom_params.m_fSecondZoomRotationFactor == 1.f)
        {
            m_zoom_params.m_bSwitchBetweenSecondsZooms = true;
            m_zoom_params.m_fSecondZoomRotationFactor = 0.f;
            if (bIncrement)
                SwitchToNextZoomableAddon();
            else
                SwitchToPrevZoomableAddon();
        }
        return;
        // иначе меняем зум в рамках текущего 3D-прицела — не выходим, идём к обновлению m_fSecondRTZoomFactor
    }
    if (!bUseAttachmentSystem && !IsScopeAttached() && !IsScopePermament())
        return;
    if (!m_zoom_params.m_bUseDynamicZoom)
        return;

    float delta, min_zoom_factor, max_zoom_factor;

    bool bIsSecondZOOM = bIsSecondVPZoomPresent() && (g_3d_scope_type == 1);

    max_zoom_factor = (bIsSecondZOOM ? GetSecondVPZoomFactor() * 100.0f : m_zoom_params.m_fScopeZoomFactor);
    GetZoomData(max_zoom_factor, delta, min_zoom_factor);
    // Для 3D-прицела (режим 1): scope_zoom_factor — нижняя граница зума
    if (g_3d_scope_type == 1)
        min_zoom_factor = 100.0f;
    if (bIsSecondZOOM)
        max_zoom_factor = _min(max_zoom_factor, m_zoom_params.m_fScopeZoomFactor);

    if (bForceLimit)
    {
        if (bIsSecondZOOM)
            m_fSecondRTZoomFactor = (bIncrement ? max_zoom_factor : min_zoom_factor);
        else
            m_fRTZoomFactor = (bIncrement ? max_zoom_factor : min_zoom_factor);
    }
    else
    {
        float f = (bIsSecondZOOM ? m_fSecondRTZoomFactor : GetZoomFactor());
        f -= delta * (bIncrement ? 1.f : -1.f);
        clamp(f, max_zoom_factor, min_zoom_factor);

        if (bIsSecondZOOM)
            m_fSecondRTZoomFactor = f;
        else
            SetZoomFactor(f);
    }
}

void CWeapon::ZoomInc()
{
    ZoomDynamicMod(true, false);
    if (ParentIsActor() && H_Parent() == Level().CurrentViewEntity() && g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
        g_pGamePersistent->m_pGShaderConstants->hud_params.w = GetScopeLenseZoomSmoothed(Device.fTimeDelta);
}

void CWeapon::ZoomDec()
{
    if (IsSecondZoomed())
    {
        if (getCountInstalledSecondAimAddons() > 1 && m_zoom_params.m_fSecondZoomRotationFactor == 1.f)
        {
            m_zoom_params.m_bSwitchBetweenSecondsZooms = true;
            m_zoom_params.m_fSecondZoomRotationFactor = 0.f;
            SwitchToPrevZoomableAddon();
        }
        else
        {
            ZoomDynamicMod(false, false);
            if (ParentIsActor() && H_Parent() == Level().CurrentViewEntity() && g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
                g_pGamePersistent->m_pGShaderConstants->hud_params.w = GetScopeLenseZoomSmoothed(Device.fTimeDelta);
        }
        return;
    }
    if (!bUseAttachmentSystem && !IsScopeAttached() && !IsScopePermament())
        return;
    if (!m_zoom_params.m_bUseDynamicZoom)
        return;

    bool bIsSecondZOOM = bIsSecondVPZoomPresent() && (g_3d_scope_type == 1);

    float delta, min_zoom_factor;
    GetZoomData(m_zoom_params.m_fScopeZoomFactor, delta, min_zoom_factor);

    float factor = GetZoomFactor();
    if (bIsSecondZOOM && (IsScopeAttached() || IsScopePermament()))
        factor = m_fSecondRTZoomFactor;
    float f = factor + delta;
    clamp(f, m_zoom_params.m_fScopeZoomFactor, min_zoom_factor);
    if (bIsSecondZOOM)
        m_fSecondRTZoomFactor = f;
    else
        SetZoomFactor(f);
    if (ParentIsActor() && H_Parent() == Level().CurrentViewEntity() && g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
        g_pGamePersistent->m_pGShaderConstants->hud_params.w = GetScopeLenseZoomSmoothed(Device.fTimeDelta);
}

void CWeapon::AdjustScopeHudFov(float wheel_delta)
{
    if (wheel_delta == 0.0f)
        return;

    // Базовое значение для редактирования — текущий m_hud_fov_before_zoom
    float base = m_hud_fov_before_zoom;

    // Шаг изменения на один тик колеса
    const float step = 0.02f;
    base += (wheel_delta > 0.f ? step : -step);

    clamp(base, 0.1f, 2.0f);

    m_hud_fov_before_zoom = base;

    // Сохраняем пресет для текущего оружия и прицела
    SetScopeHudFovPreset(base);
}

u32 CWeapon::Cost() const
{
    u32 res = CInventoryItem::Cost();
    if (IsGrenadeLauncherAttached() && GetGrenadeLauncherName().size())
    {
        res += pSettings->r_u32(GetGrenadeLauncherName(), "cost");
    }
    if (IsScopeAttached() && m_scopes.size())
    {
        res += pSettings->r_u32(GetScopeName(), "cost");
    }
    if (IsSilencerAttached() && GetSilencerName().size())
    {
        res += pSettings->r_u32(GetSilencerName(), "cost");
    }

    if (iAmmoElapsed > 0 && m_ammoType < m_ammoTypes.size())
    {
        float w = pSettings->r_float(m_ammoTypes[m_ammoType].c_str(), "cost");
        float bs = pSettings->r_float(m_ammoTypes[m_ammoType].c_str(), "box_size");

        res += iFloor(w * (iAmmoElapsed / bs));
    }
    return res;
}

// Get the HUD FOV of the current weapon
float CWeapon::GetHudFov()
{
    // We calculate the HUD FOV from the hip (taking into account the abutment against the walls)
    if (ParentIsActor() && Level().CurrentViewEntity() == H_Parent())
    {
        // Get the distance from the camera to the point in the scope
        collide::rq_result& RQ = HUD().GetCurrentRayQuery();
        float dist = RQ.range;

        // Interpolate the distance in the range from 0 (min) to 1 (max)
        clamp(dist, m_nearwall_dist_min, m_nearwall_dist_max);
        float fDistanceMod =
            ((dist - m_nearwall_dist_min) / (m_nearwall_dist_max - m_nearwall_dist_min)); // 0.f ... 1.f
        // A27: with the near-wall pose the barrel goes up instead: no second "raise" by the FOV
        if (NearWallPoseActive())
            fDistanceMod = 1.f;

        // База HUD FOV: консоль/секция weapon_hud, иначе hud_fov; сглаживание к целевому значению
        const float weaponHudTarget = GetWeaponHudBase();
        {
            float speed = 20.f;
            float step = speed * Device.fTimeDelta;
            if (step >= 1.f)
                m_weapon_hud_adjust_smoothed = weaponHudTarget;
            else
                m_weapon_hud_adjust_smoothed += (weaponHudTarget - m_weapon_hud_adjust_smoothed) * step;
        }
        float fBaseFov = m_weapon_hud_adjust_smoothed + m_hud_fov_add_mod;

        // Для 3D-прицелов (g_3d_scope_type != 0) в зуме можем использовать сохранённый пресет как базовый HUD FOV
        if (g_3d_scope_type != 0 && (IsZoomed() || IsSecondZoomed()))
        {
            float preset = 0.0f;
            if (GetScopeHudFovPreset(preset))
                fBaseFov = preset;
        }
        clamp(fBaseFov, 0.0f, FLT_MAX);

        // Smoothly calculate the final FOV from the hip
        float src = m_nearwall_speed_mod * Device.fTimeDelta;
        clamp(src, 0.f, 1.f);

        float fTrgFov = m_nearwall_target_hud_fov + fDistanceMod * (fBaseFov - m_nearwall_target_hud_fov);
        m_nearwall_last_hud_fov = m_nearwall_last_hud_fov * (1 - src) + fTrgFov * src;
    }
    return m_nearwall_last_hud_fov;
}

// Получить FOV от текущего оружия игрока для второго рендера
float CWeapon::GetSecondVPFov() const
{
    if (m_zoom_params.m_bUseDynamicZoom && bIsSecondVPZoomPresent())
        return (m_fSecondRTZoomFactor / 100.f) * 75.0f; // g_fov;

    return GetSecondVPZoomFactor() * 75.0f; // g_fov;
}

// Зум линзы 3D-прицела для шейдера: чем меньше значение — тем сильнее увеличение в прицеле.
// Маппинг m_fSecondRTZoomFactor из диапазона [zoomed_in, zoomed_out] (как в ZoomDynamicMod) в [scope_zoom_factor/100, SCOPE_LENSE_ZOOM_DEFAULT].
float CWeapon::GetScopeLenseZoom() const
{
    if (!IsScopeAttached() && !IsScopePermament())
        return ShadersExternalData::SCOPE_LENSE_ZOOM_DEFAULT;
    if (m_zoom_params.m_fZoomRotationFactor <= 0.05f)
        return ShadersExternalData::SCOPE_LENSE_ZOOM_DEFAULT;
    if (g_3d_scope_type != 1)
        return ShadersExternalData::SCOPE_LENSE_ZOOM_DEFAULT;
    if (!bIsSecondVPZoomPresent() || m_zoom_params.m_f3dZoomFactor <= 0.f)
        return ShadersExternalData::SCOPE_LENSE_ZOOM_DEFAULT;

    const float min_out = m_zoom_params.m_fSecondVPFovFactor;
    const float max_out = ShadersExternalData::SCOPE_LENSE_ZOOM_DEFAULT;

    float delta, zoomed_out;
    float zoomed_in = GetSecondVPZoomFactor() * 100.f;
    GetZoomData(zoomed_in, delta, zoomed_out);
    zoomed_in = _min(zoomed_in, m_zoom_params.m_fSecondVPFovFactor); // как в ZoomDynamicMod: нижняя граница по прицелу

    float range = zoomed_out - zoomed_in;
    if (range <= 0.f)
        return min_out;

    float val = min_out + (max_out - min_out) * (m_fSecondRTZoomFactor - zoomed_in) / range;
    return clampr(val, min_out, max_out);
}

float CWeapon::GetScopeLenseZoomSmoothed(float dt)
{
    float target = GetScopeLenseZoom();
    // При приближении — быстрее, при удалении (к SCOPE_LENSE_ZOOM_DEFAULT) — медленнее, чтобы уменьшение было плавным
    float speed = (target < m_fScopeLenseZoomSmoothed) ? 5.0f : 3.0f;
    float step = speed * dt;
    if (step >= 1.0f)
        m_fScopeLenseZoomSmoothed = target;
    else
        m_fScopeLenseZoomSmoothed += (target - m_fScopeLenseZoomSmoothed) * step;
    m_fScopeLenseZoomSmoothed = clampr(m_fScopeLenseZoomSmoothed, 0.1f, ShadersExternalData::SCOPE_LENSE_ZOOM_DEFAULT);
    return m_fScopeLenseZoomSmoothed;
}

// Обновление необходимости включения второго вьюпорта +SecondVP+
// Вызывается только для активного оружия игрока
void CWeapon::UpdateSecondVP(bool bInGrenade)
{
    // Only g_3d_scopes 1 (PiP) uses the second viewport; mode 2 (HUD overlay) renders the scope lens
    // via the offscreen overlay pipeline instead, so SVP must stay off there.
    Device.m_SecondViewport.SetSVPActive(
        g_3d_scope_type == 1 && m_zoom_params.m_fZoomRotationFactor > 0.05);
}

// Check if the currently active scope is optical (has scope_texture = reticle grid).
// Collimators/reflex sights have no scope_texture → returns false for them.
// Dynamically selects the active scope based on the current zoom mode:
//  - secondary zoom (IsSecondZoomed): the is_latest_zoomed addon (SwitchZoomableAddon target)
//  - primary zoom (IsZoomed): the main scope addon (GetAddonMainScope)
// For legacy scopes, checks scope_zoom_factor in the config section.
bool CWeapon::IsOpticalScope() const
{
    if (!IsScopeAttached() && !IsScopePermament())
        return false;

    if (bUseAttachmentSystem)
    {
        if (IsSecondZoomed())
        {
            // Secondary zoom: check the currently zoomed addon (collimator or backup scope).
            for (const auto& kv : m_addon_items)
                if (kv.second && kv.second->is_latest_zoomed)
                    return kv.second->has_scope_texture;
            return false;
        }
        // Primary zoom: the main scope addon (first with scope_texture).
        auto main = GetAddonMainScope();
        return main.second && main.second->has_scope_texture;
    }

    // Legacy path: check scope_zoom_factor in the scope section config.
    shared_str scope_name = GetScopeName();
    return pSettings->line_exist(scope_name, "scope_zoom_factor");
}

// HUD overlay scope (g_3d_scopes 2): mirror the live HUD through $user$hud_overlay instead of the
// world HUD pass. Crossfade: overlay fades in as m_fZoomRotationFactor rises (0.5-0.9),
// world HUD is hidden as soon as the overlay starts appearing.
// Вызывается только для активного оружия игрока (рядом с UpdateSecondVP).
void CWeapon::UpdateHudOverlay()
{
    // While actually aiming (IsZoomed || IsSecondZoomed) the active scope is stable, so refresh the
    // cached optical-scope flag. During the ADS exit animation the zoom flags are already cleared but
    // m_fZoomRotationFactor is still animating down — there we reuse the last cached value instead of
    // re-evaluating IsOpticalScope(), which would otherwise flip from the collimator (non-optical) to
    // the attached optical scope and make the overlay flash on mid-transition.
    const bool aiming = IsZoomed() || IsSecondZoomed();
    if (aiming)
        m_zoom_params.m_bOpticalScopeCached = IsOpticalScope();
    const bool opticalScope = m_zoom_params.m_bOpticalScopeCached;

    // Early exit: not overlay mode or no optical scope attached — clear state and bail.
    // IMPORTANT: only touch m_blender_mode.z when we are in overlay mode (g_3d_scope_type == 2).
    // In mode 1 (PiP) UpdateSecondVP() (called just before this, see Actor.cpp:1169) owns m_blender_mode.z
    // to drive the scope lens shader (model_scope_lense.ps: isSecondVPActive = m_blender_mode.z==1).
    // Resetting it here unconditionally would wipe that flag and break the lens in mode 1.
    if (g_3d_scope_type != 2 || !opticalScope)
    {
        GEnv.Render->SetHudOverlayActive(false);
        GEnv.Render->SetHudOverlayAlpha(0.f);
        if (g_3d_scope_type == 2 && g_pGamePersistent)
            g_pGamePersistent->m_pGShaderConstants->m_blender_mode.z = 0.0f;
        return;
    }

    const float rotFactor = m_zoom_params.m_fZoomRotationFactor;

    float alpha = 1.0f;
    bool active = false;

    if (ps_r__hud_overlay_crossfade)
    {
        // Crossfade mode. rotFactor animates 0→1 on ADS entry and 1→0 on ADS exit (see UpdateCL).
        // The entry and exit curves are intentionally asymmetric:
        //   entry  (IsZoomed):  alpha 0→1 over rotFactor [0.5, 0.9], then locked at 1.0 while aiming.
        //   exit   (!IsZoomed): alpha 1→0 over rotFactor [1.0, 0.9] — the overlay starts dissolving
        //                       the INSTANT the aim button is released (while the weapon is still
        //                       almost fully raised) and is gone before the lower half of the exit
        //                       animation, instead of dragging the fade all the way down to 0.5.
        // The lock only holds while aiming — once the button is released the exit fade drives alpha,
        // so the overlay dissolves smoothly instead of snapping off when the aim button is released.
        // m_bHudOverlayLocked is a per-weapon member (see Weapon.h): a function-local static would be
        // shared across all weapons and survive a weapon switch, skipping the entry fade after switching.
        if (aiming)
        {
            const float fadeAlpha = clampr((rotFactor - 0.5f) / 0.4f, 0.f, 1.f);
            if (fadeAlpha >= 1.0f)
                m_zoom_params.m_bHudOverlayLocked = true; // fully aimed - hold the overlay until released
            alpha = m_zoom_params.m_bHudOverlayLocked ? 1.0f : fadeAlpha;
            active = alpha > 0.f;
        }
        else
        {
            m_zoom_params.m_bHudOverlayLocked = false; // released - exit fade takes over
            // Exit fade window: rotFactor 1.0 (just released) → 0.9 (overlay fully gone).
            // 0.1 = 1.0 - 0.9.
            alpha = clampr((rotFactor - 0.9f) / 0.1f, 0.f, 1.f);
            active = alpha > 0.f;
        }
    }
    else
    {
        // Instant mode: overlay on/off at threshold, no fade.
        active = rotFactor > 0.5f;
        alpha = 1.0f;
    }

    GEnv.Render->SetHudOverlayActive(active);
    GEnv.Render->SetHudOverlayAlpha(active ? alpha : 0.f);

    // Reuse the lens shader "second VP" flag so the scope lens samples the backbuffer copy (rt_secondVP).
    g_pGamePersistent->m_pGShaderConstants->m_blender_mode.z = active ? 1.0f : 0.0f;
}

void CWeapon::CollectAttachmentsAI(TIItemContainer& l_list)
{
    if (bCollectedAttachmentsForAI)
        return;

    for (TIItemContainer::iterator l_it = l_list.begin(); l_list.end() != l_it; ++l_it)
    {
        PIItem pIItem = *l_it;

        const CScope* pScope = smart_cast<const CScope*>(pIItem);
        if (pScope)
        {
            const bool result = DeterminateParentSlotForAddon(pIItem, this, true);
            if (result && CanAttachWithoutEviction(pIItem))
                Attach(pIItem, true);
        }

        const CSilencer* pSilencer = smart_cast<const CSilencer*>(pIItem);
        if (pSilencer && CanAttach(pIItem) && !IsSilencerAttached())
            Attach(pIItem, true);

        const CGrenadeLauncher* pGrenadeLauncher = smart_cast<const CGrenadeLauncher*>(pIItem);
        if (pGrenadeLauncher && CanAttach(pIItem) && !IsGrenadeLauncherAttached())
            Attach(pIItem, true);
    }

    bCollectedAttachmentsForAI = true;
}

bool CWeapon::DeterminateParentSlotForAddon(PIItem& item, PIItem weapon, bool for_ai)
{
    CScope* pScope = smart_cast<CScope*>(item);
    CWeapon* wpn = smart_cast<CWeapon*>(weapon);

    if (!wpn || !pScope)
        return false;
    if (!wpn->bUseAttachmentSystem)
        return false;
    if (!weapon->CanAttach(pScope))
        return false;
    
    auto attach_plnk = [&](addon_slot slot)
    {
        item->attach_to_slot_name = slot.slot_name;
        item->parent_addon = slot.parent;
        Fvector hpb;
        slot.transform.getHPB(hpb.x, hpb.y, hpb.z);
        if (pScope->m_has_ort && hpb.z < -1.f)
            item->attach_to_ort = CInventoryItem::EIIAddonOrt::FOrtRight;
        else if (pScope->m_has_ort)
            item->attach_to_ort = CInventoryItem::EIIAddonOrt::FOrtLeft;
        else
            item->attach_to_ort = CInventoryItem::EIIAddonOrt::FOrtNone;
    };
    auto attach_scope = [&](addon_slot slot)
    {
        item->attach_to_slot_name = slot.slot_name;
        item->parent_addon = slot.parent;
        item->attach_to_ort = CInventoryItem::EIIAddonOrt::FOrtNone;
    };

    
    addon_slot plnk_1_slot;
    addon_slot plnk_1_slot_busy_but_compatible;
    addon_slot plnk_2_slot;
    addon_slot wpn_1_slot;
    addon_slot wpn_1_slot_busy_but_compatible;
    addon_slot wpn_2_slot;
    addon_slot wpn_3_slot;
    addon_slot wpn_4_slot;
    addon_slot wpn_5_slot;
    addon_slot wpn_last_free_slot;
    addon_slot free_slot;

    auto addon_allowed_in_slot = [&](const addon_slot& slot) -> bool
    {
        if (slot.parent == 0)
            return wpn->IsAddonAllowedInSlot(slot.slot_name, pScope->m_section_id);

        if (slot.allowed_addons.empty())
            return true;

        for (const shared_str& allowed_addon : slot.allowed_addons)
        {
            if (allowed_addon == pScope->m_section_id)
                return true;
        }

        return false;
    };

    auto slot_type_matches = [&](const addon_slot& slot) -> bool {
        if (slot.slot_type != pScope->m_slot_type)
            return false;
        if (!addon_allowed_in_slot(slot))
            return false;
        return true;
    };

    auto slots = wpn->getAvaliableSlots();
    for (auto slot : slots)
    {
        if (slot.parent == 0 && xr_strcmp(slot.slot_name.c_str(), WPN_MAIN_SLOT) == 0 && slot.busy_by.c_str() == nullptr && slot_type_matches(slot))
            wpn_1_slot = slot;
        if (slot.parent == 0 && xr_strcmp(slot.slot_name.c_str(), WPN_MAIN_SLOT) == 0 && slot.busy_by.c_str() != nullptr && slot_type_matches(slot))
            wpn_1_slot_busy_but_compatible = slot;
        if (slot.parent == 0 && slot.busy_by.c_str() == nullptr && xr_strcmp(slot.slot_name.c_str(), "slot_2") == 0 && slot_type_matches(slot))
            wpn_2_slot = slot;
        if (slot.parent == 0 && slot.busy_by.c_str() == nullptr && xr_strcmp(slot.slot_name.c_str(), "slot_3") == 0 && slot_type_matches(slot))
            wpn_3_slot = slot;
        if (slot.parent == 0 && slot.busy_by.c_str() == nullptr && xr_strcmp(slot.slot_name.c_str(), "slot_4") == 0 && slot_type_matches(slot))
            wpn_4_slot = slot;
        if (slot.parent == 0 && slot.busy_by.c_str() == nullptr && xr_strcmp(slot.slot_name.c_str(), "slot_5") == 0 && slot_type_matches(slot))
            wpn_5_slot = slot;
        if (slot.parent == 0 && slot.busy_by.c_str() == nullptr && slot_type_matches(slot))
            wpn_last_free_slot = slot;
        if (slot.parent != 0 && slot.busy_by.c_str() == nullptr && slot_type_matches(slot))
            free_slot = slot;
        if ((slot.parent_section.c_str() != nullptr && (strstr(slot.parent_section.c_str(), "plnk_") || strstr(slot.parent_section.c_str(), "atch_"))) && xr_strcmp(slot.slot_name.c_str(), WPN_MAIN_SLOT) == 0 && slot.busy_by.c_str() == nullptr && slot_type_matches(slot))
            plnk_1_slot = slot;
        if ((slot.parent_section.c_str() != nullptr && (strstr(slot.parent_section.c_str(), "plnk_") || strstr(slot.parent_section.c_str(), "atch_"))) && xr_strcmp(slot.slot_name.c_str(), WPN_MAIN_SLOT) == 0 && slot.busy_by.c_str() != nullptr && slot_type_matches(slot))
            plnk_1_slot_busy_but_compatible = slot;
        if ((slot.parent_section.c_str() != nullptr && (strstr(slot.parent_section.c_str(), "plnk_") || strstr(slot.parent_section.c_str(), "atch_"))) && xr_strcmp(slot.slot_name.c_str(), "slot_2") == 0 && slot.busy_by.c_str() == nullptr && slot_type_matches(slot))
            plnk_2_slot = slot;
    }

    if (pScope->HasScopeTexture())
    {
        if (wpn_1_slot)
        {
            attach_scope(wpn_1_slot);
            return true;
        }
        if (plnk_1_slot)
        {
            attach_scope(plnk_1_slot);
            return true;
        }
        // Busy slots are for the actor only: letting AI pick one starts an attach/detach ping-pong,
        // because the evicted addon respawns into the owner's inventory and is attached back.
        if (!for_ai && plnk_1_slot_busy_but_compatible)
        {
            attach_scope(plnk_1_slot_busy_but_compatible);
            return true;
        }
        if (!for_ai && wpn_1_slot_busy_but_compatible)
        {
            attach_scope(wpn_1_slot_busy_but_compatible);
            return true;
        }
    }
    if (pScope->IsLsa())
    {
        if (wpn_3_slot)
        {
            attach_scope(wpn_3_slot);
            return true;
        }
        if (wpn_2_slot)
        {
            attach_scope(wpn_2_slot);
            return true;
        }
        if (plnk_1_slot)
        {
            attach_scope(plnk_1_slot);
            return true;
        }
        if (plnk_2_slot)
        {
            attach_scope(plnk_2_slot);
            return true;
        }
        if (wpn_last_free_slot)
        {
            attach_scope(wpn_last_free_slot);
            return true;
        }
        if (free_slot)
        {
            attach_scope(free_slot);
            return true;
        }
    }

    if (strstr(item->m_section_id.c_str(), "plnk_"))
    {
        if (wpn_2_slot)
        {
            attach_plnk(wpn_2_slot);
            return true;
        }
        if (wpn_3_slot)
        {
            attach_plnk(wpn_3_slot);
            return true;
        }
        if (wpn_4_slot)
        {
            attach_plnk(wpn_4_slot);
            return true;
        }
        if (wpn_5_slot)
        {
            attach_plnk(wpn_5_slot);
            return true;
        }
        if (wpn_last_free_slot)
        {
            attach_plnk(wpn_last_free_slot);
            return true;
        }
        if (free_slot)
        {
            attach_plnk(free_slot);
            return true;
        }
    }

    if (wpn_1_slot)
    {
        attach_scope(wpn_1_slot);
        return true;
    }
    if (plnk_1_slot)
    {
        attach_scope(plnk_1_slot);
        return true;
    }
    if (plnk_2_slot)
    {
        attach_scope(plnk_2_slot);
        return true;
    }
    if (wpn_2_slot)
    {
        attach_scope(wpn_2_slot);
        return true;
    }
    if (wpn_3_slot)
    {
        attach_scope(wpn_3_slot);
        return true;
    }
    if (wpn_4_slot)
    {
        attach_scope(wpn_4_slot);
        return true;
    }
    if (wpn_5_slot)
    {
        attach_scope(wpn_5_slot);
        return true;
    }
    if (wpn_last_free_slot)
    {
        attach_scope(wpn_last_free_slot);
        return true;
    }
    if (free_slot)
    {
        attach_scope(free_slot);
        return true;
    }
    
    return false;
}

std::pair<u32, addon_item*> CWeapon::GetAddonMainScope() const
{
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->has_scope_texture)
            return std::make_pair(addon_id, addon);
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->has_scope_texture || (addon->on_first_line && (addon->has_aim_offset || addon->has_second_aim_offset)))
            return std::make_pair(addon_id, addon);
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->has_aim_offset || addon->has_second_aim_offset)
            return std::make_pair(addon_id, addon);

    return std::make_pair(0, nullptr);
}
std::pair<u32, addon_item*> CWeapon::GetAddonFromSlot(u32 parent_id, shared_str slot_name) const
{
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->parent_id == parent_id && addon->slot == slot_name)
            return std::make_pair(addon_id, addon);

    return std::make_pair(0, nullptr);
}
u16 CWeapon::getCountInstalledSecondAimAddons() const
{
    u16 count = 0;
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->has_second_aim_offset)
            count++;

    return count;
}
void CWeapon::setSecondZoomOnFirstScopeIfHaveIt()
{
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->has_second_aim_offset)
            addon->is_latest_zoomed = true;
}
void CWeapon::UpdateAvailableSecondZoom()
{
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->has_second_aim_offset)
        {
            m_zoom_params.m_bZoomSecondEnabled = true;
            return;
        }

    m_zoom_params.m_bZoomSecondEnabled = false;
}
shared_str CWeapon::GetInstalledMagType()
{
    shared_str type = "";
    for (auto [addon_id, addon]: m_addon_items)
        if (xr_strcmp(addon->slot.c_str(), "slot_mag") == 0 && pSettings->line_exist(addon->addon_item_name.c_str(), "mag_type"))
            return make_string("_%s", pSettings->r_string(addon->addon_item_name.c_str(), "mag_type")).c_str();

    return type;
}
shared_str CWeapon::GetInstalledTacGripType()
{
    shared_str type = "";
    for (auto [addon_id, addon]: m_addon_items)
        if (xr_strcmp(addon->slot.c_str(), "slot_tac_grip") == 0 && pSettings->line_exist(addon->addon_item_name.c_str(), "grip_type"))
            return make_string("_%s", pSettings->r_string(addon->addon_item_name.c_str(), "grip_type")).c_str();

    return type;
}

static void LoadAddonConflictGroupList(pcstr list, xr_vector<shared_str>& out)
{
    if (!list || !list[0])
        return;

    string256 item_name;
    const u32 count = _GetItemCount(list, ',');
    for (u32 i = 0; i < count; ++i)
    {
        _GetItem(list, i, item_name, ',');
        xr_strlwr(item_name);
        if (item_name[0])
            out.push_back(item_name);
    }

}

static bool AddonConflictGroupsIntersect(const xr_vector<shared_str>& lhs, const xr_vector<shared_str>& rhs)
{
    for (const shared_str& l : lhs)
        for (const shared_str& r : rhs)
            if (l == r)
                return true;

    return false;
}

CWeapon::SAddonConflictDesc CWeapon::GetAddonConflictDesc(const shared_str& addon_section, const shared_str& slot_name,
    const shared_str& override_section) const
{
    SAddonConflictDesc desc;
    desc.conflict_mode = "detach";

    auto read_weapon_override = [&](pcstr section, pcstr suffix, xr_vector<shared_str>& out) -> bool {
        if (!section || !section[0] || !pSettings->section_exist(section))
            return false;

        // 1) slot-based override has priority: <slot_name>_<suffix>
        if (slot_name.size())
        {
            const shared_str slot_line_name = make_string("%s_%s", slot_name.c_str(), suffix).c_str();
            if (pSettings->line_exist(section, slot_line_name.c_str()))
            {
                LoadAddonConflictGroupList(pSettings->r_string(section, slot_line_name.c_str()), out);
                return true;
            }
        }

        // 2) addon-section override: <addon_section>_<suffix>
        const shared_str addon_line_name = make_string("%s_%s", addon_section.c_str(), suffix).c_str();
        if (!pSettings->line_exist(section, addon_line_name.c_str()))
            return false;

        LoadAddonConflictGroupList(pSettings->r_string(section, addon_line_name.c_str()), out);
        return true;
    };

    auto read_weapon_mode = [&](pcstr section) -> bool {
        if (!section || !section[0] || !pSettings->section_exist(section))
            return false;

        // 1) slot-based override has priority: <slot_name>_conflict_mode
        if (slot_name.size())
        {
            const shared_str slot_line_name = make_string("%s_conflict_mode", slot_name.c_str()).c_str();
            if (pSettings->line_exist(section, slot_line_name.c_str()))
            {
                desc.conflict_mode = pSettings->r_string(section, slot_line_name.c_str());
                return true;
            }
        }

        // 2) addon-section override: <addon_section>_conflict_mode
        const shared_str addon_line_name = make_string("%s_conflict_mode", addon_section.c_str()).c_str();
        if (!pSettings->line_exist(section, addon_line_name.c_str()))
            return false;

        desc.conflict_mode = pSettings->r_string(section, addon_line_name.c_str());
        return true;
    };

    shared_str parent_section;
    if (pSettings->line_exist(m_section_id.c_str(), "parent_section"))
        parent_section = pSettings->r_string(m_section_id.c_str(), "parent_section");

    bool has_occupy_override = false;
    bool has_conflict_override = false;
    bool has_mode_override = false;

    if (override_section.size())
    {
        has_occupy_override = read_weapon_override(override_section.c_str(), "occupy_groups", desc.occupy_groups);
        has_conflict_override = read_weapon_override(override_section.c_str(), "conflict_groups", desc.conflict_groups);
        has_mode_override = read_weapon_mode(override_section.c_str());
    }

    if (!has_occupy_override)
        has_occupy_override = read_weapon_override(m_section_id.c_str(), "occupy_groups", desc.occupy_groups);
    if (!has_conflict_override)
        has_conflict_override = read_weapon_override(m_section_id.c_str(), "conflict_groups", desc.conflict_groups);
    if (!has_mode_override)
        has_mode_override = read_weapon_mode(m_section_id.c_str());

    if (parent_section.size())
    {
        if (!has_occupy_override)
            has_occupy_override = read_weapon_override(parent_section.c_str(), "occupy_groups", desc.occupy_groups);
        if (!has_conflict_override)
            has_conflict_override = read_weapon_override(parent_section.c_str(), "conflict_groups", desc.conflict_groups);
        if (!has_mode_override)
            has_mode_override = read_weapon_mode(parent_section.c_str());
    }

    if (pSettings->section_exist(addon_section.c_str()))
    {
        if (!has_occupy_override && pSettings->line_exist(addon_section.c_str(), "attachment_occupy_groups"))
            LoadAddonConflictGroupList(pSettings->r_string(addon_section.c_str(), "attachment_occupy_groups"), desc.occupy_groups);

        if (!has_conflict_override && pSettings->line_exist(addon_section.c_str(), "attachment_conflict_groups"))
            LoadAddonConflictGroupList(pSettings->r_string(addon_section.c_str(), "attachment_conflict_groups"), desc.conflict_groups);

        if (!has_mode_override && pSettings->line_exist(addon_section.c_str(), "attachment_conflict_mode"))
            desc.conflict_mode = pSettings->r_string(addon_section.c_str(), "attachment_conflict_mode");
    }

    // An empty "*_conflict_mode =" reads as null and crashed the "deny" comparison: fall back to the default.
    // The mode is compared case-insensitively, like the group names.
    if (!desc.conflict_mode.size())
        desc.conflict_mode = "detach";
    else
    {
        string256 mode;
        xr_strcpy(mode, desc.conflict_mode.c_str());
        desc.conflict_mode = xr_strlwr(mode);
    }

    return desc;
}

bool CWeapon::HasAddonConflict(const SAddonConflictDesc& lhs, const SAddonConflictDesc& rhs) const
{
    return AddonConflictGroupsIntersect(lhs.conflict_groups, rhs.occupy_groups) ||
        AddonConflictGroupsIntersect(lhs.occupy_groups, rhs.conflict_groups);
}

bool CWeapon::IsAddonConflictDenyMode(const SAddonConflictDesc& lhs, const SAddonConflictDesc& rhs) const
{
    return !xr_strcmp(lhs.conflict_mode.c_str(), "deny") || !xr_strcmp(rhs.conflict_mode.c_str(), "deny");
}

void CWeapon::RemoveChildAddonConflicts(xr_vector<u32>& addon_ids) const
{
    auto has_ancestor_in_list = [&](u32 addon_id) -> bool {
        auto addon_it = m_addon_items.find(addon_id);
        if (addon_it == m_addon_items.end() || !addon_it->second)
            return false;

        u32 parent_id = addon_it->second->parent_id;
        while (parent_id != 0)
        {
            if (std::find(addon_ids.begin(), addon_ids.end(), parent_id) != addon_ids.end())
                return true;

            auto parent_it = m_addon_items.find(parent_id);
            if (parent_it == m_addon_items.end() || !parent_it->second)
                break;

            parent_id = parent_it->second->parent_id;
        }

        return false;
    };

    addon_ids.erase(std::remove_if(addon_ids.begin(), addon_ids.end(), has_ancestor_in_list), addon_ids.end());
}

bool CWeapon::IsAddonDescendantOf(u32 addon_id, u32 ancestor_id) const
{
    auto addon_it = m_addon_items.find(addon_id);
    while (addon_it != m_addon_items.end() && addon_it->second && addon_it->second->parent_id != 0)
    {
        if (addon_it->second->parent_id == ancestor_id)
            return true;

        addon_it = m_addon_items.find(addon_it->second->parent_id);
    }

    return false;
}

void CWeapon::CollectAddonConflicts(const shared_str& addon_section, const shared_str& slot_name, u32 parent_id,
    xr_vector<u32>& conflict_ids, bool& deny, u32 replaced_id) const
{
    conflict_ids.clear();
    deny = false;

    shared_str parent_override_section;
    if (parent_id != 0)
    {
        auto parent_it = m_addon_items.find(parent_id);
        if (parent_it != m_addon_items.end() && parent_it->second)
            parent_override_section = parent_it->second->addon_item_name;
    }

    SAddonConflictDesc new_desc = GetAddonConflictDesc(addon_section, slot_name, parent_override_section);

    if (new_desc.occupy_groups.empty() && new_desc.conflict_groups.empty())
        return;

    for (const auto& [installed_id, installed] : m_addon_items)
    {
        if (!installed)
            continue;

        // The addon is mounted on its whole ancestor chain: a container must not conflict with what
        // it carries. Detaching any ancestor would also detach the direct parent and crash addAddon.
        if (parent_id != 0 && (installed_id == parent_id || IsAddonDescendantOf(parent_id, installed_id)))
            continue;

        // The addon being replaced and its children are detached anyway
        if (replaced_id != ADDON_ID_NONE && (installed_id == replaced_id || IsAddonDescendantOf(installed_id, replaced_id)))
            continue;

        shared_str installed_override_section;
        if (installed->parent_id != 0)
        {
            auto installed_parent_it = m_addon_items.find(installed->parent_id);
            if (installed_parent_it != m_addon_items.end() && installed_parent_it->second)
                installed_override_section = installed_parent_it->second->addon_item_name;
        }

        SAddonConflictDesc installed_desc = GetAddonConflictDesc(installed->addon_item_name, installed->slot, installed_override_section);

        if (installed_desc.occupy_groups.empty() && installed_desc.conflict_groups.empty())
            continue;

        if (!HasAddonConflict(new_desc, installed_desc))
            continue;

        conflict_ids.push_back(installed_id);
        deny = deny || IsAddonConflictDenyMode(new_desc, installed_desc);
    }

    RemoveChildAddonConflicts(conflict_ids);
}

bool CWeapon::CheckAddonConflicts(const shared_str& addon_section, const shared_str& slot_name, u32 parent_id,
    u32 replaced_id, xr_vector<u32>& conflict_ids) const
{
    bool deny = false;
    CollectAddonConflicts(addon_section, slot_name, parent_id, conflict_ids, deny, replaced_id);

    if (conflict_ids.empty())
        return true;

    if (deny)
    {
        Msg("[AttachmentSystem] Cannot attach [%s] to [%s]: conflict mode is deny", addon_section.c_str(), m_section_id.c_str());
        return false;
    }

    for (u32 conflict_id : conflict_ids)
    {
        auto conflict_it = m_addon_items.find(conflict_id);
        if (conflict_it == m_addon_items.end() || !conflict_it->second)
            continue;

        if (!IsAddonCanBeDetached(conflict_it->second))
        {
            Msg("[AttachmentSystem] Cannot attach [%s] to [%s]: conflicting addon [%s] is not detachable",
                addon_section.c_str(), m_section_id.c_str(), conflict_it->second->addon_item_name.c_str());
            return false;
        }
    }

    return true;
}

bool CWeapon::CanReplaceAddonInSlot(PIItem item, u32 replaced_id) const
{
    if (item->parent_addon == 0 && !IsAddonAllowedInSlot(item->attach_to_slot_name, item->m_section_id))
        return false;

    xr_vector<u32> conflict_ids;
    return CheckAddonConflicts(item->m_section_id, item->attach_to_slot_name, item->parent_addon, replaced_id, conflict_ids);
}

bool CWeapon::ResolveAddonConflictsBeforeAttach(const shared_str& addon_section, const shared_str& slot_name, u32 parent_id)
{
    xr_vector<u32> conflict_ids;
    if (!CheckAddonConflicts(addon_section, slot_name, parent_id, ADDON_ID_NONE, conflict_ids))
        return false;

    for (u32 conflict_id : conflict_ids)
    {
        auto conflict_it = m_addon_items.find(conflict_id);
        if (conflict_it == m_addon_items.end() || !conflict_it->second)
            continue;

        Msg("[AttachmentSystem] Detach conflicting addon [%s] before attaching [%s]",
            conflict_it->second->addon_item_name.c_str(), addon_section.c_str());
        Detach(conflict_id);
    }

    return true;
}

bool CWeapon::CanAttachWithoutEviction(PIItem item) const
{
    if (!item)
        return false;

    // The slot resolved for this addon must be free: Attach() would otherwise detach whatever
    // sits there, and a detached addon is respawned back into the owner's inventory.
    if (GetAddonFromSlot(item->parent_addon, item->attach_to_slot_name).second)
        return false;

    xr_vector<u32> conflict_ids;
    bool deny = false;
    CollectAddonConflicts(item->m_section_id, item->attach_to_slot_name, item->parent_addon, conflict_ids, deny);

    return conflict_ids.empty();
}

bool CWeapon::HasAddonByName(shared_str name) const
{
    for (auto [addon_id, addon]: m_addon_items)
        if (xr_strcmp(addon->addon_item_name.c_str(), name.c_str()) == 0)
            return true;

    return false;
}

bool CWeapon::HasAddonWithMagSize()
{
    for (auto [addon_id, addon]: m_addon_items)
        if (addon->has_mag_size)
            return true;

    return false;
}

xr_vector<addon_slot> CWeapon::getAvaliableSlots() const
{
    xr_vector<addon_slot> slots;

    for (auto slot: m_addon_slots)
        if (slot.second)
            slots.push_back(*slot.second);
    for (auto [addon_id, addon]: m_addon_items)
    {
        for (auto slot: addon->addon_slots)
        {
            addon_slot item;
            item.slot_name = slot.first;
            item.parent_section = addon->addon_item_name;
            item.parent_addon_section = addon->parent;
            item.transform = slot.second.transform;
            item.parent = addon_id;
            item.slot_type = slot.second.slot_type;
            item.allowed_addons = slot.second.allowed_addons;

            slots.push_back(item);
        }
    }
    for (auto [addon_id, addon]: m_addon_items)
    {
        if (addon->slot.c_str() == nullptr || xr_strcmp(addon->slot.c_str(), "") == 0)
            continue;

        std::for_each(slots.begin(), slots.end(), [&addon](addon_slot& slot) {
            if (addon->parent_id == slot.parent && slot.slot_name == addon->slot)
                slot.busy_by = addon->addon_item_name;
        });
    }

    return slots;
}

void CWeapon::addAddon(PIItem item)
{
    CScope* scope = smart_cast<CScope*>(item);
    CSilencer* pSilencer = smart_cast<CSilencer*>(item);
    R_ASSERT3(scope != nullptr || pSilencer != nullptr, "Can't add addon to weapon: addon is not WP_SCOPE or WP_SILEN class", item->m_section_id.c_str());

    AddAddonData data;
    data.item_section_id = item->m_section_id;
    data.addon_type = scope != nullptr ? scope->m_addon_type : "silencer";
    data.slot_name = item->attach_to_slot_name;
    data.ort = item->attach_to_ort;
    data.addon_id = ADDON_ID_NONE;
    data.parent_id = item->parent_addon;
    data.has_scope_texture = scope != nullptr ? scope->HasScopeTexture() : false;
    data.provided_slot_type = scope != nullptr ? scope->m_provided_slot_type : CWeapon::EWeaponAddonSlotType::eNone;
    data.has_ort = scope != nullptr ? scope->m_has_ort : false;
    data.scope_dynamic_zoom = scope != nullptr ? scope->m_scope_dynamic_zoom : false;

    addAddon(data);
}
void CWeapon::addAddon(AddAddonData data)
{
    addon_item* new_addon = xr_new<addon_item>();

    new_addon->addon_item_name = data.item_section_id;
    new_addon->addon_type = data.addon_type;
    new_addon->slot = data.slot_name;
    new_addon->ort = data.ort;
    new_addon->parent_id = data.parent_id;
    new_addon->addon_item_pos.identity();
    new_addon->has_scope_texture = data.has_scope_texture;
    new_addon->provided_slot_type = data.provided_slot_type;
    new_addon->scope_dynamic_zoom = data.scope_dynamic_zoom;
    new_addon->has_mag_size = data.has_mag_size;
    new_addon->was_inited_in_default_slots = data.was_inited_in_default_slots;

    // Read the "inverted_attachment" prop directly from the addon section: the engine
    // cannot detect a 180°-flipped visual from the skeleton (root and slot_N bones are
    // always straight), so content authors mark such addons explicitly.
    new_addon->inverted_attachment = pSettings->read_if_exists<bool>(
        data.item_section_id.c_str(), "inverted_attachment", false);

    if (!data.skip_magazine_sync_on_add && pSettings->line_exist(new_addon->addon_item_name.c_str(), "ammo_mag_size"))
    {
        int oldMagazineSize = iMagazineSize;

        iMagazineSize = pSettings->r_u32(new_addon->addon_item_name.c_str(), "ammo_mag_size");
        iAmmoElapsed = pSettings->r_u32(new_addon->addon_item_name.c_str(), "ammo_mag_size");

        if (oldMagazineSize != iMagazineSize)
            SetAmmoElapsed(0);

        new_addon->has_mag_size = true;

        NET_Packet P;
        CHudItem::object().u_EventGen(P, GE_WPN_STATE_CHANGE, CHudItem::object().ID());
        P.w_u8(u8(eReload));
        P.w_u8(u8(m_sub_state));
        P.w_u8(m_ammoType);
        P.w_u8(u8(iAmmoElapsed & 0xff));
        P.w_u8(m_set_next_ammoType_on_reload);
        CHudItem::object().u_EventSend(P, net_flags(TRUE, TRUE, FALSE, TRUE));
    }

    if (data.has_ort)
    {
        shared_str prop = new_addon->ort == CInventoryItem::EIIAddonOrt::FOrtRight ? "visual_right" : "visual";
        new_addon->addon_item_model = smart_cast<IKinematics*>(GEnv.Render->model_Create(pSettings->r_string(new_addon->addon_item_name.c_str(), prop.c_str())));
        new_addon->prop_model_name = prop;
    }
    else
    {
        new_addon->addon_item_model = smart_cast<IKinematics*>(GEnv.Render->model_Create(pSettings->r_string(new_addon->addon_item_name.c_str(), "visual")));
        new_addon->prop_model_name = "visual";
    }

    new_addon->addon_item_model->CalculateBones_Invalidate();
    new_addon->addon_item_model->CalculateBones(TRUE);

    if (pSettings->line_exist(m_section_id.c_str(), make_string("%s_scale", new_addon->addon_item_name.c_str()).c_str()))
    {
        new_addon->scale = pSettings->r_float(m_section_id.c_str(), make_string("%s_scale", new_addon->addon_item_name.c_str()).c_str());
    }

    u32 addon_id = m_addon_id++;
    if (data.addon_id != ADDON_ID_NONE)
        addon_id = data.addon_id;
    R_ASSERT2(m_addon_items[addon_id] == nullptr, make_string("Addon with id: %d already exist", addon_id).c_str());

    addon_item* parent_item = new_addon->parent_id == 0 ? new_addon : m_addon_items[new_addon->parent_id];
    R_ASSERT3(parent_item, "Parent addon not found by id", make_string("%d", new_addon->parent_id).c_str());
    new_addon->parent = parent_item->addon_item_name;
    
    if((new_addon->parent_id == 0 && xr_strcmp(new_addon->slot.c_str(), WPN_MAIN_SLOT) == 0) || parent_item->on_first_line)
        new_addon->on_first_line = true;

    addon_slot target_slot = new_addon->parent_id == 0 ? *m_addon_slots[new_addon->slot] : parent_item->addon_slots[new_addon->slot];
    Fmatrix slot_transform = target_slot.transform;
    
    bool has_bone = target_slot.bone_name.c_str() != nullptr && xr_strcmp(target_slot.bone_name.c_str(), "") != 0;
    bool has_bone_2 = target_slot.bone_2_name.c_str() != nullptr && xr_strcmp(target_slot.bone_2_name.c_str(), "") != 0;
    new_addon->bone_name = has_bone ? target_slot.bone_name : parent_item->bone_name;
    new_addon->bone_2_name = has_bone_2 ? target_slot.bone_2_name : parent_item->bone_2_name;

    new_addon->has_bone_2 = has_bone_2;

    if (target_slot.bone_2_name.c_str() != nullptr)
        new_addon->addon_item_model_2 = smart_cast<IKinematics*>(GEnv.Render->model_Create(pSettings->r_string(new_addon->addon_item_name.c_str(), "visual")));
    
    Fvector slot_rot;
    slot_transform.getHPB(slot_rot.x, slot_rot.y, slot_rot.z);

    // Msg("addAddon slot_name: %s bone_name: %s slot_rot=[%f,%f,%f]", target_slot.slot_name.c_str(), target_slot.bone_name.c_str(), slot_rot.x, slot_rot.y, slot_rot.z);
    
    if (has_bone)
        slot_rot.z = 0.0f;

    // Inverted-attachment parent (e.g. a picatinny adapter flipped 180°) produces a
    // compensating roll (pi) in its nested slot bones that cancels the weapon bone's
    // 180° at render time. That roll must not leak into the aim HUD rotation: reset it
    // so children of an inverted addon compute their roll from their own slots only.
    if (new_addon->parent_id != 0 && parent_item->inverted_attachment)
        slot_rot.z = 0.0f;

    float ortY = new_addon->ort == CInventoryItem::EIIAddonOrt::FOrtNone ? 0.0f
        : new_addon->ort == CInventoryItem::EIIAddonOrt::FOrtRight ? deg2rad(-90.0f) : deg2rad(90.0f);
    float ortZ = parent_item->ort == CInventoryItem::EIIAddonOrt::FOrtNone ? slot_rot.z
        : parent_item->ort == CInventoryItem::EIIAddonOrt::FOrtLeft ? slot_rot.z : abs(slot_rot.z);
    float hudRotZ = ortZ;

    if (new_addon->parent_id == 0)
        parent_item->inherited_aim_z_rot = slot_rot.z;

    u16 bi = new_addon->addon_item_model->LL_BoneID(DOT);
    if (bi != BI_NONE)
        hudRotZ = deg2rad(-50.0f);

    clamp(hudRotZ, -0.8f, 0.8f);
    clamp(parent_item->inherited_aim_z_rot, -0.8f, 0.8f);

    if (parent_item->inherited_aim_z_rot == 0.0f)
        new_addon->inherited_aim_z_rot = hudRotZ;
    else
        new_addon->inherited_aim_z_rot = parent_item->inherited_aim_z_rot;

    new_addon->addon_aim_z_rot = new_addon->inherited_aim_z_rot;

    // Inverted attachment (e.g. a picatinny adapter on a flipped underbarrel slot)
    // visually compensates a 180° parent rotation: its roll is purely corrective, so
    // it must not rotate the aim HUD. Reset the inherited roll so this addon and its
    // children compute their roll cleanly from their own slots instead of inheriting
    // the parent slot's 180° residual. Since for a root addon parent_item == new_addon,
    // clearing it here also prevents children from picking up the stale roll.
    if (new_addon->inverted_attachment)
    {
        new_addon->inherited_aim_z_rot = 0.0f;
        new_addon->addon_aim_z_rot = 0.0f;
    }

    const auto offset_it = m_addon_section_offsets.find(new_addon->addon_item_name);
    const bool has_section_offset = offset_it != m_addon_section_offsets.end();

    Fmatrix parent_pos_hud = parent_item->addon_item_pos;
    if (has_section_offset)
        parent_pos_hud.c.add(offset_it->second);

    Fmatrix trans, world_trans;
    trans.mul(parent_pos_hud, slot_transform);

    if (new_addon->parent_id == 0)
    {
        Fmatrix parent_pos_world = parent_item->addon_item_pos;
        if (has_section_offset)
            parent_pos_world.c.add(offset_it->second);
        world_trans.mul(parent_pos_world, bAttachmentSystemOffsetOnWorldModel);
    }
    else
        world_trans.set(parent_item->addon_item_pos_world);
    world_trans.mulB_43(target_slot.transform_world);

    u16 index = 1;
    shared_str slot_name;
    
    while (true)
    {
        slot_name = make_string("slot_%d", index).c_str();
        u16 bone_id = new_addon->addon_item_model->LL_BoneID(slot_name);
        if (bone_id == BI_NONE)
            break;

        Fmatrix bone_transform = new_addon->addon_item_model->LL_GetTransform(bone_id);
        addon_slot slot;
        slot.slot_name = slot_name;
        slot.transform.mul(new_addon->addon_item_pos, bone_transform);
        // Nested slots have no separate world offset config, so use the model bone transform
        // as the world-space local attachment transform for child addons.
        slot.transform_world.set(bone_transform);

        if (pSettings->line_exist(new_addon->addon_item_name.c_str(), slot_name.c_str()))
            slot.slot_type = pSettings->r_u16(new_addon->addon_item_name.c_str(), slot_name.c_str());
        else
            slot.slot_type = new_addon->provided_slot_type;

        new_addon->addon_slots.insert(std::make_pair(slot_name, slot));

        index++;
    }

    new_addon->addon_item_pos.set(trans);

    u16 bone_id = new_addon->addon_item_model->LL_BoneID(DOT);
    if (bone_id != BI_NONE)
    {
        new_addon->dot_bone_id = bone_id;
        new_addon->has_laser_dot = true;
        new_addon->laser_glow_texture = READ_IF_EXISTS(
            pSettings,
            r_string,
            data.item_section_id.c_str(),
            "laser_glow_texture",
            "glow\\glow_torch_r2"
        );
        new_addon->laser_glow_radius = pSettings->read_if_exists<float>(
            data.item_section_id.c_str(),
            "laser_glow_radius",
            0.1f
        );
        new_addon->laser_range = pSettings->read_if_exists<float>(
            data.item_section_id.c_str(),
            "laser_range",
            20000.f
        );
        if (pSettings->line_exist(data.item_section_id.c_str(), "laser_color"))
            new_addon->laser_color = pSettings->r_fcolor(data.item_section_id.c_str(), "laser_color");
        else
            new_addon->laser_color.set(1.f, 0.f, 0.f, 1.f);

        new_addon->laser_glow = GEnv.Render->glow_create();
        new_addon->laser_glow->set_texture(new_addon->laser_glow_texture.c_str());
        new_addon->laser_glow->set_color(new_addon->laser_color);
        new_addon->laser_glow->set_radius(new_addon->laser_glow_radius);
        new_addon->laser_glow->set_ignore_occlusion(true);
        new_addon->laser_glow->set_render_in_second_viewport(false);
        new_addon->laser_glow->set_active(false);

        // У основной модели ЛЦУ скрываем только кость dot (точку)
        if (new_addon->addon_item_model->LL_GetBoneVisible(bone_id))
            new_addon->addon_item_model->LL_SetBoneVisible(bone_id, FALSE, FALSE);
        m_zoom_params.m_bZoomSecondEnabled = true;
        new_addon->has_second_aim_offset = true;
    }
    bone_id = new_addon->addon_item_model->LL_BoneID(WPN_SCOPE_2);
    if (bone_id != BI_NONE)
    {
        m_zoom_params.m_bZoomSecondEnabled = true;
        new_addon->has_second_aim_offset = true;
    }
    m_zoom_params.m_bUseDynamicZoom = new_addon->scope_dynamic_zoom;

    new_addon->addon_item_pos_world = world_trans;

    m_addon_items[addon_id] = new_addon;

    calc_aim_addon_offset();
}

// Метод для расчета оффсета кости прицела в режиме прицеливания
// ВХодные параметры:
// - hud_transform - трансформация худа в мировых координатах
// - addon_offset - смещение и поворот аддона прицела в локальных координатах
// - bone_transform - трансформация кости (wpn_scope или wpn_scope_2) прицела внутри модели
// - hud_aim_target_pos - центр экрана в мировых координатах куда хотим сместить худ в режиме прицеливания
// - rotation_matrix - матрица поворота прицела, учитываем ее если нужно повернуть худ при прицеливании
// - add_rot - поворот худа в режиме прицеливания (радианы), не участует в расчете, только записываем в конечный результат поворота
// - need_calc_with_rot - нужно ли учитывать поворот прицела при расчете оффсета
// - сoff - коэффициент для корректировки глубины худа (ближе к камере или дальше)
// - bone_name - имя кости, трансформацию которой копирует аддон (ее так же нужно учитывать)
// Возвращаемые параметры:
// - out_offset - оффсет худа в локальных координатах в режиме прицеливания
// - out_rot - поворот худа в режиме прицеливания (радианы), записываем в конечный результат поворота
void CWeapon::get_aim_offset_to_center(
    Fmatrix hud_transform,
    Fmatrix hud_cam,
    Fmatrix addon_offset,
    Fmatrix bone_transform,
    Fvector hud_aim_target_pos,
    Fmatrix rotation_matrix,
    const Fvector& correct_offset,
    const Fvector& correct_rot,
    Fvector add_rot,
    bool need_calc_with_rot,
    float coff,
    shared_str bone_name,
    Fvector& out_offset,
    Fvector& out_rot
)
{
    attachable_hud_item* hi = HudItemData();
    if (!hi)
        return;

    // 1. Получаем базовую трансформацию худа (обычно это позиция оружия в первом кадре анимации idle)
    Fmatrix cam_base_transform = hud_cam;
    Fmatrix m_item_transform = hud_transform;
    Fmatrix bone_transform_2;
    bone_transform_2.identity();

    Fmatrix hand_ancor_transform = hi->m_parent->tmp;

    // 2. Получаем трансформацию кости оружия к которой прикреплен аддон если такая кость была указана в конфиге
    bool has_bone = bone_name.c_str() != nullptr;
    if (has_bone)
    {
        const u16 bone_id = hi->m_model_2->LL_BoneID(bone_name.c_str());
        if (bone_id != BI_NONE)
            bone_transform_2.set(hi->m_model_2->LL_GetTransform(bone_id));
    }

    // Создаем матрицу коррекции "кривой" анимации
    Fmatrix m_correction;
    m_correction.setHPB(correct_rot.x, correct_rot.y, correct_rot.z);
    m_correction.c.set(correct_offset);

    Fmatrix m_item_cur;
    m_item_cur.mul(m_item_transform, m_correction);

    // 3. Создаем матрицу с дополнительным поворотом
    Fmatrix m_item_with_rot = m_item_cur;
    if (need_calc_with_rot)
    {
        m_item_with_rot.mulB_43(rotation_matrix);
        cam_base_transform.mulB_43(rotation_matrix);
    }

    // 4. Позиция кости с кастомным поворотом
    Fmatrix scope_global_with_rot;
    scope_global_with_rot.set(m_item_with_rot);
    if (has_bone)
        scope_global_with_rot.mulB_43(bone_transform_2);
    scope_global_with_rot.mulB_43(addon_offset);
    scope_global_with_rot.mulB_43(bone_transform);

    // 5. Вычисляем где должна быть кость БЕЗ кастомного поворота
    Fmatrix scope_global_no_rot;
    scope_global_no_rot.set(m_item_cur);
    if (has_bone)
        scope_global_no_rot.mulB_43(bone_transform_2);
    scope_global_no_rot.mulB_43(addon_offset);
    scope_global_no_rot.mulB_43(bone_transform);

    // 6. Вычисляем коррекцию между этими позициями
    Fvector world_correction;
    world_correction.sub(scope_global_no_rot.c, scope_global_with_rot.c);

    // 7. Вычисляем оффсет для смещения кости в центре экрана
    Fvector world_center_correction;
    world_center_correction.sub(hud_aim_target_pos, scope_global_with_rot.c);

    // 8. Преобразуем коррекции в локальные координаты
    Fmatrix inv_item_transform;
    // inv_item_transform.invert(m_item_with_rot);
    inv_item_transform.invert(cam_base_transform);
    Fvector local_correction;
    inv_item_transform.transform_dir(local_correction, world_correction);
    Fvector local_center_correction;
    inv_item_transform.transform_dir(local_center_correction, world_center_correction);
    Fvector local_correction_w_rot;
    local_correction_w_rot.set(local_center_correction);

    // 9. Компенсируем разницу если есть поворот
    if (need_calc_with_rot)
        local_correction_w_rot.sub(local_correction);

    // 10. Записываем результаты
    out_offset.set(
        local_correction_w_rot.x,
        local_correction_w_rot.y,
        local_correction_w_rot.z * 0.2f * coff
    );
    out_rot.set(add_rot);

}
void CWeapon::calc_aim_addon_offset()
{
    if (!bUseAttachmentSystem)
        return;

    CDebugRenderer& render = Level().debug_renderer();

    bool latest_was_inited = false;
    Fvector hud_aim_pos, hud_aim_rot;
    float depth = 0.5f;
    for (auto [addon_id, item] : m_addon_items)
    {
        attachable_hud_item* hi = HudItemData();
        if (!hi)
            continue;

        Fmatrix bone_transform;
        Fmatrix m_item_transform = hi->hud_transform;
        Fmatrix hand_ancor_transform = hi->m_parent->tmp;
        Fvector ancor_rot;
        hand_ancor_transform.getHPB(ancor_rot.x, ancor_rot.y, ancor_rot.z);

        if (!bApplyAncorTransform)
            ancor_rot.set(0.0f, 0.0f, 0.0f);

        // 3. Вычисляем центр экрана
        Fmatrix hud_cam;
        Actor()->Cameras().hud_camera_Matrix(hud_cam);
        // центр экрана в мировых координатах куда хотим сместить худ в режиме прицеливания
        Fvector hud_aim_target_pos;
        hud_aim_target_pos.mad(hud_cam.c, hud_cam.k, depth);
    
        Fmatrix addon_offset = item->addon_item_pos;
        u8 idx = item->on_first_line ? 3 : 4;

        u16 bone_id = item->addon_item_model->LL_BoneID(WPN_SCOPE);
        if (bone_id != BI_NONE)
        {
            // 1. Получаем трансформацию кости прицела
            bone_transform = item->addon_item_model->LL_GetTransform(bone_id);

            // берем попорот худа в режиме прицеливания (радианы)
            Fvector rot = ancor_rot;
            Fmatrix rotation_matrix;
            rotation_matrix.identity();
            Fmatrix R;
            // Вектор корректировки поворота худа в локальных координатах в режиме прицеливания
            Fvector correct_rot = hi->m_measures.m_hands_offset[1][idx];
            rot.add(correct_rot);
            R.rotateZ(-item->addon_aim_z_rot); rotation_matrix.mulA_43(R);
            // R.rotateX(correct_rot.x); rotation_matrix.mulA_43(R);
            // R.rotateY(correct_rot.y); rotation_matrix.mulA_43(R);
            // R.rotateZ(correct_rot.z); rotation_matrix.mulA_43(R);

            rot.z += item->addon_aim_z_rot;

            get_aim_offset_to_center(
                m_item_transform,
                hud_cam,
                addon_offset,
                bone_transform,
                hud_aim_target_pos,
                rotation_matrix,
                hi->m_measures.m_hands_offset[0][idx],
                correct_rot,
                rot,
                // false,
                !fis_zero(rot.magnitude()),
                g_aim_z_offset_coff,
                item->bone_name,
                item->calc_aim_offset,
                item->calc_aim_rot
            );

            item->has_aim_offset = true;
        }

        bone_id = item->addon_item_model->LL_BoneID(WPN_SCOPE_2);
        if (bone_id != BI_NONE)
        {
            // Получаем трансформацию кости
            bone_transform = item->addon_item_model->LL_GetTransform(bone_id);

            // берем поворот худа в режиме прицеливания (радианы)
            Fvector rot = ancor_rot;
            Fmatrix rotation_matrix;
            rotation_matrix.identity();
            Fmatrix R;
            // Вектор корректировки поворота худа в локальных координатах в режиме прицеливания
            Fvector correct_rot = hi->m_measures.m_hands_offset[1][idx];
            rot.add(correct_rot);
            R.rotateZ(-item->addon_aim_z_rot); rotation_matrix.mulA_43(R);
            // R.rotateY(correct_rot.y); rotation_matrix.mulA_43(R);
            // R.rotateX(correct_rot.x); rotation_matrix.mulA_43(R);
            // R.rotateZ(correct_rot.z); rotation_matrix.mulA_43(R);

            rot.z += item->addon_aim_z_rot;

            get_aim_offset_to_center(
                m_item_transform,
                hud_cam,
                addon_offset,
                bone_transform,
                hud_aim_target_pos,
                rotation_matrix,
                hi->m_measures.m_hands_offset[0][idx],
                correct_rot,
                rot,
                // false,
                !fis_zero(rot.magnitude()),
                g_second_aim_z_offset_coff,
                item->bone_name,
                item->calc_second_aim_offset,
                item->calc_second_aim_rot
            );

            item->has_second_aim_offset = true;
        }

        bone_id = item->addon_item_model->LL_BoneID(DOT);
        if (bone_id != BI_NONE)
        {
            // Позиционирование самой точки ЛЦУ считает CWeapon::UpdateLaserDots().
            // Здесь остаётся только смещение худа в режиме прицеливания для ЛЦУ.
            item->calc_aim_offset.set(-0.04f, -0.04f, 0);
            item->calc_aim_rot.set(0, 0, -0.2f);
            item->calc_second_aim_offset.set(-0.04f, -0.04f, 0);
            item->calc_second_aim_rot.set(0.f, 0.f, -0.2f);
            item->has_second_aim_offset = true;
        }

        if (item->has_second_aim_offset && !latest_was_inited)
        {
            hud_aim_pos = item->calc_second_aim_offset;
            hud_aim_rot = item->calc_second_aim_rot;
        }
        if (item->is_latest_zoomed)
            latest_was_inited = true;
    }

    m_hands_offset[0][1].set(hud_aim_pos);
    m_hands_offset[1][1].set(hud_aim_rot);

    UpdateAltScope();
    UpdateAddonsVisibility();
    InitAddons();
    LoadAltHudAim();
    UpdateAddonsOffset();
}

void CWeapon::SwitchZoomableAddon(bool forward)
{
    auto current = FindCurrentZoomedAddon();
    auto found = m_addon_items.end();
    
    if (current != m_addon_items.end())
    {
        auto next = forward ? std::next(current) : current == m_addon_items.begin() 
                          ? m_addon_items.end() : std::prev(current);
        found = FindNextAddon(next, forward);
    }
    
    if (found == m_addon_items.end())
        found = FindNextAddon(forward ? m_addon_items.begin() : std::prev(m_addon_items.end()), forward);

    UpdateZoomedAddon(current, found);
}

CWeapon::AddonIter CWeapon::FindNextAddon(CWeapon::AddonIter start, bool forward)
{
    if (m_addon_items.empty() || start == m_addon_items.end())
        return m_addon_items.end();

    auto it = start;
    const auto& end = forward ? m_addon_items.end() : m_addon_items.begin();

    while (it != end) 
    {
        if (it->second && IsAddonSuitableForZoom(*it))
            return it;

        forward ? ++it : --it;

        // Защита от выхода за границы контейнера
        if (it == m_addon_items.end())
            break;
    }

    // Дополнительная проверка для reverse-итерации (если дошли до begin)
    if (!forward && it == end && end != m_addon_items.end() && IsAddonSuitableForZoom(*end))
        return end;

    return m_addon_items.end();
}

bool CWeapon::IsAddonSuitableForZoom(const std::pair<u32, addon_item*>& addon)
{
    if (!addon.second)
        return false;

    // Аддон должен иметь второе прицеливание
    if (!addon.second->has_second_aim_offset)
        return false;

    // При g_3d_scope_type == 0 пропускаем прицелы, у которых есть сетка (has_scope_texture)
    if (g_3d_scope_type == 0 && addon.second->has_scope_texture)
        return false;

    return true;
}

CWeapon::AddonIter CWeapon::FindCurrentZoomedAddon()
{
    return std::find_if(m_addon_items.begin(), m_addon_items.end(), [](std::pair<u32, addon_item*> item) {
        return item.second->is_latest_zoomed;
    });
}

void CWeapon::UpdateZoomedAddon(AddonIter current, AddonIter found)
{
    if (found == m_addon_items.end()) return;

    if (current != m_addon_items.end())
        current->second->is_latest_zoomed = false;
    
    found->second->is_latest_zoomed = true;
    m_hands_offset[0][1].set(found->second->calc_second_aim_offset);
    m_hands_offset[1][1].set(found->second->calc_second_aim_rot);
}

namespace
{
void destroy_addon_item_models(addon_item* a)
{
    if (!a || !GEnv.Render)
        return;
    if (a->addon_item_model)
    {
        IRenderVisual* v = a->addon_item_model->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
        a->addon_item_model = nullptr;
    }
    if (a->addon_item_model_2)
    {
        IRenderVisual* v = a->addon_item_model_2->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
        a->addon_item_model_2 = nullptr;
    }
    a->laser_glow.destroy();
}

// Препятствие ближе эмиттера на столько метров - считаем, что ствол упёрт в него.
constexpr float LASER_DOT_MUZZLE_EPS = 0.05f;

// Раскладывает аддон в мир для заданной трансформации оружия и позы его скелета.
// parent_bone - кость оружия, к которой прикреплён аддон (identity, если кости нет).
//
// addon_world - трансформация самого аддона: из неё берётся БАЗИС луча.
// dot_origin  - мировая точка кости "dot": из неё берётся ТОЧКА ВЫХОДА луча.
//
// Ориентацию кости "dot" использовать нельзя: в моделях ЛЦУ её оси вырождены (нулевые),
// потому что скелет модели аддона отдельно не пересчитывается. Старый код по этой же причине
// брал направление из трансформации аддона, а позицию - из кости.
void build_dot_placement(const addon_item& item, const Fmatrix& item_world, const Fmatrix& parent_bone,
    Fmatrix& addon_world, Fvector& dot_origin)
{
    addon_world.set(item_world);

    if (!fis_zero(item.scale))
    {
        Fmatrix scale_transform;
        scale_transform.scale(Fvector().set(item.scale, item.scale, item.scale));
        addon_world.mulB_43(scale_transform);
    }

    addon_world.mulB_43(parent_bone);
    addon_world.mulB_43(item.addon_item_pos);

    Fmatrix dot_world;
    dot_world.mul_43(addon_world, item.addon_item_model->LL_GetTransform(item.dot_bone_id));
    dot_origin.set(dot_world.c);
}

// Оси матрицы без масштаба: направление луча переносим между позами только поворотом.
// Возвращает false, если базис вырожден (нулевые оси) и пользоваться им нельзя.
bool extract_basis(const Fmatrix& src, Fvector& i, Fvector& j, Fvector& k)
{
    i.normalize_safe(src.i);
    j.normalize_safe(src.j);
    k.normalize_safe(src.k);

    return i.square_magnitude() > EPS_S && j.square_magnitude() > EPS_S && k.square_magnitude() > EPS_S;
}

// Базис оружия как запасной вариант: если трансформация аддона вырождена, луч всё равно
// должен остаться жёстко связанным с оружием.
void extract_basis_with_fallback(
    const Fmatrix& preferred, const Fmatrix& fallback, Fvector& i, Fvector& j, Fvector& k)
{
    if (extract_basis(preferred, i, j, k))
        return;

    if (extract_basis(fallback, i, j, k))
        return;

    i.set(1.f, 0.f, 0.f);
    j.set(0.f, 1.f, 0.f);
    k.set(0.f, 0.f, 1.f);
}
} // namespace

bool CWeapon::LaserDotsAllowed()
{
    if (m_addon_items.empty())
        return false;

    if (!ParentIsActor() || H_Parent() != Level().CurrentEntity())
        return false;

    CActor* actor = smart_cast<CActor*>(H_Parent());
    if (!actor || actor->inventory().ActiveItem() != this)
        return false;

    // Заодно отсекает вид от третьего лица, потерю фокуса и отсутствие данных худа.
    return GetHUDmode() != FALSE;
}

void CWeapon::DeactivateLaserDots()
{
    for (auto& [addon_id, item] : m_addon_items)
    {
        if (item && item->laser_glow)
            item->laser_glow->set_active(false);
    }
}

// Позиционирование точки ЛЦУ.
//
// Луч жёстко привязан к оружию, но его направление в локальных координатах кости "dot"
// подбирается каждый кадр так, чтобы в позе покоя луч проходил ровно через перекрестие на
// текущей дистанции до препятствия. Затем это направление переносится в реальную
// (анимированную) позу оружия.
//
// В покое обе позы совпадают, поэтому точка стоит в центре экрана на любой дистанции; при
// анимации худа точка смещается ровно на дельту анимации. Позиция и ориентация крепления
// аддона при переносе сокращаются, поэтому поведение одинаково для всех стволов и всех мест
// крепления ЛЦУ - без единой настройки в конфигах и консоли.
void CWeapon::UpdateLaserDots()
{
    if (!LaserDotsAllowed())
    {
        DeactivateLaserDots();
        return;
    }
    // K5: below the dots may be activated - CWeapon::UpdateCL switches them off once out of the actor's hands
    m_laser_dots_maybe_active = true;

    attachable_hud_item* hi = HudItemData();
    CActor* actor = smart_cast<CActor*>(H_Parent());

    // Базис худ-камеры - тот же, из которого строятся трансформации худа. Device.vCamera*
    // здесь использовать нельзя: камерные эффекторы (отдача) разводят эти базисы, и точка
    // начинает дёргаться отдельно от оружия.
    Fmatrix cam;
    actor->Cameras().hud_camera_Matrix(cam);

    const float zoom_factor = clampr(GetZRotatingFactor(), 0.f, 1.f);

    // Дистанция до препятствия по оси взгляда - на ней и должно стоять перекрестие.
    // Сцена одна на все аддоны, поэтому трассируем один раз по максимальной дальности.
    float max_range = 0.f;
    for (const auto& [addon_id, item] : m_addon_items)
    {
        if (item && item->laser_glow && item->has_laser_dot && item->addon_item_model &&
            item->laser_range > max_range)
        {
            max_range = item->laser_range;
        }
    }

    if (max_range <= 0.f)
        return;

    collide::rq_result center_query{};
    const bool center_hit = Level().ObjectSpace.RayPick(
        cam.c, cam.k, max_range, collide::rqtBoth, center_query, Level().CurrentEntity());

    const float center_range = center_hit ? center_query.range : max_range;

    Fvector center_point;
    center_point.mad(cam.c, cam.k, center_range);

    for (auto& [addon_id, item] : m_addon_items)
    {
        if (!item || !item->laser_glow || !item->has_laser_dot || !item->addon_item_model)
            continue;

        // Поза кости оружия, на которой висит аддон: текущая и опорная (статический первый
        // кадр idle, смешанный между положением от бедра и в прицеле).
        Fmatrix cur_parent, rest_parent;
        cur_parent.identity();
        rest_parent.identity();

        if (item->bone_name.c_str() != nullptr)
        {
            const u16 parent_bone_id = hi->m_model->LL_BoneID(item->bone_name.c_str());
            if (parent_bone_id != BI_NONE)
            {
                cur_parent.set(hi->m_model->LL_GetTransform(parent_bone_id));
                hi->rest_bone_transform(parent_bone_id, zoom_factor, rest_parent);
            }
        }

        Fmatrix rest_addon, cur_addon;
        Fvector rest_origin, cur_origin;
        build_dot_placement(*item, hi->m_item_rest_transform, rest_parent, rest_addon, rest_origin);
        build_dot_placement(*item, hi->m_item_transform, cur_parent, cur_addon, cur_origin);

        // Базис луча берём из трансформации аддона: оси кости "dot" в моделях ЛЦУ вырождены.
        Fvector rest_i, rest_j, rest_k;
        Fvector cur_i, cur_j, cur_k;
        extract_basis_with_fallback(rest_addon, hi->m_item_rest_transform, rest_i, rest_j, rest_k);
        extract_basis_with_fallback(cur_addon, hi->m_item_transform, cur_i, cur_j, cur_k);

        // Препятствие ближе самого эмиттера: ствол упёрт в стену, трассировать нечего -
        // держим точку прямо на перекрестии.
        const float emitter_depth = cam.k.dotproduct(Fvector().sub(rest_origin, cam.c));
        if (center_range <= emitter_depth + LASER_DOT_MUZZLE_EPS)
        {
            item->laser_glow->set_position(center_point);
            item->laser_glow->set_direction(cam.k);
            item->laser_glow->set_color(item->laser_color);
            item->laser_glow->set_radius(item->laser_glow_radius);
            item->laser_glow->set_active(true);
            continue;
        }

        // Направление, при котором луч из позы покоя попадает ровно в центр экрана.
        Fvector rest_dir;
        rest_dir.sub(center_point, rest_origin);
        if (rest_dir.square_magnitude() <= EPS_S)
        {
            item->laser_glow->set_active(false);
            continue;
        }
        rest_dir.normalize();

        // Переносим направление в текущую позу через локальные координаты аддона.
        const float local_x = rest_dir.dotproduct(rest_i);
        const float local_y = rest_dir.dotproduct(rest_j);
        const float local_z = rest_dir.dotproduct(rest_k);

        Fvector laser_direction;
        laser_direction.set(0.f, 0.f, 0.f);
        laser_direction.mad(cur_i, local_x);
        laser_direction.mad(cur_j, local_y);
        laser_direction.mad(cur_k, local_z);

        if (laser_direction.square_magnitude() <= EPS_S)
        {
            item->laser_glow->set_active(false);
            continue;
        }
        laser_direction.normalize();

        collide::rq_result ray_query{};
        const bool has_pick = Level().ObjectSpace.RayPick(cur_origin, laser_direction, item->laser_range,
            collide::rqtBoth, ray_query, Level().CurrentEntity());

        if (!has_pick)
        {
            item->laser_glow->set_active(false);
            continue;
        }

        Fvector hit_position;
        hit_position.mad(cur_origin, laser_direction, ray_query.range);

        item->laser_glow->set_position(hit_position);
        item->laser_glow->set_direction(laser_direction);
        item->laser_glow->set_color(item->laser_color);
        item->laser_glow->set_radius(item->laser_glow_radius);
        item->laser_glow->set_active(true);
    }
}

void CWeapon::HotReloadModelsAfterSystemIni()
{
    if (GEnv.isDedicatedServer || !GEnv.Render)
        return;

    pcstr section = m_section_id.c_str();
    if (!section || !section[0] || !pSettings->section_exist(section))
        return;

    const int saved_ammo = iAmmoElapsed;
    const int saved_mag = iMagazineSize;

    reload(section);
    // Like CHudItem::Load but replace sndBore (LoadSound asserts if alias already exists).
    // Use m_section_id (shared_str) so read_if_exists is not ambiguous vs pcstr overload.
    hud_sect = pSettings->read_if_exists<pcstr>(m_section_id, "hud", nullptr);
    if (m_animation_slot != u32(-1))
        m_animation_slot = pSettings->read_if_exists<u32>(m_section_id, "animation_slot", m_animation_slot);
    else
        m_animation_slot = pSettings->r_u32(m_section_id.c_str(), "animation_slot");
    m_sounds.RemoveSoundItem("sndBore");
    m_sounds.LoadSound(section, "snd_bore", "sndBore", true);

    // CWeapon::reload() does not refresh these (only Load() does); stale values break slot/world offsets after ini hot reload.
    bUseAttachmentSystem = pSettings->read_if_exists<bool>(section, "use_attachment_system", false);
    if (pSettings->line_exist(section, "dont_detachable_slots"))
        sDontDetachableSlots = pSettings->r_string_wb(section, "dont_detachable_slots");
    else
        sDontDetachableSlots = nullptr;
    if (bUseAttachmentSystem)
    {
        Fvector4 w_pos = pSettings->read_if_exists<Fvector4>(m_section_id.c_str(), "attachment_system_offset_on_world_model",
            Fvector4().set(0.f, 0.f, 0.f, 0.f));
        bAttachmentSystemOffsetOnWorldModel.identity();
        bAttachmentSystemOffsetOnWorldModel.setHPB(0.0f, 0.0f, w_pos.w);
        bAttachmentSystemOffsetOnWorldModel.translate_over(w_pos.x, w_pos.y, w_pos.z);
        bApplyAncorTransform = pSettings->read_if_exists<bool>(section, "apply_anchor_transform", false);
    }

    if (pSettings->line_exist(section, "visual"))
    {
        string_path tmp;
        xr_strcpy(tmp, pSettings->r_string(section, "visual"));
        if (strext(tmp))
            *strext(tmp) = 0;
        xr_strlwr(tmp);
        CHudItem::object().cNameVisual_set(tmp);
    }
    CHudItem::object().ReloadVisualFromDisk();

    if (bUseAttachmentSystem)
    {
        xr_map<u32, AddAddonData> by_id;
        for (auto& kv : m_addon_items)
        {
            addon_item* const a = kv.second;
            if (!a)
                continue;
            AddAddonData d{};
            d.item_section_id = a->addon_item_name;
            d.addon_type = a->addon_type;
            d.slot_name = a->slot;
            d.ort = a->ort;
            d.addon_id = kv.first;
            d.parent_id = a->parent_id;
            d.has_scope_texture = a->has_scope_texture != FALSE;
            d.provided_slot_type = a->provided_slot_type;
            d.has_ort = (a->ort != CInventoryItem::EIIAddonOrt::FOrtNone);
            d.scope_dynamic_zoom = a->scope_dynamic_zoom != FALSE;
            d.has_mag_size = a->has_mag_size != FALSE;
            d.was_inited_in_default_slots = a->was_inited_in_default_slots != FALSE;
            d.skip_magazine_sync_on_add = true;
            by_id.emplace(kv.first, d);
        }

        for (auto& kv : m_addon_items)
        {
            destroy_addon_item_models(kv.second);
            xr_delete(kv.second);
        }
        m_addon_items.clear();

        for (auto& kv : m_addon_slots)
            xr_delete(kv.second);
        m_addon_slots.clear();

        LoadAddonSlosts(section);

        if (!by_id.empty())
        {
            xr_set<u32> done;
            const size_t n = by_id.size();
            while (done.size() < n)
            {
                bool progressed = false;
                for (auto& kv : by_id)
                {
                    const u32 id = kv.first;
                    if (done.count(id))
                        continue;
                    const u32 pid = kv.second.parent_id;
                    if (pid == 0 || done.count(pid))
                    {
                        addAddon(kv.second);
                        done.insert(id);
                        progressed = true;
                    }
                }
                if (!progressed)
                {
                    Msg("! HotReloadModelsAfterSystemIni: addon dependency order failed [%s]", section);
                    break;
                }
            }

            u32 max_id = 0;
            for (auto& kv : by_id)
                if (kv.first > max_id)
                    max_id = kv.first;
            m_addon_id = max_id + 1;
        }

        iMagazineSize = saved_mag;
        iAmmoElapsed = saved_ammo;

        UpdateAddonsVisibility();
        UpdateAvailableSecondZoom();
        setSecondZoomOnFirstScopeIfHaveIt();
    }
    else
    {
        for (auto& kv : m_addon_items)
        {
            destroy_addon_item_models(kv.second);
            xr_delete(kv.second);
        }
        m_addon_items.clear();
        for (auto& kv : m_addon_slots)
            xr_delete(kv.second);
        m_addon_slots.clear();
    }

    UpdateAddonsVisibility();

    if (CHudItem* const hud = cast_hud_item())
    {
        if (g_player_hud[0])
            g_player_hud[0]->hot_reload_attached_weapon_hud(hud);
        if (g_player_hud[1])
            g_player_hud[1]->hot_reload_attached_weapon_hud(hud);
    }

    if (bUseAttachmentSystem)
        calc_aim_addon_offset();
    LoadAltHudAim();
    UpdateAddonsOffset();

    InvalidateDynamicInventoryIcons();
    weapon_inv_icon::RenderDynamicInvIconsImmediateForItem(this);
}
