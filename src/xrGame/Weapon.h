#pragma once

#include "xrPhysics/PhysicsShell.h"
#include "WeaponAmmo.h"
#include "PHShellCreator.h"

#include "ShootingObject.h"
#include "hud_item_object.h"
#include "Actor_Flags.h"
#include "Include/xrRender/KinematicsAnimated.h"
#include "xrEngine/Render.h"
#include "firedeps.h"
#include "game_cl_single.h"
#include "first_bullet_controller.h"

#include "CameraRecoil.h"
#include "weapon_inv_icon.h"

class CEntity;
class CActor;
class ENGINE_API CMotionDef;
class CSE_ALifeItemWeapon;
class CSE_ALifeItemWeaponAmmo;
class CWeaponMagazined;
class CParticlesObject;
class CUIWindow;
class CBinocularsVision;
class CNightVisionEffector;

// Always on since 2026-10-18 (their switches wpn_npc_ucl_lite, wpn_npc_dead_owner_skip removed, 41-cvar-cleanup.md):
// K5 of plans/optimization_mt/26-framemove-game-next.md - a cheaper UpdateCL of weapons that are not in the hands of the
// actor: the show / hide / reload sounds are positioned only while one of them plays, state_Fire takes the fire point
// only on the frames that may shoot, the HUD addons and laser dots are left out;
// W1 of plans/optimization_mt/28-updatecl-main.md - the UpdateCL of an idle (or hidden) weapon in the hands of a dead
// owner is skipped like the one of a hidden NPC weapon (CWeapon::TrySkipNpcUpdateCL, its skip_dead_owner reason).

struct addon_slot {
    shared_str slot_name;
    shared_str parent_section;
    shared_str parent_addon_section;
    shared_str bone_name;
    shared_str bone_2_name;
    u32 parent;
    Fmatrix transform;
    Fmatrix transform_2;
    Fmatrix transform_world;
    shared_str busy_by;
    u16 slot_type;
    xr_vector<shared_str> allowed_addons;

    explicit operator bool() const {
        return !slot_name.empty(); // или любое другое условие
    }
};

class addon_item
{
public:
    u32 parent_id;
	shared_str addon_item_name;
	shared_str addon_type;
	shared_str slot;
	shared_str parent;
	shared_str prop_model_name;
    shared_str bone_name;
    shared_str bone_2_name;
	Fmatrix addon_item_transform;
	float addon_aim_z_rot;
	float inherited_aim_z_rot;
	float scale;
	Fmatrix addon_item_pos;
	Fmatrix addon_item_pos_world;
	Fvector calc_aim_offset{};
	Fvector calc_aim_rot{};
	Fvector calc_second_aim_offset{};
	Fvector calc_second_aim_rot{};
    shared_str laser_glow_texture;
    Fcolor laser_color{};
    float laser_glow_radius{};
    float laser_range{};
	IKinematics* addon_item_model{};
	IKinematics* addon_item_model_2{};
    ref_glow laser_glow;
    u16 dot_bone_id{BI_NONE};
	BOOL has_laser_dot{false};
	BOOL has_second_aim_offset{false};
	BOOL has_aim_offset{false};
	BOOL is_latest_zoomed{false};
	BOOL has_scope_texture{false};
	BOOL on_first_line{false};
	BOOL scope_dynamic_zoom{false};
	BOOL has_mag_size{false};
	BOOL was_inited_in_default_slots{false};
	BOOL has_bone_2{false};
    // Inverted attachment: addon visually compensates a 180° parent rotation,
    // so its roll must not rotate the aim HUD. Set via "inverted_attachment" ini prop.
    bool inverted_attachment{false};
    xr_map<shared_str, addon_slot> addon_slots;
    CInventoryItem::EIIAddonOrt ort;
    u16 provided_slot_type;
};

struct AddAddonData {
    shared_str item_section_id;
    shared_str slot_name;
    shared_str addon_type;
    CInventoryItem::EIIAddonOrt ort;
    u32 addon_id; // нужно только для того чтобы корректно востановить аддоны при загрузке
    u32 parent_id;
    u16 provided_slot_type;
    bool has_scope_texture{false};
    bool scope_dynamic_zoom{false};
    bool has_ort{false};
    bool has_mag_size{false};
    bool was_inited_in_default_slots{false};
    // When restoring addons without changing gameplay state (e.g. ini hot reload).
    bool skip_magazine_sync_on_add{};
};

// 24-critical-path.md, M4: tags the CalculateBones of the owner in CWeapon::UpdateXForm with its caller
#if XR_PERF_METRICS
#define WEAPON_XFORM_SOURCE(v) CWeapon::XFormSourceScope CONCATENIZE(_wpn_xfs_, __LINE__)(CWeapon::v)
#else
#define WEAPON_XFORM_SOURCE(v) ((void)0)
#endif

namespace world_commands { struct StalkerUpdateJob; }
class CWeapon : public CHudItemObject, public CShootingObject
{
    friend struct world_commands::StalkerUpdateJob;
    typedef CHudItemObject inherited;

public:
    CWeapon();
    virtual ~CWeapon();

    // аддоны и управление аддонами
    bool bUseAltScope;
    bool bScopeIsHasTexture;
    bool bNVsecondVPavaible;
    bool bNVsecondVPstatus;
    bool bUseAttachmentSystem;
    bool bCollectedAttachmentsForAI{false};
    bool bApplyAncorTransform{false};

    shared_str sDontDetachableSlots;

    Fmatrix bAttachmentSystemOffsetOnWorldModel;

    xr_map<u32, addon_item*> m_addon_items;
    mutable xr_map<shared_str, addon_slot*> m_addon_slots;
    xr_map<shared_str, Fvector3> m_addon_section_offsets;

    void addAddon(AddAddonData data);
    void addAddon(PIItem item);
    void calc_aim_addon_offset();
    void get_aim_offset_to_center(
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
    );
    void CollectAttachmentsAI(TIItemContainer& l_list);
    bool DeterminateParentSlotForAddon(PIItem& item, PIItem weapon, bool for_ai = false);
    bool HasAddonByName(shared_str name) const;
    bool HasAddonWithMagSize();
    std::pair<u32, addon_item*> GetAddonFromSlot(u32 parent_id, shared_str slot_name) const;
    std::pair<u32, addon_item*> GetAddonMainScope() const;
    u16 getCountInstalledSecondAimAddons() const;
    void setSecondZoomOnFirstScopeIfHaveIt();
    void HotReloadModelsAfterSystemIni();
    shared_str GetSlotKey(shared_str slot_name, u32 addon_parent_id, u32 addon_id);

    virtual bool bInZoomRightNow() const { return !IsSecondZoomed() && m_zoom_params.m_fZoomRotationFactor > 0.05; }
    IC bool bIsSecondVPZoomPresent() const { return GetSecondVPZoomFactor() > 0.000f; }
    bool bLoadAltScopesParams(LPCSTR section);
    bool bLoadzCollimatorScopesParams(LPCSTR section);
    virtual bool bMarkCanShow() { return IsZoomed() || IsSecondZoomed(); }
    bool bChangeNVSecondVPStatus();

    virtual void UpdateSecondVP(bool bInGrenade = false);
    void UpdateHudOverlay(); // g_3d_scopes 3: HUD overlay scope (no second world render)
    void LoadModParams(LPCSTR section);
    void Load3DScopeParams(LPCSTR section);
    void LoadOriginalScopesParams(LPCSTR section);
    void LoadCurrentScopeParams(LPCSTR section);
    void GetZoomData(const float scope_factor, float& delta, float& min_zoom_factor) const;
    void ZoomDynamicMod(bool bIncrement, bool bForceLimit);
    void UpdateAltScope();

    virtual float GetControlInertionFactor() const;
    IC float GetZRotatingFactor() const { return m_zoom_params.m_fZoomRotationFactor; }

    //============= ЛЦУ (лазерная точка) =============//
    // Позиционирование точки. Вызывается из player_hud::update() после того, как посчитаны
    // трансформы худа текущего кадра, чтобы луч и оружие были из одного кадра.
    void UpdateLaserDots();
    // Гасит все точки (оружие убрано в инвентарь / не активный предмет худа).
    void DeactivateLaserDots();
    // true, если оружие сейчас активный предмет худа игрока и точки нужно рисовать.
    bool LaserDotsAllowed();
    // Смещение худа при прицеливании текущего кадра (identity от бедра). Часть позы покоя:
    // без него точка уезжала бы из центра во время перехода бедро <-> прицел.
    IC const Fmatrix& GetHudZoomOffset() const { return m_hud_zoom_offset; }
    IC float GetSecondVPZoomFactor() const { return m_zoom_params.m_fSecondVPFovFactor; }
    float GetHudFov();
    float GetSecondVPFov() const;
    float GetScopeLenseZoom() const;
    /// Обновляет сглаженное значение зума линзы и возвращает его (для плавного уменьшения при выходе из прицела)
    float GetScopeLenseZoomSmoothed(float dt);
    /// true — сетка прицела во второй фокальной плоскости (SFP, постоянный экранный размер),
    /// false — в первой (FFP, сетка растёт вместе с увеличением)
    IC bool IsScopeReticleSFP() const { return m_bScopeReticleSFP; }

    shared_str GetNameWithAttachment();

    float m_fScopeInertionFactor;
    float m_fZoomStepCount;
    float m_fZoomMinKoeff;
    // SWM3.0 hud collision
    float m_hud_fov_add_mod;
    float m_nearwall_dist_max;
    float m_nearwall_dist_min;
    float m_nearwall_last_hud_fov;
    float m_nearwall_target_hud_fov;
    float m_nearwall_speed_mod;
    float m_hud_fov_before_zoom; // Editing base for wheel-adjusted scope HUD FOV (AdjustScopeHudFov)

    // A27 (plans/addons_gwd_wave/engine_a27_weapon_handling.md): HUD pose near a wall (the barrel is raised, OGSR-style)
    // and a lowered weapon on sprint for weapons without their own anm_idle_sprint. Offsets are in HUD space: metres and
    // radians, rotation order X, Y, Z like the hands offset. Faded out while aiming; console: hud_nearwall_pose,
    // hud_sprint_lower
    bool m_nearwall_pose_on{true};
    Fvector m_nearwall_target_hud_offset{};
    Fvector m_nearwall_target_hud_rotate{};
    float m_nearwall_pose_time{0.1f}; // ease-out time constant, s: ~95% of the raise / drop in 3x this
    float m_nearwall_pose_k{0.f}; // 0..1, smoothed
    Fvector m_sprint_lower_hud_offset{};
    Fvector m_sprint_lower_hud_rotate{};
    float m_sprint_lower_time{0.2f};
    float m_sprint_lower_k{0.f}; // 0..1, smoothed
    u32 m_handling_pose_frame{0}; // the factors move once per frame even if the HUD is updated twice

    // A27: a fire / aim press that came while the weapon was busy (reload, draw ...) - replayed when it is ready, if the
    // key was not released meanwhile and the press is not older than wpn_input_buffer_ms (console: wpn_input_buffer)
    bool m_input_buffered{false};
    u16 m_input_buffer_cmd{0};
    u32 m_input_buffer_time{0};
    bool BufferInput(u16 cmd, u32 flags);
    void ReplayBufferedInput();
    bool NearWallPoseActive() const; // A27: the near-wall pose replaces the HUD FOV shrink near walls

    float m_weapon_hud_config;
    bool m_weapon_hud_config_valid;
    float m_weapon_hud_adjust_smoothed;

    float m_fLR_MovingFactor;  // Фактор бокового наклона худа при ходьбе [-1; +1]
    float m_fLR_CameraFactor;  // Фактор бокового наклона худа при движении камеры [-1; +1]
    float m_fLR_InertiaFactor; // Фактор горизонтальной инерции худа при движении камеры [-1; +1]
    float m_fUD_InertiaFactor; // Фактор вертикальной инерции худа при движении камеры [-1; +1]

    Fvector m_strafe_offset[4][2]; //pos,rot,data1,data2/ normal,aim-GL --#SM+#--

    // End=================================

    // Generic
    virtual void Load(LPCSTR section);

    virtual bool net_Spawn(CSE_Abstract* DC);
    virtual void net_Destroy();
    virtual void net_Export(NET_Packet& P);
    virtual void net_Import(NET_Packet& P);

    virtual CWeapon* cast_weapon() { return this; }
    virtual CWeaponMagazined* cast_weapon_magazined() { return 0; }
    // serialization
    virtual void save(NET_Packet& output_packet);
    virtual void load(IReader& input_packet);
    virtual bool net_SaveRelevant() { return inherited::net_SaveRelevant(); }
    virtual bool AlwaysTheCrow() override;
    virtual void UpdateCL();
    virtual void shedule_Update(u32 dt);

protected:
    // W3 of plans/optimization_mt/28-updatecl-main.md: CWeapon::UpdateCL after its skip check.
    // CWeaponMagazined::UpdateCL makes the same check first and calls this one, not CWeapon::UpdateCL - the check is not
    // repeated (a second call right after a "no" would answer "no" again: nothing changes in between)
    void UpdateCLChecked();
    // A1 of plans/world_simulation/28-s6c-weapon-fast.md: the skip check at the top of the UpdateCL of the most
    // derived class - which of the three NPC skips of a weapon applies this frame (skip_hidden > skip_owner_lod >
    // skip_dead_owner: the priority the three separate checks had); false = the weapon runs its whole UpdateCL
    bool TrySkipNpcUpdateCL();
    // A1: the one predicate of the three skips: one game type test per frame, one parent lookup, one
    // NpcUpdateCLNothingInFlight, and the crow rules of UpdateCLSkippedChild by the root of the weapon instead of a
    // second H_Root() walk. Non-zero (ENpcSkipReason) = the weapon has nothing to do this frame
    u32 NpcSkipReasons();
    // A1: which of the three NPC skips a weapon has; each keeps the conditions and the bookkeeping of the check it
    // replaces, all three share NpcUpdateCLNothingInFlight():
    //  skip_hidden     - stage 2b of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md (always on in single
    //                    player): a hidden weapon in a slot of an NPC (single player game, the parent is not the
    //                    actor, no show / hide / reload sound playing)
    //  skip_owner_lod  - the UpdateCL LOD (stage 3): an idle (or hidden) weapon whose owner skipped its UpdateCL this
    //                    frame by the distance LOD (CGameObject::ucl_lod_skipped_this_frame of the parent)
    //  skip_dead_owner - W1 of plans/optimization_mt/28-updatecl-main.md: an idle (or hidden) weapon in the hands of a
    //                    dead NPC with no shot timer running (a shot fired at the death still runs its UpdateCL:
    //                    eFire, then the timer)
    enum ENpcSkipReason : u32
    {
        skip_hidden = 1u << 0,
        skip_owner_lod = 1u << 1,
        skip_dead_owner = 1u << 2,
    };

private:
    // Shared by all three: no action, motion, light, particles, vision, laser dot or weapon sound in flight
    bool NpcUpdateCLNothingInFlight();
    // A3 of plans/world_simulation/28-s6c-weapon-fast.md: m_sounds.AnyPlaying() and AnyPlaying({sndShow, sndHide,
    // sndReload, sndReloadEmpty}) of the collection, remembered for the serial of the collection they were asked at
    // (HUD_SOUND_COLLECTION::m_play_serial). A sound starts playing only by a PlaySound of the collection, which moves
    // the serial, and a sound that has finished only turns "playing" into "not playing" - so an answer "this plays
    // nothing" still holds while the serial stays
    void RefreshSoundsQuiet();
    u32 m_sounds_quiet_serial{~0u};
    bool m_sounds_quiet_any{false};   // known: nothing of m_sounds plays (m_sounds.AnyPlaying() == false)
    bool m_sounds_quiet_named{false}; // known: none of sndShow / sndHide / sndReload / sndReloadEmpty plays
    // K5: a laser dot of this weapon may be active (set by UpdateLaserDots, the only place that activates them; reset
    // once K5 has deactivated them out of the actor's hands)
    bool m_laser_dots_maybe_active{false};

protected:
    // K5: the weapon is not in the hands of the actor (an NPC, a monster, the ground) - nothing of it is drawn in the
    // HUD
    bool NpcUclLite();
    // K5: NpcUclLite() and none of the sounds of m_sounds plays - every m_sounds.SetPosition of this frame would be a
    // no-op (CWeaponMagazined::UpdateSounds and its overrides; the XFORM is still refreshed by sounds_fire_point)
    bool NpcSoundsQuiet();

private:

    // F3 of plans/optimization_mt/24-critical-path.md (always on): how UpdateXFormFromOwner gets the bones of the
    // owner - computes them (CalculateBones, what UpdateXForm always did), only advances the animation tracks (an owner
    // nobody draws: its blend callbacks keep their pace, the bone math waits for whoever needs the bones) or takes them
    // as they are (the bones prepass computes them later this frame)
    enum class EOwnerBones : u8
    {
        Calculate,
        TracksOnly,
        AsTheyAre,
    };
    // The body of UpdateXForm after its once-per-frame check: the XFORM from the hand bones of the owner
    void UpdateXFormFromOwner(EOwnerBones bones);
    // F3: how the bones of the owner may be taken for the sound fire point now (Calculate = the exact UpdateXForm);
    // also counts bones/caller/weapon/sounds_* while perf_metrics runs
    EOwnerBones SoundsOwnerBones();
    // The frame dwXF_Frame was stamped by an XFORM built from the owner's bones as they were (F3); 0 = the XFORM of
    // dwXF_Frame is exact. An exact request of the same frame (get_LastFP, the render prepare) recomputes it
    u32 m_xf_lazy_frame{0};
    // The owner the last exact XFORM was computed for (F3 takes the bones as they are only after one exact compute
    // in the same hands: never the bones of a model nobody computed yet)
    u16 m_xf_exact_owner_id{u16(-1)};
    Fvector m_lazy_fp{};

public:
    // F3: the fire point for the show / hide / reload sounds (CWeaponMagazined::UpdateSounds and its overrides). For
    // the actor, the view entity, a dead owner, a second viewport, an owner drawn but not by the bones prepass, or once
    // the fire point of this frame is known (a shot, the flame): get_LastFP(). Otherwise the XFORM is built from the
    // owner's current XFORM and its last computed bones (at most a frame old when the bones prepass computes the owner;
    // older for an owner nobody draws), without stamping the fire point: the shots (state_Fire) and the render prepare
    // of the same frame still get the exact one
    const Fvector& sounds_fire_point();

#if XR_PERF_METRICS
    // 24-critical-path.md, M4: who asks UpdateXForm for the owner's bones (bones/caller/weapon/*): a thread-local tag
    // set around the parts of UpdateCL (WEAPON_XFORM_SOURCE)
    enum : u8
    {
        xfsOther = 0,
        xfsSounds,
        xfsFire,
        xfsFlame,
    };
    struct XFormSourceScope
    {
        explicit XFormSourceScope(u8 source);
        ~XFormSourceScope();
        XFormSourceScope(const XFormSourceScope&) = delete;
        XFormSourceScope& operator=(const XFormSourceScope&) = delete;

    private:
        u8 m_prev;
    };
#endif

public:
    void renderable_Render(u32 context_id, IRenderable* root) override;
    // Render prepare of held items (always, plans/optimization_mt/05-render-prepare-weapons.md): + the shot light (RenderLight) and
    // the render-hud flag, once per frame on main; the addon models go to the bones prepass with the weapon's own visual
    void render_prepare() override;
    void render_prepare_models(xr_vector<IKinematics*>& models) override;
    void SetWeaponIconSnapshot(bool v) { m_bWeaponIconSnapshot = v; }
    bool IsWeaponInventoryIconSnapshot() const override { return m_bWeaponIconSnapshot; }
    void render_hud_mode() override;
    bool need_renderable() override;

    virtual void render_item_ui();
    virtual bool render_item_ui_query();

    virtual void OnH_B_Chield();
    virtual void OnH_A_Chield();
    virtual void OnH_B_Independent(bool just_before_destroy);
    virtual void OnH_A_Independent();
    virtual void OnEvent(NET_Packet& P, u16 type); // {inherited::OnEvent(P,type);}

    virtual void Hit(SHit* pHDS);

    virtual void reinit();
    virtual void reload(LPCSTR section);
    virtual void create_physic_shell();
    virtual void activate_physic_shell();
    virtual void setup_physic_shell();

    virtual void SwitchState(u32 S);

    virtual void OnActiveItem();
    virtual void OnHiddenItem();
    virtual void SendHiddenItem(); // same as OnHiddenItem but for client... (sends message to a server)...
    virtual void OnMoveToRuck(const SInvItemPlace& previous_place);

private:
    bool m_bWeaponIconSnapshot{};
    bool default_addons_was_loaded{false};
    u32 m_addon_id{1};
    typedef xr_map<u32, addon_item*>::iterator AddonIter;

    // для переключения вторичного зума между аддонами
    bool IsAddonSuitableForZoom(const std::pair<u32, addon_item*>& addon);
    AddonIter FindCurrentZoomedAddon();
    AddonIter FindNextAddon(AddonIter start, bool forward);
    void UpdateZoomedAddon(AddonIter current, AddonIter found);
    void SwitchZoomableAddon(bool direction);

    void SwitchToNextZoomableAddon() { SwitchZoomableAddon(true); }
    void SwitchToPrevZoomableAddon() { SwitchZoomableAddon(false); }


public:
    virtual bool can_kill() const;
    virtual CInventoryItem* can_kill(CInventory* inventory) const;
    virtual const CInventoryItem* can_kill(const xr_vector<const CGameObject*>& items) const;
    virtual bool ready_to_kill() const;
    virtual bool NeedToDestroyObject() const;
    virtual ALife::_TIME_ID TimePassedAfterIndependant() const;

protected:
    //время удаления оружия
    ALife::_TIME_ID m_dwWeaponRemoveTime;
    ALife::_TIME_ID m_dwWeaponIndependencyTime;

    virtual bool IsHudModeNow();
    void LoadScope(const shared_str& section);

public:
    void signal_HideComplete();
    virtual bool Action(u16 cmd, u32 flags);

    enum EWeaponStates
    {
        eFire = eLastBaseState + 1,
        eFire2,
        eReload,
        eMisfire,
        eMagEmpty,
        eSwitch,
        eUnMisfire,
        eAimStart,
        eAimEnd,
    };
    enum EWeaponSubStates
    {
        eSubstateReloadBegin = 0,
        eSubstateReloadInProcess,
        eSubstateReloadEnd,
    };
    enum EWeaponAddonSlotType
    {
        ePicatinny = 0,
        eWeaver,
        eDovetail,
        eG3,

        eNone = u16(-1)
    };
    enum
    {
        undefined_ammo_type = u8(-1)
    };
    enum EWeaponLatestZoom
    {
        eMainZoom = 1, // Обычный зум
        eSecondZoom, // Вторичный зум
        eGLZoom, // На подствол

        noZoom,
    };

    IC BOOL IsValid() const { return iAmmoElapsed; }
    // Does weapon need's update?
    BOOL IsUpdating();

    BOOL IsMisfire() const;
    BOOL CheckForMisfire();

    BOOL AutoSpawnAmmo() const { return m_bAutoSpawnAmmo; };
    bool IsTriStateReload() const { return m_bTriStateReload; }
    EWeaponSubStates GetReloadState() const { return (EWeaponSubStates)m_sub_state; }
protected:
    bool m_bTriStateReload;

    // Inv icon GPU regen: set from attach/detach / GE_ADDON_CHANGE; consumed at end of CWeapon::reload().
    bool m_defer_inv_icon_invalidate_after_reload{};

    // a misfire happens, you'll need to rearm weapon
    bool bMisfire;
    bool bClearJamOnly; //used for "reload" misfire animation

    BOOL m_bAutoSpawnAmmo;
    virtual bool AllowBore();

public:
    u8 m_sub_state; // Alundaio: made public
    bool b_forceIconUpdate = false;

    bool IsGrenadeLauncherAttached() const;
    bool IsScopeAttached() const;
    bool IsScopePermament() const;
    bool IsSilencerAttached() const;
    bool IsAddonCanBeDetached(addon_item* addon) const;

    bool mainScopeSlotIsBusy() const;

    xr_vector<addon_slot> getAvaliableSlots() const;
    bool IsAddonAllowedInSlot(const shared_str& slot_key, shared_str addon_section) const;

    ALife::EWeaponAddonStatus GetScopeStatusParent() const;

    virtual bool GrenadeLauncherAttachable();
    virtual bool ScopeAttachable();
    virtual bool SilencerAttachable();

    ALife::EWeaponAddonStatus get_GrenadeLauncherStatus() const { return m_eGrenadeLauncherStatus; }
    ALife::EWeaponAddonStatus get_ScopeStatus() const { return m_eScopeStatus; }
    ALife::EWeaponAddonStatus get_SilencerStatus() const { return m_eSilencerStatus; }
    virtual bool UseScopeTexture() { return bScopeIsHasTexture; };
    // True if the current scope section has scope_zoom_factor (optical/telescopic scope, not collimator).
    bool IsOpticalScope() const;
    //обновление видимости для косточек аддонов
    void SpawnDefaultAddons();
    void UpdateAddonsVisibility();
    void UpdateHUDAddonsVisibility();
    //инициализация свойств присоединенных аддонов
    virtual void InitAddons();
    void LoadAltHudAim();
    void UpdateAddonsOffset();
    void UpdateAvailableSecondZoom();
    void LoadAddonSlosts(LPCSTR section);
    // Section that holds the addon_slot_*_offset lines of a weapon: the weapon itself or its parent_section
    static shared_str SectionForAddonSlotLines(pcstr weapon_section);
    // Root slot lines of a slot-lines section in load order: (line name, slot key), e.g. ("addon_slot_mag_offset", "slot_mag")
    static void GetAddonSlotLines(pcstr slot_lines_section, xr_vector<std::pair<shared_str, shared_str>>& out);
    shared_str GetInstalledMagType();
    shared_str GetInstalledTacGripType();
    bool ResolveAddonConflictsBeforeAttach(const shared_str& addon_section, const shared_str& slot_name, u32 parent_id = 0);
    // True when the addon can take its resolved slot without detaching anything already installed.
    // AI uses it to keep away from evicting addons: an evicted one respawns into the owner's
    // inventory and would immediately be attached back, ping-ponging every frame.
    bool CanAttachWithoutEviction(PIItem item) const;
    // Everything AttachAttachment() would reject (white list, conflicts), checked before Attach() frees
    // the target slot: a rejected replacement must not leave the slot empty. replaced_id is the addon
    // that currently occupies the slot; it and its children are not counted as conflicts.
    bool CanReplaceAddonInSlot(PIItem item, u32 replaced_id) const;

    void SetScopeOffset(Ivector2 pos) { m_iScopeX = pos.x; m_iScopeY = pos.y; }
    void SetSilencerOffset(Ivector2 pos) { m_iSilencerX = pos.x; m_iSilencerY = pos.y; }
    void SetGLOffset(Ivector2 pos) { m_iGrenadeLauncherX = pos.x; m_iGrenadeLauncherY = pos.y; }

    //для отоброажения иконок апгрейдов в интерфейсе
    int GetScopeX() { return m_iScopeX; }
    int GetScopeY() { return m_iScopeY; }
    int GetSilencerX() { return m_iSilencerX; }
    int GetSilencerY() { return m_iSilencerY; }
    int GetGrenadeLauncherX() { return m_iGrenadeLauncherX; }
    int GetGrenadeLauncherY() { return m_iGrenadeLauncherY; }

    const shared_str& GetGrenadeLauncherName() const { return m_sGrenadeLauncherName; }
    const shared_str GetScopeName() const;
    const shared_str& GetSilencerName() const { return m_sSilencerName; }
    IC void ForceUpdateAmmo() { m_BriefInfo_CalcFrame = 0; }
    u8 GetAddonsState() const { return m_flagsAddOnState; };
    void SetAddonsState(u8 st) { m_flagsAddOnState = st; } // dont use!!! for buy menu only!!!
protected:
    //состояние подключенных аддонов
    u8 m_flagsAddOnState;

    //возможность подключения различных аддонов
    ALife::EWeaponAddonStatus m_eScopeStatus;
    ALife::EWeaponAddonStatus m_eSilencerStatus;
    ALife::EWeaponAddonStatus m_eGrenadeLauncherStatus;

    //названия секций подключаемых аддонов
    shared_str m_sScopeName;
    shared_str m_sSilencerName;
    shared_str m_sGrenadeLauncherName;

    //смещение иконов апгрейдов в инвентаре
    int m_iScopeX, m_iScopeY;
    int m_iSilencerX, m_iSilencerY;
    int m_iGrenadeLauncherX, m_iGrenadeLauncherY;

    struct current_addon_t
    {
        union
        {
            u16 data;
            struct
            {
                u16 scope : 6; // 2^6 possible scope sections
                u16 silencer : 5; // 2^5 possible silencer/launcher sections
                u16 launcher : 5;
            };
        };
    };

protected:
    struct SZoomParams
    {
        EWeaponLatestZoom m_iLatestZoomType = EWeaponLatestZoom::noZoom; // какой был последний режим прицеливания

        bool m_bZoomEnabled; //разрешение режима приближения
        bool m_bZoomSecondEnabled; //разрешение режима приближения на коллиматор
        bool m_bHideCrosshairInZoom;
        bool m_bZoomDofEnabled;

        bool m_bIsZoomModeNow; //когда режим приближения включен
        bool m_bIsZoomSecondModeNow; //когда режим приближения включен на коллиматор
        // Frozen result of IsOpticalScope() captured while the player is actually aiming.
        // Holds its value during the ADS exit animation (zoom flags already cleared, but
        // m_fZoomRotationFactor still animating down), so the overlay doesn't flash on
        // when the active-scope check flips from the collimator to the optical scope mid-transition.
        bool m_bOpticalScopeCached = false;
        // Per-weapon crossfade lock for the HUD overlay (g_3d_scopes 3). Set true once the entry
        // fade reaches full alpha while aiming; cleared on aim release. Must be a member (not a
        // function-local static) so switching weapons starts a fresh, clean fade instead of inheriting
        // the previous weapon's lock and skipping the entry animation.
        bool m_bHudOverlayLocked = false;
        float m_fCurrentZoomFactor; //текущий фактор приближения
        float m_fZoomRotateTime; //время приближения

        float m_fIronSightZoomFactor; //коэффициент увеличения прицеливания
        float m_fSecondScopeZoomFactor; //коэффициент увеличения второго прицела (коллиматора)
        float m_fScopeZoomFactor; //коэффициент увеличения прицела

        float m_f3dZoomFactor; //коэффициент мирового зума при использовании второго вьюпорта

        float m_fZoomRotationFactor;
        float m_fSecondZoomRotationFactor;
        float m_fSecondVPFovFactor;

        Fvector m_ZoomDof;
        Fvector4 m_ReloadDof;
        Fvector4 m_ReloadEmptyDof;

        bool m_bUseDynamicZoom;
        bool m_bSwitchBetweenSecondsZooms{false};
        shared_str m_sUseZoomPostprocess;
        shared_str m_sUseBinocularVision;
        CBinocularsVision* m_pVision;
        CNightVisionEffector* m_pNight_vision;

    } m_zoom_params;

    float m_fRTZoomFactor; // run-time zoom factor
    float m_fSecondRTZoomFactor; //текущий зум для 3д прицела
    float m_fScopeLenseZoomSmoothed; // сглаженное значение зума линзы для шейдера [0.1, 1.0], плавный переход при выходе из прицела
    bool m_bScopeReticleSFP; // сетка прицела в SFP (не масштабируется зумом); читается из секции прицела
    CUIWindow* m_UIScope;

    xr_vector<shared_str> bullets_bones;
    int bullet_cnt;
    int last_hide_bullet;
    bool bHasBulletsToHide;
    u16 m_bullet_show_frame;

    virtual void HUD_VisualBulletUpdate(bool force = false, int force_idx = -1);

public:
    IC bool IsZoomEnabled() const { return m_zoom_params.m_bZoomEnabled; }
    IC bool IsZoomSecondEnabled() const { return m_zoom_params.m_bZoomSecondEnabled; }
    virtual void ZoomInc();
    virtual void ZoomDec();
    virtual void OnZoomIn();
    virtual void OnZoomOut();
    virtual void OnZoomFirstOut();
    virtual void OnZoomSecondOut();
    virtual void OnZoomSecondIn();
    // Ручная подстройка базового HUD FOV в прицеливании (используется при зажатом LCTRL и прокрутке колеса)
    void AdjustScopeHudFov(float wheel_delta);
    // Per-weapon HUD FOV (от бедра): консоль weapon_hud / секция weapon_hud
    void AdjustWeaponHudFov(float wheel_delta);
    IC bool IsZoomed() const { return m_zoom_params.m_bIsZoomModeNow; };
    IC bool IsSecondZoomed() const { return m_zoom_params.m_bIsZoomSecondModeNow; };
    CUIWindow* ZoomTexture();

    bool ZoomHideCrosshair();
    IC float GetZoomFactor() const { return m_zoom_params.m_fCurrentZoomFactor; }
    IC void SetZoomFactor(float f) { m_zoom_params.m_fCurrentZoomFactor = f; }
    virtual float CurrentZoomFactor();
    //показывает, что оружие находится в соостоянии поворота для приближенного прицеливания
    bool IsRotatingToZoom() const { return (m_zoom_params.m_fZoomRotationFactor < 1.f); }
    virtual u8 GetCurrentHudOffsetIdx();

    virtual float Weight() const;
    virtual u32 Cost() const;

    Fvector m_hands_offset[2][3]; // pos,rot/ normal,aim,GL
    Fvector m_tmp_offs;
    Fvector m_tmp_rot;
    // Заполняется в UpdateHudAdditional(), читается через GetHudZoomOffset().
    Fmatrix m_hud_zoom_offset{ Fidentity };
    // Aim settle wobble state (cosmetic, not part of m_hud_zoom_offset).
    float m_fAimSettleTimer{ -1.f }; // seconds since the sight was reached, < 0 - inactive
    float m_fPrevAimProgress{ 0.f }; // hip -> sight transition progress of the previous frame
    // Aim HUD pose interpolated towards the target, port of xray-monolith (hud_aim_transition_mode 2).
    Fvector m_aim_lerp_offs{ 0.f, 0.f, 0.f };
    Fquaternion m_aim_lerp_rot; // initialized on the first update (m_aim_lerp_valid)
    u32 m_aim_lerp_frame{ 0 }; // Device.dwFrame of the last interpolation step
    bool m_aim_lerp_valid{ false };

public:
    virtual EHandDependence HandDependence() const { return eHandDependence; }
    bool IsSingleHanded() const { return m_bIsSingleHanded; }
public:
    IC LPCSTR strap_bone0() const { return m_strap_bone0; }
    IC LPCSTR strap_bone1() const { return m_strap_bone1; }
    IC void strapped_mode(bool value) { m_strapped_mode = value; }
    IC bool strapped_mode() const { return m_strapped_mode; }
protected:
    LPCSTR m_strap_bone0;
    LPCSTR m_strap_bone1;
    Fmatrix m_StrapOffset;
    bool m_strapped_mode;
    bool m_can_be_strapped;

    Fmatrix m_Offset;
    // 0-используется без участия рук, 1-одна рука, 2-две руки
    EHandDependence eHandDependence;
    bool m_bIsSingleHanded;

public:
    current_addon_t m_cur_addon;

    //загружаемые параметры
    Fvector vLoadedFirePoint;
    Fvector vLoadedFirePoint2;

private:
    struct SAddonConflictDesc
    {
        xr_vector<shared_str> occupy_groups;
        xr_vector<shared_str> conflict_groups;
        shared_str conflict_mode;
    };

    SAddonConflictDesc GetAddonConflictDesc(const shared_str& addon_section, const shared_str& slot_name = "",
        const shared_str& override_section = "") const;
    bool HasAddonConflict(const SAddonConflictDesc& lhs, const SAddonConflictDesc& rhs) const;
    bool IsAddonConflictDenyMode(const SAddonConflictDesc& lhs, const SAddonConflictDesc& rhs) const;
    void RemoveChildAddonConflicts(xr_vector<u32>& addon_ids) const;
    // Dry run of ResolveAddonConflictsBeforeAttach: collects the installed addons that would have
    // to be detached, without touching anything.
    // Installed addons that are ancestors of the target slot are never conflicts; replaced_id (if any)
    // and its children are skipped too, since a replacement detaches them anyway.
    void CollectAddonConflicts(const shared_str& addon_section, const shared_str& slot_name, u32 parent_id,
        xr_vector<u32>& conflict_ids, bool& deny, u32 replaced_id = u32(-1)) const;
    // Collects conflicts and tells whether they can be resolved: false (with a log line) on a deny
    // conflict or a conflicting addon that cannot be detached.
    bool CheckAddonConflicts(const shared_str& addon_section, const shared_str& slot_name, u32 parent_id,
        u32 replaced_id, xr_vector<u32>& conflict_ids) const;
    bool IsAddonDescendantOf(u32 addon_id, u32 ancestor_id) const;
    bool CanRestoreSavedAddon(const AddAddonData& data) const;
    void WarnDefaultAddonSlotTypeMismatch(pcstr addon_section, pcstr slot_key, u16 slot_type) const;

    // Ключ и операции для пресетов HUD FOV в прицеливании (per-weapon + per-scope)
    shared_str GetScopeHudFovKey() const;
    bool GetScopeHudFovPreset(float& outValue) const;
    void SetScopeHudFovPreset(float value);

    bool GetWeaponHudFovPreset(float& outValue) const;
    void SetWeaponHudFovPreset(float value);
    float GetWeaponHudBase() const;

    firedeps m_current_firedeps;

protected:
    virtual void UpdateFireDependencies_internal();
    virtual void UpdatePosition(const Fmatrix& transform); //.
    virtual void UpdateXForm();
    virtual void UpdateHudAdditional(Fmatrix&);
    // A27: near-wall pose and sprint lowering, applied by UpdateHudAdditional after the aim pose
    void UpdateHandlingPose(CActor* actor, Fmatrix& trans);
    IC void UpdateFireDependencies()
    {
        if (dwFP_Frame == Device.dwFrame)
            return;
        UpdateFireDependencies_internal();
    };

    virtual void LoadFireParams(LPCSTR section);

public:
    IC const Fvector& get_LastFP()
    {
        UpdateFireDependencies();
        return m_current_firedeps.vLastFP;
    }
    IC const Fvector& get_LastFP2()
    {
        UpdateFireDependencies();
        return m_current_firedeps.vLastFP2;
    }
    IC const Fvector& get_LastFD()
    {
        UpdateFireDependencies();
        return m_current_firedeps.vLastFD;
    }
    IC const Fvector& get_LastSP()
    {
        UpdateFireDependencies();
        return m_current_firedeps.vLastSP;
    }

    virtual const Fvector& get_CurrentFirePoint() { return get_LastFP(); }
    virtual const Fvector& get_CurrentFirePoint2() { return get_LastFP2(); }
    virtual const Fmatrix& get_ParticlesXFORM()
    {
        UpdateFireDependencies();
        return m_current_firedeps.m_FireParticlesXForm;
    }
    virtual void ForceUpdateFireParticles();

protected:
    virtual void SetDefaults();

    virtual bool MovingAnimAllowedNow();
    virtual void OnStateSwitch(u32 S, u32 oldState);
    virtual void OnAnimationEnd(u32 state);

    //трассирование полета пули
    virtual void FireTrace(const Fvector& P, const Fvector& D);
    virtual float GetWeaponDeterioration();

    virtual void FireStart() { CShootingObject::FireStart(); }
    virtual void FireEnd();

    virtual void Reload();
    void StopShooting();

    // обработка визуализации выстрела
    virtual void OnShot(){};
    virtual void AddShotEffector();
    virtual void RemoveShotEffector();
    virtual void ClearShotEffector();
    virtual void StopShotEffector();

public:
    float GetBaseDispersion(float cartridge_k);
    float GetFireDispersion(bool with_cartridge, bool for_crosshair = false);
    virtual float GetFireDispersion(float cartridge_k, bool for_crosshair = false);
    virtual int ShotsFired() { return 0; }
    virtual int GetCurrentFireMode() { return 1; }
    //параметы оружия в зависимоти от его состояния исправности
    float GetConditionDispersionFactor() const;
    float GetConditionMisfireProbability() const;
    virtual float GetConditionToShow() const;

public:
    CameraRecoil cam_recoil; // simple mode (walk, run)
    CameraRecoil zoom_cam_recoil; // using zoom =(ironsight or scope)

protected:
    //фактор увеличения дисперсии при максимальной изношености
    //(на сколько процентов увеличится дисперсия)
    float fireDispersionConditionFactor;

    //вероятность осечки при максимальной изношености
    float misfireProbability;
    float misfireConditionK;
    // modified by Peacemaker [17.10.08]
    bool  misfireUseOldFormula{};
    float misfireStartCondition; //изношенность, при которой появляется шанс осечки
    float misfireEndCondition; //изношеность при которой шанс осечки становится константным
    float misfireStartProbability; //шанс осечки при изношености больше чем misfireStartCondition
    float misfireEndProbability; //шанс осечки при изношености больше чем misfireEndCondition
    float conditionDecreasePerQueueShot; //увеличение изношености при выстреле очередью
    float conditionDecreasePerShot; //увеличение изношености при одиночном выстреле

public:
    float GetMisfireStartCondition() const { return misfireStartCondition; }
    float GetMisfireEndCondition() const { return misfireEndCondition; }

protected:
    struct SPDM
    {
        float m_fPDM_disp_base;
        float m_fPDM_disp_vel_factor;
        float m_fPDM_disp_accel_factor;
        float m_fPDM_disp_crouch;
        float m_fPDM_disp_crouch_no_acc;
    };
    SPDM m_pdm;

    float m_crosshair_inertion;
    first_bullet_controller m_first_bullet_controller;

protected:
    //для отдачи оружия
    Fvector m_vRecoilDeltaAngle;

protected:
    //для второго ствола
    void StartFlameParticles2();
    void StopFlameParticles2();
    void UpdateFlameParticles2();

protected:
    shared_str m_sFlameParticles2;
    //объект партиклов для стрельбы из 2-го ствола
    CParticlesObject* m_pFlameParticles2;

protected:
    int GetAmmoCount(u8 ammo_type) const;

public:
    IC int GetAmmoElapsed() const { return /*int(m_magazine.size())*/ iAmmoElapsed; }
    u32 m_aureliusShotSequence{}; // Confirmed native recoil events, independent from magazine refill.
    IC int GetAmmoMagSize() const { return iMagazineSize; }
    int GetSuitableAmmoTotal(bool use_item_to_spawn = false) const;

    void SetAmmoElapsed(int ammo_count);

    virtual void OnMagazineEmpty();
    void SpawnAmmo(u32 boxCurr = 0xffffffff, LPCSTR ammoSect = NULL, u32 ParentID = 0xffffffff);
    bool SwitchAmmoType(u32 flags);

    virtual float Get_PDM_Base() const { return m_pdm.m_fPDM_disp_base; };
    virtual float Get_PDM_Vel_F() const { return m_pdm.m_fPDM_disp_vel_factor; };
    virtual float Get_PDM_Accel_F() const { return m_pdm.m_fPDM_disp_accel_factor; };
    virtual float Get_PDM_Crouch() const { return m_pdm.m_fPDM_disp_crouch; };
    virtual float Get_PDM_Crouch_NA() const { return m_pdm.m_fPDM_disp_crouch_no_acc; };
    virtual float GetCrosshairInertion() const { return m_crosshair_inertion; };
    float GetFirstBulletDisp() const { return m_first_bullet_controller.get_fire_dispertion(); };
protected:
    int iAmmoElapsed; // ammo in magazine, currently
    int iMagazineSize; // size (in bullets) of magazine

    //для подсчета в GetSuitableAmmoTotal
    mutable int m_iAmmoCurrentTotal;
    mutable u32 m_BriefInfo_CalcFrame; //кадр на котором просчитали кол-во патронов
    bool m_bAmmoWasSpawned;

    virtual bool IsNecessaryItem(const shared_str& item_sect);

public:
    xr_vector<shared_str> m_ammoTypes;

    using SCOPES_VECTOR = xr_vector<shared_str>;
    SCOPES_VECTOR m_scopes;
    SCOPES_VECTOR m_addons;
    EWeaponAddonSlotType m_addon_slot_type{eNone};
    u8 m_cur_scope;

    CWeaponAmmo* m_pCurrentAmmo;
    u8 m_ammoType;
    //-	shared_str				m_ammoName; <== deleted
    bool m_bHasTracers;
    u8 m_tracer_phase{0}; // per weapon, across magazines, never serialized
    u8 m_u8TracerColorID;
    u8 m_set_next_ammoType_on_reload;
    // Multitype ammo support
    xr_vector<CCartridge> m_magazine;
    CCartridge m_DefaultCartridge;
    float m_fCurrentCartirdgeDisp;

    bool unlimited_ammo();
    IC bool can_be_strapped() const { return m_can_be_strapped; };

    float GetMagazineWeight(const decltype(m_magazine)& mag) const;

protected:
    u32 m_ef_main_weapon_type;
    u32 m_ef_weapon_type;

public:
    virtual u32 ef_main_weapon_type() const;
    virtual u32 ef_weapon_type() const;

    //Alundaio
    int GetAmmoCount_forType(shared_str const& ammo_type) const;
    virtual void set_ef_main_weapon_type(u32 type) { m_ef_main_weapon_type = type; };
    virtual void set_ef_weapon_type(u32 type) { m_ef_weapon_type = type; };
    virtual void SetAmmoType(u8 type) { m_ammoType = type; };
    u8 GetAmmoType() { return m_ammoType; }
    //-Alundaio

protected:
    // This is because when scope is attached we can't ask scope for these params
    // therefore we should hold them by ourself :-((
    float m_addon_holder_range_modifier;
    float m_addon_holder_fov_modifier;

public:
    virtual void modify_holder_params(float& range, float& fov) const;
    virtual bool use_crosshair() const { return true; }
    bool show_crosshair();
    bool show_indicators();
    virtual BOOL ParentMayHaveAimBullet();
    virtual BOOL ParentIsActor();

private:
    virtual bool install_upgrade_ammo_class(LPCSTR section, bool test);
    bool install_upgrade_disp(LPCSTR section, bool test);
    bool install_upgrade_hit(LPCSTR section, bool test);
    bool install_upgrade_addon(LPCSTR section, bool test);

protected:
    virtual bool install_upgrade_impl(LPCSTR section, bool test);

private:
    float m_hit_probability[egdCount];

public:
    const float& hit_probability() const;

private:
    Fvector m_overriden_activation_speed;
    bool m_activation_speed_is_overriden;
    virtual bool ActivationSpeedOverriden(Fvector& dest, bool clear_override);

    bool m_bRememberActorNVisnStatus;

    Lock render_lock{};

public:
    virtual void SetActivationSpeedOverride(Fvector const& speed);
    bool GetRememberActorNVisnStatus() { return m_bRememberActorNVisnStatus; };
    virtual void EnableActorNVisnAfterZoom();

    virtual void DumpActiveParams(shared_str const& section_name, CInifile& dst_ini) const;
    virtual shared_str const GetAnticheatSectionName() const { return cNameSect(); };

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CGameObject);
};
