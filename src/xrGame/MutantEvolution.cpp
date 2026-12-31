#include "pch_script.h"
#include "MutantEvolution.h"
#include "MutantEvolutionGod.h"
#include "CommandMode.h"
#include "Level.h"
#include "Actor.h"
#include "CharacterPhysicsSupport.h"
#include "entity_alive.h"
#include "xrEngine/Environment.h"
#include "xrEngine/IGame_Persistent.h"
#include "xrEngine/CameraManager.h"
#include "xrEngine/EffectorPP.h"
#include "xrEngine/CameraBase.h"
#include "xrCDB/xrCDB.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "CustomMonster.h"
#include "PHMovementControl.h"
#include "xrPhysics/PHCharacter.h"
#include "Hit.h"
#include "PhysicsShellHolder.h"
#include "ParticlesObject.h"
#include "PhysicObject.h"
#include "xrPhysics/IColisiondamageInfo.h"
#include "Explosive.h"
#include "xrPhysics/IPHWorld.h"
#include "xrPhysics/PHStepDefer.h"
#include "xrPhysics/PhysicsShell.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"
#include "UIGameCustom.h"
#include "ActorEffector.h"
#include "sound_player.h"
#include "ai/monsters/bloodsucker/bloodsucker.h"
#include "ai/monsters/poltergeist/poltergeist.h"
#include "ai/monsters/pseudodog/psy_dog.h"
#include "ai/monsters/controller/controller.h"
#include "ai/monsters/ai_monster_effector.h"
#include "memory_manager.h"
#include "visual_memory_manager.h"
#include "ai/monsters/burer/burer.h"
#include "ai/monsters/pseudogigant/pseudo_gigant.h"
#include "ai/monsters/controlled_entity.h"
#include "ai/monsters/control_animation_base.h"
#include "ai/monsters/control_movement_base.h"
#include "ai/monsters/control_path_builder_base.h"
#include "ai/monsters/monster_velocity_space.h"
#include "ai/stalker/ai_stalker.h"
#include "Include/xrRender/Kinematics.h"
#include "Include/xrRender/KinematicsAnimated.h"
#include "stalker_animation_manager.h"
#include "stalker_animation_manager_inline.h"
#include "stalker_movement_manager_smart_cover.h"
#include "Inventory.h"
#include "CustomOutfit.h"
#include "player_hud.h"
#include "Weapon.h"
#include "WeaponAmmo.h"
#include "EntityCondition.h"
#include "memory_manager.h"
#include "monster_community.h"
#include "xrEngine/Render.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "xrServer_Objects_ALife.h"
#include "ai/monsters/chimera/chimera.h"
#include "xrEngine/IInputReceiver.h"
#include "ai/monsters/dog/dog.h"
#include "memory_manager.h"
#include "visual_memory_manager.h"
#include <algorithm>
#include <shared_mutex>
#include <mutex>
#include <memory>
#include <array>
#include "xrCore/Animation/Bone.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"

namespace mutant_evolution
{
namespace
{
enum class Ability { None, Pounce, Charge, Sweep, Cloak, Shield, Stomp, Psi, PhantomPsi, Telekinesis };
enum class BurerTelePhase { None, AwaitPrepare, Preparing, Held };

struct AbilityProfile
{
    Ability ability = Ability::None;
    float range = 0.f;
    float power = 0.f;
    u32 cooldown = 0;
};

AbilityProfile ability_profile(pcstr section)
{
    struct Entry { pcstr section; AbilityProfile profile; };
    static constexpr Entry profiles[] = {
        {"tushkano_normal", {Ability::Pounce, 1.5f, .16f, 1700}},
        {"boar_normal", {Ability::Charge, 2.25f, .38f, 2400}},
        {"dog_normal", {Ability::Charge, 1.6f, .23f, 1800}},
        {"pseudodog_normal", {Ability::Pounce, 1.8f, .32f, 2300}},
        {"cat_normal_a", {Ability::Pounce, 1.6f, .32f, 1900}},
        {"fracture_normal", {Ability::Sweep, 2.5f, .35f, 1800}},
        {"snork_normal", {Ability::Pounce, 2.2f, .36f, 2100}},
        {"bloodsucker_normal", {Ability::Cloak, 0.f, 0.f, 12000}},
        {"burer_normal", {Ability::Shield, 25.f, .5f, 11000}},
        {"chimera_normal", {Ability::Pounce, 2.7f, .52f, 3000}},
        {"gigant_normal", {Ability::Stomp, 20.f, 1.2f, 7000}},
        {"m_controller_normal", {Ability::Psi, 17.f, .55f, 4000}},
        {"psy_dog", {Ability::PhantomPsi, 9.f, .32f, 6500}},
        {"m_poltergeist_normal_tele", {Ability::Telekinesis, 30.f, .32f, 3200}},
    };
    for (const auto& entry : profiles)
        if (xr_strcmp(section, entry.section) == 0)
            return entry.profile;
    return {};
}

struct ChargeDown
{
    u16 id;
    shared_str name;
    u32 until;
    bool stand_up;
    bool animated;
};
struct Possession
{
    CLevel* level = nullptr;
    CActor* actor = nullptr;
    CCustomMonster* identity = nullptr;
    u16 id = u16(-1);
    CAI_Stalker* host = nullptr;
    u16 host_id = u16(-1);
    std::array<shared_str,2> host_hud_previous{};
    bool host_hud_saved=false;
    bool host_force_update = false;
    bool host_fire = false;
    bool host_fire_request = false;
    bool host_weapon_changed = false;
    bool host_weapon_driven = false;
    bool host_initial_equip=false, host_walk=false, host_crouch=false, host_sprint=false;
    xr_vector<u16> host_weapons;
    u32 host_until = 0;
    float controller_wave_damage=1.f,controller_wave_range=1.f,controller_wave_cooldown=1.f;
    float controller_hold_range=1.f,controller_host_accuracy=1.f,controller_turn=1.f;
    float controller_slow_time=1.f,controller_slow=0.f,controller_host_power=1.f,controller_return_factor=1.f;
    float controller_source_last_hp=0.f,controller_candidate_angle=0.f;
    bool controller_host_exhausted=false;
    u32 controller_candidate_hit_at=0;
    u32 controller_transition_start=0,controller_transition_until=0;
    int controller_transition_kind=0;
    Fvector controller_transition_from{},controller_transition_dir{},controller_zombie_focus{};
    ref_sound controller_fx_sound;
    CParticlesObject* controller_wave_visual=nullptr;
    Fvector controller_wave_visual_origin{},controller_wave_visual_dir{},controller_wave_visual_pos{};
    u32 controller_wave_visual_start=0,controller_wave_visual_end=0;
    float controller_wave_visual_distance=0.f;
    bool controller_cinematic_cut=false,controller_cinematic_cut_done=false;
    bool controller_cinematic_face_turn=false;
    float controller_cinematic_initial_yaw=0.f;
    EEffectorPPType controller_fx_pp_id=ppeNext;
    CEffectorPP* controller_fx_pp=nullptr;
    EEffectorPPType controller_host_psi_id=ppeNext;
    CEffectorPP* controller_host_psi_pp=nullptr;
    u32 controller_host_psi_tick=0;
    xr_vector<u16> controller_ammo;
    u32 controller_disorient_ms=0,controller_turn_ms=0,controller_capture_ready=0;
    u32 controller_source_hit_at=0,controller_slow_at=0,controller_threat_ms=0;
    float controller_hit_angle=0.f;
    int controller_rank=0,controller_mode=1,controller_feedback=0,controller_filter=0;
    u16 controller_pending_zombie=u16(-1);
    const CEntityAlive* controller_pending_identity=nullptr;
    u32 controller_pending_until=0;
    u16 controller_transition_zombie_id=u16(-1);
    const CEntityAlive* controller_transition_zombie_identity=nullptr;
    bool source_offline_allowed = true;
    u16 host_weapon = u16(-1);
    bool selecting_host = false;
    u32 selection_started = 0;
    u16 selected_host = u16(-1);
    const CAI_Stalker* selected_host_identity=nullptr;
    u32 controller_scan_ready=0;
    bool host_zoom = false;
    bool first_person = false;
    bool host_first_person = true;
    bool camera_key_down = false;
    Fvector eye_offset{0.f, .4f, 0.f};
    // FPS: model-local, animated anatomical eye; never smooth world movement.
    Fvector fp_eye_local{};
    bool fp_eye_valid=false;
    bool evolution_camera_pose_valid=false;
    float return_yaw = 0.f;
    float return_pitch = 0.f;
    bool preparing = false;
    bool actor_visible = false;
    bool actor_enabled = false;
    bool actor_visible_for_ai = false;
    bool indicators_shown = false;
    bool crosshair_shown = false;
    bool blocked = false;
    bool aiming = false;
    // Third-person movement owns a world-space target heading. Retaining
    // this intent (rather than the partly turned current heading) lets a
    // short tap complete its turn after release without following the camera.
    bool movement_facing_valid=false;
    float movement_facing_heading=0.f;
    float third_turn_velocity=0.f;
    u32 third_turn_frame=u32(-1),third_turn_at=0;
    bool rat = false;
    float movement_speed = 0.f;
    float original_max_health = 1.f;
    float bite_min = .13f, bite_max = .13f;
    float walk_speed = 0.f, sprint_speed = 0.f;
    float damage_resistance = 0.f, attack_rate = 1.f, pack_bonus = 0.f;
    float bullet_multiplier = -1.f, wound_multiplier = -1.f;
    u32 combat_at = 0;
    float blood_cloak_noise=1.f,blood_heal=0.f,blood_first_hit=0.f,blood_wound_resist=0.f,blood_walk_noise=1.f;
    u32 blood_duration=0,blood_cooldown_ms=0,blood_ready=0,blood_last_hit=0,blood_first_until=0;
    bool blood_first_pending=false;
    struct BloodCorpse { u16 id; shared_str name; const CEntityAlive* identity; };
    xr_vector<BloodCorpse> blood_corpses;
    float chimera_bleed=0.f,chimera_landing_factor=1.f,chimera_long_range=0.f,chimera_long_power=1.f,chimera_ribs=0.f;
    float chimera_travel=0.f,chimera_limit=0.f;
    float chimera_standing_recovery=1.f,chimera_turn_recovery=1.f,chimera_turn_factor=1.f;
    u32 chimera_run_since=0;
    bool chimera_turn_accel=false;
    bool god_host_exit=false;
    float chimera_turn_requested_speed=0.f;
    u32 chimera_last_hit=0,chimera_jump_timeout=0,chimera_landed_at=0;
    int chimera_jump_kind=0;
    bool chimera_airborne=false;
    Fvector chimera_previous{};
    struct ChimeraBleed { u16 id; shared_str name; const CEntityAlive* identity; float remaining; float ratio; u32 started; u32 next; int ticks; };
    xr_vector<ChimeraBleed> chimera_bleeds;
    float boar_stun_factor = 1.f, boar_range = 0.f, boar_damage = 1.f;
    float pseudo_weak=0.f,pseudo_grip=0.f,pseudo_range=0.f,pseudo_pounce_power=1.f;
    u32 pseudo_grip_ms=0;
    float cat_ambush=0.f,cat_leap_factor=1.f;
    u32 cat_undetected_at=0,cat_next_scan=0;
    bool cat_ambush_pending=false,cat_leap_active=false;
    float cat_leap_travel=0.f;
    Fvector cat_leap_previous{};
    float fracture_reach=3.f,fracture_leverage=0.f,fracture_recovery=1.f;
    float fracture_sweep_angle=0.f,fracture_sweep_range=0.f,fracture_sweep_min=0.f,fracture_sweep_max=0.f;
    u32 fracture_recognition_ms=0,fracture_next_scan=0,fracture_last_recovery=0,fracture_last_full_recovery=0;
    unsigned fracture_sweep_targets=0,fracture_last_sweep_hits=0;
    bool fracture_sweeping=false;
    float fracture_last_hit_distance=0.f,fracture_last_hit_power=0.f;
    float zombie_stack_bonus=0.f,zombie_slow_factor=1.f,zombie_slow=0.f;
    u32 zombie_last_hit=0,zombie_grip_ms=0,zombie_slow_at=0;
    u16 zombie_last_target=u16(-1),zombie_grip_id=u16(-1);
    const CEntityAlive* zombie_last_identity=nullptr;
    unsigned zombie_stacks=0;
    float snork_detection=1.f,snork_recovery=1.f,snork_reflex=0.f,snork_range=0.f,snork_power=1.f;
    float snork_wound=0.f,snork_walk=1.f,snork_grip=0.f;
    float snork_slow_factor=1.f,snork_slow_peak=0.f,snork_slow_time_factor=1.f;
    u32 snork_slow_at=0;
    u32 snork_stagger_ms=0,snork_next_hit_until=0,snork_started=0;
    bool snork_leaping=false,snork_airborne=false,snork_blocked=false;
    Fvector snork_landing{},snork_previous{};
    float snork_travel=0.f;
    u16 snork_hit=u16(-1);
    float polter_visibility=1.f,polter_shot_radius=0.f,polter_collision_bonus=0.f,polter_throw_bonus=0.f,polter_capture=1.f,polter_step=1.f;
    u32 polter_shot_duration=0,polter_capture_ms=380;
    bool polter_enhanced=false,polter_throw_event=false;
    float polter_actual_range=30.f;
    float polter_inertia=1.f,polter_hold_threshold=1.f,polter_miss_factor=1.f;
    float polter_accel_calm=0.f,polter_accel_run=0.f;
    u32 polter_balance_ms=0;
    bool polter_motion_configured=false,polter_last_running=false,polter_miss_preparing=false;
    Fvector polter_drive_velocity{};
    // Player-only lightning, finite active interval and independent auto throw.
    // Cooldowns persist across species transfer in the same challenge.
    u32 polter_lightning_until=0,polter_lightning_ready=0,polter_auto_ready=0,polter_next_scan=0,polter_contact_next=0;
    u16 polter_auto_target=u16(-1);
    const CEntityAlive* polter_auto_identity=nullptr;
    unsigned polter_lightning_hits=0,polter_auto_starts=0,polter_auto_fires=0;
    bool polter_flight_gravity=false,polter_accel_key=false;
    // Read-only QA telemetry, no new physics effects or log spam.
    float polter_flight_requested=0.f,polter_flight_actual=0.f,polter_contact_min=999.f,polter_contact_loss=0.f;
    float polter_damage_raw=0.f,polter_damage_scaled=0.f;
    bool polter_flight_fast=false;
    u16 polter_contact_target=u16(-1);
    unsigned polter_contact_attempts=0,polter_damage_seq=0;
    int polter_damage_type=-1;
    Fvector polter_lightning_previous{};
    struct LightningContact {u16 id;const CEntityAlive* identity;u32 ready;};
    xr_vector<LightningContact> polter_lightning_contacts;
    bool pounce_active=false;
    u16 pounce_target=u16(-1);
    const CEntityAlive* pounce_identity=nullptr;
    float pounce_travel=0.f;
    int pounce_stop=0;
    Fvector pounce_previous{};
    float charge_travel = 0.f;
    bool charge_active = false, charge_knockdown = false;
    u16 charge_target = u16(-1);
    int charge_stop = 0;
    u32 stun_until = 0, stun_duration = 0, charge_last_progress = 0;
    Fvector charge_previous{};
    xr_vector<ChargeDown> charge_down;
    bool stats_configured = false;
    bool player_saves_unlocked = false;
    bool previous_visible_for_ai = true, stealth_active = false;
    int stealth_rank = 0;
    u32 stealth_last_action = 0;
    float camera_size = .5f;
    bool previous_force_update = false;
    bool special_animation = false;
    ref_sound melee_sound;
    Hitmark hitmark;
    bool attack_sound = false;
    float yaw = 0.f;
    float pitch = -0.2f;
    u32 attack_start = 0;
    u32 attack_end = 0;
    u32 feed_end = 0;
    u32 jump_time = 0;
    u32 jump_request = 0;
    u32 step_time = 0;
    u32 step_probe_at = 0;
    AbilityProfile profile;
    u32 ability_ready = 0;
    u32 ability_impact = 0;
    u32 dash_end = 0;
    float dash_yaw = 0.f;
    float dash_speed = 0.f;
    float dash_jump_speed = 5.2f;
    float dash_range = 0.f;
    float dash_power = 0.f;
    Fvector dash_previous{};
    bool dash_striking = false;
    u16 held_object = u16(-1);
    u32 cloak_end = 0;
    u32 shield_end = 0;
    float giant_turn=1.f, giant_recovery=1.f, giant_seismic_range=0.f, giant_seismic_factor=0.f;
    float giant_base_bite_min=0.f, giant_base_bite_max=0.f;
    u32 giant_stagger_ms=0, giant_wave_stagger_ms=0, giant_seismic_cooldown=0;
    bool giant_seismic_active=false;
    float giant_accel_factor=1.f, giant_stun_factor=1.f, giant_hit_slow=0.f;
    Fvector giant_drive_velocity{};
    bool giant_last_running=false;
    float burer_gravi_factor = 1.f, burer_mass_factor = 1.f, burer_slow = 0.f;
    u32 burer_slow_ms = 0, burer_shield_bonus_ms = 0, burer_shield_ready = 0;
    float burer_push_factor=1.f,burer_grab_factor=1.f,burer_hold_mobility=0.f,burer_concentration_factor=1.f,burer_release_factor=1.f;
    BurerTelePhase burer_tele_phase=BurerTelePhase::None;
    u16 burer_pending_object=u16(-1),burer_push_target=u16(-1);
    const CPhysicsShellHolder* burer_object_identity=nullptr;
    u32 burer_grab_at=0,burer_hold_until=0,burer_recovery_until=0,burer_release_until=0,burer_shield_continue_at=0;
    u32 burer_grab_base_ms=0,burer_grab_started=0,burer_grab_completed=0,burer_last_recovery_ms=0,burer_release_base_ms=0;
    bool burer_held_kept=false,burer_shield_continuing=false;
    // Owned, finite native character-drive override for purchased TS_Keep mobility.
    CPHCharacter* burer_hold_drive_character=nullptr;
    float burer_hold_saved_max_velocity=0.f;
    Fvector burer_hold_saved_acceleration{};
    // Only a genuinely stalled, ordinarily grounded possessed mutant may use
    // the stock native walking motor. Never let this lease outlive its body.
    CPHCharacter* ground_motor_character=nullptr;
    bool ground_motor_low=false;
    CPHCharacter* ground_motor_sample_character=nullptr;
    Fvector ground_motor_saved_acceleration{};
    float ground_motor_saved_max_velocity=0.f;
    Fvector ground_motor_sample_position{}, ground_motor_sample_direction{};
    u32 ground_motor_sample_at=0;
    float burer_push_distance=0.f;
    u32 awakening_start = 0;
    bool dash_jump = false;
    bool movement[5]{};
    bool rat_slow_walk=false;
    Fvector2 controller_movement{};
    const char* queued_action = nullptr;
    Motion current_motion = Motion::Idle;
};

Possession run;
// Step sounds can be updated by parallel object handlers; no shared mutable
// possession state is read from the step producer. Only the exact cat body is affected.
std::atomic<const CEntityAlive*> cat_step_body{nullptr};
std::atomic<float> cat_step_power{1.f};
std::atomic<u32> cat_step_count{0};
std::atomic<float> cat_step_nominal{0.f},cat_step_emitted{0.f};
void reset_cat_step()
{
    cat_step_body.store(nullptr,std::memory_order_release);
    cat_step_power.store(1.f,std::memory_order_relaxed);
    cat_step_count.store(0,std::memory_order_relaxed);
    cat_step_nominal.store(0.f,std::memory_order_relaxed);cat_step_emitted.store(0.f,std::memory_order_relaxed);
}
// Only one living stalker may be rammed per charge cooldown. Atomic ID/deadline
// lets existing parallel stalker object handlers read without racing a container.
std::atomic<u32> charge_stalker_id{u16(-1)}, charge_stalker_until{0};
// Native AI knockdown owns neither the game script controller nor its action queue.
std::atomic<u32> charge_monster_id{u16(-1)}, charge_monster_until{0};
// One timed howl from the possessed blind dog. Parallel AI readers never
// dereference a stored target pointer or modify an NPC script controller.
struct DogHowlTarget { u16 id; const CCustomMonster* identity; };
std::shared_mutex dog_howl_mutex;
xr_vector<DogHowlTarget> dog_howl_targets;
std::atomic<u32> dog_howl_until{0};
float dog_howl_speed=0.f, dog_howl_radius=0.f;
struct GripTarget { u16 id; const CEntityAlive* identity; u32 until; float factor; };
std::shared_mutex grip_mutex;
xr_vector<GripTarget> grip_targets;
std::atomic<u32> grip_until{0};
// These snapshots are scoped to the currently owned tele-poltergeist.
std::atomic<const CEntityAlive*> polter_owner{nullptr};
std::atomic<float> polter_visible_factor{1.f},polter_noise_factor{1.f};
std::atomic<u32> polter_epoch{0},polter_contact_count{0};
std::atomic<float> polter_hold_scale{1.f};
std::atomic<bool> polter_preparing{false},polter_interrupt_requested{false},polter_miss_credit{false};
std::atomic<u32> polter_break_count{0},polter_surface_count{0},polter_last_balance_ms{0};
// Actual ActorCondition::HitSlowmo baseline for owned physical object strikes:
// Wound/Strike peak = clamp(raw damage,0,1), then Actor.cpp linear decay in seconds.
// Only duration changes at purchased rank, and only light targets.
struct PolterBalance { u16 id; const CEntityAlive* identity; u32 started,duration,eligible; float peak; };
std::shared_mutex polter_balance_mutex;
xr_vector<PolterBalance> polter_balance;
std::atomic<bool> polter_any_balance{false};
struct PolterSurface { u32 packet_time; u16 bone; float power; };
struct PolterThrown
{
    u16 id;const CPhysicObject* identity;u32 epoch,until;bool miss_eligible;
    std::atomic<bool> hit{false},destroyed{false};
    xr_vector<PolterSurface> surfaces; // guarded by polter_throw_mutex
    PolterThrown(u16 i,const CPhysicObject* p,u32 e,u32 t,bool miss):id(i),identity(p),epoch(e),until(t),miss_eligible(miss){}
};
std::mutex polter_throw_mutex;
xr_vector<std::shared_ptr<PolterThrown>> polter_throws;
void tick_polter_extra(bool clear)
{
    const u32 now=Device.dwTimeGlobal;
    {
        std::lock_guard lock(polter_throw_mutex);
        if (clear) polter_throws.clear();
        else polter_throws.erase(std::remove_if(polter_throws.begin(),polter_throws.end(),[now](const auto& t)
            {return s32(t->until-now)<=0;}),polter_throws.end());
    }
    {
        std::unique_lock lock(polter_balance_mutex);
        if (clear) polter_balance.clear();
        else polter_balance.erase(std::remove_if(polter_balance.begin(),polter_balance.end(),[now](const auto& b)
            {return s32(b.eligible-now)<=0 && now-b.started>=b.duration;}),polter_balance.end());
        polter_any_balance.store(!polter_balance.empty(),std::memory_order_release);
    }
}
void apply_polter_balance(CEntityAlive& target,float raw,u32 bonus_ms,float source_mass)
{
    // Use real physics body mass, not a fictional list. Humans and non-heavy
    // mutants are eligible; psychic ghosts and scripted bodies are excluded.
    auto* human=smart_cast<CAI_Stalker*>(&target);
    auto* mutant=smart_cast<CBaseMonster*>(&target);
    if (!human)
    {
        if (!mutant || mutant->GetScriptControl() || smart_cast<CPoltergeist*>(mutant) ||
            smart_cast<CPseudoGigant*>(mutant) || smart_cast<CChimera*>(mutant)) return;
        auto* support=mutant->character_physics_support();
        auto* movement=support?support->movement():nullptr;
        if (!movement || movement->GetMass()>source_mass) return;
    }
    const float peak=std::clamp(raw,0.f,1.f);
    if (peak<=0.f) return;
    const auto now=Device.dwTimeGlobal;
    const u32 base=u32(peak*1000.f+.5f);
    if (!base) return;
    std::unique_lock lock(polter_balance_mutex);
    auto it=std::find_if(polter_balance.begin(),polter_balance.end(),[&](const auto& b)
        {return b.id==target.ID() && b.identity==&target;});
    if (it==polter_balance.end())
    {
        polter_balance.push_back({target.ID(),&target,now,base+bonus_ms,bonus_ms?now+7000:now,peak});
        polter_last_balance_ms.store(base+bonus_ms,std::memory_order_relaxed);
    }
    else
    {
        const auto elapsed=now-it->started;
        const float old_peak=elapsed<it->duration?it->peak*(1.f-float(elapsed)/float(it->duration)):0.f;
        const bool bonus=bonus_ms && s32(it->eligible-now)<=0;
        // A second weaker hit cannot erase a larger currently active disruption.
        if (peak>=old_peak)
        {
            it->started=now;it->duration=base+(bonus?bonus_ms:0);it->peak=peak;
            if (bonus) it->eligible=now+7000;
            polter_last_balance_ms.store(it->duration,std::memory_order_relaxed);
        }
        else if (bonus)
        {
            // Keep the existing stronger disruption; the new physical hit
            // has not applied a stronger balance effect, so don't spend its bonus.
        }
    }
    polter_any_balance.store(true,std::memory_order_release);
}
std::atomic<float> polter_last_contact_base{0.f},polter_last_contact_scaled{0.f};
struct PolterSound { Fvector position; u32 started,until; };
std::mutex polter_sound_mutex;
xr_vector<PolterSound> polter_sounds;
Fvector polter_listener_pos{};
float polter_listener_radius=0.f;
u32 polter_listener_duration=0;
// Actual callback is stored by CPhysicObject. No new damage is produced: modify
// positive native collision health loss from this ONE thrown object, once.
class PolterOwnedHit final : public ICollisionHitCallback
{
    const CEntityAlive* source;
    u32 epoch,until,balance_ms;
    float multiplier,source_mass;
    std::shared_ptr<PolterThrown> thrown;
    std::atomic<bool> used{false};
public:
    PolterOwnedHit(const CEntityAlive* s,u32 e,u32 t,float m,u32 balance,float mass,std::shared_ptr<PolterThrown> trace):
        source(s),epoch(e),until(t),balance_ms(balance),multiplier(m),source_mass(mass),thrown(std::move(trace)){}
    void call(IPhysicsShellHolder* object,float min_cs,float max_cs,float& cs,float& hl,ICollisionDamageInfo* di) override
    {
        if (!object || !di || epoch!=polter_epoch.load(std::memory_order_acquire) ||
            source!=polter_owner.load(std::memory_order_acquire) ||
            s32(until-Device.dwTimeGlobal)<=0 || cs<=min_cs || hl<=0.f) return;
        auto* entity=smart_cast<CEntityAlive*>(object->IObject());
        if (!entity || entity==source || !entity->g_Alive() || entity->getDestroy()) return;
        if (thrown) thrown->hit.store(true,std::memory_order_release);
        if (used.exchange(true,std::memory_order_acq_rel)) return;
        polter_last_contact_base.store(hl,std::memory_order_relaxed);
        // Keep rank 3 damage independent from rank 6 balance amplitude.
        const float native_loss=hl;
        if (di->HitType()==ALife::eHitTypeStrike || di->HitType()==ALife::eHitTypeWound)
            apply_polter_balance(*entity,native_loss,balance_ms,source_mass);
        hl*=multiplier;
        polter_last_contact_scaled.store(hl,std::memory_order_relaxed);
        polter_contact_count.fetch_add(1,std::memory_order_relaxed);
        // Keep callback alive until the scope ends; never delete from inside the physics callback.
    }
};
struct PolterCallbackEntry { u16 id; const CPhysicObject* identity; ICollisionHitCallback* token; u32 until; };
xr_vector<PolterCallbackEntry> polter_callbacks;
void remove_polter_callback(const PolterCallbackEntry& entry)
{
    const auto remove=[entry](IGameObject& game_object)
    {
        if (auto* object=smart_cast<CPhysicObject*>(&game_object);
            object && object==entry.identity && object->get_collision_hit_callback()==entry.token)
            object->set_collision_hit_callback(nullptr);
    };
    if (!run.level || run.level!=g_pGameLevel) return;
    if (ph_step_defer::DeferForObject(ph_step_defer::Kind::Contact,entry.id,remove)) return;
    if (auto* object=run.level->Objects.net_Find(entry.id)) remove(*object);
}
void tick_polter_callbacks(bool clear)
{
    for (auto it=polter_callbacks.begin();it!=polter_callbacks.end();)
        if (clear || s32(it->until-Device.dwTimeGlobal)<=0)
        {
            remove_polter_callback(*it);it=polter_callbacks.erase(it);
        }
        else ++it;
}
void clear_polter_runtime()
{
    polter_epoch.fetch_add(1,std::memory_order_acq_rel);
    polter_owner.store(nullptr,std::memory_order_release);
    polter_visible_factor.store(1.f,std::memory_order_relaxed);
    polter_noise_factor.store(1.f,std::memory_order_relaxed);
    tick_polter_callbacks(true);
    tick_polter_extra(true);
    polter_preparing.store(false,std::memory_order_release);
    polter_interrupt_requested.store(false,std::memory_order_release);
    polter_miss_credit.store(false,std::memory_order_release);
    polter_hold_scale.store(1.f,std::memory_order_release);
    {
        std::lock_guard lock(polter_sound_mutex);
        polter_sounds.clear();polter_listener_radius=0.f;polter_listener_duration=0;
    }
    run.polter_enhanced=run.polter_throw_event=false;
    run.polter_miss_preparing=false;
    run.polter_drive_velocity.set(0.f,0.f,0.f);
    run.polter_last_running=false;
    run.polter_auto_target=u16(-1);run.polter_auto_identity=nullptr;
    run.polter_next_scan=run.polter_contact_next=run.polter_lightning_until=0;
    run.polter_lightning_contacts.clear();
    run.polter_flight_gravity=false;
}
void polter_loud()
{
    polter_visible_factor.store(1.f,std::memory_order_release);
    polter_noise_factor.store(1.f,std::memory_order_release);
}
// Published to the visual-memory and movement workers; no mutable run reads there.
std::atomic<const CGameObject*> snork_visible_source{nullptr};
std::atomic<float> snork_visibility{1.f};
std::atomic<const CEntityAlive*> snork_stagger_target{nullptr};
std::atomic<u32> snork_stagger_until{0},snork_stagger_id{u16(-1)};
void clear_snork_runtime()
{
    snork_visibility.store(1.f,std::memory_order_relaxed);
    snork_visible_source.store(nullptr,std::memory_order_release);
    snork_stagger_until.store(0,std::memory_order_relaxed);
    snork_stagger_id.store(u16(-1),std::memory_order_relaxed);
    snork_stagger_target.store(nullptr,std::memory_order_release);
    run.snork_leaping=run.snork_airborne=run.snork_blocked=false;
    run.snork_next_hit_until=0;
}
// Separate from the normal predator debuff; same lock protects ID+identity.
GripTarget zombie_grip{u16(-1),nullptr,0,0.f};
std::atomic<u32> zombie_grip_until{0};
// Owner/observer identities are scoped to this possessed body. The real visual
// memory threshold is still computed by each NPC; only a qualifying first
// recognition is delayed by its learned time, never an invisibility flag.
std::atomic<const CEntityAlive*> fracture_owner{nullptr};
std::atomic<u32> fracture_detected_at{0},fracture_delay{0},fracture_delay_count{0};
std::atomic<bool> fracture_quiet{false};
struct FractureObserver { u16 id; const CCustomMonster* identity; u32 since; bool known,pending; };
std::mutex fracture_mutex;
xr_vector<FractureObserver> fracture_observers;
void reset_fracture()
{
    fracture_owner.store(nullptr,std::memory_order_release);
    fracture_quiet.store(false,std::memory_order_release);
    fracture_delay.store(0,std::memory_order_relaxed);
    fracture_detected_at.store(Device.dwTimeGlobal,std::memory_order_relaxed);
    fracture_delay_count.store(0,std::memory_order_relaxed);
    std::lock_guard lock(fracture_mutex);fracture_observers.clear();
}
void fracture_alert()
{
    fracture_quiet.store(false,std::memory_order_release);
    fracture_detected_at.store(Device.dwTimeGlobal,std::memory_order_release);
}

void release_zombie_grip()
{
    zombie_grip_until.store(0,std::memory_order_release);
    std::unique_lock lock(grip_mutex);
    zombie_grip={u16(-1),nullptr,0,0.f};
    run.zombie_grip_id=u16(-1);
}
struct GiantStaggerTarget { u16 id; const CEntityAlive* identity; u32 until, ordinary_immune_until; };
std::shared_mutex giant_stagger_mutex;
xr_vector<GiantStaggerTarget> giant_stagger_targets;
// One independent, bounded entry per actual hostile victim. Identity checked as
// well as ID; no stored pointer is dereferenced. Shared AI readers use the lock.
struct PsyEffect { u16 id; const CEntityAlive* identity; u32 tag=0,scatter=0,scatter_ready=0,distract=0,distract_ready=0,forget=0,forget_ready=0; };
std::shared_mutex psy_mutex;
xr_vector<PsyEffect> psy_effects;
const CCustomMonster* psy_owner=nullptr;
int psy_distract_ms=0,psy_count=2,psy_duration=5500,psy_forget_ms=0;
float psy_bite=0.f,psy_scatter=0.f,psy_radius=18.f,psy_speed=0.f,psy_hearing=0.f;
u32 psy_pack_ready=0; // Main simulation thread; preserved across body transfers.
float psy_resist_factor=1.f,psy_incoming_pp_original=0.f,psy_incoming_cam_original=0.f;
float psy_incoming_hp_loss=0.f,psy_incoming_psy_loss=0.f;
u32 psy_incoming_count=0;
void clear_psi_incoming()
{
    if(run.actor && g_actor==run.actor)
    {
        run.actor->Cameras().RemovePPEffector(EEffectorPPType(effEvolutionPsi));
        run.actor->Cameras().RemoveCamEffector(eCEEvolutionPsi);
    }
    psy_resist_factor=1.f;psy_incoming_count=0;
    psy_incoming_pp_original=psy_incoming_cam_original=psy_incoming_hp_loss=psy_incoming_psy_loss=0.f;
}
u32 psy_step_count=0,psy_step_until=0;
int psy_step_sector=0;
void clear_psy_perks()
{
    std::unique_lock lock(psy_mutex);
    psy_owner=nullptr;psy_effects.clear();psy_distract_ms=0;psy_count=2;psy_duration=5500;psy_forget_ms=0;
    psy_bite=psy_scatter=psy_speed=0.f;psy_radius=18.f;psy_hearing=0.f;psy_step_count=psy_step_until=0;psy_step_sector=0;
}
bool psy_time(u32 until){return until && s32(until-Device.dwTimeGlobal)>0;}
PsyEffect& psy_effect(const CEntityAlive& victim)
{
    psy_effects.erase(std::remove_if(psy_effects.begin(),psy_effects.end(),[](const auto& e)
    {return !psy_time(e.tag)&&!psy_time(e.scatter_ready)&&!psy_time(e.distract_ready)&&!psy_time(e.forget_ready);}),psy_effects.end());
    for (auto& e:psy_effects) if(e.id==victim.ID()&&e.identity==&victim) return e;
    if(psy_effects.size()>=256) psy_effects.erase(psy_effects.begin());
    psy_effects.push_back({victim.ID(),&victim});return psy_effects.back();
}
float psy_tag_bonus(const CCustomMonster& source,const CEntityAlive& victim)
{
    std::shared_lock lock(psy_mutex);
    if(psy_owner!=&source) return 0.f;
    for(const auto& e:psy_effects) if(e.id==victim.ID()&&e.identity==&victim&&psy_time(e.tag)) return psy_bite;
    return 0.f;
}
// These are read by parallel NPC sight/weapon/relation code. Do not retain
// dangling pointers for dereference: identity+ID are compared only.
struct ControllerRecord {
    u16 id;
    const CEntityAlive* identity;
    u32 accuracy_at=0,accuracy_until=0,turn_at=0,turn_until=0;
    float turn_factor=1.f;
};
struct ControllerAlly { u16 id; const CEntityAlive* identity; };
std::shared_mutex controller_mutex;
xr_vector<ControllerRecord> controller_effects;
xr_vector<ControllerAlly> controller_allies;
std::atomic<const CEntityAlive*> controller_source{nullptr};
std::atomic<int> controller_source_community{-1};
std::atomic<u16> controller_weapon{u16(-1)};
std::atomic<unsigned> controller_allies_count{0},controller_effects_count{0};
std::atomic<float> controller_weapon_factor{1.f};
// Published exact identity for only the aimed enemy. Never dereference stored
// pointer; the live caller compares itself. A short lease prevents stale freezes.
std::atomic<const CEntityAlive*> controller_stupor_identity{nullptr};
std::atomic<u16> controller_stupor_id{u16(-1)};
std::atomic<u32> controller_stupor_until{0};
void clear_controller_stupor()
{
    controller_stupor_identity.store(nullptr,std::memory_order_release);
    controller_stupor_until.store(0,std::memory_order_relaxed);
    controller_stupor_id.store(u16(-1),std::memory_order_relaxed);
}
// Expire only this queued operation, never an unrelated selection/transition.
void clear_pending_controller_zombie()
{
    if (run.controller_pending_zombie!=u16(-1) &&
        controller_stupor_identity.load(std::memory_order_acquire)==run.controller_pending_identity)
        clear_controller_stupor();
    run.controller_pending_zombie=u16(-1);
    run.controller_pending_identity=nullptr;
    run.controller_pending_until=0;
    if (run.queued_action && xr_strcmp(run.queued_action,"controller_zombify")==0)
        run.queued_action=nullptr;
}
void publish_controller_stupor(const CAI_Stalker* target,u32 deadline)
{
    if (!target || !target->g_Alive() || target->getDestroy() || target->GetScriptControl())
    {
        clear_controller_stupor();return;
    }
    controller_stupor_identity.store(nullptr,std::memory_order_release);
    controller_stupor_id.store(target->ID(),std::memory_order_relaxed);
    controller_stupor_until.store(deadline,std::memory_order_relaxed);
    controller_stupor_identity.store(target,std::memory_order_release);
}
bool controller_is_ally(const CEntityAlive& entity)
{
    if (!controller_allies_count.load(std::memory_order_acquire)) return false;
    std::shared_lock lock(controller_mutex);
    return std::any_of(controller_allies.begin(),controller_allies.end(),[&](const auto& a)
        {return a.id==entity.ID() && a.identity==&entity;});
}
void clear_controller_effects(bool clear_allies)
{
    std::unique_lock lock(controller_mutex);
    controller_effects.clear();controller_effects_count.store(0,std::memory_order_release);
    if (clear_allies) {controller_allies.clear();controller_allies_count.store(0,std::memory_order_release);}
}
struct BurerSlowTarget { u16 id; const CEntityAlive* identity; u32 until, immune_until; float factor; };
std::shared_mutex burer_slow_mutex;
xr_vector<BurerSlowTarget> burer_slow_targets;
enum class Travel { None, Departing, Arriving };
Travel travel = Travel::None;

CCustomMonster* resolve()
{
    if (!run.identity || !g_pGameLevel || run.level != g_pGameLevel)
        return nullptr;
    auto* monster = smart_cast<CCustomMonster*>(run.level->Objects.net_Find(run.id));
    return monster == run.identity && !monster->getDestroy() ? monster : nullptr;
}

CAI_Stalker* resolve_host()
{
    if (!run.host || run.level != g_pGameLevel ||
        run.level->Objects.net_Find(run.host_id) != run.host || run.host->getDestroy())
        return nullptr;
    return run.host;
}

CCustomMonster* as_monster(CScriptGameObject* object)
{
    return object ? object->object().cast_custom_monster() : nullptr;
}

CPHMovementControl* movement(CCustomMonster& monster)
{
    auto* physics = monster.character_physics_support();
    return physics ? physics->movement() : nullptr;
}
void restore_ground_motor(CCustomMonster& monster)
{
    run.ground_motor_sample_at=0;
    run.ground_motor_sample_character=nullptr;
    run.ground_motor_low=false;
    auto* token=run.ground_motor_character;
    if (!token) return;
    const auto acceleration=run.ground_motor_saved_acceleration;
    const float max_velocity=run.ground_motor_saved_max_velocity;
    run.ground_motor_character=nullptr;
    const auto identity=&monster;
    const auto restore=[token,identity,acceleration,max_velocity](IGameObject& object)
    {
        auto* body=smart_cast<CCustomMonster*>(&object);
        if (!body || body!=identity || run.ground_motor_character==token) return;
        auto* ctrl=movement(*body);
        if (!ctrl || !ctrl->CharacterExist() || ctrl->PHCharacter()!=token) return;
        token->SetAcceleration(acceleration);
        token->SetMaximumVelocity(max_velocity);
    };
    if (ph_step_defer::DeferForObject(ph_step_defer::Kind::Object,monster.ID(),restore)) return;
    restore(monster);
}

void restore_burer_hold_drive(CCustomMonster& monster)
{
    // Do not dereference a removed/replaced physics character; save the exact
    // prior motor settings and restore only the matching still-live body.
    auto* token=run.burer_hold_drive_character;
    if (!token) return;
    const auto acceleration=run.burer_hold_saved_acceleration;
    const float max_velocity=run.burer_hold_saved_max_velocity;
    run.burer_hold_drive_character=nullptr;
    const auto identity=&monster;
    const auto restore=[token,identity,acceleration,max_velocity](IGameObject& object)
    {
        auto* body=smart_cast<CCustomMonster*>(&object);
        if (!body || body!=identity || run.burer_hold_drive_character==token) return;
        auto* control=movement(*body);
        if (!control || !control->CharacterExist() || control->PHCharacter()!=token) return;
        token->SetAcceleration(acceleration);
        token->SetMaximumVelocity(max_velocity);
    };
    if (ph_step_defer::DeferForObject(ph_step_defer::Kind::Object,monster.ID(),restore)) return;
    restore(monster);
}

bool drive_burer_hold(CPHMovementControl& control,const Fvector& desired)
{
    auto* character=control.PHCharacter();
    if (!character || !control.CharacterExist()) return false;
    if (run.burer_hold_drive_character!=character)
    {
        // A replaced/destroyed character must not be dereferenced. Preserve
        // actual prior settings of the new one before the first override.
        run.burer_hold_drive_character=character;
        run.burer_hold_saved_max_velocity=character->GetMaximumVelocity();
        run.burer_hold_saved_acceleration=character->GetAcceleration();
    }
    Fvector direction;direction.set(desired.x,0.f,desired.z);
    const float speed=direction.magnitude();
    if (speed>EPS_L)
    {
        // Exactly the stock CPHMovementControl::Calculate(path,speed) drive:
        // velocity cap in m/s, normalized acceleration for physical traction.
        // SetVelocity alone at .35*walk is eaten by ground friction.
        direction.div(speed);
        character->SetMaximumVelocity(speed);
        character->SetAcceleration(direction);
    }
    else
    {
        character->SetAcceleration(Fvector().set(0.f,0.f,0.f));
        character->SetMaximumVelocity(run.burer_hold_saved_max_velocity);
        control.SetVelocity(0.f,desired.y,0.f); // unchanged no-input hold, preserve gravity
    }
    return true;
}


bool ground_under_feet(CCustomMonster& monster, CPHMovementControl& control, Fvector& ground,
    bool locomotion_slope=false)
{
    Fvector position, velocity;
    control.GetCharacterPosition(position);
    control.GetCharacterVelocity(velocity);
    if (_abs(velocity.y) > .8f)
    {
        // Only ordinary locomotion may accept the vertical component of a
        // real supported slope. Explicit jump/ability ground tests retain V15.
        auto* ch=control.PHCharacter();
        if(!locomotion_slope || !ch || !control.CharacterExist() || ch->JumpState() ||
            ch->IsLosingControl() || ch->CheckInvironment()!=peOnGround)return false;
        Fvector n;ch->GroundNormal(n);
        if(!_valid(n) || n.y<=.70710678f || _abs(velocity.dotproduct(n))>.8f)return false;
    }
    position.y += .2f;
    // Only physical, detached objects can support the body; ignore the invisible actor.
    const auto support = [](const collide::ray_defs&, IGameObject* object, LPVOID) -> bool
    {
        auto* holder = smart_cast<CPhysicsShellHolder*>(object);
        return holder && holder != run.actor && !holder->getDestroy() && !holder->H_Parent() &&
            holder->PPhysicsShell() && holder->PPhysicsShell()->isActive();
    };
    collide::rq_results hits;
    const collide::ray_defs ray(position, Fvector().set(0.f, -1.f, 0.f), .39f,
        CDB::OPT_ONLYNEAREST, collide::rqtBoth);
    if (run.level->ObjectSpace.RayQuery(hits, ray, nullptr, nullptr, support, &monster))
    {
        ground = position;
        ground.y -= hits.r_begin()->range;
        return true;
    }

    // Center can miss a genuine slope/edge while the physical character wheel
    // remains supported by its perimeter. Never synthesize ground from a graph
    // vertex or a nearby ray alone: require the actual physics good-ground state.
    auto* character=control.PHCharacter();
    if (!character || !control.CharacterExist() || character->JumpState() ||
        character->IsLosingControl() || character->CheckInvironment()!=peOnGround)
        return false;
    Fvector contact_normal;
    character->GroundNormal(contact_normal);
    constexpr float good_ground=.70710678f; // stock CPHSimpleCharacter b_good_graund
    if (!_valid(contact_normal) || contact_normal.y<=good_ground)
        return false;
    const float radius=control.FootRadius()*.8f;
    if (radius<=EPS_L)
        return false;
    auto& space=run.level->ObjectSpace;
    const Fvector offsets[]={
        Fvector().set(1.f,0.f,0.f), Fvector().set(-1.f,0.f,0.f),
        Fvector().set(0.f,0.f,1.f), Fvector().set(0.f,0.f,-1.f),
        Fvector().set(good_ground,0.f,good_ground), Fvector().set(good_ground,0.f,-good_ground),
        Fvector().set(-good_ground,0.f,good_ground), Fvector().set(-good_ground,0.f,-good_ground)
    };
    float closest=.39f;
    bool found=false;
    for (const auto& offset:offsets)
    {
        Fvector origin;origin.mad(position,offset,radius);
        collide::rq_result result;
        if (!space.RayPick(origin,Fvector().set(0.f,-1.f,0.f),.39f,collide::rqtStatic,result,&monster))
            continue;
        const auto& triangle=space.GetStaticTris()[result.element];
        const auto* vertices=space.GetStaticVerts();
        Fvector normal;normal.mknormal(vertices[triangle.verts[0]],vertices[triangle.verts[1]],vertices[triangle.verts[2]]);
        if (normal.y<=good_ground || normal.dotproduct(contact_normal)<.5f)
            continue;
        closest=std::min(closest,result.range);
        found=true;
    }
    if (!found)
        return false;
    // Keep the physical body center X/Z for the subsequent riser test; only
    // its actual supporting floor elevation is corrected.
    ground=position;
    ground.y-=closest;
    return true;
}

bool grounded(CCustomMonster& monster, CPHMovementControl& control)
{
    Fvector ground;
    return ground_under_feet(monster, control, ground);
}

float step_rise(CCustomMonster& monster, CPHMovementControl& control, const Fvector& ground, Fvector forward)
{
    auto* ch=control.PHCharacter();
    if(!ch || !control.CharacterExist() || ch->JumpState() || ch->IsLosingControl() ||
        ch->CheckInvironment()!=peOnGround)return 0.f;
    Fvector normal;ch->GroundNormal(normal);
    if(!_valid(normal) || normal.y<=.70710678f)return 0.f;

    auto& space=run.level->ObjectSpace;
    constexpr float max_rise=.32f; // never turn ordinary walking into fence hopping
    const float foot=control.FootRadius();
    if(!std::isfinite(foot)||foot<=EPS_L)return 0.f;
    forward.y=0.f;forward.normalize_safe();
    if(!_valid(forward)||forward.square_magnitude()<.5f)return 0.f;
    Fvector right;right.set(forward.z,0.f,-forward.x);
    const float reach=foot+.16f;
    const auto& box=control.Box();
    const float height=box.vMax.y-box.vMin.y;
    if(!std::isfinite(height)||height<.08f||height>5.f)return 0.f;

    const auto surface_normal=[&](const collide::rq_result& result)
    {
        const auto& tri=space.GetStaticTris()[result.element];
        const auto* v=space.GetStaticVerts();
        Fvector n;n.mknormal(v[tri.verts[0]],v[tri.verts[1]],v[tri.verts[2]]);
        return n;
    };
    const auto ray=[&](const Fvector& p,const Fvector& dir,float range,collide::rq_result& result)
    {
        return space.RayPick(p,dir,range,collide::rqtStatic,result,&monster);
    };

    // Preserve the established center step first; add narrower low seam and
    // side-of-wheel probes when the center ray missed the actual riser.
    const float side=std::min(.55f*foot,.22f);
    struct Probe {float offset,low;};
    const Probe probes[]={{0.f,.07f},{0.f,.025f},{-side,.025f},{side,.025f}};
    for(const auto& probe:probes)
    {
        Fvector base;base.mad(ground,right,probe.offset);
        Fvector origin=base;origin.y+=probe.low;
        collide::rq_result riser,tread;
        if(!ray(origin,forward,reach,riser))continue;
        const Fvector rn=surface_normal(riser);
        // A walkable slope needs traction, not repeated automatic jumps.
        if(!_valid(rn) || _abs(rn.y)>.82f || _abs(rn.dotproduct(forward))<.20f)continue;
        // A real, walkable boar ramp is not a step or a kerb.
        if(monster.cNameSect()=="boar_normal" && rn.y>.70710678f)continue;
        const float depth=riser.range+.12f;
        origin=base;origin.y+=max_rise+.025f;
        if(ray(origin,forward,depth,tread))continue; // wall extends above max step
        origin.mad(forward,depth);
        if(!ray(origin,Fvector().set(0.f,-1.f,0.f),max_rise+.025f,tread))continue;
        const Fvector top=surface_normal(tread);
        const float rise=origin.y-tread.range-ground.y;
        if(!_valid(top)||top.y<=.85f||rise<.035f||rise>max_rise)continue;

        // A real continuous tread at least one short sample deeper is needed;
        // never jump a thin rail, gap, lip of a fence or a tall wall.
        Fvector next=origin;next.mad(forward,std::clamp(.25f*foot,.05f,.12f));
        collide::rq_result end_tread;
        if(!ray(next,Fvector().set(0.f,-1.f,0.f),max_rise+.025f,end_tread))continue;
        const Fvector end_normal=surface_normal(end_tread);
        if(!_valid(end_normal)||end_normal.y<=.82f||
            _abs((next.y-end_tread.range)-(origin.y-tread.range))>.075f)continue;

        // Both actual character head room and the raised forward volume must
        // be open. Center + side rays are conservative; final physical JumpV
        // still resolves every real contact. Never change position/geometry.
        bool clear=true;
        const Fvector up=Fvector().set(0.f,1.f,0.f);
        for(float offset:{0.f,-side,side})
        {
            Fvector p;p.mad(ground,right,offset);p.y+=height-.015f;
            collide::rq_result obstruction;
            if(ray(p,up,rise+.08f,obstruction)){clear=false;break;}
            p.y+=rise+.025f;
            if(ray(p,forward,reach+.12f,obstruction)){clear=false;break;}
        }
        if(!clear)continue;
        return rise;
    }
    return 0.f;
}

bool assist_stalled_ground_motor(CCustomMonster& monster, CPHMovementControl& control,
    const Fvector& desired, bool eligible)
{
    auto* character=control.PHCharacter();
    Fvector heading;heading.set(desired.x,0.f,desired.z);
    const float speed=heading.magnitude();
    Fvector position;
    if (!eligible || !character || speed<.15f || character->JumpState() ||
        character->IsLosingControl() || character->CheckInvironment()!=peOnGround)
    {
        restore_ground_motor(monster);
        return false;
    }
    heading.div(speed);
    // V15 proved the normal acceleration drive on low rat gaits. Apply that
    // existing physical drive to all genuinely supported low gaits. Higher
    // gaits keep their previous velocity mode unless measurable partial stall.
    Fvector contact;character->GroundNormal(contact);
    if(!_valid(contact) || contact.y<=.70710678f)
    {restore_ground_motor(monster);return false;}
    // A possessed boar needs stock traction continuously, including its
    // faster gaits: measuring a fresh 160 ms stall on every zigzag turn
    // causes it to lose the motor just as the new direction is requested.
    const bool boar_drive=monster.cNameSect()=="boar_normal";
    const bool low_gait=speed<2.f || boar_drive;
    if(run.ground_motor_low && !low_gait)
        restore_ground_motor(monster);
    control.GetCharacterPosition(position);
    if (!_valid(position))
    {
        restore_ground_motor(monster);
        return false;
    }
    const u32 now=Device.dwTimeGlobal;
    // A changed collider or significant turn gets a fresh measurement rather
    // than borrowing traction from the previous movement direction.
    if (run.ground_motor_sample_character!=character || !run.ground_motor_sample_at ||
        (!boar_drive && run.ground_motor_sample_direction.dotproduct(heading)<.94f))
    {
        restore_ground_motor(monster);
        run.ground_motor_sample_character=character;
        run.ground_motor_sample_at=now;
        run.ground_motor_sample_position=position;
        run.ground_motor_sample_direction=heading;
        if(!low_gait)return false;
    }
    if (!run.ground_motor_character)
    {
        const u32 elapsed=now-run.ground_motor_sample_at;
        if (!low_gait && elapsed<160) return false;
        // A long frame/pause is not a valid speed sample.
        Fvector actual;actual.sub(position,run.ground_motor_sample_position);actual.y=0.f;
        run.ground_motor_sample_at=now;
        run.ground_motor_sample_position=position;
        run.ground_motor_sample_direction=heading;
        const float requested=speed*float(elapsed)*.001f;
        const float progress=actual.dotproduct(heading);
        if (!low_gait && (elapsed>450 || progress>=requested*.60f || actual.magnitude()>=requested*.75f))
            return false;
        run.ground_motor_character=character;
        run.ground_motor_low=low_gait;
        run.ground_motor_saved_acceleration=character->GetAcceleration();
        run.ground_motor_saved_max_velocity=character->GetMaximumVelocity();
    }
    // Same physical traction as stock CPHMovementControl::Calculate. No
    // teleport / collision override / upward force; existing requested gait is cap.
    character->SetMaximumVelocity(speed);
    character->SetAcceleration(heading);
    return true;
}

bool dialog_shown()
{
    auto* ui = CurrentGameUI();
    return Device.Paused() || (ui && ui->TopInputReceiver());
}

void clear_input()
{
    clear_pending_controller_zombie();
    clear_controller_stupor();
    run.selecting_host = false;
    run.selection_started = 0;
    run.selected_host = u16(-1);run.selected_host_identity=nullptr;run.controller_scan_ready=0;
    for (auto& key : run.movement)
        key = false;
    run.controller_movement.set(0.f, 0.f);
    run.polter_accel_key=false;
    run.rat_slow_walk=false;
    run.host_walk=false;run.host_sprint=false;
    if(!psActorFlags.test(AF_CROUCH_TOGGLE)) run.host_crouch=false;
    run.jump_request = 0;
    run.camera_key_down = false;
    if (run.host_fire || run.host_fire_request || run.host_weapon_driven)
        run.host_weapon_changed = true;
    run.host_fire = run.host_fire_request = false;
}


// Main-view-only, render-only clones. Never change live bones or collision.
struct FirstPersonPrototype
{
    pcstr section, source, asset;
    IRenderVisual* visual=nullptr;
    IKinematics* bones=nullptr;
    std::array<Fmatrix,64> pose{};
    bool attempted=false;
};
std::array<FirstPersonPrototype,18> first_person_models{{
    {"rat_normal","monsters\\rat\\rat_normal1","monsters\\gw_evolution_fp\\rat"},
    {"gigant_normal","monsters\\psevdogigant\\psevdogigant","monsters\\gw_evolution_fp\\giant"},
    {"burer_normal","monsters\\burer\\burer","monsters\\gw_evolution_fp\\burer"},
    {"m_poltergeist_normal_tele","monsters\\poltergeist\\poltergeist","monsters\\gw_evolution_fp\\poltergeist"},
    {"tushkano_normal","monsters\\tushkano\\tushkano","monsters\\gw_evolution_fp\\tushkan"},
    {"flesh_normal","monsters\\flesh\\flesh","monsters\\gw_evolution_fp\\flesh"},
    {"boar_normal","monsters\\mutant_boar\\mutant_boar","monsters\\gw_evolution_fp\\boar"},
    {"dog_normal","monsters\\dog\\dog_red","monsters\\gw_evolution_fp\\dog"},
    {"pseudodog_normal","monsters\\pseudodog\\pseudodog","monsters\\gw_evolution_fp\\pseudodog"},
    {"cat_normal_a","monsters\\cat\\cat_normal","monsters\\gw_evolution_fp\\cat"},
    {"zombie_normal","monsters\\zombi\\zombi_trup_2","monsters\\gw_evolution_fp\\zombie"},
    {"fracture_normal","monsters\\izlom\\izlom","monsters\\gw_evolution_fp\\fracture"},
    {"snork_normal","monsters\\snork\\snork","monsters\\gw_evolution_fp\\snork"},
    {"bloodsucker_normal","monsters\\krovosos\\krovosos_green","monsters\\gw_evolution_fp\\bloodsucker"},
    {"bloodsucker_normal","monsters\\krovosos\\krovosos_green_xray","monsters\\gw_evolution_fp\\bloodsucker_predator"},
    {"chimera_normal","monsters\\chimera\\chimera","monsters\\gw_evolution_fp\\chimera"},
    {"psy_dog","monsters\\pseudodog\\pseudodog_grey","monsters\\gw_evolution_fp\\psydog"},
    {"m_controller_normal","monsters\\controller\\controller_1","monsters\\gw_evolution_fp\\controller"}
}};
std::atomic<u32> first_person_generation{0};

FirstPersonPrototype* first_person_model(const CGameObject& owner)
{
    const shared_str section=owner.cNameSect(), visual=owner.cNameVisual();
    if (!section.c_str() || !visual.c_str()) return nullptr;
    for (auto& m:first_person_models)
        if (section==m.section && visual==m.source) return &m;
    return nullptr;
}

void first_person_pose(CBoneInstance* bone)
{
    bone->mTransform.set(*static_cast<const Fmatrix*>(bone->callback_param()));
}

void queue_first_person_entry(FirstPersonPrototype* entry)
{
    const auto generation=first_person_generation.load(std::memory_order_acquire);
    const auto* level=g_pGameLevel;
    Device.PostJoin([entry,generation,level]()
    {
        if (!g_pGameLevel || g_pGameLevel!=level ||
            first_person_generation.load(std::memory_order_acquire)!=generation ||
            entry->attempted) return;
        entry->attempted=true;
        string_path file,path;
        strconcat(sizeof(file),file,entry->asset,".ogf");
        if (!FS.exist(path,"$game_meshes$",file)) return;
        entry->visual=GEnv.Render->model_Create(entry->asset);
        if (!entry->visual) return;
        entry->bones=smart_cast<IKinematics*>(entry->visual);
        if (!entry->bones || entry->bones->LL_BoneCount()>entry->pose.size())
        {
            GEnv.Render->model_Delete(entry->visual,true);
            entry->bones=nullptr;
            return;
        }
        // Stable callback storage, no raw pointers to live NPCs.
        for (u16 i=0;i<entry->bones->LL_BoneCount();++i)
        {
            entry->pose[i].identity();
            entry->bones->LL_GetBoneInstance(i).set_callback(bctCustom,
                first_person_pose,&entry->pose[i],TRUE);
        }
    });
}

void queue_first_person_model(CCustomMonster& owner)
{
    const auto* entry=first_person_model(owner);
    if (!entry) return;
    // Load only exact configured assets for the selected form. Bloodsucker
    // can switch its actual visual while cloaking: cache both corresponding
    // render-only variants before the player uses the ability. The renderer
    // still selects the clone by the current real cNameVisual(), so different
    // textures/materials never get substituted for an active visual.
    for (auto& variant:first_person_models)
        if (xr_strcmp(variant.section,entry->section)==0)
            queue_first_person_entry(&variant);
}

void publish_blood_noise(CCustomMonster* monster);
void stop_controller_cinematic_sounds();
void stop_controller_wave_visual();
void select(CCustomMonster& monster)
{
    stop_controller_wave_visual();
    stop_controller_cinematic_sounds();
    // Detach a selected body from stock controller ownership before taking over.
    // The existing lifecycle method restores the old team and updates its controller.
    if (auto* controlled = smart_cast<CControlledEntityBase*>(&monster);
        controlled && controlled->is_under_control())
        controlled->on_destroy();
    run.identity = &monster;
    queue_first_person_model(monster);
    controller_source.store(&monster,std::memory_order_release);
    controller_source_community.store(monster.monster_community?monster.monster_community->index():-1,std::memory_order_release);
    clear_controller_effects(false);
    run.controller_wave_damage=run.controller_wave_range=run.controller_wave_cooldown=1.f;
    run.controller_hold_range=run.controller_host_accuracy=run.controller_turn=1.f;
    run.controller_slow_time=1.f;run.controller_slow=0.f;run.controller_host_power=1.f;run.controller_host_exhausted=false;run.controller_return_factor=1.f;
    run.controller_disorient_ms=run.controller_turn_ms=run.controller_capture_ready=0;
    run.controller_source_hit_at=run.controller_slow_at=run.controller_threat_ms=0;
    run.controller_rank=run.controller_feedback=run.controller_filter=0;run.controller_mode=1;
    clear_pending_controller_zombie();
    run.controller_transition_zombie_id=u16(-1);run.controller_transition_zombie_identity=nullptr;
    run.controller_transition_start=run.controller_transition_until=0;
    run.controller_transition_kind=0;run.controller_ammo.clear();clear_controller_stupor();
    run.id = monster.ID();
    run.attack_start = run.attack_end = run.feed_end = run.jump_time = run.step_time = run.step_probe_at = 0;
    run.awakening_start = 0;
    run.current_motion = Motion::Idle;
    run.profile = ability_profile(monster.cNameSect().c_str());
    run.rat = xr_strcmp(monster.cNameSect().c_str(), "rat_normal") == 0;
    run.original_max_health = monster.GetMaxHealth();
    run.stats_configured = false;
    run.boar_stun_factor=1.f;run.boar_range=0.f;run.boar_damage=1.f;
    run.pseudo_weak=run.pseudo_grip=run.pseudo_range=0.f;run.pseudo_pounce_power=1.f;run.pseudo_grip_ms=0;
    reset_cat_step();run.cat_ambush=0.f;run.cat_leap_factor=1.f;
    run.cat_undetected_at=Device.dwTimeGlobal;run.cat_next_scan=0;
    run.cat_ambush_pending=run.cat_leap_active=false;run.cat_leap_travel=0.f;
    run.blood_cloak_noise=run.blood_walk_noise=1.f;
    run.blood_heal=run.blood_first_hit=run.blood_wound_resist=0.f;
    run.blood_duration=run.blood_cooldown_ms=run.blood_first_until=0;
    run.blood_last_hit=Device.dwTimeGlobal;run.blood_first_pending=false;
    if (auto* blood=smart_cast<CAI_Bloodsucker*>(&monster)) blood->evolution_player_cloak(false);
    publish_blood_noise(&monster);
    run.chimera_bleed=run.chimera_long_range=run.chimera_ribs=0.f;
    run.chimera_landing_factor=run.chimera_long_power=1.f;
    run.chimera_travel=run.chimera_limit=0.f;run.chimera_last_hit=Device.dwTimeGlobal;
    run.chimera_jump_kind=0;run.chimera_airborne=false;run.chimera_bleeds.clear();
    run.chimera_jump_timeout=run.chimera_landed_at=0;
    run.chimera_standing_recovery=run.chimera_turn_recovery=run.chimera_turn_factor=1.f;
    run.chimera_run_since=0;run.chimera_turn_accel=false;run.chimera_turn_requested_speed=0.f;
    clear_psy_perks();
    run.pounce_active=false;run.pounce_target=u16(-1);run.pounce_identity=nullptr;run.pounce_travel=0.f;run.pounce_stop=0;
    clear_polter_runtime();
    run.polter_visibility=run.polter_capture=run.polter_step=1.f;
    run.polter_shot_radius=run.polter_collision_bonus=run.polter_throw_bonus=0.f;
    run.polter_shot_duration=0;run.polter_capture_ms=380;run.polter_actual_range=30.f;
    run.polter_inertia=run.polter_hold_threshold=run.polter_miss_factor=1.f;
    run.polter_accel_calm=run.polter_accel_run=0.f;run.polter_balance_ms=0;run.polter_motion_configured=false;
    polter_break_count.store(0,std::memory_order_relaxed);polter_surface_count.store(0,std::memory_order_relaxed);
    polter_last_balance_ms.store(0,std::memory_order_relaxed);
    polter_contact_count.store(0,std::memory_order_relaxed);
    polter_last_contact_base.store(0.f,std::memory_order_relaxed);
    polter_last_contact_scaled.store(0.f,std::memory_order_relaxed);
    if (monster.cNameSect()=="m_poltergeist_normal_tele") polter_owner.store(&monster,std::memory_order_release);
    clear_snork_runtime();
    run.snork_detection=run.snork_recovery=run.snork_walk=run.snork_power=1.f;
    run.snork_reflex=run.snork_range=run.snork_wound=run.snork_grip=0.f;
    run.snork_stagger_ms=0;run.snork_travel=0.f;run.snork_hit=u16(-1);
    run.snork_slow_factor=run.snork_slow_time_factor=1.f;run.snork_slow_peak=0.f;run.snork_slow_at=0;
    if (monster.cNameSect()=="snork_normal") snork_visible_source.store(&monster,std::memory_order_release);
    reset_fracture();
    run.fracture_reach=3.f;run.fracture_leverage=0.f;run.fracture_recovery=1.f;
    run.fracture_sweep_angle=run.fracture_sweep_range=run.fracture_sweep_min=run.fracture_sweep_max=0.f;
    run.fracture_recognition_ms=run.fracture_next_scan=run.fracture_last_recovery=run.fracture_last_full_recovery=0;
    run.fracture_sweep_targets=run.fracture_last_sweep_hits=0;run.fracture_sweeping=false;
    run.fracture_last_hit_distance=run.fracture_last_hit_power=0.f;
    if (monster.cNameSect()=="fracture_normal") fracture_owner.store(&monster,std::memory_order_release);
    run.zombie_stack_bonus=0.f;run.zombie_slow_factor=1.f;run.zombie_slow=0.f;
    run.zombie_last_hit=run.zombie_grip_ms=run.zombie_slow_at=0;run.zombie_stacks=0;
    run.zombie_last_target=u16(-1);run.zombie_last_identity=nullptr;
    release_zombie_grip();
    run.stun_until=run.stun_duration=0;run.charge_active=false;run.charge_travel=0.f;
    run.charge_target=u16(-1);run.charge_stop=0;run.charge_knockdown=false;
    run.damage_resistance = run.pack_bonus = 0.f;
    run.attack_rate = 1.f;
    run.stealth_rank = 0; run.stealth_active = false;
    run.stealth_last_action = Device.dwTimeGlobal;
    run.previous_visible_for_ai = (monster.spatial.type & STYPE_VISIBLEFORAI) != 0;
    run.movement_speed = 0.f;
    run.giant_turn=run.giant_recovery=1.f;
    run.giant_stagger_ms=run.giant_wave_stagger_ms=run.giant_seismic_cooldown=0;
    run.giant_seismic_range=run.giant_seismic_factor=0.f;
    run.giant_base_bite_min=run.giant_base_bite_max=0.f;run.giant_seismic_active=false;
    run.giant_accel_factor=run.giant_stun_factor=1.f;run.giant_hit_slow=0.f;
    run.giant_drive_velocity.set(0.f,0.f,0.f);run.giant_last_running=false;
    run.burer_gravi_factor=run.burer_mass_factor=run.burer_push_factor=run.burer_grab_factor=run.burer_concentration_factor=run.burer_release_factor=1.f;
    run.burer_slow=run.burer_hold_mobility=0.f;run.burer_slow_ms=run.burer_shield_bonus_ms=0;
    run.burer_tele_phase=BurerTelePhase::None;run.burer_pending_object=u16(-1);run.burer_object_identity=nullptr;
    run.burer_grab_at=run.burer_hold_until=run.burer_recovery_until=run.burer_release_until=run.burer_shield_continue_at=0;
    run.burer_grab_base_ms=run.burer_grab_started=run.burer_grab_completed=run.burer_last_recovery_ms=run.burer_release_base_ms=0;
    run.burer_held_kept=false;run.burer_shield_continuing=false;run.burer_push_target=u16(-1);run.burer_push_distance=0.f;
    if (auto* burer=smart_cast<CBurer*>(&monster)) {burer->DeactivateShield();burer->CTelekinesis::deactivate();}
    // Animated visual bounds expand and shrink during idle/run clips.
    // Keep the third-person framing independent of those per-frame bounds.
    run.camera_size = std::clamp(monster.Radius(), .25f, 1.75f);
    run.eye_offset.set(0.f, run.camera_size * .82f + .2f, 0.f);
    run.fp_eye_valid=false;
    if (auto* bones = smart_cast<IKinematics*>(monster.Visual());
        bones && monster.eye_bone >= 0 && monster.eye_bone < bones->LL_BoneCount())
    {
        // Cache the rest-pose head position. Animated bounds/neck clips must not shake the camera.
        xr_vector<Fmatrix> bind_pose;
        bones->LL_GetBindTransform(bind_pose);
        const Fvector& head = bind_pose[monster.eye_bone].c;
        if (_valid(head))
            run.eye_offset.set(0.f, std::clamp(head.y, .16f, run.camera_size * 2.5f + .4f),
                std::clamp(head.z, -run.camera_size, run.camera_size));
    }
    run.previous_force_update = monster.AlwaysTheCrow();
    monster.force_client_update(true);
    monster.MakeMeCrow();
    if (auto* base = smart_cast<CBaseMonster*>(&monster))
    {
        base->path().disable_path();
        base->anim().clear_override_animation();
    }
    if (auto* control = movement(monster))
        control->SetVelocity(0.f, 0.f, 0.f);
    run.hitmark = {};
    run.attack_sound = false;
    run.aiming = false;
    run.movement_facing_valid=false;
    run.third_turn_velocity=0.f;
    run.third_turn_frame=u32(-1);run.third_turn_at=0;
    clear_input();
}

bool before(u32 deadline);

// Capture physical input edges too: a key may be pressed and released
// between two game updates. Never latch a movement that could not be used,
// nor overwrite a directed target on a release or zero-vector input.
void remember_movement_heading()
{
    if(!run.actor || run.host || run.first_person || run.blocked || dialog_shown() ||
        controller_transition() || before(run.attack_end) || before(run.dash_end) ||
        before(run.feed_end) || before(run.stun_until) || before(run.polter_lightning_until) ||
        before(run.burer_release_until) || run.burer_tele_phase==BurerTelePhase::AwaitPrepare ||
        run.burer_tele_phase==BurerTelePhase::Preparing ||
        (run.burer_tele_phase==BurerTelePhase::Held && (!run.burer_held_kept || run.burer_hold_mobility<=0.f)))
        return;
    Fvector forward,right,desired;
    forward.setHP(-run.yaw,0.f);right.set(forward.z,0.f,-forward.x);
    desired.set(0.f,0.f,0.f);
    desired.mad(forward,float(run.movement[0])-float(run.movement[1])-run.controller_movement.y);
    desired.mad(right,float(run.movement[3])-float(run.movement[2])+run.controller_movement.x);
    if(_valid(desired) && desired.square_magnitude()>EPS_S)
    {
        run.movement_facing_heading=desired.getH();
        run.movement_facing_valid=true;
    }
}

bool movement_key(EGameActions key, bool down)
{
    switch (key)
    {
    case kFWD: run.movement[0] = down; if(down)remember_movement_heading(); return true;
    case kBACK: run.movement[1] = down; if(down)remember_movement_heading(); return true;
    case kL_STRAFE: run.movement[2] = down; if(down)remember_movement_heading(); return true;
    case kR_STRAFE: run.movement[3] = down; if(down)remember_movement_heading(); return true;
    case kEVOLUTION_SPRINT: run.movement[4] = down; return true;
    case kACCEL: // Existing rebindable Shift/action.
        if(run.host){run.host_walk=down;return true;}
        if(run.rat){run.rat_slow_walk=down;return true;}
        if(run.profile.ability==Ability::Telekinesis) {run.polter_accel_key=down;return true;}
        return false;
    default: return false;
    }
}

bool before(u32 deadline)
{
    return deadline && static_cast<s32>(deadline - Device.dwTimeGlobal) > 0;
}
bool cooldown_pending(u32 deadline) { return !god_mode() && before(deadline); }
u32 cooldown_deadline(u32 deadline) { return god_mode()?0:deadline; }
void clear_god_cooldowns()
{
    if(!god_mode())return;
    run.ability_ready=run.polter_lightning_ready=run.polter_auto_ready=0;
    run.controller_capture_ready=run.blood_ready=run.burer_shield_ready=psy_pack_ready=0;
}

// Only active for the possessed electric (tele) variant. Stock Hide()
// destroys the character; retain the physical capsule and normal collision.
constexpr u32 polter_lightning_duration=6000,polter_lightning_cooldown=18000,polter_auto_period=15000;
constexpr float polter_lightning_speed=6.5f,polter_lightning_sprint=9.f;
bool polter_lightning_active(const CCustomMonster& monster)
{
    return &monster==run.identity && monster.ID()==run.id && monster.g_Alive() &&
        monster.cNameSect()=="m_poltergeist_normal_tele" && before(run.polter_lightning_until);
}
void stop_polter_lightning(CCustomMonster& monster)
{
    if (!run.polter_lightning_until && !run.polter_flight_gravity) return;
    if (auto* polter=smart_cast<CPoltergeist*>(&monster)) polter->SetPlayerLightning(false);
    if (run.polter_flight_gravity)
        if (auto* control=movement(monster);control && control->CharacterExist())
        {
            control->SetApplyGravity(TRUE);
            control->SetVelocity(Fvector().set(0.f,0.f,0.f));
            control->EnableCharacter();
        }
    run.polter_flight_gravity=false;run.polter_lightning_until=run.polter_contact_next=0;
    run.polter_lightning_contacts.clear();
    run.polter_drive_velocity.set(0.f,0.f,0.f);
}
bool start_polter_lightning(CCustomMonster& monster)
{
    if (monster.cNameSect()!="m_poltergeist_normal_tele" || !monster.g_Alive() ||
        !run.stats_configured || run.blocked || dialog_shown() || before(run.feed_end) || before(run.stun_until) ||
        cooldown_pending(run.polter_lightning_ready) || run.polter_lightning_until) return false;
    auto* polter=smart_cast<CPoltergeist*>(&monster);
    auto* control=movement(monster);
    if (!polter || !control || !control->CharacterExist() || !polter->SetPlayerLightning(true)) return false;
    const auto now=Device.dwTimeGlobal;
    run.polter_lightning_until=now+polter_lightning_duration;
    run.polter_lightning_ready=cooldown_deadline(now+polter_lightning_cooldown);
    run.polter_flight_gravity=true;
    control->SetApplyGravity(FALSE);control->EnableCharacter();
    monster.Center(run.polter_lightning_previous);run.polter_contact_next=now+50;
    run.polter_flight_requested=run.polter_flight_actual=0.f;run.polter_flight_fast=false;
    run.polter_contact_min=999.f;run.polter_contact_loss=0.f;run.polter_contact_target=u16(-1);
    run.polter_lightning_contacts.clear();
    run.jump_request=run.jump_time=run.step_time=run.step_probe_at=0;
    run.polter_drive_velocity.set(0.f,0.f,0.f);
    return true;
}
bool polter_hostile_visible(CCustomMonster& source,CEntityAlive& target,float range,const CGameObject* allowed_occluder=nullptr)
{
    if (!run.level || &target==&source || &target==run.actor || !target.g_Alive() ||
        target.getDestroy() || !source.is_relation_enemy(&target) || !smart_cast<CAI_Stalker*>(&target)) return false;
    Fvector origin,center,dir;source.Center(origin);target.Center(center);
    dir.sub(center,origin);const float distance=dir.magnitude();
    if (distance>range || distance<=EPS_L) return false;
    dir.div(distance);collide::rq_result block;
    if(!run.level->ObjectSpace.RayPick(origin,dir,distance,collide::rqtBoth,block,&source) || block.O==&target) return true;
    // The held prop itself may momentarily cover the enemy; the selected
    // target must still have a clear static path (and throw has its own ray).
    return allowed_occluder && block.O==allowed_occluder &&
        !run.level->ObjectSpace.RayPick(origin,dir,distance,collide::rqtStatic,block,&source);
}
CEntityAlive* polter_current_auto_target(CCustomMonster& monster,const CGameObject* allowed_occluder=nullptr)
{
    if (!run.level || run.polter_auto_target==u16(-1)) return nullptr;
    auto* target=smart_cast<CEntityAlive*>(run.level->Objects.net_Find(run.polter_auto_target));
    return target && target==run.polter_auto_identity &&
        polter_hostile_visible(monster,*target,run.profile.range+std::min(5.f,run.profile.range*run.polter_throw_bonus),allowed_occluder)?target:nullptr;
}
void polter_lightning_contact(CCustomMonster& monster)
{
    if (!polter_lightning_active(monster) || !run.level || before(run.polter_contact_next)) return;
    run.polter_contact_next=Device.dwTimeGlobal+50;
    Fvector current;monster.Center(current);
    const Fvector previous=run.polter_lightning_previous;
    run.polter_lightning_previous=current;
    Fvector segment;segment.sub(current,previous);
    // No stationary area attack and no hit after an external teleport.
    const float len2=segment.square_magnitude();
    if (len2<.000025f || len2>4.f) return;
    const auto now=Device.dwTimeGlobal;
    auto& contacts=run.polter_lightning_contacts;
    contacts.erase(std::remove_if(contacts.begin(),contacts.end(),[now](const auto& c)
        {return s32(c.ready-now)<=0;}),contacts.end());
    Fvector middle;middle.lerp(previous,current,.5f);
    xr_vector<IGameObject*> close;run.level->ObjectSpace.GetNearest(close,middle,2.4f+std::sqrt(len2)*.5f,&monster);
    for(auto* object:close)
    {
        auto* target=smart_cast<CEntityAlive*>(object);
        if (!target || target==run.actor || !target->g_Alive() || target->getDestroy() ||
            !smart_cast<CAI_Stalker*>(target) || !monster.is_relation_enemy(target)) continue;
        if(std::any_of(contacts.begin(),contacts.end(),[target](const auto& c)
            {return c.id==target->ID() && c.identity==target;})) continue;
        Fvector center,offset,nearest;target->Center(center);offset.sub(center,previous);
        nearest.mad(previous,segment,std::clamp(offset.dotproduct(segment)/len2,0.f,1.f));
        Fvector dir;dir.sub(center,nearest);const float distance=dir.magnitude();
        run.polter_contact_min=std::min(run.polter_contact_min,distance);
        const float reach=std::min(1.40f,std::max(.70f,monster.Radius()+target->Radius()+.15f));
        if (distance>reach) continue;
        collide::rq_result block;
        if(distance>EPS_L)
        {
            dir.div(distance);
            if(run.level->ObjectSpace.RayPick(nearest,dir,distance,collide::rqtBoth,block,&monster) &&
                block.O!=target) continue;
        }
        else dir.set(0.f,1.f,0.f);
        contacts.push_back({target->ID(),target,now+750});
        const float power=.22f,hp=target->GetfHealth();
        SHit hit(power,power,dir,&monster,BI_NONE,Fvector().set(0.f,0.f,0.f),0.f,ALife::eHitTypeShock,0.f,false);
        ++run.polter_contact_attempts;run.polter_contact_target=target->ID();
        target->Hit(&hit);
        run.polter_contact_loss=std::max(0.f,hp-target->GetfHealth());
        if(target->GetfHealth()<hp)
        {
            ++run.polter_lightning_hits;
            if(auto* base=smart_cast<CBaseMonster*>(&monster)) base->PlayParticles("monsters\\polter_damage",center,dir);
            run.combat_at=now;
            const auto kind=target->g_Alive()?HitmarkKind::Normal:HitmarkKind::Kill;
            if(kind>run.hitmark.kind && (kind!=HitmarkKind::Kill || target->killer_id()==monster.ID()))
                run.hitmark={kind,target->Position()};
        }
    }
}

// Observe actual AI detection, not a cosmetic visibility flag. A selected
// enemy keeps the cat in open combat even when it briefly passes behind cover.
void cat_scan(CCustomMonster& monster, bool force=false)
{
    if (monster.cNameSect()!="cat_normal_a") return;
    const u32 now=Device.dwTimeGlobal;
    if (!force && before(run.cat_next_scan)) return;
    run.cat_next_scan=now+200;
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby,monster.Position(),100.f,&monster);
    for(auto* obj:nearby)
    {
        auto* observer=smart_cast<CCustomMonster*>(obj);
        if(!observer || observer==&monster || !observer->g_Alive() || observer->getDestroy() ||
            !observer->is_relation_enemy(&monster)) continue;
        if(observer->memory().enemy().selected()==&monster || observer->memory().visual().visible_now(&monster))
        {
            run.cat_undetected_at=now;
            return;
        }
    }
}
void cat_prepare_attack(CCustomMonster& monster)
{
    if(monster.cNameSect()!="cat_normal_a") return;
    cat_scan(monster,true);
    const u32 now=Device.dwTimeGlobal;
    run.cat_ambush_pending=run.cat_ambush>0.f && now-run.cat_undetected_at>=3000;
    // Consumed at the start of the first attack, even if it misses. A later
    // frame may record a real hit, but cannot arm another bonus this attack.
    run.cat_undetected_at=now;
}
bool play_sound(CCustomMonster& monster, pcstr prefix)
{
    if (!prefix || !*prefix)
        return false;
    string_path file;
    xr_vector<shared_str> variants;
    if (FS.exist(file, "$game_sounds$", prefix, ".ogg"))
        variants.emplace_back(prefix);
    else
        for (int i = 0; i < 12; ++i)
        {
            string_path name;
            xr_sprintf(name, "%s%d", prefix, i);
            if (FS.exist(file, "$game_sounds$", name, ".ogg"))
                variants.emplace_back(name);
        }
    if (variants.empty())
        return false;
    ref_sound sound;
    sound.create(variants[Random.randI(static_cast<u32>(variants.size()))].c_str(), st_Effect, sg_SourceType);
    sound.play_no_feedback(&monster, sm_2D);
    return true;
}

bool configured_sound(CCustomMonster& monster, pcstr key)
{
    return play_sound(monster, READ_IF_EXISTS(pSettings, r_string, monster.cNameSect().c_str(), key, nullptr));
}

void transfer_host_weapon(u16 owner, u16 target, u16 item)
{
    NET_Packet packet;
    CGameObject::u_EventGen(packet, GE_TRADE_SELL, owner);
    packet.w_u16(item);
    CGameObject::u_EventSend(packet);
    CGameObject::u_EventGen(packet, GE_TRADE_BUY, target);
    packet.w_u16(item);
    CGameObject::u_EventSend(packet);
}

constexpr u32 controller_capture_flight_ms=3788; // approved controller_capture_v2.html
float controller_cinematic_ease(float a,float b,float q)
{
    const float x=std::clamp((q-a)/(b-a),0.f,1.f);
    return x*x*(3.f-2.f*x);
}
float controller_cinematic_bell(float q,float x,float w)
{
    const float d=(q-x)/w;return std::exp(-d*d);
}

// This is an intentional local transition, not incoming mutant psi damage.
// It does not touch the immunity/effect IDs used by the stock enemy attacks.
class ControllerCinematicPP final:public CEffectorPP
{
    const u32 started,deadline;
    const int kind;
public:
    ControllerCinematicPP(EEffectorPPType id,u32 start,u32 until,int mode)
        :CEffectorPP(id,float(until-start)/1000.f+.15f),started(start),deadline(until),kind(mode)
    { bOverlap=false; }
    bool Process(SPPInfo& pp) override
    {
        if (run.controller_transition_start!=started || run.controller_transition_kind!=kind ||
            run.controller_transition_until!=deadline || !before(deadline)) return false;
        CEffectorPP::Process(pp);
        const float q=std::clamp(float(Device.dwTimeGlobal-started)/float(deadline-started),0.f,1.f);
        const float tunnel=std::sin(q*PI);
        float flash=kind==1?controller_cinematic_ease(.955f,.985f,q):
            kind==2?.85f*controller_cinematic_bell(q,.86f,.13f):.20f*controller_cinematic_bell(q,.50f,.18f);
        // Only a genuinely obstructed flight receives a second, deliberate
        // horror cut. During the full-black plateau no geometry is rendered
        // while the camera is independently placed safely on the target side.
        if(kind==1 && run.controller_cinematic_cut)
            flash=std::max(flash,controller_cinematic_ease(.34f,.38f,q)*
                (1.f-controller_cinematic_ease(.49f,.55f,q)));
        const float pulse=kind==1?controller_cinematic_bell(q,.12f,.09f)+.5f*controller_cinematic_bell(q,.61f,.19f):tunnel;
        pp=pp_identity;
        pp.gray=std::clamp(.45f*tunnel+.18f*pulse,0.f,.75f);
        pp.blur=std::clamp(.075f*pulse,0.f,.12f);
        pp.duality.set(.024f*pulse*(1.f-flash),.009f*pulse*(1.f-flash));
        const float dim=(1.f-flash)*(1.f-.26f*tunnel);
        pp.color_base.set(pp_identity.color_base.r*dim,pp_identity.color_base.g*dim,pp_identity.color_base.b*dim);
        pp.color_add.set(0.f,0.f,0.f);
        return true;
    }
};
void stop_controller_cinematic_sounds()
{
    if(run.controller_fx_sound._feedback()) run.controller_fx_sound.stop();
    run.controller_fx_sound.destroy();
    // Exact registration identity prevents removing another effector if the
    // dynamic ID has already been freed/reused. Never dereference a dead actor.
    if(run.controller_fx_pp && run.actor && run.actor==g_actor &&
        run.level==g_pGameLevel && !run.actor->getDestroy())
    {
        auto& cameras=run.actor->Cameras();
        if(cameras.GetPPEffector(run.controller_fx_pp_id)==run.controller_fx_pp)
            cameras.RemovePPEffector(run.controller_fx_pp_id);
    }
    run.controller_fx_pp=nullptr;
    run.controller_fx_pp_id=ppeNext;
}
void controller_cinematic_sound(CCustomMonster& source,int kind)
{
    // Exact user-provided 3.787755s WAV from the reference, converted to
    // validated mono Vorbis with the stock controller X-Ray comment.
    pcstr name=kind==1?"gw_evolution\\controller_capture_reference":
        "monsters\\controller\\controller_first_hit";
    string_path file;
    if(!FS.exist(file,"$game_sounds$",name,".ogg"))
        name="monsters\\controller\\controller_first_hit";
    if(!FS.exist(file,"$game_sounds$",name,".ogg")) return;
    run.controller_fx_sound.create(name,st_Effect,sg_SourceType);
    run.controller_fx_sound.play(&source,sm_2D);
    if(kind==1 && run.controller_fx_sound._feedback()) run.controller_fx_sound.set_volume(.35f);
}
void start_controller_transition(int kind,u32 duration)
{
    if (!run.actor) return;
    run.controller_transition_zombie_id=u16(-1);run.controller_transition_zombie_identity=nullptr;
    run.controller_transition_from=run.actor->Cameras().Position();
    run.controller_transition_dir=run.actor->Cameras().Direction();
    run.controller_transition_start=Device.dwTimeGlobal;
    run.controller_transition_until=Device.dwTimeGlobal+duration;
    run.controller_transition_kind=kind;
    run.controller_cinematic_cut=false;run.controller_cinematic_cut_done=false;
    stop_controller_cinematic_sounds();
    auto& cameras=run.actor->Cameras();
    run.controller_fx_pp_id=cameras.RequestPPEffectorId();
    run.controller_fx_pp=xr_new<ControllerCinematicPP>(run.controller_fx_pp_id,
        run.controller_transition_start,run.controller_transition_until,kind);
    cameras.AddPPEffector(run.controller_fx_pp);
    if(auto* source=resolve()) controller_cinematic_sound(*source,kind);
    if (auto* ui=CurrentGameUI()) {ui->ShowGameIndicators(false);ui->ShowCrosshair(false);}
}
int controller_transition_impl()
{
    return before(run.controller_transition_until)?run.controller_transition_kind:0;
}
// Borrow the real NPC's existing outfit HUD instead of the hidden actor's
// original hands. Lookup uses authored outfit mappings and offline-verified
// arm material/geometry families of existing models. No NPC or HUD arms spawn.
std::atomic<u32> controller_hud_generation{0};

xr_string controller_hud_visual_key(pcstr visual)
{
    xr_string key=visual?visual:"";
    for (auto& ch:key)
    {
        if(ch=='/') ch='\\';
        if(ch>='A' && ch<='Z') ch=char(ch-'A'+'a');
    }
    if(key.size()>=4 && key.compare(key.size()-4,4,".ogf")==0)
        key.resize(key.size()-4);
    return key;
}

bool controller_hud_section_valid(pcstr section)
{
    if(!section || !*section || !pSettings->section_exist(section) ||
        !pSettings->line_exist(section,"visual")) return false;
    const auto visual=controller_hud_visual_key(pSettings->r_string(section,"visual"));
    if(visual.empty()) return false;
    string_path file,path;
    strconcat(sizeof(file),file,visual.c_str(),".ogf");
    return !!FS.exist(path,"$game_meshes$",file);
}

shared_str controller_host_hud_section(CAI_Stalker& host,shared_str& quality)
{
    const auto key=controller_hud_visual_key(host.cNameVisual().c_str());
    // An outfit item is authoritative only if its actual visual equals this
    // NPC's visual. The latter is not guessed from faction or server section.
    pcstr outfit_approx=nullptr;
    if(const auto* outfit=host.GetOutfit())
    {
        const auto section=outfit->cNameSect();
        if(pSettings->line_exist(section,"player_hud_section"))
        {
            const auto candidate=pSettings->r_string(section,"player_hud_section");
            if(controller_hud_section_valid(candidate))
            {
                outfit_approx=candidate;
                if(pSettings->line_exist(section,"actor_visual") &&
                    controller_hud_visual_key(pSettings->r_string(section,"actor_visual"))==key)
                {
                    quality="outfit_exact";
                    return shared_str(candidate);
                }
            }
        }
    }
    // Separate optional LTX, not a global outfit/actor setting mutation.
    string_path file;
    FS.update_path(file,"$game_config$","plugins\\gw_controller_host_hud.ltx");
    if(!key.empty() && FS.exist(file))
    {
        const CInifile ini(file,true,true,false);
        if(ini.section_exist("visuals") && ini.line_exist("visuals",key.c_str()))
        {
            const auto candidate=ini.r_string("visuals",key.c_str());
            if(controller_hud_section_valid(candidate))
            {
                quality=ini.section_exist("quality") && ini.line_exist("quality",key.c_str())?
                    ini.r_string("quality",key.c_str()):"mapped_unclassified";
                return shared_str(candidate);
            }
        }
    }
    // Unmapped custom models may still have a real configured outfit. Do
    // not invent an exact visual; default is used only if neither exists.
    if(outfit_approx)
    {
        quality="actual_outfit_approx";
        return shared_str(outfit_approx);
    }
    quality="unsupported_stock_default";
    return shared_str("actor_hud_05");
}

void controller_apply_host_hud(CAI_Stalker& host)
{
    if(!run.actor || !run.level || !g_player_hud[0] || !g_player_hud[1]) return;
    if(!run.host_hud_saved)
    {
        for(size_t i=0;i<run.host_hud_previous.size();++i)
            run.host_hud_previous[i]=g_player_hud[i]->section_name();
        run.host_hud_saved=true;
    }
    shared_str quality;
    const auto target=controller_host_hud_section(host,quality);
    const auto key=controller_hud_visual_key(host.cNameVisual().c_str());
    const auto generation=controller_hud_generation.fetch_add(1,std::memory_order_acq_rel)+1;
    const auto host_id=host.ID();
    const auto* level=run.level;
    const auto* actor=run.actor;
    // Use the existing render-safe join boundary (as for first-person
    // prototypes). The 750 ms transfer hides the normal HUD until ready.
    Device.PostJoin([target,quality,key,generation,host_id,level,actor]()
    {
        if(controller_hud_generation.load(std::memory_order_acquire)!=generation ||
            g_pGameLevel!=level || g_actor!=actor || run.host_id!=host_id || !resolve_host()) return;
        if(!controller_hud_section_valid(target.c_str())) return;
        for(auto* hud:g_player_hud) if(hud) hud->load(target);
#ifndef MASTER_GOLD
        Msg("[EvolutionControllerHUD] host=%u visual=%s quality=%s section=%s right=%s left=%s",
            u32(host_id),key.c_str(),quality.c_str(),target.c_str(),
            g_player_hud[0]?g_player_hud[0]->section_name().c_str():"none",
            g_player_hud[1]?g_player_hud[1]->section_name().c_str():"none");
#endif
    });
}

void controller_restore_host_hud()
{
    if(!run.host_hud_saved) return;
    const auto previous=run.host_hud_previous;
    run.host_hud_previous={};
    run.host_hud_saved=false;
    const auto generation=controller_hud_generation.fetch_add(1,std::memory_order_acq_rel)+1;
    const auto* level=run.level;
    const auto* actor=run.actor;
    Device.PostJoin([previous,generation,level,actor]()
    {
        if(controller_hud_generation.load(std::memory_order_acquire)!=generation ||
            g_pGameLevel!=level || g_actor!=actor) return;
        for(size_t i=0;i<previous.size();++i)
            if(auto* hud=g_player_hud[i])
            {
                if(controller_hud_section_valid(previous[i].c_str())) hud->load(previous[i]);
                else hud->load_default();
            }
#ifndef MASTER_GOLD
        Msg("[EvolutionControllerHUD] restored right=%s left=%s",
            g_player_hud[0]?g_player_hud[0]->section_name().c_str():"none",
            g_player_hud[1]?g_player_hud[1]->section_name().c_str():"none");
#endif
    });
}

void clear_controller_host_psi()
{
    if(run.actor && g_actor==run.actor && run.controller_host_psi_pp)
    {
        auto& cameras=run.actor->Cameras();
        if(cameras.GetPPEffector(run.controller_host_psi_id)==run.controller_host_psi_pp)
            cameras.RemovePPEffector(run.controller_host_psi_id);
    }
    run.controller_host_psi_pp=nullptr;
    run.controller_host_psi_id=ppeNext;
    run.controller_host_psi_tick=0;
}
void tick_controller_host_psi(CAI_Stalker& host)
{
    if(!run.actor || run.actor!=g_actor || !host.g_Alive() || controller_transition_impl())
    {
        clear_controller_host_psi();
        return;
    }
    // Real stock purple psi.ppe, a dedicated cyclic effector, not an incoming
    // short hit effect. It follows the active human only and does not affect the mutant.
    auto& cameras=run.actor->Cameras();
    if(!run.controller_host_psi_pp && pSettings->section_exist("psy_antenna"))
    {
        run.controller_host_psi_id=cameras.RequestPPEffectorId();
        AddEffector(run.actor,int(run.controller_host_psi_id),"psy_antenna",.65f);
        run.controller_host_psi_pp=cameras.GetPPEffector(run.controller_host_psi_id);
    }
    // The human anchor's normal condition update is bypassed. Reuse real
    // nearby monsters' native psi influence and their real telepathic hit,
    // preserving host health, armor/immunity and NPC identity.
    const u32 now=Device.dwTimeGlobal;
    if(!run.controller_host_psi_tick){run.controller_host_psi_tick=now;return;}
    const u32 elapsed=now-run.controller_host_psi_tick;
    if(elapsed<100)return;
    const float dt=float(std::min(elapsed,u32(300)))*.001f;
    run.controller_host_psi_tick=now;
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby,host.Position(),50.f,&host);
    for(auto* obj:nearby)
    {
        auto* psi=smart_cast<CBaseMonster*>(obj);
        if(!psi || psi==resolve() || !psi->g_Alive() || psi->getDestroy() ||
            !psi->is_relation_enemy(&host))continue;
        const float influence=psi->get_psy_influence();
        if(influence>EPS_L)psi->Hit_Psy(&host,influence*dt);
    }
}
void leave_host(bool early = false,bool wounded = false)
{
    if (run.host)
    {
        auto* source=resolve();
        if(source && source->g_Alive() && (early || wounded || !resolve_host() || !resolve_host()->g_Alive()))
            start_controller_transition(2,u32(450.f*run.controller_return_factor));
        else
        {
            stop_controller_cinematic_sounds();
            run.controller_transition_until=0;
        }
    }
    clear_controller_host_psi();
    controller_restore_host_hud();
    controller_weapon.store(u16(-1),std::memory_order_release);
    if (run.host && ai().get_alife())
        if (auto* source = ai().alife().objects().object(run.id, true))
            source->can_switch_offline(run.source_offline_allowed);
    if (auto* host = resolve_host())
    {
        for(u16 id:run.host_weapons)
        {
            auto* item = smart_cast<CWeapon*>(run.level->Objects.net_Find(id));
            if (item && item->H_Parent() == run.actor)
            {
                item->Action(kWPN_FIRE, CMD_STOP);
                item->Action(kWPN_ZOOM, CMD_STOP);
                transfer_host_weapon(run.actor->ID(), host->ID(), item->ID());
            }
        }
        for (u16 id:run.controller_ammo)
            if (auto* ammo=smart_cast<CWeaponAmmo*>(run.level->Objects.net_Find(id));ammo && ammo->H_Parent()==run.actor)
                transfer_host_weapon(run.actor->ID(),host->ID(),id);
        run.controller_ammo.clear();
        host->force_client_update(run.host_force_update);
        if (host->g_Alive())
        {
            if (auto* weapon = smart_cast<CWeapon*>(host->inventory().ActiveItem()))
                weapon->Action(kWPN_FIRE, CMD_STOP);
            host->CObjectHandler::set_goal(MonsterSpace::eObjectActionIdle);
            // Latest user specification: voluntary exit kills, normal timeout
            // leaves the actual same NPC critically wounded (never heals it).
            run.god_host_exit=true;
            if (early)
                host->KillEntity(run.id);
            else if (wounded)
                host->conditions().ChangeHealth(std::min(.08f,host->GetfHealth())-host->GetfHealth());
            run.god_host_exit=false;
        }
    }
    if (!run.host)
        return;
    if (!resolve_host() && run.actor)
    {
        // If a server removal races the possession, release the existing
        // physical objects at the anchor, not into a persistent ghost inventory.
        xr_vector<u16> ids=run.controller_ammo;
        ids.insert(ids.end(),run.host_weapons.begin(),run.host_weapons.end());
        for (u16 id:ids)
            if (auto* object=run.level->Objects.net_Find(id);object && object->H_Parent()==run.actor)
            {
                NET_Packet packet;
                CGameObject::u_EventGen(packet,GE_OWNERSHIP_REJECT,run.actor->ID());
                packet.w_u16(id);CGameObject::u_EventSend(packet);
            }
    }
    run.controller_ammo.clear();
    run.host = nullptr;
    run.host_id = u16(-1);
    run.host_weapon_driven = false;
    run.host_weapons.clear();run.host_initial_equip=false;
    run.host_crouch=run.host_walk=run.host_sprint=false;
    if(run.actor)
    {
        run.actor->SetBodyState(0);run.actor->SetWishfulBodyState(0);
        if(g_player_hud[0])g_player_hud[0]->OnMovementChanged(ACTOR_DEFS::EMoveCommand(0));
        if(g_player_hud[1])g_player_hud[1]->OnMovementChanged(ACTOR_DEFS::EMoveCommand(0));
    }
    run.host_until = 0;
    run.host_weapon = u16(-1);
    run.host_zoom = false;
    run.yaw = run.return_yaw;
    run.pitch = run.return_pitch;
    clear_input();
}

// The interception range is intentionally separate from the short psi-wave radius.
float controller_capture_range() { return 60.f*run.controller_hold_range; }
constexpr float controller_acquire_cos=.99756405f; // 4 degrees
constexpr float controller_retain_cos=.99619470f;  // 5 degrees
int controller_host_status(CCustomMonster& monster,CAI_Stalker* host)
{
    if (!host || !host->g_Alive() || host->getDestroy() ||
        !movement(*host) || !movement(*host)->CharacterExist()) return 0;
    if (controller_is_ally(*host)) return run.controller_filter>=2?3:0;
    if (!monster.is_relation_enemy(host)) return run.controller_filter>0?2:0;
    return 1;
}

// Do not let the invisible actor or its attached inventory occlude the real
// controller. Every other dynamic collision and all static geometry remain.
bool controller_ray(CCustomMonster& monster,const Fvector& origin,const Fvector& direction,
    float distance,collide::rq_result& result)
{
    const auto solid=[](const collide::ray_defs&,IGameObject* object,LPVOID)->bool
    {
        return object && object!=run.actor && (!run.actor || object->H_Parent()!=run.actor);
    };
    collide::rq_results hits;
    const collide::ray_defs ray(origin,direction,distance,CDB::OPT_ONLYNEAREST,collide::rqtBoth);
    if (!run.level->ObjectSpace.RayQuery(hits,ray,nullptr,nullptr,solid,&monster)) return false;
    result=*hits.r_begin();
    return true;
}

bool controller_clear_to(CCustomMonster& monster,const Fvector& from,const Fvector& point,
    const CAI_Stalker& host)
{
    Fvector dir;dir.sub(point,from);
    const float distance=dir.magnitude();
    if (distance<=EPS_L) return false;
    dir.div(distance);
    collide::rq_result hit;
    return !controller_ray(monster,from,dir,distance,hit) || hit.O==&host;
}

bool controller_visible_host(CCustomMonster& monster,CAI_Stalker& host,float cone,bool require_aim)
{
    if (!run.actor || !run.level || controller_transition_impl() || !controller_host_status(monster,&host)) return false;
    const Fvector camera=run.actor->Cameras().Position();
    Fvector aim=run.actor->Cameras().Direction();aim.normalize_safe();
    Fvector body,center;monster.Center(body);host.Center(center);
    const float radius=controller_capture_range();
    if (body.distance_to_sqr(center)>radius*radius) return false;
    const float half=std::max(.05f,center.y-host.Position().y);
    const float y_offsets[]={0.f,half*.55f,-half*.4f};
    for(float y:y_offsets)
    {
        Fvector sample=center;sample.y+=y;
        Fvector delta;delta.sub(sample,camera);
        if (delta.square_magnitude()<=EPS_S) continue;
        delta.normalize_safe();
        if (require_aim && aim.dotproduct(delta)<cone) continue;
        if (controller_clear_to(monster,camera,sample,host) &&
            controller_clear_to(monster,body,sample,host)) return true;
    }
    return false;
}

CAI_Stalker* controller_direct_host(CCustomMonster& monster)
{
    if (!run.actor || !run.level || controller_transition_impl()) return nullptr;
    const Fvector camera=run.actor->Cameras().Position();
    Fvector aim=run.actor->Cameras().Direction();aim.normalize_safe();
    Fvector body;monster.Center(body);
    const float radius=controller_capture_range();
    collide::rq_result hit;
    if (!controller_ray(monster,camera,aim,radius+camera.distance_to(body),hit)) return nullptr;
    auto* host=smart_cast<CAI_Stalker*>(hit.O);
    if (!controller_host_status(monster,host)) return nullptr;
    Fvector center;host->Center(center);
    if(body.distance_to_sqr(center)>radius*radius) return nullptr;
    Fvector impact;impact.mad(camera,aim,hit.range);
    return controller_clear_to(monster,body,impact,*host)?host:nullptr;
}
CAI_Stalker* controller_selected(CCustomMonster& monster,bool hostile_only,bool check_aim)
{
    if (!run.level || run.selected_host==u16(-1)) return nullptr;
    auto* host=smart_cast<CAI_Stalker*>(run.level->Objects.net_Find(run.selected_host));
    if (!host || host!=run.selected_host_identity) return nullptr;
    const int status=controller_host_status(monster,host);
    if (!status || (hostile_only && status!=1)) return nullptr;
    if (!check_aim) return host;
    // The exact same silhouette hit can be valid even when the centre is
    // outside the assist cone (e.g. at arm's length against a limb).
    if (controller_direct_host(monster)==host) return host;
    return controller_visible_host(monster,*host,controller_retain_cos,true)?host:nullptr;
}

CAI_Stalker* looked_stalker(CCustomMonster& monster)
{
    if (!run.actor || !run.level || controller_transition_impl()) return nullptr;
    // Exact crosshair hit wins, including informative neutral/ally hits if the
    // filter perk permits those. An ordinary obstacle never becomes a target.
    const Fvector camera=run.actor->Cameras().Position();
    Fvector aim=run.actor->Cameras().Direction();aim.normalize_safe();
    Fvector body;monster.Center(body);
    const float radius=controller_capture_range();
    if(auto* host=controller_direct_host(monster)) return host;

    // Retain a selected target only while its fresh aim, identity and both LOS
    // checks pass; no grace through cover, death or an intervening character.
    if(auto* host=controller_selected(monster,false,false))
        if(controller_visible_host(monster,*host,controller_retain_cos,true)) return host;
    if(before(run.controller_scan_ready)) return nullptr;
    run.controller_scan_ready=Device.dwTimeGlobal+100;

    // Score visible centres of nearby live enemies by angular error; distance
    // breaks ties. The broadphase runs only while actively aiming, at <=10Hz.
    struct Candidate { CAI_Stalker* host;float dot;float distance; };
    xr_vector<IGameObject*> nearby;
    xr_vector<Candidate> candidates;
    run.level->ObjectSpace.GetNearest(nearby,body,radius,&monster);
    for(auto* object:nearby)
    {
        auto* host=smart_cast<CAI_Stalker*>(object);
        if(controller_host_status(monster,host)!=1) continue;
        Fvector center,dir;host->Center(center);dir.sub(center,camera);
        const float distance=body.distance_to_sqr(center);
        if(distance>radius*radius || dir.square_magnitude()<=EPS_S) continue;
        dir.normalize_safe();
        const float dot=aim.dotproduct(dir);
        if(dot>=controller_acquire_cos) candidates.push_back({host,dot,distance});
    }
    std::sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b)
    {
        if(a.dot!=b.dot) return a.dot>b.dot;
        if(a.distance!=b.distance) return a.distance<b.distance;
        return a.host->ID()<b.host->ID();
    });
    for(const auto& item:candidates)
        if(controller_visible_host(monster,*item.host,controller_acquire_cos,true)) return item.host;
    return nullptr;
}


// Borrow only a current, real item belonging to this exact captured NPC.
// AI can holster or switch slots during the aim/stupor interval, so an empty
// ActiveItem does not mean that this stalker has no firearm.
CWeapon* controller_host_weapon(CAI_Stalker& host)
{
    const auto valid=[&](CWeapon* weapon)
    {
        return weapon && !weapon->getDestroy() && weapon->H_Parent()==&host &&
            run.level && run.level->Objects.net_Find(weapon->ID())==weapon;
    };
    if (auto* active=smart_cast<CWeapon*>(host.inventory().ActiveItem());valid(active))
        return active;

    // Do not call AI best_weapon(): it can invoke Lua equipment callbacks.
    // Prefer a loaded, equipped, serviceable firearm from the real inventory.
    CWeapon* best=nullptr;
    const auto better=[&](CWeapon& a,CWeapon& b)
    {
        const bool al=a.GetAmmoElapsed()>0,bl=b.GetAmmoElapsed()>0;
        if (al!=bl) return al;
        const bool as=host.inventory().InSlot(&a),bs=host.inventory().InSlot(&b);
        if (as!=bs) return as;
        if (a.GetCondition()!=b.GetCondition()) return a.GetCondition()>b.GetCondition();
        if (a.GetAmmoElapsed()!=b.GetAmmoElapsed()) return a.GetAmmoElapsed()>b.GetAmmoElapsed();
        return a.ID()<b.ID();
    };
    for (auto* item:host.inventory().m_all)
        if (auto* weapon=smart_cast<CWeapon*>(item);valid(weapon) && weapon->GetAmmoMagSize()>0 &&
            weapon->GetCondition()>0.f && (!best || better(*weapon,*best)))
            best=weapon;
    return best;
}

// The reference enters through the front of the frozen target's head. Turn
// the REAL NPC only if its immediate shoulder/head envelope permits it.
// Preserve the physical capsule and original source return orientation.
bool controller_can_face_source(CAI_Stalker& host)
{
    Fvector centre;host.Center(centre);
    for(float y:{0.f,.55f})
    {
        Fvector origin=centre;origin.y+=y;
        for(int i=0;i<8;++i)
        {
            Fvector ray;ray.setHP(float(i)*PI*.25f,0.f);
            collide::rq_result hit;
            if(controller_ray(host,origin,ray,.52f,hit)) return false;
        }
    }
    return true;
}
bool take_host(CCustomMonster& monster)
{
    auto* host = controller_selected(monster,true,true);
    if (!host)
        return false;
    stop_controller_wave_visual();
    // Source-body psi visuals must never persist into the captured human view.
    if (run.actor && monster.cNameSect()=="m_controller_normal")
    {
        run.actor->Cameras().RemovePPEffector(EEffectorPPType(effEvolutionPsi));
        run.actor->Cameras().RemoveCamEffector(eCEEvolutionPsi);
    }
    run.host = host;
    run.host_id = host->ID();
    controller_apply_host_hud(*host);
    run.host_force_update = host->CGameObject::AlwaysTheCrow();
    run.host_first_person = true;
    run.return_yaw = run.yaw;
    run.return_pitch = run.pitch;
    run.controller_cinematic_initial_yaw=-host->Direction().getH();
    Fvector face;face.sub(monster.Position(),host->Position());face.y=0.f;
    float target_yaw=run.controller_cinematic_initial_yaw;
    if(face.square_magnitude()>EPS_S)
    {
        face.normalize_safe();
        target_yaw=-face.getH();
    }
    const float turn=angle_normalize_signed(target_yaw-run.controller_cinematic_initial_yaw);
    run.controller_cinematic_face_turn=std::abs(turn)>.03f && controller_can_face_source(*host);
    // If blocked by nearby geometry, leave the original facing untouched;
    // never rotate clothing/gear through a close wall simply for the shot.
    run.yaw=run.controller_cinematic_face_turn?target_yaw:run.controller_cinematic_initial_yaw;
    run.pitch=0.f;
    run.host_weapon_changed = true;
    run.host_initial_equip=true;run.host_weapons.clear();
    run.host_walk=run.host_crouch=run.host_sprint=false;
    // Timer starts after the visual possession transfer completes.
    run.host_until=Device.dwTimeGlobal+30000+controller_capture_flight_ms;
    run.controller_source_hit_at=0;run.controller_candidate_hit_at=0;
    run.controller_source_last_hp=monster.GetfHealth();run.controller_host_exhausted=false;
    start_controller_transition(1,controller_capture_flight_ms);
    if (ai().get_alife())
        if (auto* source = ai().alife().objects().object(monster.ID(), true))
        {
            run.source_offline_allowed = source->can_switch_offline();
            source->can_switch_offline(false);
        }
    auto* active=smart_cast<CWeapon*>(host->inventory().ActiveItem());
    auto* borrowed=controller_host_weapon(*host);
#ifndef MASTER_GOLD
    // Bounded capture event: compare commit-time item with the earlier QA sample.
    Msg("[EvolutionController] host=%u active=%u borrowed=%u fallback=%s",
        u32(host->ID()),active?u32(active->ID()):u32(-1),
        borrowed?u32(borrowed->ID()):u32(-1),borrowed && borrowed!=active?"yes":"no");
#endif
    if (auto* weapon=borrowed)
    {
        // A fighter can be captured in the middle of an AI-owned firing burst.
        weapon->Action(kWPN_FIRE, CMD_STOP);
        weapon->Action(kWPN_ZOOM, CMD_STOP);
        run.host_weapon = weapon->ID();
        controller_weapon_factor.store(run.controller_host_accuracy,std::memory_order_relaxed);
        controller_weapon.store(weapon->ID(),std::memory_order_release);
        host->CObjectHandler::set_goal(MonsterSpace::eObjectActionIdle);
        run.host_weapons.push_back(weapon->ID());
        for(auto* item:host->inventory().m_all)
            if(auto* other=smart_cast<CWeapon*>(item);other && other!=weapon &&
               other->H_Parent()==host && !other->getDestroy() &&
               other->GetAmmoMagSize()>0 && other->GetCondition()>0.f &&
               other->BaseSlot()!=weapon->BaseSlot() &&
               (other->BaseSlot()==INV_SLOT_2 || other->BaseSlot()==INV_SLOT_3))
            {
                other->Action(kWPN_FIRE,CMD_STOP);other->Action(kWPN_ZOOM,CMD_STOP);
                run.host_weapons.push_back(other->ID());break;
            }
        for(u16 id:run.host_weapons)transfer_host_weapon(host->ID(),run.actor->ID(),id);
        // Move only the real ammo objects, no spawning, restore still
        // existing magazines/boxes to this same NPC when control ends.
        run.controller_ammo.clear();
        for (auto* item:host->inventory().m_all)
            if (auto* ammo=smart_cast<CWeaponAmmo*>(item))
                run.controller_ammo.push_back(ammo->ID());
        for (u16 id:run.controller_ammo)
            transfer_host_weapon(host->ID(),run.actor->ID(),id);
    }
    host->force_client_update(true);
    host->MakeMeCrow();
    clear_input();
    return true;
}

void attack_voice(CCustomMonster& monster)
{
    if (monster.cNameSect() == "zombie_normal" || monster.cNameSect() == "fracture_normal")
    {
        run.melee_sound.destroy();
        run.melee_sound.create("gw_evolution\\melee_swing", st_Effect, sg_SourceType);
        run.melee_sound.play(&monster, sm_2D);
    }
    else if (smart_cast<CPoltergeist*>(&monster))
        play_sound(monster, "monsters\\poltergeist\\attack_hit_0");
    else if (!configured_sound(monster, "sound_aggressive"))
        configured_sound(monster, "sound_attack_hit");
}

std::atomic<const IGameObject*> blood_noise_owner{nullptr};
std::atomic<const IGameObject*> blood_cloak_owner{nullptr};
std::atomic<float> blood_noise{1.f};
std::atomic<float> blood_visible_radius_sq{0.f};
void publish_blood_noise(CCustomMonster* monster)
{
    if (!monster || monster->cNameSect()!="bloodsucker_normal")
    {
        blood_noise_owner.store(nullptr);blood_cloak_owner.store(nullptr);blood_noise.store(1.f);return;
    }
    const bool cloaked=run.cloak_end && before(run.cloak_end);
    blood_noise_owner.store(monster);
    blood_noise.store(cloaked?run.blood_cloak_noise:
        (run.current_motion==Motion::Walk && Device.dwTimeGlobal-run.combat_at>=8000?run.blood_walk_noise:1.f));
    blood_cloak_owner.store(cloaked?monster:nullptr);
    if(auto* blood=smart_cast<CAI_Bloodsucker*>(monster))
       blood_visible_radius_sq.store(blood->get_full_visibility_radius()*blood->get_full_visibility_radius());
}
void stop_cloak(CCustomMonster& monster, bool play_exit_sound = true)
{
    if (run.cloak_end)
        if (auto* bloodsucker = smart_cast<CAI_Bloodsucker*>(&monster))
        {
            bloodsucker->evolution_player_cloak(false);
            if (monster.cNameSect()=="bloodsucker_normal" && run.blood_duration)
            {
                const auto now=Device.dwTimeGlobal;
                run.blood_ready=cooldown_deadline(now+run.blood_cooldown_ms);
                run.blood_first_until=now+2000;
                run.blood_first_pending=run.blood_first_hit>0.f;
            }
            if (play_exit_sound && monster.g_Alive())
                play_sound(monster, "monsters\\bloodsucker\\invisible_2");
        }
    run.cloak_end = 0;
    publish_blood_noise(&monster);
}

void release_charge_down()
{
    charge_stalker_until.store(0,std::memory_order_relaxed);
    charge_stalker_id.store(u16(-1),std::memory_order_relaxed);
    charge_monster_until.store(0,std::memory_order_relaxed);
    charge_monster_id.store(u16(-1),std::memory_order_relaxed);
    if (run.level)
        for (const auto& entry : run.charge_down)
            if (auto* base=smart_cast<CBaseMonster*>(run.level->Objects.net_Find(entry.id));
                entry.animated && base && base->cName()==entry.name && !base->GetScriptControl())
                base->anim().clear_override_animation();
    run.charge_down.clear();
}
void clear_abilities(CCustomMonster& monster)
{
    stop_controller_wave_visual();
    restore_ground_motor(monster);
    restore_burer_hold_drive(monster);
    release_charge_down();
    release_zombie_grip();
    stop_dog_howl();
    reset_cat_step();run.cat_ambush_pending=run.cat_leap_active=false;
    reset_fracture();run.fracture_sweeping=false;
    clear_snork_runtime();
    stop_polter_lightning(monster);
    clear_polter_runtime();
    run.charge_active=false;run.stun_until=0;run.pounce_active=false;run.pounce_identity=nullptr;
    run.chimera_jump_kind=0;run.chimera_airborne=false;run.chimera_bleeds.clear();
    run.giant_seismic_active=false;
    {std::unique_lock lock(giant_stagger_mutex);giant_stagger_targets.clear();}
    if (run.stats_configured)
    {
        const float fraction = std::clamp(monster.GetfHealth() / std::max(.001f, monster.GetMaxHealth()), 0.f, 1.f);
        monster.SetMaxHealth(run.original_max_health);
        monster.SetfHealth(run.original_max_health * fraction);
    }
    if (run.stealth_active && run.previous_visible_for_ai)
        monster.spatial.type |= STYPE_VISIBLEFORAI;
    run.stealth_active = false;
    run.stats_configured = false;
    run.bullet_multiplier = run.wound_multiplier = -1.f;
    run.combat_at = Device.dwTimeGlobal;
    run.melee_sound.destroy();
    leave_host();
    stop_controller_cinematic_sounds();run.controller_transition_until=0;
    stop_cloak(monster, false);
    publish_blood_noise(nullptr);
    run.blood_first_pending=false;run.blood_first_until=0;
    run.blood_corpses.clear();
    monster.force_client_update(run.previous_force_update);
    if (auto* base = smart_cast<CBaseMonster*>(&monster))
        if (run.special_animation)
            base->anim().clear_override_animation();
    run.special_animation = false;
    if (run.burer_tele_phase==BurerTelePhase::Held && run.level)
        if (auto* burer=smart_cast<CBurer*>(&monster))
            if (auto* holder=smart_cast<CPhysicsShellHolder*>(run.level->Objects.net_Find(run.burer_pending_object));holder && holder==run.burer_object_identity)
                burer->StopTeleObjectParticle(holder);
    run.burer_tele_phase=BurerTelePhase::None;run.burer_pending_object=u16(-1);run.burer_object_identity=nullptr;
    run.burer_held_kept=false;run.burer_release_until=run.burer_shield_continue_at=0;
    if (auto* burer = smart_cast<CBurer*>(&monster))
    {
        burer->DeactivateShield();
        burer->CTelekinesis::deactivate();
    }
    if (auto* poltergeist = smart_cast<CPoltergeist*>(&monster))
        poltergeist->CTelekinesis::deactivate();
    run.held_object = u16(-1);
    if (auto* dog = smart_cast<CPsyDog*>(&monster))
        dog->ClearPlayerPhantoms();
    clear_psy_perks();
    clear_psi_incoming();
}

bool charge_small_hostile(CCustomMonster& source,CEntityAlive& target)
{
    auto* base=smart_cast<CBaseMonster*>(&target);
    return base && base->Radius()<source.Radius()*.7f &&
        (source.is_relation_enemy(&target) || base->EnemyMan.get_enemy()==&source);
}
void apply_predator_grip(CCustomMonster& source,CEntityAlive& target)
{
    if (run.pseudo_grip<=0.f || !run.pseudo_grip_ms || !target.g_Alive() || target.getDestroy() ||
        !source.is_relation_enemy(&target) || smart_cast<CPseudoGigant*>(&target) ||
        smart_cast<CChimera*>(&target) || smart_cast<CPoltergeist*>(&target))
        return;
    if (!smart_cast<CAI_Stalker*>(&target) && !smart_cast<CBaseMonster*>(&target)) return;
    std::unique_lock lock(grip_mutex);
    const u32 now=Device.dwTimeGlobal,until=now+run.pseudo_grip_ms;
    grip_targets.erase(std::remove_if(grip_targets.begin(),grip_targets.end(),[&](const auto& entry)
        {return !before(entry.until) || entry.id==target.ID();}),grip_targets.end());
    grip_targets.push_back({target.ID(),&target,until,1.f-run.pseudo_grip});
    if (!before(grip_until.load(std::memory_order_relaxed)) || s32(until-grip_until.load(std::memory_order_relaxed))>0)
        grip_until.store(until,std::memory_order_release);
}
bool giant_stagger_eligible(CCustomMonster& source,CEntityAlive& target)
{
    if (!target.g_Alive() || target.getDestroy() || !source.is_relation_enemy(&target) ||
        target.conditions().GetHitImmunity(ALife::eHitTypeStrike)<=.001f ||
        smart_cast<CPseudoGigant*>(&target) || smart_cast<CChimera*>(&target) || smart_cast<CPoltergeist*>(&target)) return false;
    if (auto* human=smart_cast<CAI_Stalker*>(&target))
        return !human->animation().global_selector() && human->animation().script_animations().empty() &&
            !human->movement().current_params().cover();
    if (auto* base=smart_cast<CBaseMonster*>(&target))
        return base->Radius()<source.Radius() && !base->GetScriptControl() && !base->state_invisible &&
            !base->anim().has_override_animation();
    return false;
}
void apply_giant_stagger(CCustomMonster& source,CEntityAlive& target,u32 duration,bool ordinary)
{
    if (!duration || !giant_stagger_eligible(source,target)) return;
    const u32 now=Device.dwTimeGlobal;
    std::unique_lock lock(giant_stagger_mutex);
    giant_stagger_targets.erase(std::remove_if(giant_stagger_targets.begin(),giant_stagger_targets.end(),
        [&](const auto& entry){return !before(entry.until) && !before(entry.ordinary_immune_until);}),giant_stagger_targets.end());
    for (auto& entry : giant_stagger_targets)
        if (entry.id==target.ID() && entry.identity==&target)
        {
            if (before(entry.until) || (ordinary && before(entry.ordinary_immune_until))) return;
            entry.until=now+duration;
            if (ordinary) entry.ordinary_immune_until=now+6000;
            return;
        }
    giant_stagger_targets.push_back({target.ID(),&target,now+duration,ordinary?now+6000:0});
}
void apply_burer_push(CCustomMonster& source,CEntityAlive& target,Fvector direction,float power)
{
    if (!target.g_Alive() || target.getDestroy() || !source.is_relation_enemy(&target) ||
        target.conditions().GetHitImmunity(ALife::eHitTypeStrike)<=.001f ||
        smart_cast<CPseudoGigant*>(&target) || smart_cast<CChimera*>(&target) || smart_cast<CPoltergeist*>(&target)) return;
    auto* body=smart_cast<CCustomMonster*>(&target);
    auto* control=body?movement(*body):nullptr;
    if (!body || !control || !control->CharacterExist() || !grounded(*body,*control)) return;
    if (auto* human=smart_cast<CAI_Stalker*>(&target))
    {
        if (human->animation().global_selector() || !human->animation().script_animations().empty() || human->movement().current_params().cover()) return;
    }
    else if (!charge_small_hostile(source,target)) return;
    direction.y=0.f;direction.normalize_safe();
    if (direction.square_magnitude()<EPS_S) return;
    // Existing strike impulse is mass*unboosted_power*8. Convert its horizontal
    // velocity to an actual physical shove using the stock Wound/Strike hit-slow
    // duration (ActorCondition::HitSlowmo, linear recovery). Never teleport.
    const float flight=std::clamp(power,0.f,1.f);
    if (flight<=.001f) return;
    float distance=power*8.f*flight*run.burer_push_factor;
    Fvector center;body->Center(center);
    collide::rq_result obstacle;
    if (run.level->ObjectSpace.RayPick(center,direction,distance+body->Radius(),collide::rqtStatic,obstacle,body))
        distance=std::min(distance,std::max(0.f,obstacle.range-body->Radius()-.05f));
    if (distance<.05f) return;
    Fvector ground;
    if (!ground_under_feet(*body,*control,ground)) return;
    Fvector start;control->GetCharacterPosition(start);Fvector endpoint;endpoint.mad(start,direction,distance);
    Fvector probe=endpoint;probe.y+=.5f;
    collide::rq_result floor;
    if (!run.level->ObjectSpace.RayPick(probe,Fvector().set(0.f,-1.f,0.f),2.25f,collide::rqtStatic,floor,body)) return;
    const float floor_y=probe.y-floor.range;
    if (_abs(floor_y-ground.y)>.6f) return;
    endpoint.y=floor_y+(start.y-ground.y);
    run.burer_push_target=target.ID();run.burer_push_distance=distance;
    control->Jump(start,endpoint,flight);
}
void apply_burer_slow(CCustomMonster& source, CEntityAlive& target)
{
    if (!run.burer_slow_ms || run.burer_slow <= 0.f || !target.g_Alive() || target.getDestroy() ||
        !smart_cast<CAI_Stalker*>(&target) || !source.is_relation_enemy(&target)) return;
    std::unique_lock lock(burer_slow_mutex);
    const u32 now=Device.dwTimeGlobal;
    burer_slow_targets.erase(std::remove_if(burer_slow_targets.begin(), burer_slow_targets.end(),
        [&](const auto& entry){return !before(entry.immune_until);}), burer_slow_targets.end());
    for (const auto& entry : burer_slow_targets)
        if (entry.id==target.ID() && entry.identity==&target) return;
    burer_slow_targets.push_back({target.ID(),&target,now+run.burer_slow_ms,now+8000,1.f-run.burer_slow});
}
// Stock controller attack emits from the animated head, not its bounding centre.
// A malformed bone or a head embedded through a wall falls back to the safe
// physical centre. The same chosen origin is used for visual and hit cone.
Fvector controller_wave_origin(CCustomMonster& monster)
{
    Fvector body;monster.Center(body);
    auto* bones=smart_cast<IKinematics*>(monster.Visual());
    if(!bones) return body;
    const u16 id=bones->LL_BoneID("bip01_head");
    if(id>=bones->LL_BoneCount()) return body;
    Fvector head;monster.XFORM().transform_tiny(head,bones->LL_GetTransform(id).c);
    if(!_valid(head)) return body;
    Fvector ray;ray.sub(head,body);
    const float length=ray.magnitude();
    if(length<=EPS_L || length>2.f) return body;
    ray.div(length);
    collide::rq_result block;
    if(controller_ray(monster,body,ray,length,block)) return body;
    return head;
}
// A single stock violet/blue vortex particle makes the real wave's forward
// travel legible. Damage, cone, cooldown and original distortion stay exactly
// as before. No new particle library or replicated effect spawn.
void stop_controller_wave_visual()
{
    if(run.controller_wave_visual)
    {
#ifndef MASTER_GOLD
        Msg("[EvolutionController] WAVE_VISUAL stop travelled=%.3f limit=%.3f",
            run.controller_wave_visual_pos.distance_to(run.controller_wave_visual_origin),run.controller_wave_visual_distance);
#endif
        // Explicit ownership: no auto-removal and no game-load auto-delete;
        // every source transition/end releases the single pointer here.
        if(g_pGamePersistent) CParticlesObject::Destroy(run.controller_wave_visual);
        else run.controller_wave_visual=nullptr;
    }
    run.controller_wave_visual_start=run.controller_wave_visual_end=0;
    run.controller_wave_visual_distance=0.f;
}
void controller_wave_visual_transform(const Fvector& position)
{
    auto* visual=run.controller_wave_visual;
    if(!visual || visual->Locked()) return;
    Fmatrix matrix;matrix.identity();
    matrix.k=run.controller_wave_visual_dir;
    Fvector::generate_orthonormal_basis_normalized(matrix.k,matrix.j,matrix.i);
    // Stock psi_glow is 3m, max one particle, alpha .38. Half-sized
    // transform keeps a restrained roughly 1.65m rippling pulse, not an orb
    // filling the entire first-person camera at hand/head distance.
    matrix.i.mul(.55f);matrix.j.mul(.55f);matrix.k.mul(.55f);
    matrix.translate_over(position);
    visual->SetXFORM(matrix);
}
void start_controller_wave_visual(CCustomMonster& monster,const Fvector& origin,const Fvector& aim,float range)
{
    stop_controller_wave_visual();
    if(GEnv.isDedicatedServer || !run.level || !g_pGamePersistent || !_valid(aim)) return;
    Fvector direction=aim;direction.normalize_safe();
    constexpr float muzzle=.65f,skin=.50f;
    collide::rq_result block;
    float limit=range;
    if(controller_ray(monster,origin,direction,range,block))
        limit=std::max(0.f,block.range-skin);
    if(limit<=muzzle+.15f) return; // no safe space for a moving visual
    run.controller_wave_visual_origin=origin;
    run.controller_wave_visual_dir=direction;
    run.controller_wave_visual_pos.mad(origin,direction,muzzle);
    run.controller_wave_visual_distance=limit;
    run.controller_wave_visual_start=Device.dwTimeGlobal;
    const u32 duration=u32(std::clamp((limit-muzzle)*1000.f/32.f,160.f,460.f));
    run.controller_wave_visual_end=run.controller_wave_visual_start+duration;
    // Existing verified stock effect, 0.5s, one particle maximum.
    run.controller_wave_visual=CParticlesObject::Create("anomaly2\\group_items\\psi_glow",FALSE,false);
    controller_wave_visual_transform(run.controller_wave_visual_pos);
    run.controller_wave_visual->Play(false);
#ifndef MASTER_GOLD
    Msg("[EvolutionController] WAVE_VISUAL start limit=%.3f ms=%u",limit,duration);
#endif
}
void update_controller_wave_visual(CCustomMonster& monster)
{
    if(!run.controller_wave_visual) return;
    if(!monster.g_Alive() || monster.cNameSect()!="m_controller_normal" || run.host ||
        !run.level || run.level!=g_pGameLevel || !before(run.controller_wave_visual_end))
    {stop_controller_wave_visual();return;}
    // Particle worker may own its async batch momentarily. Do not write
    // transform on a locked object; the next main tick catches up safely.
    if(run.controller_wave_visual->Locked()) return;
    const float q=std::clamp(float(Device.dwTimeGlobal-run.controller_wave_visual_start)/
        float(run.controller_wave_visual_end-run.controller_wave_visual_start),0.f,1.f);
    constexpr float muzzle=.65f,skin=.50f;
    Fvector wanted;wanted.mad(run.controller_wave_visual_origin,run.controller_wave_visual_dir,
        muzzle+(run.controller_wave_visual_distance-muzzle)*q);
    Fvector delta;delta.sub(wanted,run.controller_wave_visual_pos);
    const float length=delta.magnitude();
    if(length<=EPS_L) return;
    delta.div(length);
    // Recheck the next real segment including a conservative leading margin;
    // a newly moved door/prop/character cannot be rendered through.
    collide::rq_result block;
    if(controller_ray(monster,run.controller_wave_visual_pos,delta,length+skin,block))
    {stop_controller_wave_visual();return;}
    run.controller_wave_visual_pos=wanted;
    controller_wave_visual_transform(wanted);
}
CEntityAlive* strike(CCustomMonster& monster, const Fvector& aim, float range, float power, ALife::EHitType type,
    float cone, bool area, const Fvector* previous = nullptr, bool charge = false, bool ordinary = false,
    u16 specific_target = u16(-1), const Fvector* directed_origin=nullptr)
{
    Fvector origin;
    if(directed_origin) origin=*directed_origin;else monster.Center(origin);
    const bool controller_wave=!ordinary && type==ALife::eHitTypeTelepatic && monster.cNameSect()=="m_controller_normal";
    Fvector segment = {};
    if (previous)
        segment.sub(origin, *previous);
    const float travel_length = segment.magnitude();
    xr_vector<IGameObject*> nearby;
    const bool pseudo_contact=ordinary && monster.cNameSect()=="pseudodog_normal";
    const bool chimera_contact=monster.cNameSect()=="chimera_normal" && run.chimera_jump_kind!=0;
    // A close enemy's actual collision body can prevent its centre from
    // reaching the old fixed bite radius. Keep the existing maximum reach
    // and require line of sight; only this form's physical contact changes.
    const float query_range=(charge || specific_target!=u16(-1))?std::max(range,6.f):
        (pseudo_contact||chimera_contact)?std::max(range,3.4f):range;
    run.level->ObjectSpace.GetNearest(nearby, origin, query_range + travel_length, &monster);
    CEntityAlive* target = nullptr;
    Fvector attack_direction = {};
    std::optional<Fvector> target_impact;
    float best_distance = query_range;
    const auto hit_target = [&](CEntityAlive& entity, Fvector direction, const std::optional<Fvector>& impact)
    {
        const bool burer_gravi = !ordinary && run.profile.ability == Ability::Shield && type == ALife::eHitTypeStrike;
        float damage = burer_gravi ? power * run.burer_gravi_factor : power;
        if (ordinary && monster.cNameSect()=="fracture_normal")
        {
            Fvector center,offset;entity.Center(center);
            center.y=std::clamp(origin.y,std::min(center.y,entity.Position().y+.1f),
                std::max(center.y,center.y*2.f-entity.Position().y));
            offset.sub(center,origin);
            run.fracture_last_hit_distance=offset.magnitude();
            if (run.fracture_last_hit_distance>=2.6f) damage*=1.f+run.fracture_leverage;
            run.fracture_last_hit_power=damage*100.f;
        }
        if(monster.cNameSect()=="cat_normal_a" && run.cat_ambush_pending &&
            (ordinary || run.cat_leap_active) && monster.is_relation_enemy(&entity))
        {
            damage*=1.f+run.cat_ambush;
            run.cat_ambush_pending=false;
        }
        const bool zombie_hit=ordinary && monster.cNameSect()=="zombie_normal" &&
            monster.is_relation_enemy(&entity);
        if (zombie_hit)
        {
            if (run.zombie_last_target!=entity.ID() || run.zombie_last_identity!=&entity ||
                !before(run.zombie_last_hit+5000))
                run.zombie_stacks=0;
            damage*=1.f+run.zombie_stack_bonus*float(run.zombie_stacks);
        }

        if (ordinary && monster.cNameSect()=="snork_normal")
        {
            float bonus=before(run.snork_next_hit_until)?run.snork_reflex:0.f;
            if (smart_cast<CAI_Stalker*>(&entity) && monster.Position().distance_to(entity.Position())<=1.6f)
                bonus=std::max(bonus,run.snork_grip);
            damage*=1.f+bonus;
        }
        const bool blood_ordinary=ordinary && monster.cNameSect()=="bloodsucker_normal" && monster.is_relation_enemy(&entity);
        const bool blood_bonus=blood_ordinary && run.blood_first_pending && before(run.blood_first_until);
        if(blood_bonus) damage*=1.f+run.blood_first_hit;
        if(ordinary && type==ALife::eHitTypeWound && monster.cNameSect()=="psy_dog" && monster.is_relation_enemy(&entity))
            damage*=1.f+psy_tag_bonus(monster,entity);
        if (ordinary && monster.cNameSect()=="pseudodog_normal" && run.pseudo_weak>0.f && entity.GetMaxHealth()>.001f &&
            entity.GetfHealth()/entity.GetMaxHealth()<=.35f && monster.is_relation_enemy(&entity))
            damage*=1.f+run.pseudo_weak;
        float impulse = 0.f;
        if (type == ALife::eHitTypeStrike)
        {
            if (run.profile.ability == Ability::Stomp)
                damage *= std::clamp(1.f - monster.Position().distance_to(entity.Position()) / range, 0.f, 1.f);
            if (auto* physics = entity.character_physics_support())
                impulse = physics->movement()->GetMass() * (burer_gravi ? power : damage) * 8.f;
        }
        if (charge && (smart_cast<CAI_Stalker*>(&entity) || charge_small_hostile(monster,entity)))
            if (auto* physics=entity.character_physics_support())
                impulse=physics->movement()->GetMass()*2.5f;
        SHit hit(damage, damage, direction, &monster, BI_NONE, Fvector().set(0.f, 0.f, 0.f), impulse, type, 0.f, false);
        const auto* phantom = smart_cast<const CPsyDogPhantom*>(&entity);
        const bool is_own_phantom = phantom && phantom->BelongsTo(monster);
        const float health_before = entity.GetfHealth();
        entity.Hit(&hit);
        // Both passives apply only to a real hostile stalker reached by the
        // controller wave. Separate last-activation timestamps resist spam.
        if (type==ALife::eHitTypeTelepatic && !ordinary &&
            monster.cNameSect()=="m_controller_normal" && smart_cast<CAI_Stalker*>(&entity) &&
            entity.g_Alive() && monster.is_relation_enemy(&entity))
        {
            const u32 now=Device.dwTimeGlobal;
            std::unique_lock lock(controller_mutex);
            controller_effects.erase(std::remove_if(controller_effects.begin(),controller_effects.end(),[&](const auto& e)
                {return (e.id==entity.ID() && e.identity!=&entity) ||
                    (!before(e.accuracy_until) && !before(e.turn_until) &&
                    (!e.accuracy_at || now-e.accuracy_at>=10000) &&
                    (!e.turn_at || now-e.turn_at>=10000));}),controller_effects.end());
            auto found=std::find_if(controller_effects.begin(),controller_effects.end(),[&](const auto& e)
                {return e.id==entity.ID() && e.identity==&entity;});
            if (found==controller_effects.end())
            {
                controller_effects.push_back({entity.ID(),&entity});
                found=std::prev(controller_effects.end());
            }
            controller_effects_count.store(unsigned(controller_effects.size()),std::memory_order_release);
            if (run.controller_disorient_ms && (!found->accuracy_at || now-found->accuracy_at>=10000))
            {found->accuracy_at=now;found->accuracy_until=now+run.controller_disorient_ms;}
            if (run.controller_turn_ms && (!found->turn_at || now-found->turn_at>=10000))
            {found->turn_at=now;found->turn_until=now+run.controller_turn_ms;found->turn_factor=run.controller_turn;}
        }
        // Classify this direct strike while the target's before and after health are both known.
        if (is_own_phantom || !(entity.GetfHealth() < health_before))
            return;
        if (zombie_hit)
        {
            run.zombie_last_target=entity.ID();
            run.zombie_last_identity=&entity;
            run.zombie_last_hit=Device.dwTimeGlobal;
            run.zombie_stacks=std::min(2u,run.zombie_stacks+1u);
        }
        if(blood_bonus) run.blood_first_pending=false;
        if(blood_ordinary && smart_cast<CAI_Stalker*>(&entity) && !entity.g_Alive() && entity.killer_id()==monster.ID())
        {
            if(entity.GetMaxHealth()>.001f && health_before/entity.GetMaxHealth()<=.30f && run.blood_heal>0.f)
                monster.SetfHealth(std::min(monster.GetMaxHealth(),monster.GetfHealth()+monster.GetMaxHealth()*run.blood_heal));
            run.blood_corpses.erase(std::remove_if(run.blood_corpses.begin(),run.blood_corpses.end(),
                [&](const auto& c){return c.id==entity.ID();}),run.blood_corpses.end());
            run.blood_corpses.push_back({entity.ID(),entity.cName(),&entity});
        }
        if(chimera_contact && run.chimera_jump_kind==1 && run.chimera_bleed>0.f && entity.g_Alive() &&
            monster.is_relation_enemy(&entity))
        {
            const float actual=health_before-entity.GetfHealth();
            if(actual>0.f)
            {
                auto& records=run.chimera_bleeds;
                records.erase(std::remove_if(records.begin(),records.end(),[&](const auto& entry){return entry.id==entity.ID();}),records.end());
                records.push_back({entity.ID(),entity.cName(),&entity,actual*run.chimera_bleed,
                    damage/std::max(actual,.000001f),Device.dwTimeGlobal,Device.dwTimeGlobal+250,16});
            }
        }
        if (ordinary && monster.cNameSect()=="pseudodog_normal")
            apply_predator_grip(monster,entity);
        if (ordinary && monster.cNameSect()=="gigant_normal")
            apply_giant_stagger(monster,entity,run.giant_stagger_ms,true);
        if (burer_gravi) {apply_burer_push(monster,entity,direction,power);apply_burer_slow(monster,entity);}
        if (type == ALife::eHitTypeWound && !run.rat)
        {
            const pcstr voice = READ_IF_EXISTS(pSettings, r_string, monster.cNameSect().c_str(), "sound_aggressive", "");
            const pcstr impact_sound = READ_IF_EXISTS(pSettings, r_string, monster.cNameSect().c_str(), "sound_attack_hit", "");
            if (monster.cNameSect() == "zombie_normal" || monster.cNameSect() == "fracture_normal")
            {
                run.melee_sound.destroy();
                run.melee_sound.create("gw_evolution\\melee_impact", st_Effect, sg_SourceType);
                run.melee_sound.play(&monster, sm_2D);
            }
            else if (impact_sound && *impact_sound && (!voice || xr_strcmp(voice, impact_sound) != 0))
                play_sound(monster, impact_sound);
        }
        const auto kind = entity.g_Alive() ? HitmarkKind::Normal : HitmarkKind::Kill;
        if (kind == HitmarkKind::Kill && entity.killer_id() != monster.ID())
            return;
        if (kind > run.hitmark.kind)
            run.hitmark = {kind, impact};
    };
    const bool melee = type == ALife::eHitTypeWound;
    for (auto* object : nearby)
    {
        auto* candidate = smart_cast<CEntityAlive*>(object);
        if (!candidate || candidate == run.actor || !candidate->g_Alive() || candidate->getDestroy())
            continue;
        if (chimera_contact && !monster.is_relation_enemy(candidate))
            continue;
        if (controller_wave && (!monster.is_relation_enemy(candidate) || controller_is_ally(*candidate)))
            continue;
        if (candidate->cNameSect() == "gw_evolution_rat_companion")
            continue;
        if (run.profile.ability==Ability::Shield && type==ALife::eHitTypeStrike && !monster.is_relation_enemy(candidate)) continue;
        if (specific_target!=u16(-1) && (candidate->ID()!=specific_target || candidate!=run.pounce_identity))
            continue;
        Fvector center, direction, contact_origin = origin;
        candidate->Center(center);
        if (previous && travel_length > EPS_L)
        {
            direction.sub(center, *previous);
            contact_origin.mad(*previous, segment,
                std::clamp(direction.dotproduct(segment) / segment.square_magnitude(), 0.f, 1.f));
        }
        if (melee)
            center.y = std::clamp(contact_origin.y, std::min(center.y, candidate->Position().y + .1f),
                std::max(center.y, center.y * 2.f - candidate->Position().y));
        direction.sub(center, contact_origin);
        const float distance = direction.magnitude();
        if (ordinary && monster.cNameSect()=="fracture_normal" && distance<1.8f)
            continue;
        // Swept charge contact is sized for the actual two bodies. A giant's
        // physical capsule may stop the boar well before its centre is near.
        if ((charge || specific_target!=u16(-1)) && distance>std::clamp(monster.Radius()+candidate->Radius()+.12f,1.f,5.5f))
            continue;
        if ((pseudo_contact||chimera_contact) && distance>std::max(range,std::min(3.4f,monster.Radius()+candidate->Radius()+.25f)))
            continue;
        if (distance >= best_distance)
            continue;
        if (distance > EPS_L)
            direction.div(distance);
        else
            direction = aim;
        if (direction.dotproduct(aim) < cone)
            continue;
        collide::rq_result hit;
        std::optional<Fvector> impact;
        // Ground stomps retain their old static-only coverage. A directed
        // controller wave checks the real forward LOS, including solid props
        // and intervening characters, ignoring only the hidden actor itself.
        if (distance > EPS_L && (controller_wave ?
                controller_ray(monster,contact_origin,direction,distance,hit):
                run.level->ObjectSpace.RayPick(contact_origin, direction, distance,
                    area ? collide::rqtStatic : collide::rqtBoth, hit, &monster)))
        {
            if (hit.O != candidate)
                continue;
            impact = Fvector().mad(contact_origin, direction, hit.range);
        }
        if (area)
            hit_target(*candidate, direction, impact);
        else
        {
            target = candidate;
            attack_direction = direction;
            target_impact = impact;
            best_distance = distance;
        }
    }

    if (target && power > 0.f)
        hit_target(*target, attack_direction, target_impact);
    return target;
}

bool charge_knock_down(CCustomMonster& source, CEntityAlive& target)
{
    if (!target.g_Alive() || target.GetfHealth()<=0.f || target.getDestroy())
        return false;
    if (auto* stalker=smart_cast<CAI_Stalker*>(&target))
    {
        auto* visual=smart_cast<IKinematicsAnimated*>(stalker->Visual());
        auto& anim=stalker->animation();
        if (!visual || anim.global_selector() || !anim.script_animations().empty() || stalker->movement().current_params().cover())
            return false;
        const MotionID fall=visual->ID_Cycle_Safe("idle_to_wounded_1");
        const MotionID rise=visual->ID_Cycle_Safe("waunded_1_out");
        if (!fall.valid() || !rise.valid()) return false;
        const u32 duration=u32(std::clamp((visual->get_animation_length(fall)+visual->get_animation_length(rise))*1000.f+600.f,800.f,12000.f));
        charge_stalker_id.store(stalker->ID(),std::memory_order_relaxed);
        charge_stalker_until.store(Device.dwTimeGlobal+duration,std::memory_order_relaxed);
        stalker->movement().set_movement_type(eMovementTypeStand);
        if (auto* weapon=smart_cast<CWeapon*>(stalker->inventory().ActiveItem()))
            stalker->set_goal(eObjectActionAimReady1,stalker->inventory().ActiveItem());
        anim.add_script_animation("idle_to_wounded_1",false,true);
        anim.add_script_animation("waunded_1_out",false,true);
        return true;
    }
    auto* base=smart_cast<CBaseMonster*>(&target);
    if (!base || !charge_small_hostile(source,target) || base->GetScriptControl() ||
        base->anim().has_override_animation())
        return false;
    auto& anim=base->anim();
    MotionID motion;float length=0.f;
    if (!anim.get_animation_info(eAnimStandLieDown,0,motion,length))
    {
        // Tiny models such as Tushkan have no lying/get-up sequence.
        // Perform an actual short physics knock-off-feet and finite native
        // AI recovery, without taking ownership away from existing scripts.
        auto* physics=movement(*base);
        if (!physics || !physics->CharacterExist() || !grounded(*base,*physics))
            return false;
        Fvector direction;direction.sub(base->Position(),source.Position());direction.y=0.f;
        direction.normalize_safe();direction.mul(2.4f);direction.y=2.8f;
        const u32 until=Device.dwTimeGlobal+900;
        charge_monster_id.store(base->ID(),std::memory_order_relaxed);
        charge_monster_until.store(until,std::memory_order_relaxed);
        base->path().disable_path();
        physics->JumpV(direction);
        run.charge_down.push_back({base->ID(),base->cName(),until,true,false});
        return true;
    }
    const u32 until=Device.dwTimeGlobal+u32(std::clamp(length*1000.f,350.f,2500.f));
    charge_monster_id.store(base->ID(),std::memory_order_relaxed);
    charge_monster_until.store(until,std::memory_order_relaxed);
    base->path().disable_path();
    anim.set_override_animation(eAnimStandLieDown,0);
    run.charge_down.push_back({base->ID(),base->cName(),until,false,true});
    return true;
}
void tick_charge_down()
{
    if (!run.level) return;
    const u32 stalker_until=charge_stalker_until.load(std::memory_order_relaxed);
    if (stalker_until && !before(stalker_until))
    {
        const u32 id=charge_stalker_id.load(std::memory_order_relaxed);
        if (auto* stalker=smart_cast<CAI_Stalker*>(run.level->Objects.net_Find(u16(id)));stalker && stalker->g_Alive())
        {
            // Recover only our own unfinished animation queue, never a new
            // unrelated NPC script. Ordinarily both clips stop on callbacks.
            if (auto* visual=smart_cast<IKinematicsAnimated*>(stalker->Visual()))
            {
                const auto fall=visual->ID_Cycle_Safe("idle_to_wounded_1");
                const auto rise=visual->ID_Cycle_Safe("waunded_1_out");
                auto& anim=stalker->animation();
                const auto& queue=anim.script_animations();
                const bool ours=!queue.empty() && std::all_of(queue.begin(),queue.end(),[&](const auto& clip)
                    {return clip.animation()==fall || clip.animation()==rise;});
                if (ours)
                    anim.clear_script_animations();
            }
        }
        charge_stalker_until.store(0,std::memory_order_relaxed);
        charge_stalker_id.store(u16(-1),std::memory_order_relaxed);
    }
    if (run.charge_down.empty()) return;
    auto& entries=run.charge_down;
    for (auto it=entries.begin();it!=entries.end();)
    {
        auto* base=smart_cast<CBaseMonster*>(run.level->Objects.net_Find(it->id));
        if (!base || base->cName()!=it->name)
        {
            charge_monster_until.store(0,std::memory_order_relaxed);
            charge_monster_id.store(u16(-1),std::memory_order_relaxed);
            it=entries.erase(it);continue;
        }
        if (!base->g_Alive() || !before(it->until))
        {
            MotionID motion;float length=0.f;
            if (base->g_Alive() && it->animated && !it->stand_up && !base->GetScriptControl() &&
                base->anim().get_animation_info(eAnimLieStandUp,0,motion,length))
            {
                base->anim().set_override_animation(eAnimLieStandUp,0);
                it->stand_up=true;it->until=Device.dwTimeGlobal+u32(std::clamp(length*1000.f,350.f,2500.f));
                charge_monster_until.store(it->until,std::memory_order_relaxed);
                ++it;continue;
            }
            if (it->animated && !base->GetScriptControl())
                base->anim().clear_override_animation();
            charge_monster_until.store(0,std::memory_order_relaxed);
            charge_monster_id.store(u16(-1),std::memory_order_relaxed);
            it=entries.erase(it);
        }
        else ++it;
    }
}
void stop_boar_charge(int reason)
{
    if (!run.charge_active) return;
    run.charge_active=false;run.charge_stop=reason;
    run.dash_end=0;run.dash_striking=false;run.dash_jump=false;
    run.attack_end=Device.dwTimeGlobal+180;
}
void stop_predator_pounce(int reason)
{
    if (!run.pounce_active) return;
    run.pounce_active=false;run.pounce_stop=reason;run.pounce_identity=nullptr;
    run.dash_end=0;run.dash_striking=false;run.dash_jump=false;
    run.attack_end=Device.dwTimeGlobal+200;
}
u32 special_animation(CCustomMonster& monster, EMotionAnim animation, u32 index, u32 fallback)
{
    auto* base = smart_cast<CBaseMonster*>(&monster);
    if (!base)
        return fallback;
    auto& anim = base->anim();
    MotionID motion;
    float length;
    if (!anim.get_animation_info(animation, index, motion, length))
        return fallback;
    anim.clear_override_animation();
    anim.set_override_animation(animation, index);
    run.special_animation = true;
    return static_cast<u32>(std::clamp(length * 1000.f, 250.f, 4000.f));
}

void cancel_chimera_jump()
{
    if(!run.chimera_jump_kind)return;
    run.chimera_jump_kind=0;run.chimera_airborne=false;run.chimera_landed_at=0;
    run.dash_end=0;run.dash_striking=run.dash_jump=false;
}
bool chimera_pounce(CCustomMonster& monster, bool strong)
{
    auto* control=movement(monster);
    if(!control||!control->CharacterExist()||!grounded(monster,*control)||run.chimera_jump_kind)return false;
    if(strong&&run.chimera_long_range<=0.f)return false;
    const u32 now=Device.dwTimeGlobal;
    float travel_limit=strong?run.chimera_long_range:5.2f*.55f;
    Fvector center,aim,heading;monster.Center(center);heading.setHP(-run.yaw,0.f);aim.setHP(-run.yaw,run.pitch);
    if(strong)
    {
        collide::rq_result target;
        if(run.level->ObjectSpace.RayPick(center,aim,travel_limit,collide::rqtStatic,target,&monster))
        {
            // Aim at the actual accessible ground or at an obstruction; never jump through it.
            Fvector hit;hit.mad(center,aim,target.range);
            Fvector planar;planar.sub(hit,center);planar.y=0.f;
            travel_limit=std::min(travel_limit,planar.magnitude());
        }
    }
    const float speed=strong?std::max(10.f,run.chimera_long_range/.95f):5.2f;
    const auto travel_time=u32(std::max(.08f,travel_limit/speed)*1000.f);
    special_animation(monster,eAnimUpperAttack,1,500);
    run.attack_start=run.ability_impact=0;
    run.chimera_jump_kind=strong?2:1;
    run.chimera_airborne=false;run.chimera_landed_at=0;
    run.chimera_limit=std::max(0.f,travel_limit);run.chimera_travel=0.f;run.chimera_previous=monster.Position();
    run.chimera_jump_timeout=now+std::max(travel_time+1500u,2500u);
    run.attack_end=run.chimera_jump_timeout+150;
    run.dash_yaw=run.yaw;run.dash_speed=speed;
    run.dash_jump_speed=strong?5.2f:3.7f;
    run.dash_range=1.45f;
    const float base=run.stats_configured?::Random.randF(run.bite_min,run.bite_max):.65f;
    run.dash_power=strong?base*run.chimera_long_power:base;
    run.dash_end=now+travel_time;
    run.dash_jump=run.dash_striking=true;
    monster.Center(run.dash_previous);
    run.combat_at=now;attack_voice(monster);
    return true;
}
void tick_chimera_bleed(CCustomMonster& monster)
{
    const auto now=Device.dwTimeGlobal;
    auto& records=run.chimera_bleeds;
    for(auto it=records.begin();it!=records.end();)
    {
        auto* entity=smart_cast<CEntityAlive*>(run.level->Objects.net_Find(it->id));
        if(!entity||entity!=it->identity||entity->cName()!=it->name||!entity->g_Alive()||entity->getDestroy()||
           !monster.g_Alive()||!monster.is_relation_enemy(entity))
        {it=records.erase(it);continue;}
        while(it->ticks>0 && now>=it->next && entity->g_Alive())
        {
            Fvector direction;direction.sub(entity->Position(),monster.Position());direction.normalize_safe();
            const float desired=std::max(0.f,it->remaining)/float(it->ticks);
            const float raw=desired*it->ratio;
            if(raw>0.f)
            {
                const float health_before=entity->GetfHealth();
                SHit hit(raw,raw,direction,&monster,BI_NONE,Fvector().set(0.f,0.f,0.f),0.f,ALife::eHitTypeWound,0.f,false);
                entity->Hit(&hit);
                const float applied=std::max(0.f,health_before-entity->GetfHealth());
                it->remaining=std::max(0.f,it->remaining-applied);
                if(applied>.000001f)it->ratio=raw/applied;
            }
            --it->ticks;it->next+=250;
        }
        if(it->ticks==0||!entity->g_Alive()||it->remaining<=.000001f)it=records.erase(it);else ++it;
    }
}
void tick_chimera_jump(CCustomMonster& monster,bool attacking)
{
    if(!run.chimera_jump_kind)return;
    const auto now=Device.dwTimeGlobal;
    auto* control=movement(monster);
    if(!attacking||!control||!control->CharacterExist()){cancel_chimera_jump();return;}
    const Fvector pos=monster.Position();
    const float dx=pos.x-run.chimera_previous.x,dz=pos.z-run.chimera_previous.z;
    run.chimera_previous=pos;run.chimera_travel+=std::sqrt(dx*dx+dz*dz);
    const bool on_ground=grounded(monster,*control);
    if(!on_ground)run.chimera_airborne=true;
    if(!run.chimera_landed_at && (on_ground&&(run.chimera_airborne||!before(run.dash_end)) || !before(run.chimera_jump_timeout)))
    {
        run.chimera_landed_at=now;
        run.dash_end=0;run.dash_jump=false;
        const float factor=run.chimera_jump_kind==1?run.chimera_landing_factor:1.f;
        run.attack_end=now+u32(150.f*factor);
    }
    if(!run.chimera_landed_at&&(run.chimera_travel>=run.chimera_limit || !before(run.dash_end)))
    {run.dash_end=0;run.dash_jump=false;}
    if(before(run.dash_end))
    {
        Fvector center,aim;monster.Center(center);aim.setHP(-run.dash_yaw,0.f);
        collide::rq_result obstacle;
        if(run.level->ObjectSpace.RayPick(center,aim,monster.Radius()+.12f,collide::rqtStatic,obstacle,&monster))
        {run.dash_end=0;run.dash_jump=false;}
    }
    if(run.chimera_landed_at && !before(run.attack_end))cancel_chimera_jump();
}
bool chimera_standing_strike(CCustomMonster& monster)
{
    auto* control=movement(monster);
    auto* base=smart_cast<CBaseMonster*>(&monster);
    if(!base||!control||!control->CharacterExist()||!grounded(monster,*control)||run.chimera_jump_kind)return false;
    MotionID motion;float clip_seconds=0.f;
    // The shipped model only supplies jump_attack_0/1/2. Reuse its real contact clip
    // jump_attack_1 as a planted claw lunge, but never start JumpV or a dash.
    if(!base->anim().get_animation_info(eAnimUpperAttack,1,motion,clip_seconds))return false;
    const auto now=Device.dwTimeGlobal;
    const u32 duration=special_animation(monster,eAnimUpperAttack,1,740);
    // Original chimera attack params time is 0.3 of the attack clip.
    const u32 contact=u32(duration*.30f);
    const u32 recovery=duration-contact;
    run.attack_start=now+contact;
    run.attack_end=now+contact+u32(float(recovery)*run.chimera_standing_recovery);
    run.dash_end=0;run.dash_striking=run.dash_jump=false;
    run.combat_at=now;attack_voice(monster);
    return true;
}
void start_ability(CCustomMonster& monster)
{
    // One active purchased fracture ability. Old stock unlimited Sweep
    // must not bypass the evolution rank/cooldown.
    if (monster.cNameSect()=="fracture_normal") return;
    if (monster.cNameSect()=="snork_normal") return; // the purchased active uses start_snork_leap, not legacy dash
    const auto ability = run.profile.ability;
    if (ability == Ability::Cloak) return;
    if (ability == Ability::None || cooldown_pending(run.ability_ready) || before(run.attack_end) || before(run.feed_end) || before(run.shield_end) ||
        run.burer_tele_phase!=BurerTelePhase::None || (ability==Ability::PhantomPsi && cooldown_pending(psy_pack_ready)))
        return;
    if (smart_cast<CChimera*>(&monster))
    {
        // The existing rebindable legacy secondary attack action is a base planted strike;
        // the ONLY purchased active perk remains the separately registered long pounce.
        chimera_standing_strike(monster);
        return;
    }
    const bool dash = ability == Ability::Charge || ability == Ability::Pounce;
    if (dash)
    {
        auto* control = movement(monster);
        if (!control || !control->CharacterExist() || !grounded(monster, *control))
            return;
    }
    const auto now = Device.dwTimeGlobal;
    if(monster.cNameSect()=="cat_normal_a" && dash) cat_prepare_attack(monster);
    run.ability_ready = cooldown_deadline(now + (ability==Ability::Psi?u32(float(run.profile.cooldown)*run.controller_wave_cooldown):run.profile.cooldown));
    if(ability==Ability::PhantomPsi) psy_pack_ready=run.ability_ready;
    if (ability == Ability::Cloak)
    {
        if (auto* bloodsucker = smart_cast<CAI_Bloodsucker*>(&monster))
        {
            bloodsucker->start_invisible_predator();
            run.cloak_end = now + 4200;
            play_sound(monster, "monsters\\bloodsucker\\invisible");
        }
        return;
    }
    u32 duration = 850;
    u32 impact = 380;
    if (ability == Ability::Stomp)
    {
        duration = special_animation(monster, eAnimThreaten, 0, 1400);
        impact = duration * 43 / 100;
        configured_sound(monster, "sound_threaten_start");
    }
    else if (ability == Ability::Shield)
    {
        duration = special_animation(monster, eAnimGraviFire, 1, 1200);
        impact = duration / 2;
        // Gravity/throw and the existing barrier must never overlap. Barrier uses its own key.
        configured_sound(monster, "sound_gravi_wave");
    }
    else if (ability == Ability::Psi)
    {
        duration = special_animation(monster, eAnimAttackPsi, 1, 850);
        impact = duration * 45 / 100;
        configured_sound(monster, "sound_control_start");
    }
    else if (ability == Ability::Telekinesis)
    {
        configured_sound(monster, "sound_tele_hold");
        if (monster.cNameSect()=="m_poltergeist_normal_tele")
        {
            run.combat_at=now;polter_loud();
            // The one-shot discount is earned by an actual surface-destroyed
            // thrown prop without a positive creature hit. Stock throw cooldown
            // and enhanced 16s cooldown are independent.
            run.polter_miss_preparing=!run.polter_enhanced && run.polter_miss_factor<1.f &&
                polter_miss_credit.load(std::memory_order_acquire);
            impact=u32(380.f*run.polter_capture*(run.polter_miss_preparing?run.polter_miss_factor:1.f)+.5f);
            run.polter_capture_ms=impact;
            polter_preparing.store(true,std::memory_order_release);
        }
    }
    else if (ability == Ability::PhantomPsi)
        configured_sound(monster, "sound_psy_attack");
    else if (ability == Ability::Sweep)
    {
        duration = special_animation(monster, eAnimAttack, 1, 1000);
        impact = duration * 55 / 100;
        attack_voice(monster);
    }
    else
        attack_voice(monster);
    run.attack_end = now + duration;
    run.ability_impact = now + impact;
    if (dash)
    {
        run.dash_yaw = run.yaw;
        run.dash_speed = 0.f;
        if(monster.cNameSect()=="cat_normal_a")
        {
            // Exactly the existing innate leap, same duration, jump height,
            // reach and damage. Only horizontal physical speed increases.
            run.dash_speed=std::clamp(monster.Radius()*1.6f+1.f,1.4f,3.6f)*2.9f*run.cat_leap_factor;
            run.cat_leap_active=true;run.cat_leap_travel=0.f;run.cat_leap_previous=monster.Position();
        }
        run.dash_jump_speed = 5.2f;
        run.dash_range = run.profile.range;
        run.dash_power = run.profile.power;
        run.dash_end = now + 570;
        run.dash_jump = ability == Ability::Pounce;
        monster.Center(run.dash_previous);
        run.dash_striking = true;
        run.ability_impact = 0;
    }
}

u32 burer_grab_clip_ms(CBurer& burer)
{
    MotionID motion;float length=0.f;
    if (!burer.anim().get_animation_info(eAnimTelekinesis,0,motion,length) || length<=0.f) return 0;
    return u32(std::clamp(length*1000.f,250.f,4000.f));
}
u32 burer_shield_fade_ms(CBurer& burer,bool running,bool continuing=true)
{
    auto* visual=smart_cast<IKinematicsAnimated*>(burer.Visual());
    MotionID shield,gait;float length=0.f;
    if (!visual || !burer.anim().get_animation_info(continuing?eAnimShieldContinue:eAnimShieldStart,0,shield,length) ||
        !burer.anim().get_animation_info(running?eAnimRun:eAnimWalkFwd,0,gait,length)) return 0;
    const auto* shield_def=visual->LL_GetMotionDef(shield);
    const auto* gait_def=visual->LL_GetMotionDef(gait);
    if (!shield_def || !gait_def || shield_def->Speed()<=0.f || gait_def->Falloff()<=0.f) return 0;
    // SkeletonAnimated.cpp fades the previous blend by dt*incoming Falloff*previous Speed.
    return u32(std::clamp(1000.f/(gait_def->Falloff()*shield_def->Speed()),1.f,4000.f));
}
bool burer_object_eligible(CBurer& burer,CPhysicsShellHolder* holder)
{
    if (!holder || holder->getDestroy() || holder->H_Parent() || smart_cast<CEntityAlive*>(holder) || holder->cast_explosive()) return false;
    auto* shell=holder->PPhysicsShell();
    if (!shell || !shell->isActive() || !shell->get_ApplyByGravity() ||
        shell->getMass()<burer.m_tele_object_min_mass || shell->getMass()>burer.m_tele_object_max_mass*run.burer_mass_factor ||
        (holder->spawn_ini() && holder->spawn_ini()->section_exist("ph_heavy")) || burer.CTelekinesis::is_active_object(holder)) return false;
    for (u16 i=0;i<shell->get_ElementsNumber();++i)
        if (auto* element=shell->get_ElementByStoreOrder(i);element && element->isFixed()) return false;
    Fvector origin,center,dir,aim;burer.Center(origin);holder->Center(center);
    dir.sub(center,origin);const float distance=dir.magnitude();
    if (distance<.2f || distance>run.profile.range) return false;
    dir.div(distance);aim.setHP(-run.yaw,run.pitch);
    if (aim.dotproduct(dir)<.65f) return false;
    collide::rq_result hit;
    return !run.level->ObjectSpace.RayPick(origin,dir,distance,collide::rqtBoth,hit,&burer) || hit.O==holder;
}
CPhysicsShellHolder* burer_reserved_object()
{
    auto* holder=run.level && run.burer_pending_object!=u16(-1)?
        smart_cast<CPhysicsShellHolder*>(run.level->Objects.net_Find(run.burer_pending_object)):nullptr;
    return holder && holder==run.burer_object_identity && !holder->getDestroy()?holder:nullptr;
}
void burer_cancel_tele(CBurer& burer)
{
    restore_burer_hold_drive(burer);
    if (run.burer_tele_phase!=BurerTelePhase::None) run.attack_end=Device.dwTimeGlobal;
    if (run.burer_tele_phase==BurerTelePhase::Held)
    {
        if (auto* holder=burer_reserved_object()) burer.StopTeleObjectParticle(holder);
        burer.CTelekinesis::deactivate();
    }
    run.burer_tele_phase=BurerTelePhase::None;run.burer_pending_object=run.held_object=u16(-1);
    run.burer_object_identity=nullptr;run.burer_grab_at=run.burer_hold_until=run.burer_recovery_until=0;
    run.burer_held_kept=false;
    if (run.special_animation) {burer.anim().clear_override_animation();run.special_animation=false;}
}
void burer_tick_tele(CBurer& burer)
{
    if (run.burer_tele_phase==BurerTelePhase::None) return;
    if (!burer.g_Alive() || run.blocked || dialog_shown() || before(run.feed_end) || before(run.shield_end))
    {burer_cancel_tele(burer);return;}
    auto* holder=burer_reserved_object();
    if (!holder) {burer_cancel_tele(burer);return;}
    const u32 now=Device.dwTimeGlobal;
    if (run.burer_tele_phase==BurerTelePhase::AwaitPrepare)
    {
        if (before(run.attack_end)) return;
        const u32 baseline=burer_grab_clip_ms(burer);
        if (!baseline || !burer_object_eligible(burer,holder)) {burer_cancel_tele(burer);return;}
        run.burer_grab_base_ms=baseline;run.burer_grab_started=now;run.burer_grab_completed=0;run.burer_last_recovery_ms=0;
        special_animation(burer,eAnimTelekinesis,0,baseline);
        run.burer_grab_at=now+u32(float(baseline)*run.burer_grab_factor);
        run.attack_end=run.burer_grab_at;
        run.burer_tele_phase=BurerTelePhase::Preparing;
        return;
    }
    if (run.burer_tele_phase==BurerTelePhase::Preparing)
    {
        if (before(run.burer_grab_at)) return;
        if (!burer_object_eligible(burer,holder)) {burer_cancel_tele(burer);return;}
        auto* held=burer.CTelekinesis::activate(holder,burer.m_tele_raise_speed,burer.m_tele_object_height,burer.m_tele_max_time,false);
        if (!held) {burer_cancel_tele(burer);return;}
        held->set_sound(burer.sound_tele_hold,burer.sound_tele_throw);
        burer.StartTeleObjectParticle(holder);
        run.held_object=holder->ID();run.burer_grab_completed=now;
        run.burer_tele_phase=BurerTelePhase::Held;run.burer_held_kept=false;
        // Native raise may take more than 900ms. Wait for actual TS_Keep,
        // then the stock AI keep interval (1500ms), identical at every rank.
        run.burer_hold_until=0;run.attack_end=now+burer.m_tele_max_time;
        special_animation(burer,eAnimTelekinesis,1,burer.m_tele_max_time);
        return;
    }
    if (run.burer_tele_phase==BurerTelePhase::Held)
    {
        bool active=false;u32 keep_started=0;run.burer_held_kept=false;
        for (u32 i=0,n=burer.CTelekinesis::get_objects_total_count();i<n;++i)
        {
            auto object=burer.CTelekinesis::get_object_by_index(i);
            if (object.get_object()!=holder) continue;
            active=object.get_state()==TS_Raise || object.get_state()==TS_Keep;
            run.burer_held_kept=object.get_state()==TS_Keep;
            if (run.burer_held_kept) keep_started=object.time_keep_started;
            break;
        }
        if (!active) {burer_cancel_tele(burer);return;}
        if (!run.burer_held_kept) return;
        if (!run.burer_hold_until) {run.burer_hold_until=keep_started+1500;run.attack_end=run.burer_hold_until;}
        if (before(run.burer_hold_until)) return;
        Fvector aim,target;aim.setHP(-run.yaw,run.pitch);burer.Center(target);target.mad(aim,run.profile.range);
        burer.StopTeleObjectParticle(holder);
        burer.CTelekinesis::fire_t(holder,target,.65f);
        restore_burer_hold_drive(burer);
        run.burer_tele_phase=BurerTelePhase::None;run.burer_pending_object=run.held_object=u16(-1);
        run.burer_object_identity=nullptr;run.burer_held_kept=false;run.burer_hold_until=0;
        if (run.special_animation) {burer.anim().clear_override_animation();run.special_animation=false;}
    }
}
// Automatic stock telekinesis, nearest genuinely visible enemy. Revalidate
// the exact object at impact and again at actual release of a real prop.
void polter_auto_tick(CCustomMonster& monster)
{
    const auto now=Device.dwTimeGlobal;
    if(!monster.g_Alive() || run.blocked || dialog_shown() || !run.stats_configured ||
        before(run.feed_end) || before(run.attack_end) || cooldown_pending(run.ability_ready) ||
        cooldown_pending(run.polter_auto_ready) || before(run.polter_next_scan) ||
        run.held_object!=u16(-1) || polter_preparing.load(std::memory_order_acquire)) return;
    run.polter_next_scan=now+250;
    Fvector origin;monster.Center(origin);
    const float range=run.profile.range+std::min(5.f,run.profile.range*run.polter_throw_bonus);
    xr_vector<IGameObject*> close;run.level->ObjectSpace.GetNearest(close,origin,range,&monster);
    CEntityAlive* selected=nullptr;float closest=range*range;
    for(auto* object:close)
    {
        auto* target=smart_cast<CEntityAlive*>(object);
        if(!target) continue;
        Fvector center;target->Center(center);
        const float d=origin.distance_to_sqr(center);
        if(d>closest || (selected && d==closest && target->ID()>=selected->ID()) ||
            !polter_hostile_visible(monster,*target,range)) continue;
        closest=d;selected=target;
    }
    if(!selected) return;
    run.polter_auto_target=selected->ID();run.polter_auto_identity=selected;
    run.polter_enhanced=run.polter_throw_bonus>0.f;
    start_ability(monster);
    if(polter_preparing.load(std::memory_order_acquire))
    {
        run.polter_auto_ready=cooldown_deadline(now+polter_auto_period);
        run.ability_ready=run.polter_auto_ready;
        ++run.polter_auto_starts;
    }
    else {run.polter_auto_target=u16(-1);run.polter_auto_identity=nullptr;run.polter_enhanced=false;}
}

CPhysicsShellHolder* find_tele_object(CCustomMonster& monster)
{
    Fvector origin, aim;
    monster.Center(origin);
    aim.setHP(-run.yaw, run.pitch);
    const bool auto_polter=monster.cNameSect()=="m_poltergeist_normal_tele";
    Fvector hostile_center{};auto* hostile=auto_polter?polter_current_auto_target(monster):nullptr;
    if (auto_polter && !hostile) return nullptr;
    if(hostile){hostile->Center(hostile_center);aim.sub(hostile_center,origin);aim.normalize_safe();}
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby, origin, run.profile.range, &monster);
    CPhysicsShellHolder* selected = nullptr;
    // Prefer a nearby unobstructed actual throwable, regardless of crosshair.
    float best = auto_polter?-2.f:.65f;
    for (auto* object : nearby)
    {
        auto* holder = smart_cast<CPhysicsShellHolder*>(object);
        if (!holder || holder->H_Parent() || smart_cast<CEntityAlive*>(object))
            continue;
        auto* shell = holder->PPhysicsShell();
        if (!shell || !shell->isActive())
            continue;
        if (monster.cNameSect()=="m_poltergeist_normal_tele" &&
            (!shell->get_ApplyByGravity() || (holder->spawn_ini() && holder->spawn_ini()->section_exist("ph_heavy"))))
            continue;
        if (auto* burer = smart_cast<CBurer*>(&monster))
            if (!burer_object_eligible(*burer,holder)) continue;
        Fvector offset, center;
        holder->Center(center);
        offset.sub(center, origin);
        const float distance = offset.magnitude();
        if (distance < .2f || distance > run.profile.range)
            continue;
        offset.div(distance);
        const float alignment = auto_polter?-distance/run.profile.range:aim.dotproduct(offset);
        if (alignment <= best)
            continue;
        collide::rq_result block;
        if (run.level->ObjectSpace.RayPick(origin, offset, distance, collide::rqtBoth, block, &monster) &&
            block.O != holder)
            continue;
        if(auto_polter)
        {
            Fvector prop_dir;prop_dir.sub(hostile_center,center);const float d=prop_dir.magnitude();
            if(d<=EPS_L || d>run.profile.range+std::min(5.f,run.profile.range*run.polter_throw_bonus)) continue;
            prop_dir.div(d);
            if(run.level->ObjectSpace.RayPick(center,prop_dir,d,collide::rqtStatic,block,holder)) continue;
        }
        best = alignment;
        selected = holder;
    }
    return selected;
}
void telekinesis(CCustomMonster& monster)
{
    auto* selected=find_tele_object(monster);
    if (!selected)
    {
        if (monster.cNameSect()=="m_poltergeist_normal_tele")
        {
            run.polter_enhanced=run.polter_miss_preparing=false;
            polter_preparing.store(false,std::memory_order_release);
        }
        return;
    }
    if (auto* poltergeist = smart_cast<CPoltergeist*>(&monster))
    {
        if (poltergeist->player_tele()->player_raise(*selected))
        {
            run.held_object = selected->ID();
            if (run.polter_miss_preparing) polter_miss_credit.store(false,std::memory_order_release);
        }
        run.polter_miss_preparing=false;
    }
    else if (smart_cast<CBurer*>(&monster))
    {
        // The real native tele-start clip is the acquisition stage. Gravity
        // itself has already hit and its ordinary animation must finish first.
        run.burer_pending_object=selected->ID();run.burer_object_identity=selected;
        run.burer_tele_phase=BurerTelePhase::AwaitPrepare;
        return;
    }
    if (run.held_object != u16(-1))
        run.ability_impact = Device.dwTimeGlobal + 900;    else if (monster.cNameSect()=="m_poltergeist_normal_tele")
    {
        run.polter_enhanced=false;
        polter_preparing.store(false,std::memory_order_release);
    }
}

void apply_fracture_sweep(CCustomMonster& monster)
{
    run.fracture_sweeping=false;
    run.fracture_last_sweep_hits=0;
    Fvector origin,aim;monster.Center(origin);aim.setHP(-run.yaw,0.f);
    const float cone=std::cos(run.fracture_sweep_angle*PI/360.f);
    xr_vector<IGameObject*> nearby_entities;run.level->ObjectSpace.GetNearest(nearby_entities,origin,run.fracture_sweep_range,&monster);
    struct Candidate { CEntityAlive* entity; Fvector direction; float distance; std::optional<Fvector> impact; };
    xr_vector<Candidate> hits;
    for (auto* object:nearby_entities)
    {
        auto* entity=smart_cast<CEntityAlive*>(object);
        if (!entity || entity==&monster || entity==run.actor || !entity->g_Alive() || entity->getDestroy() ||
            !monster.is_relation_enemy(entity)) continue;
        if (entity->cNameSect()=="gw_evolution_rat_companion") continue;
        const auto* phantom=smart_cast<const CPsyDogPhantom*>(entity);
        if (phantom && phantom->BelongsTo(monster)) continue;
        Fvector center,dir;entity->Center(center);
        center.y=std::clamp(origin.y,std::min(center.y,entity->Position().y+.1f),
            std::max(center.y,center.y*2.f-entity->Position().y));
        dir.sub(center,origin);const float distance=dir.magnitude();
        if (distance<=EPS_L || distance>run.fracture_sweep_range) continue;
        dir.div(distance);
        Fvector horizontal=dir;horizontal.y=0.f;horizontal.normalize_safe();
        if (horizontal.dotproduct(aim)<cone) continue;
        collide::rq_result ray;
        // Static obstacles block the swing. A nearer body must not shield
        // a distinct valid target in the same sector.
        if (run.level->ObjectSpace.RayPick(origin,dir,distance,collide::rqtStatic,ray,&monster)) continue;
        hits.push_back({entity,dir,distance,center});
    }
    std::sort(hits.begin(),hits.end(),[](const auto& a,const auto& b)
        {return a.distance==b.distance?a.entity->ID()<b.entity->ID():a.distance<b.distance;});
    unsigned remaining=run.fracture_sweep_targets;
    for (const auto& contact:hits)
    {
        if (!remaining) break;
        auto& entity=*contact.entity;
        if (!entity.g_Alive() || entity.getDestroy()) continue;
        --remaining; // each selected entity can be hit just once
        const float power=::Random.randF(run.fracture_sweep_min,run.fracture_sweep_max);
        Fvector direction=contact.direction;
        const float health_before=entity.GetfHealth();
        SHit hit(power,power,direction,&monster,BI_NONE,Fvector().set(0.f,0.f,0.f),0.f,ALife::eHitTypeWound,0.f,false);
        entity.Hit(&hit);
        if (!(entity.GetfHealth()<health_before)) continue;
        ++run.fracture_last_sweep_hits;
        const auto kind=entity.g_Alive()?HitmarkKind::Normal:HitmarkKind::Kill;
        if ((kind!=HitmarkKind::Kill || entity.killer_id()==monster.ID()) && kind>run.hitmark.kind)
            run.hitmark={kind,contact.impact};
    }
    if (run.fracture_last_sweep_hits)
    {
        run.melee_sound.destroy();run.melee_sound.create("gw_evolution\\melee_impact",st_Effect,sg_SourceType);
        run.melee_sound.play(&monster,sm_2D);
    }
}
void giant_seismic_impact(CCustomMonster& monster)
{
    auto* giant=smart_cast<CPseudoGigant*>(&monster);
    auto* control=movement(monster);
    if (!giant || !control || !control->CharacterExist() || !grounded(monster,*control)) return;
    Fvector origin=monster.Position();origin.y+=.25f;
    configured_sound(monster,"sound_threaten_hit");
    if (pSettings->line_exist(monster.cNameSect(),"HugeKick_Particles"))
        giant->PlayParticles(pSettings->r_string(monster.cNameSect(),"HugeKick_Particles"),origin,monster.Direction());
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby,origin,run.giant_seismic_range+1.f,&monster);
    struct WaveTarget { CEntityAlive* target; float distance; Fvector direction; };
    xr_vector<WaveTarget> targets;
    for (auto* object : nearby)
    {
        auto* entity=smart_cast<CEntityAlive*>(object);
        if (!entity || entity==&monster || entity==run.actor || !entity->g_Alive() || entity->getDestroy() ||
            !monster.is_relation_enemy(entity) || entity->cNameSect()=="gw_evolution_rat_companion") continue;
        Fvector to=entity->Position();to.y+=.25f;
        if (_abs(to.y-origin.y)>1.f) continue; // same ground level only
        Fvector direction;direction.sub(to,origin);
        const float distance=std::sqrt(direction.x*direction.x+direction.z*direction.z);
        if (distance>run.giant_seismic_range) continue;
        const float line_distance=direction.magnitude();
        if (line_distance>EPS_L)
        {
            direction.div(line_distance);
            collide::rq_result hit;
            if (run.level->ObjectSpace.RayPick(origin,direction,line_distance,collide::rqtStatic,hit,&monster)) continue;
        }
        else direction.setHP(-run.yaw,0.f);
        targets.push_back({entity,distance,direction});
    }
    std::sort(targets.begin(),targets.end(),[](const auto& a,const auto& b){return a.distance<b.distance;});
    const float center=::Random.randF(run.giant_base_bite_min,run.giant_base_bite_max)*run.giant_seismic_factor;
    for (auto& t : targets)
    {
        auto& entity=*t.target;
        if (!entity.g_Alive() || entity.getDestroy()) continue;
        const float damage=center*(1.f-.7f*std::clamp(t.distance/run.giant_seismic_range,0.f,1.f));
        float impulse=0.f;
        if (giant_stagger_eligible(monster,entity))
            if (auto* phy=entity.character_physics_support()) impulse=phy->movement()->GetMass()*damage*8.f;
        SHit hit(damage,damage,t.direction,&monster,BI_NONE,Fvector().set(0.f,0.f,0.f),impulse,ALife::eHitTypeStrike,0.f,false);
        const float before_hp=entity.GetfHealth();
        entity.Hit(&hit);
        if (entity.GetfHealth()<before_hp)
        {
            apply_giant_stagger(monster,entity,run.giant_wave_stagger_ms,false);
            const auto kind=entity.g_Alive()?HitmarkKind::Normal:HitmarkKind::Kill;
            if (kind>run.hitmark.kind && (kind!=HitmarkKind::Kill || entity.killer_id()==monster.ID()))
                run.hitmark={kind,entity.Position()};
        }
    }
}
void fire_owned_polter(CPoltergeist& source,CPhysicsShellHolder& holder,const Fvector& target,float range,bool enhanced)
{
    const auto identity=&source;const auto prop_identity=&holder;
    const auto epoch=polter_epoch.load(std::memory_order_acquire);
    const auto fire=[identity,prop_identity,epoch,target,range,enhanced](IGameObject& object)
    {
        auto* prop=smart_cast<CPhysicsShellHolder*>(&object);
        auto* polter=smart_cast<CPoltergeist*>(resolve());
        if (!prop || prop!=prop_identity || !polter || polter!=identity || !polter->g_Alive() ||
            epoch!=polter_epoch.load(std::memory_order_acquire) || !prop->PPhysicsShell() ||
            !prop->PPhysicsShell()->isActive() || prop->H_Parent() || !polter->is_active_object(prop))
        {run.polter_enhanced=false;polter_preparing.store(false,std::memory_order_release);return;}
        if (!polter_preparing.load(std::memory_order_acquire) || polter_interrupt_requested.exchange(false,std::memory_order_acq_rel))
        {
            if (polter->is_active_object(prop)) polter->CTelekinesis::deactivate(prop);
            run.polter_enhanced=run.polter_miss_preparing=false;
            polter_preparing.store(false,std::memory_order_release);
            return;
        }
        if (enhanced)
        {
            Fvector center,dir;prop->Center(center);dir.sub(target,center);const float length=dir.magnitude();
            collide::rq_result obstruction;
            if (length>EPS_L)
            {
                dir.div(length);
                if (run.level->ObjectSpace.RayPick(center,dir,length,collide::rqtStatic,obstruction,prop))
                {polter->CTelekinesis::deactivate(prop);run.polter_enhanced=false;
                    polter_preparing.store(false,std::memory_order_release);return;}
            }
        }
        // Preserve the real stock launch time; refresh the actual hostile
        // centre after physics deferral. No throw through static obstacles.
        Fvector final_target=target;
        if(auto* hostile=polter_current_auto_target(*polter,prop))
        {
            hostile->Center(final_target);
            Fvector position,dir;prop->Center(position);dir.sub(final_target,position);
            const float distance=dir.magnitude();collide::rq_result obstacle;
            if(distance<=EPS_L || distance>range)
            {polter->CTelekinesis::deactivate(prop);run.polter_enhanced=false;polter_preparing.store(false,std::memory_order_release);return;}
            dir.div(distance);
            if(run.level->ObjectSpace.RayPick(position,dir,distance,collide::rqtStatic,obstacle,prop))
            {polter->CTelekinesis::deactivate(prop);run.polter_enhanced=false;polter_preparing.store(false,std::memory_order_release);return;}
        }
        else {polter->CTelekinesis::deactivate(prop);run.polter_enhanced=false;polter_preparing.store(false,std::memory_order_release);return;}
        if (auto* physics=smart_cast<CPhysicObject*>(prop);physics && !physics->get_collision_hit_callback())
        {
            const auto until=Device.dwTimeGlobal+3250;
            auto trace=std::make_shared<PolterThrown>(physics->ID(),physics,epoch,until,run.polter_miss_factor<1.f);
            {
                std::lock_guard lock(polter_throw_mutex);polter_throws.push_back(trace);
            }
            auto* control=movement(*polter);
            const float mass=control?control->GetMass():0.f;
            auto* callback=xr_new<PolterOwnedHit>(polter,epoch,until,1.f+run.polter_collision_bonus,
                run.polter_balance_ms,mass,trace);
            physics->set_collision_hit_callback(callback);
            polter_callbacks.push_back({physics->ID(),physics,callback,until});
        }
        polter->CTelekinesis::fire_t(prop,final_target,.75f);
        ++run.polter_auto_fires;
        run.polter_actual_range=range;
        if (enhanced) run.polter_throw_event=true;
        run.polter_enhanced=false;run.combat_at=Device.dwTimeGlobal;polter_loud();
        polter_preparing.store(false,std::memory_order_release);
    };
    if (ph_step_defer::DeferForObject(ph_step_defer::Kind::Object,holder.ID(),fire)) return;
    fire(holder);
}
void apply_ability(CCustomMonster& monster)
{
    if (monster.cNameSect()=="fracture_normal")
    {
        if (run.fracture_sweeping) apply_fracture_sweep(monster);
        return;
    }
    if (run.giant_seismic_active)
    {
        run.giant_seismic_active=false;
        giant_seismic_impact(monster);
        return;
    }
    const auto ability = run.profile.ability;
    if (ability == Ability::Telekinesis || ability == Ability::Shield)
    {
        if (run.held_object != u16(-1))
        {
            auto* holder = smart_cast<CPhysicsShellHolder*>(run.level->Objects.net_Find(run.held_object));
            run.held_object = u16(-1);
            Fvector aim, target;
            aim.setHP(-run.yaw, run.pitch);
            monster.Center(target);
            const bool enhanced=monster.cNameSect()=="m_poltergeist_normal_tele" && run.polter_enhanced;
            const float range=run.profile.range+(enhanced?std::min(5.f,run.profile.range*run.polter_throw_bonus):0.f);
            target.mad(aim, range);
            if (monster.cNameSect()=="m_poltergeist_normal_tele")
            {
                auto* hostile=polter_current_auto_target(monster,holder);
                if(!hostile)
                {
                    if(auto* polter=smart_cast<CPoltergeist*>(&monster);polter && holder && polter->is_active_object(holder))
                        polter->CTelekinesis::deactivate(holder);
                    run.polter_enhanced=false;polter_preparing.store(false,std::memory_order_release);
                    run.polter_auto_target=u16(-1);run.polter_auto_identity=nullptr;return;
                }
                hostile->Center(target);
            }
            if (holder)
            {
                if (auto* poltergeist = smart_cast<CPoltergeist*>(&monster))
                    fire_owned_polter(*poltergeist,*holder,target,range,enhanced);
                else if (auto* burer = smart_cast<CBurer*>(&monster))
                    burer->CTelekinesis::fire_t(holder, target, .65f);
            }
            else if (monster.cNameSect()=="m_poltergeist_normal_tele")
            {
                run.polter_enhanced=false;polter_preparing.store(false,std::memory_order_release);
            }
            return;
        }
        Fvector aim;
        aim.setHP(-run.yaw, run.pitch);
        if(monster.cNameSect()=="m_poltergeist_normal_tele")
        {
            auto* hostile=polter_current_auto_target(monster);
            if(!hostile)
            {
                run.polter_enhanced=run.polter_miss_preparing=false;
                polter_preparing.store(false,std::memory_order_release);
                run.polter_auto_target=u16(-1);run.polter_auto_identity=nullptr;return;
            }
            Fvector source,destination;monster.Center(source);hostile->Center(destination);
            aim.sub(destination,source);aim.normalize_safe();
        }
        if (auto* burer = smart_cast<CBurer*>(&monster))
        {
            Fvector origin;
            burer->Center(origin);
            burer->PlayParticles(burer->particle_gravi_wave, origin, aim);
        }
        strike(monster, aim, run.profile.range, run.profile.power,
            ability == Ability::Shield ? ALife::eHitTypeStrike : ALife::eHitTypeTelepatic, .76f, false);
        telekinesis(monster);
        return;
    }
    auto type = ALife::eHitTypeWound;
    if (ability == Ability::Psi || ability == Ability::PhantomPsi)
        type = ALife::eHitTypeTelepatic;
    else if (ability == Ability::Stomp)
    {
        type = ALife::eHitTypeStrike;
        if (auto* giant = smart_cast<CPseudoGigant*>(&monster))
            giant->stomp_effects();
    }
    const bool wave = ability == Ability::Stomp;
    const bool dash = ability == Ability::Pounce || ability == Ability::Charge;
    const bool aimed = ability == Ability::Psi || ability == Ability::PhantomPsi;
    Fvector aim;
    aim.setHP(dash ? -run.dash_yaw : -run.yaw, aimed ? run.pitch : 0.f);
    Fvector directed_origin{};
    const float range=run.profile.range*(ability==Ability::Psi?run.controller_wave_range:1.f);
    if (ability == Ability::Psi)
    {
        directed_origin=controller_wave_origin(monster);
        // Actual rendered camera aim in either view. Resolve parallax by
        // aiming from the physical head toward the crosshair ray endpoint.
        if(run.actor)
        {
            const Fvector camera=run.actor->Cameras().Position();
            Fvector view=run.actor->Cameras().Direction();view.normalize_safe();
            collide::rq_result hit;
            const float reach=range+camera.distance_to(directed_origin);
            Fvector target;target.mad(camera,view,reach);
            if(controller_ray(monster,camera,view,reach,hit))
                target.mad(camera,view,hit.range);
            Fvector directed;directed.sub(target,directed_origin);
            if(directed.square_magnitude()>EPS_S)
            {
                directed.normalize_safe();
                if(directed.dotproduct(view)>.4f) aim=directed;else aim=view;
            }
            else aim=view;
        }
        aim.normalize_safe();
        if (auto* base = smart_cast<CBaseMonster*>(&monster))
            base->PlayParticles(pSettings->r_string(base->cNameSect(), "Control_Hit"), directed_origin, aim);
        start_controller_wave_visual(monster,directed_origin,aim,range);
        configured_sound(monster, "sound_control_hit");
    }
    const float power=run.profile.power*(ability==Ability::Psi?run.controller_wave_damage:1.f);
    auto* target = strike(monster, aim, range, power, type,
        wave ? -1.f : ability == Ability::Sweep ? .05f : ability == Ability::Psi ? .55f : .65f,
        wave || ability == Ability::Sweep || ability == Ability::Psi,nullptr,false,false,u16(-1),
        ability==Ability::Psi?&directed_origin:nullptr);
    if (ability == Ability::PhantomPsi)
        if (auto* dog = smart_cast<CPsyDog*>(&monster))
            dog->SpawnPlayerPhantoms(target && target->g_Alive() ? target : nullptr);
}

void follow_anchor(CActor& actor)
{
    const CCustomMonster* monster = resolve_host();
    if (!monster)
        monster = resolve();
    if (&actor != run.actor || !monster || !monster->g_Alive() ||
        actor.Position().distance_to_sqr(monster->Position()) <= .04f)
        return;

    auto* control = actor.character_physics_support()->movement();
    if (control->CharacterExist())
    {
        // The anchor has no collision. A shape activation here freezes the entire physics world.
        control->SetPosition(monster->Position());
        control->SetVelocity(0.f, 0.f, 0.f);
    }
    actor.Position() = monster->Position();
}
}

bool god_mode()
{
    if(!IsGameTypeSingle() || !psActorFlags.test(AF_GODMODE) ||
        !run.actor || run.actor!=g_actor)return false;
    const auto* body=resolve();
    return body && body->g_Alive();
}
bool god_target(const CEntity* target)
{
    if(!target || (target!=run.identity && target!=run.host) || !target->g_Alive()) return false;
    if(!god_mode()) return false;
    // Keep parked mutant protected; only the actively possessed human body
    // is protected, never during the intentional return/wound/kill sequence.
    if(target==run.identity) return target==resolve();
    return target==resolve_host() && !run.god_host_exit && !controller_transition_impl();
}
bool supported() { return true; }
bool prepared() { return run.preparing; }
bool player_saves_unlocked() { return run.preparing && run.player_saves_unlocked; }
bool set_saves_unlocked(bool allowed)
{
    if (!run.preparing || !run.actor || !resolve()) return false;
    run.player_saves_unlocked=allowed;
    return true;
}
bool can_player_save()
{
    auto* monster=resolve();
    if (auto* dog=smart_cast<CPsyDog*>(monster);dog && dog->get_phantoms_count()>0) return false;
    if (auto* burer=smart_cast<CBurer*>(monster);burer && (run.burer_tele_phase!=BurerTelePhase::None || before(run.burer_release_until) || burer->CTelekinesis::get_objects_total_count()>0)) return false;
    return player_saves_unlocked() && monster && monster->g_Alive() && travel==Travel::None && !run.blocked && !run.host &&
        !before(run.feed_end) && !before(run.attack_end) && !before(run.cloak_end) && !before(run.shield_end) &&
        !run.ability_impact && run.held_object==u16(-1) && !run.selecting_host && !before(run.controller_transition_until);
}
bool ready() { return !Device.dwPrecacheFrame && !load_screen_renderer.IsActive(); }

bool can_change_level()
{
    auto* monster = resolve();
    return travel == Travel::None && monster && monster->g_Alive() && !run.host && !run.blocked && !before(run.feed_end);
}

bool start_level_change()
{
    if (!can_change_level())
        return false;
    travel = Travel::Departing;
    return true;
}

void cancel_level_change()
{
    if (travel == Travel::Departing) travel = Travel::None;
}

bool level_changing() { return travel != Travel::None; }

bool resume_level_change(const char* save_name)
{
    if (xr_strcmp(save_name, travel_save_name) != 0)
    {
        if (level_changing())
            end();
        return false;
    }
    if (travel != Travel::Departing)
        return false;
    travel = Travel::Arriving;
    return true;
}

bool prepare()
{
    if (run.identity)
        return false;
    run.preparing = true;
    return true;
}

bool can_place(CScriptGameObject* object)
{
    auto* monster = as_monster(object);
    if (!g_pGameLevel || !IsGameTypeSingle() || !monster || !monster->Local() || !monster->g_Alive() ||
        monster->getDestroy() || !monster->Visual() || !_valid(monster->Position()))
        return false;
    if (auto* poltergeist = smart_cast<CPoltergeist*>(monster))
        poltergeist->PreparePlayerBody();
    const auto* control = movement(*monster);
    if (!control || !control->CharacterExist())
        return false;
    Fvector origin = monster->Position();
    origin.y += .45f;
    collide::rq_result ground;
    return Level().ObjectSpace.RayPick(origin, Fvector().set(0.f, -1.f, 0.f), 2.25f,
        collide::rqtStatic, ground, monster);
}

bool begin(CScriptGameObject* object)
{
    if (!run.preparing || run.identity || !g_actor || !g_actor->g_Alive() || !ready() || !can_place(object))
        return false;
    run.level = &Level();
    run.actor = g_actor;
    run.actor_visible = g_actor->getVisible();
    run.actor_enabled = g_actor->getEnabled();
    run.actor_visible_for_ai = (g_actor->spatial.type & STYPE_VISIBLEFORAI) != 0;
    run.yaw = -g_actor->Direction().getH();
    g_actor->StopAnyMove();
    g_actor->setVisible(false);
    g_actor->setEnabled(false);
    g_actor->spatial.type.fetch_and(~STYPE_VISIBLEFORAI, std::memory_order_relaxed);
    g_actor->character_physics_support()->movement()->CollisionEnable(FALSE);
    if (auto* ui = CurrentGameUI())
    {
        run.indicators_shown = ui->GameIndicatorsShown();
        run.crosshair_shown = ui->CrosshairShown();
        ui->ShowGameIndicators(false);
        ui->ShowCrosshair(false);
    }
    select(*as_monster(object));
    travel = Travel::None;
    return true;
}

bool transfer(CScriptGameObject* object)
{
    auto* previous = resolve();
    auto* next = as_monster(object);
    if (!previous || !previous->g_Alive() || next == previous || !can_place(object))
        return false;
    clear_abilities(*previous);
    run.ability_impact = run.ability_ready = run.dash_end = run.shield_end = 0;
    run.dash_jump = false;
    select(*next);
    return true;
}

void end()
{
    if (g_pGameLevel && run.level == g_pGameLevel) release_charge_down();
    stop_controller_wave_visual();
    leave_host();
    stop_controller_cinematic_sounds();run.controller_transition_until=0;
    if (auto* monster = resolve())
        clear_abilities(*monster);
    if (g_pGameLevel && run.level == g_pGameLevel && run.actor && g_actor == run.actor && !g_actor->getDestroy())
    {
        g_actor->setVisible(run.actor_visible);
        g_actor->setEnabled(run.actor_enabled);
        if (run.actor_visible_for_ai)
            g_actor->spatial.type |= STYPE_VISIBLEFORAI;
        g_actor->character_physics_support()->movement()->CollisionEnable(TRUE);
        if (auto* ui = CurrentGameUI())
        {
            ui->ShowGameIndicators(run.indicators_shown);
            ui->ShowCrosshair(run.crosshair_shown);
        }
    }
    {
        grip_until.store(0,std::memory_order_relaxed);
        std::unique_lock lock(grip_mutex);grip_targets.clear();
    }
    release_zombie_grip();
    reset_fracture();
    clear_snork_runtime();
    psy_pack_ready=0;clear_psy_perks();clear_psi_incoming();
    clear_controller_stupor();
    controller_source.store(nullptr,std::memory_order_release);
    controller_source_community.store(-1,std::memory_order_release);
    controller_weapon.store(u16(-1),std::memory_order_release);
    clear_controller_effects(true);
    clear_polter_runtime();
    {
        std::unique_lock lock(burer_slow_mutex); burer_slow_targets.clear();
    }
    run = Possession{};
    travel = Travel::None;
}

CScriptGameObject* body()
{
    if (auto* monster = resolve())
        return monster->lua_game_object();
    return nullptr;
}

void busy(bool value)
{
    run.blocked = value;
    clear_input();
    run.feed_end = 0;
    if (value)
    {
        if (run.snork_leaping) {run.snork_leaping=false;run.snork_blocked=true;}
        snork_visibility.store(1.f,std::memory_order_relaxed);
        run.fracture_sweeping=false;fracture_quiet.store(false,std::memory_order_release);
        stop_boar_charge(4);
        cancel_chimera_jump();
        run.attack_start = run.attack_end = 0;
        run.ability_impact = run.dash_end = 0;
        run.giant_seismic_active=false;
        run.dash_jump = run.dash_striking = false;
        if (auto* monster = resolve())
        {
            stop_cloak(*monster);
            if (auto* burer = smart_cast<CBurer*>(monster))
            {
                burer_cancel_tele(*burer);
                burer->DeactivateShield();
                burer->CTelekinesis::deactivate();
            }
            if (auto* poltergeist = smart_cast<CPoltergeist*>(monster))
            {
                stop_polter_lightning(*poltergeist);
                poltergeist->CTelekinesis::deactivate();
            }
        }
        run.shield_end = 0;
        run.polter_enhanced=run.polter_miss_preparing=false;
        polter_preparing.store(false,std::memory_order_release);
        polter_interrupt_requested.store(false,std::memory_order_release);
        run.held_object = u16(-1);
        run.burer_tele_phase=BurerTelePhase::None;run.burer_pending_object=u16(-1);run.burer_object_identity=nullptr;
        run.burer_held_kept=false;run.burer_grab_at=run.burer_hold_until=run.burer_recovery_until=run.burer_shield_continue_at=0;
    }
}

void feed(float seconds)
{
    if (auto* monster=resolve())
    {
        if (run.snork_leaping) {run.snork_leaping=false;run.snork_blocked=true;}
        snork_visibility.store(1.f,std::memory_order_relaxed);
        run.fracture_sweeping=false;fracture_quiet.store(false,std::memory_order_release);
        if (monster->cNameSect()=="m_poltergeist_normal_tele")
        {
            if (auto* polter=smart_cast<CPoltergeist*>(monster))
            {
                stop_polter_lightning(*polter);
                polter->CTelekinesis::deactivate();
            }
            run.held_object=u16(-1);run.polter_enhanced=run.polter_miss_preparing=false;
            polter_preparing.store(false,std::memory_order_release);
            polter_interrupt_requested.store(false,std::memory_order_release);
        }
        stop_boar_charge(4);
        cancel_chimera_jump();
        run.attack_start = run.attack_end = run.ability_impact = run.dash_end = 0;
        run.dash_jump = false;
        if(auto* monster=resolve())stop_cloak(*monster);
        run.feed_end = Device.dwTimeGlobal + static_cast<u32>(std::clamp(seconds, 0.f, 30.f) * 1000.f);
    }
}

int ability_cooldown()
{
    if (auto* monster=resolve();monster && monster->cNameSect()=="bloodsucker_normal") return -1;
    if(auto* monster=resolve();monster&&monster->cNameSect()=="chimera_normal")return -1;
    if (!resolve() || run.profile.ability == Ability::None)
        return -1;
    if(run.profile.ability==Ability::PhantomPsi) return psy_dog_pack_remaining();
    if(run.profile.ability==Ability::Telekinesis) return cooldown_pending(run.polter_lightning_ready)?
        static_cast<int>(run.polter_lightning_ready-Device.dwTimeGlobal):0;
    return cooldown_pending(run.ability_ready) ? static_cast<int>(run.ability_ready - Device.dwTimeGlobal) : 0;
}

bool restore_ability_cooldown(int remaining)
{
    auto* monster=resolve();
    if (!monster || !monster->g_Alive() || run.profile.ability==Ability::None) return false;
    const u32 value=u32(std::clamp(remaining,0,120000));
    if(run.profile.ability==Ability::Telekinesis)
        run.polter_lightning_ready=cooldown_deadline(value?Device.dwTimeGlobal+value:0);
    else run.ability_ready=cooldown_deadline(value?Device.dwTimeGlobal+value:0);
    return true;
}

void awaken(bool value)
{
    run.awakening_start = value && resolve() ? Device.dwTimeGlobal : 0;
}

bool owns_attack(CScriptGameObject* object)
{
    const auto* body = resolve();
    if (body && body->g_Alive() && resolve_host() && object && &object->object() == run.actor)
        return true;
    const auto* source = as_monster(object);
    if (!body || !source)
        return false;
    if (body == source)
        return true;
    const auto* phantom = smart_cast<const CPsyDogPhantom*>(source);
    return phantom && phantom->BelongsTo(*body);
}

const char* action()
{
    const auto value = run.queued_action;
    run.queued_action = nullptr;
    return value;
}

Hitmark take_hitmark()
{
    const auto value = run.hitmark;
    run.hitmark = {};
    return value;
}

bool take_attack_sound()
{
    const bool value = run.attack_sound;
    run.attack_sound = false;
    return value;
}

bool anchor(const CActor& actor) { return run.actor == &actor || command_mode::anchor(actor); }
bool mutant_psi_view_immune()
{
    const auto* monster = resolve();
    const auto* host = resolve_host();
    return run.actor && run.actor == g_actor && monster && monster->g_Alive() &&
        !(host && host->g_Alive() && !controller_transition_impl());
}

bool monster_psi_target_immune(const CEntityAlive* target)
{
    if (!target || !run.actor || run.actor != g_actor)
        return false;
    const auto* mutant = resolve();
    if (!mutant || !mutant->g_Alive())
        return false;
    // The parked mutant body remains immune even while its consciousness is in a human.
    return target == mutant || (target == run.actor && mutant_psi_view_immune());
}

bool ignore_monster_psi_hit(const CEntityAlive& target, const SHit& hit)
{
    return hit.hit_type == ALife::eHitTypeTelepatic && monster_psi_target_immune(&target) &&
        hit.who && smart_cast<const CBaseMonster*>(hit.who);
}

bool human_host_psi_target(const CEntityAlive* target)
{
    const auto* host = resolve_host();
    return target && host && target == host && host->g_Alive() && run.actor && run.actor == g_actor && !controller_transition_impl();
}
bool possessed(const CCustomMonster& monster) { return run.identity == &monster && run.id == monster.ID(); }
bool controlled_stalker(const CCustomMonster& stalker) { return run.host == &stalker && run.host_id == stalker.ID(); }
bool controller_stupor(const CCustomMonster& target)
{
    return controller_stupor_identity.load(std::memory_order_acquire)==&target &&
        controller_stupor_id.load(std::memory_order_relaxed)==target.ID() &&
        before(controller_stupor_until.load(std::memory_order_relaxed)) &&
        target.g_Alive() && !target.getDestroy() && !target.GetScriptControl();
}
bool controller_stupor_active(CScriptGameObject* object)
{
    auto* target=object?smart_cast<CCustomMonster*>(&object->object()):nullptr;
    return target && controller_stupor(*target);
}
void update_controller_stupor(CCustomMonster& target)
{
    if (!controller_stupor(target)) return;
    auto* host=smart_cast<CAI_Stalker*>(&target);
    auto* control=movement(target);
    if (!host || !control || !control->CharacterExist()) return;
    if (ph_step_defer::DeferForObject(ph_step_defer::Kind::Object,target.ID(),[](IGameObject& owner)
    {
        if (auto* body=smart_cast<CCustomMonster*>(&owner)) update_controller_stupor(*body);
    })) return;
    Fvector velocity;control->GetCharacterVelocity(velocity);
    control->SetVelocity(0.f,velocity.y,0.f); // preserve gravity/vertical motion
    host->m_fCurSpeed=0.f;
    if (auto* weapon=smart_cast<CWeapon*>(host->inventory().ActiveItem()))
        weapon->Action(kWPN_FIRE,CMD_STOP);
    host->CObjectHandler::set_goal(MonsterSpace::eObjectActionIdle);
    Fvector forward=host->Direction(),idle;idle.set(0.f,0.f,0.f);
    host->SelectAnimation(forward,idle,0.f);
}
bool host_hud(const CActor& actor)
{
    auto* source = resolve();
    return !controller_transition() && run.host_first_person && run.actor == &actor && resolve_host() && resolve_host()->g_Alive() && source && source->g_Alive();
}
bool camera_first_person()
{
    auto* source = resolve();
    if (!source || !source->g_Alive())
        return false;
    return resolve_host() ? run.host_first_person && resolve_host()->g_Alive() : run.first_person;
}
bool hide_body(const CCustomMonster& monster)
{
    return xray::perf::TlPass()==xray::perf::pass::Main && !controller_transition() && camera_first_person() && run.host && controlled_stalker(monster);
}

// The original poltergeist walk/run animation can dip its thumbs through
// the supporting floor by 6--14mm (real F12 and CFORM/43 live-joint QA).
// This is not near-plane clipping. Correct only the display clone's actual
// forearm pose, preserving elbow pivot, all segment lengths, source motion,
// physical collisions, camera projection and the alternate lightning model.
void polter_fp_ground_arms(FirstPersonPrototype& entry,CCustomMonster& owner,const Fmatrix& world)
{
    if(owner.cNameSect()!="m_poltergeist_normal_tele" || polter_lightning_active(owner) || !run.level)
        return;
    auto* skeleton=entry.bones;
    if(!skeleton || skeleton->LL_BoneCount()>64)return;
    // Renderer-thread-local static CDB only: no dynamic physics query or
    // shared collider; immutable level triangles, no actor transform change.
    static thread_local CDB::COLLIDER collider;
    auto& space=run.level->ObjectSpace;
    const auto solid=[](const CDB::RESULT& hit)
    {
        return !GMLib.GetMaterialByIdx(static_cast<u16>(hit.material))->Flags.is(SGameMtl::flPassable);
    };
    const auto floor_at=[&](const Fvector& p,float& height)->bool
    {
        Fvector origin=p;origin.y+=.075f;
        collider.ray_query(0,space.GetStaticModel(),origin,Fvector().set(0.f,-1.f,0.f),.145f);
        float closest=.145f;bool found=false;
        for(const auto& hit:*collider.r_get())
        {
            if(!solid(hit) || hit.range<0.f || hit.range>=closest)continue;
            Fvector normal;normal.mknormal(hit.verts[0],hit.verts[1],hit.verts[2]);
            // No walls/sloped obstructions, fake surfaces or passable grass.
            if(!_valid(normal)||normal.y<.80f)continue;
            closest=hit.range;found=true;
        }
        if(found)height=origin.y-closest;
        return found;
    };
    const auto no_new_side_obstacle=[&](const Fvector& from,const Fvector& to)->bool
    {
        Fvector d;d.sub(to,from);const float len=d.magnitude();
        if(len<=.002f)return true;
        d.div(len);
        // Resolve allowable support before the ray, never re-enter this
        // thread-local collider while iterating its results.
        float support=0.f;const bool from_support=d.y>0.f &&
            _abs(from.y-owner.Position().y)<.18f && floor_at(from,support) && from.y<=support+.002f;
        collider.ray_query(0,space.GetStaticModel(),from,d,len);
        for(const auto& hit:*collider.r_get())
        {
            if(!solid(hit)||hit.range<=.001f||hit.range>=len-.001f)continue;
            Fvector n;n.mknormal(hit.verts[0],hit.verts[1],hit.verts[2]);
            // A small correction may lift a fingertip out of its supporting
            // floor. Never move it across a wall or an overhead triangle.
            if(!_valid(n)||n.y<.80f||!from_support||
                _abs(from.y+d.y*hit.range-support)>.007f)return false;
        }
        return true;
    };
    Fvector local_up;local_up.set(world.i.y,world.j.y,world.k.y);local_up.normalize_safe();
    if(!_valid(local_up)||local_up.square_magnitude()<.9f)return;
    constexpr pcstr arm_names[2][17]={
        {"bip01_l_forearm","bip01_l_hand","bip01_l_finger0","bip01_l_finger01","bip01_l_finger02",
         "bip01_l_finger1","bip01_l_finger11","bip01_l_finger12","bip01_l_finger2","bip01_l_finger21","bip01_l_finger22",
         "bip01_l_finger3","bip01_l_finger31","bip01_l_finger32","bip01_l_finger4","bip01_l_finger41","bip01_l_finger42"},
        {"bip01_r_forearm","bip01_r_hand","bip01_r_finger0","bip01_r_finger01","bip01_r_finger02",
         "bip01_r_finger1","bip01_r_finger11","bip01_r_finger12","bip01_r_finger2","bip01_r_finger21","bip01_r_finger22",
         "bip01_r_finger3","bip01_r_finger31","bip01_r_finger32","bip01_r_finger4","bip01_r_finger41","bip01_r_finger42"}};
    for(const auto& names:arm_names)
    {
        // Cheap early reject: only the observed terminal thumb close to the
        // real physical base, not high attack gestures or ordinary raised paws.
        const u16 tip=skeleton->LL_BoneID(names[4]);
        if(tip>=skeleton->LL_BoneCount())continue;
        Fvector tip_world;world.transform_tiny(tip_world,entry.pose[tip].c);
        if(!_valid(tip_world)||_abs(tip_world.y-owner.Position().y)>.18f)continue;
        float floor=0.f;if(!floor_at(tip_world,floor))continue;
        const float gap=tip_world.y-floor;
        // Tiny local correction only where the actual thumb approaches or
        // penetrates supporting opaque floor. No repositioning for deep clipping.
        if(gap<-.030f||gap>=.018f)continue;
        const float lift=std::clamp(.018f-gap,0.f,.030f);
        if(lift<.001f)continue;
        std::array<u16,17> ids{};bool valid=true;
        for(unsigned j=0;j<ids.size();++j)
        {
            ids[j]=skeleton->LL_BoneID(names[j]);
            if(ids[j]>=skeleton->LL_BoneCount()){valid=false;break;}
        }
        if(!valid)continue;
        const Fvector pivot=entry.pose[ids[0]].c;
        Fvector radial;radial.sub(entry.pose[tip].c,pivot);
        Fvector axis;axis.crossproduct(radial,local_up);
        const float horizontal=axis.magnitude();
        if(!_valid(axis)||horizontal<.09f)continue;
        axis.div(horizontal);
        float max_radius=0.f;
        for(auto id:ids)max_radius=std::max(max_radius,entry.pose[id].c.distance_to(pivot));
        if(max_radius<.12f||max_radius>1.3f)continue;
        // In the measured pose a 2.8 degree elbow rotation gives ~24mm
        // thumb lift. Never translate joints or exceed 4cm at any bone.
        const float angle=std::min({lift/horizontal,.09f,.040f/max_radius});
        if(!std::isfinite(angle)||angle<.001f)continue;
        const float c=std::cos(angle),s=std::sin(angle);
        const auto rotate=[&](const Fvector& v)
        {
            Fvector cross;cross.crossproduct(axis,v);
            Fvector out;out.mul(v,c);out.mad(cross,s);out.mad(axis,axis.dotproduct(v)*(1.f-c));
            return out;
        };
        const auto new_position=[&](u16 id)
        {
            Fvector relative;relative.sub(entry.pose[id].c,pivot);
            Fvector p=rotate(relative);p.add(pivot);return p;
        };
        // Exact corrected terminal floor is still checked; if a narrow
        // ledge/other obstacle would worsen depth, leave source pose intact.
        Fvector new_tip;world.transform_tiny(new_tip,new_position(tip));
        float new_floor=0.f;
        if(!_valid(new_tip)||!floor_at(new_tip,new_floor)||new_tip.y-new_floor<.004f||
            new_tip.y-new_floor<gap+.004f||!no_new_side_obstacle(tip_world,new_tip))continue;
        // Validate the wrist and all five distal finger joints before
        // committing the whole rigid forearm subtree correction. Only this
        // contact case issues extra short local rays.
        constexpr unsigned endpoints[]={1,7,10,13,16};
        for(auto index:endpoints)
        {
            Fvector a,b;world.transform_tiny(a,entry.pose[ids[index]].c);world.transform_tiny(b,new_position(ids[index]));
            if(!_valid(a)||!_valid(b)||!no_new_side_obstacle(a,b)){valid=false;break;}
        }
        if(!valid)continue;
        // Preserve the wrist/forearm segment geometry by rotating every bone
        // matrix rigidly around the *actual* elbow. No source or physics edit.
        for(auto id:ids)
        {
            auto& m=entry.pose[id];m.c=new_position(id);
            m.i=rotate(m.i);m.j=rotate(m.j);m.k=rotate(m.k);
        }
    }
}

// True means the standard main-pass visual is suppressed, even if an asset is
// missing in the prototype. Shadow/SVP use the original visual and body.
bool render_first_person_body(CGameObject& owner,u32 context_id,IRenderable* root)
{
    if (xray::perf::TlPass()!=xray::perf::pass::Main || !run.first_person ||
        run.host || run.identity!=&owner || run.id!=owner.ID() ||
        controller_transition())
        return false;
    auto* monster=smart_cast<CCustomMonster*>(&owner);
    if (!monster || !monster->g_Alive()) return false;
    auto* entry=first_person_model(owner);
    if (!entry || !entry->visual || !entry->bones) return true;
    auto* source=smart_cast<IKinematics*>(owner.Visual());
    if (!source || source->LL_BoneCount()!=entry->bones->LL_BoneCount()) return true;
    const u16 count=source->LL_BoneCount();
    source->CalculateBones(TRUE);
    Fmatrix world=owner.XFORM();
    const void* token{};
    if (!source->LockBones(token)) return true;
    bool valid=source->BonesPrepass_Done();
    for (u16 i=0;valid && i<count;++i)
    {
        valid=xr_strcmp(source->LL_BoneName_dbg(i),entry->bones->LL_BoneName_dbg(i))==0;
        if (valid)
        {
            entry->pose[i].set(source->LL_GetTransform(i));
            valid=_valid(entry->pose[i]);
        }
    }
    source->UnlockBones(token);
    if (!valid) return true;
    polter_fp_ground_arms(*entry,*monster,world);
    entry->bones->CalculateBones_Invalidate();
    entry->bones->CalculateBones(TRUE);
    // Actual world depth/lighting and source transform; no overlay or fake hands.
    GEnv.Render->add_Visual(context_id,root,entry->visual,world);
    entry->visual->getVisData().hom_frame=Device.dwFrame;
    return true;
}

void clear_first_person_models()
{
    first_person_generation.fetch_add(1,std::memory_order_acq_rel);
    for (auto& entry:first_person_models)
    {
        if (entry.visual) GEnv.Render->model_Delete(entry.visual,true);
        entry.visual=nullptr;
        entry.bones=nullptr;
        entry.attempted=false;
    }
}

CEntityAlive* weapon_body(const CActor& actor)
{
    auto* source = resolve();
    auto* host = resolve_host();
    return run.actor == &actor && source && source->g_Alive() && host && host->g_Alive() ? host : nullptr;
}
int host_remaining()
{
    return resolve_host() && before(run.host_until) ? std::min(30000,int(run.host_until - Device.dwTimeGlobal)) : 0;
}
int controller_transition() {return controller_transition_impl();}
CScriptGameObject* selected_host()
{
    auto* source = resolve();
    if (!source || !source->g_Alive() || run.blocked || dialog_shown() || run.host ||
        !run.selecting_host || Device.dwTimeGlobal - run.selection_started < 300)
        return nullptr;
    if (run.controller_rank<=0) return nullptr;
    auto* host=controller_selected(*source,false,false);
    return host?host->lua_game_object():nullptr;
}
bool configure_controller_core(float wave_damage,float host_accuracy,float hold_range,float wave_range,float wave_cooldown,
    int disorient_ms,float turn_factor,int turn_ms,float slow_time,float host_power)
{
    auto* o=resolve();
    if (!o || !o->g_Alive() || !run.stats_configured || o->cNameSect()!="m_controller_normal") return false;
    run.controller_wave_damage=std::clamp(wave_damage,1.f,1.18f);
    run.controller_host_accuracy=std::clamp(host_accuracy,.7f,1.f);
    run.controller_hold_range=std::clamp(hold_range,1.f,1.22f);
    run.controller_wave_range=std::clamp(wave_range,1.f,1.18f);
    run.controller_wave_cooldown=std::clamp(wave_cooldown,.85f,1.f);
    run.controller_disorient_ms=u32(std::clamp(disorient_ms,0,3000));
    run.controller_turn=std::clamp(turn_factor,.8f,1.f);
    run.controller_turn_ms=u32(std::clamp(turn_ms,0,2500));
    run.controller_slow_time=std::clamp(slow_time,.7f,1.f);
    run.controller_host_power=std::clamp(host_power,.75f,1.f);
    return true;
}
bool configure_controller_mode(int rank,int mode,int feedback,int threat_ms,int filter,float return_factor)
{
    auto* o=resolve();
    if (!o || !o->g_Alive() || !run.stats_configured || o->cNameSect()!="m_controller_normal" || run.host) return false;
    run.controller_rank=std::clamp(rank,0,2);
    run.controller_mode=(run.controller_rank==2 && mode==2)?2:1;
    run.controller_feedback=std::clamp(feedback,0,3);
    run.controller_threat_ms=u32(std::clamp(threat_ms,0,4000));
    run.controller_filter=std::clamp(filter,0,2);
    run.controller_return_factor=std::clamp(return_factor,.7f,1.f);
    return true;
}
float controller_turn_factor(const CEntityAlive& e)
{
    if (!controller_effects_count.load(std::memory_order_acquire)) return 1.f;
    std::shared_lock lock(controller_mutex);
    for (const auto& x:controller_effects)
        if (x.id==e.ID() && x.identity==&e && before(x.turn_until)) return x.turn_factor;
    return 1.f;
}
float controller_weapon_dispersion(const CWeapon& w)
{
    if (controller_weapon.load(std::memory_order_acquire)==w.ID() && w.H_Parent()==g_actor)
        return controller_weapon_factor.load(std::memory_order_relaxed);
    if (!controller_effects_count.load(std::memory_order_acquire)) return 1.f;
    auto* e=smart_cast<const CEntityAlive*>(w.H_Parent());
    if (!e) return 1.f;
    std::shared_lock lock(controller_mutex);
    for (const auto& x:controller_effects)
        if (x.id==e->ID() && x.identity==e && before(x.accuracy_until)) return 1.2f;
    return 1.f;
}
int controller_relation(const CEntityAlive& a,const CEntityAlive& b)
{
    const CEntityAlive* source=controller_source.load(std::memory_order_acquire);
    if (!source || &a==&b || !controller_allies_count.load(std::memory_order_acquire)) return 0;
    std::shared_lock lock(controller_mutex);
    if (controller_allies.empty()) return 0;
    const auto ally=[&](const auto& o){return std::any_of(controller_allies.begin(),controller_allies.end(),[&](const auto& x)
        { return x.id==o.ID() && x.identity==&o; });};
    const bool aa=ally(a),bb=ally(b);
    if (aa && (&b==source || bb)) return 1;
    if (bb && &a==source) return 1;
    const int c=controller_source_community.load(std::memory_order_relaxed);
    if (c<0) return 0;
    if (aa && b.monster_community && b.monster_community->index()>=0)
    {
        const int r=MONSTER_COMMUNITY::relation(c,b.monster_community->index());
        return r==1?1:r<0?-1:0;
    }
    if (bb && a.monster_community && a.monster_community->index()>=0)
    {
        const int r=MONSTER_COMMUNITY::relation(a.monster_community->index(),c);
        return r==1?1:r<0?-1:0;
    }
    return 0;
}
CScriptGameObject* controller_zombie_candidate()
{
    auto* source=resolve();
    if (run.controller_pending_zombie==u16(-1)) return nullptr;
    if (!run.level || !source || !source->g_Alive() || run.controller_rank!=2 || run.controller_mode!=2 ||
        run.blocked || dialog_shown() || !before(run.controller_pending_until) || cooldown_pending(run.controller_capture_ready))
    {
        clear_pending_controller_zombie();return nullptr;
    }
    auto* target=smart_cast<CAI_Stalker*>(run.level->Objects.net_Find(run.controller_pending_zombie));
    if (!target || target!=run.controller_pending_identity || controller_host_status(*source,target)!=1 ||
        !controller_visible_host(*source,*target,controller_retain_cos,false))
    {
        clear_pending_controller_zombie();return nullptr;
    }
    return target->lua_game_object();
}
bool controller_mark_zombie(CScriptGameObject* object,bool restoring)
{
    auto* source=resolve();
    auto* target=object?smart_cast<CAI_Stalker*>(&object->object()):nullptr;
    if (!source || !target || !target->g_Alive() || target->getDestroy()) return false;
    if (!restoring)
    {
        if (controller_zombie_candidate()!=object) return false;
        clear_pending_controller_zombie();
        run.controller_capture_ready=cooldown_deadline(Device.dwTimeGlobal+run.profile.cooldown);
    }
    {
        std::unique_lock lock(controller_mutex);
        controller_allies.erase(std::remove_if(controller_allies.begin(),controller_allies.end(),[&](const auto& x){return x.id==target->ID();}),controller_allies.end());
        controller_allies.push_back({target->ID(),target});
        controller_allies_count.store(unsigned(controller_allies.size()),std::memory_order_release);
    }
    target->memory().enemy().remove_links(source);
    if (!restoring)
    {
        target->Center(run.controller_zombie_focus);
        start_controller_transition(3,650);
        run.controller_transition_zombie_id=target->ID();run.controller_transition_zombie_identity=target;
        publish_controller_stupor(target,run.controller_transition_until);
    }
    return true;
}
void controller_unmark_zombie(CScriptGameObject* object)
{
    auto* e=object?smart_cast<const CEntityAlive*>(&object->object()):nullptr;
    if (!e) return;
    if (run.controller_pending_zombie==e->ID() && run.controller_pending_identity==e)
        clear_pending_controller_zombie();
    std::unique_lock lock(controller_mutex);
    const auto erased=std::remove_if(controller_allies.begin(),controller_allies.end(),[&](const auto& x){return x.id==e->ID() && x.identity==e;});
    if (erased==controller_allies.end()) return;
    controller_allies.erase(erased,controller_allies.end());
    controller_allies_count.store(unsigned(controller_allies.size()),std::memory_order_release);
    run.controller_capture_ready=0;
    if (controller_stupor_identity.load(std::memory_order_acquire)==e) clear_controller_stupor();
    // Lua can reject the community mutation after the native mark succeeded.
    // Cancel only its exact in-flight zombie transition. Existing frame cleanup
    // restores HUD/crosshair on the next frame.
    if (run.controller_transition_kind==3 && run.controller_transition_zombie_id==e->ID() &&
        run.controller_transition_zombie_identity==e)
    {
        stop_controller_cinematic_sounds();run.controller_transition_until=0;
        run.controller_transition_zombie_id=u16(-1);run.controller_transition_zombie_identity=nullptr;
    }
}
int controller_target_status()
{
    auto* source=resolve();
    if (!source || run.controller_rank<=0 || !run.selecting_host || Device.dwTimeGlobal-run.selection_started<300) return 0;
    return controller_host_status(*source,controller_selected(*source,false,false));
}
float controller_feedback_value(int index)
{
    auto* source=resolve();
    if (!source || !run.host || !source->g_Alive()) return -1.f;
    const u32 now=Device.dwTimeGlobal;
    const bool hit=run.controller_source_hit_at && now-run.controller_source_hit_at<5000;
    switch(index)
    {
    case 1:return run.controller_feedback>0 && run.controller_source_hit_at && now-run.controller_source_hit_at<1500?1.f:0.f;
    case 2:return (run.controller_feedback==3 || (run.controller_feedback>=2 && hit))?source->GetfHealth()/std::max(.01f,source->GetMaxHealth()):-1.f;
    case 3:return run.controller_threat_ms && run.controller_source_hit_at && now-run.controller_source_hit_at<run.controller_threat_ms?run.controller_hit_angle:100.f;
    default:return -1.f;
    }
}
float controller_target_factor(CScriptGameObject* object,int kind)
{
    auto* e=object?smart_cast<const CEntityAlive*>(&object->object()):nullptr;
    if (!e) return 1.f;
    if (kind==1) return controller_turn_factor(*e);
    std::shared_lock lock(controller_mutex);
    for (const auto& x:controller_effects)
        if (x.id==e->ID() && x.identity==e && before(x.accuracy_until)) return 1.2f;
    return 1.f;
}
bool driving_stalker_weapon(const CCustomMonster& stalker)
{
    return controlled_stalker(stalker) && run.host_weapon_driven;
}
bool possessed_rat(const CEntityAlive& entity) { return run.rat && run.identity == &entity && run.id == entity.ID(); }

bool configure_stats(float hp, float bite_min, float bite_max, float walk, float sprint,
    float resistance, float attack_rate, float pack_bonus, int stealth_rank)
{
    auto* monster = resolve();
    if (!monster || !monster->g_Alive() || !(hp > 0.f) || !(walk > 0.f) || !(sprint > 0.f))
        return false;
    if (!run.stats_configured)
        run.combat_at = Device.dwTimeGlobal;
    run.bullet_multiplier = run.wound_multiplier = -1.f;
    const float old_max = std::max(.001f, monster->GetMaxHealth());
    const float fraction = std::clamp(monster->GetfHealth() / old_max, 0.f, 1.f);
    const float maximum = std::clamp(hp * .01f, .01f, 1000.f);
    monster->SetMaxHealth(maximum);
    monster->SetfHealth(maximum * fraction);
    run.bite_min = std::clamp(bite_min * .01f, 0.f, 100.f);
    run.bite_max = std::clamp(bite_max * .01f, run.bite_min, 100.f);
    run.walk_speed = std::clamp(walk, .1f, 30.f);
    run.sprint_speed = std::clamp(sprint, .1f, 30.f);
    run.damage_resistance = std::clamp(resistance, 0.f, .95f);
    run.attack_rate = std::clamp(attack_rate, .2f, 4.f);
    run.pack_bonus = std::clamp(pack_bonus * .01f, 0.f, 5.f);
    const int old_stealth = run.stealth_rank;
    run.stealth_rank = run.rat ? std::clamp(stealth_rank, 0, 4) : 0;
    if (run.stealth_rank == 4 && old_stealth < 4)
        run.stealth_last_action = Device.dwTimeGlobal - 5000;
    run.stats_configured = true;
    return true;
}

// Challenge-only type modifiers. A negative multiplier keeps the natural
// creature coefficient untouched; NPCs never enter this path.
bool knocked_stalker(const CAI_Stalker& stalker)
{
    const u32 until=charge_stalker_until.load(std::memory_order_relaxed);
    return until && charge_stalker_id.load(std::memory_order_relaxed)==stalker.ID() && before(until) && stalker.g_Alive();
}
bool knocked_monster(const CCustomMonster& monster)
{
    const u32 until=charge_monster_until.load(std::memory_order_relaxed);
    return until && charge_monster_id.load(std::memory_order_relaxed)==monster.ID() && before(until) && monster.g_Alive();
}
bool configure_boar_perks(float stun_factor,float distance,float multiplier)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="boar_normal")
        return false;
    run.boar_stun_factor=std::clamp(stun_factor,.5f,1.f);
    run.boar_range=std::clamp(distance,0.f,15.f);
    run.boar_damage=std::clamp(multiplier,1.f,1.9f);
    return true;
}
bool start_boar_charge()
{
    auto* monster=resolve();
    if (!monster || !monster->g_Alive() || monster->cNameSect()!="boar_normal" || run.boar_range<=0.f ||
        run.charge_active || run.blocked || dialog_shown() || before(run.stun_until) || before(run.attack_end) || before(run.feed_end))
        return false;
    auto* control=movement(*monster);
    if (!control || !control->CharacterExist() || !grounded(*monster,*control))
        return false;
    const u32 now=Device.dwTimeGlobal;
    run.charge_active=true;run.charge_travel=0.f;run.charge_target=u16(-1);run.charge_stop=0;run.charge_knockdown=false;
    run.charge_previous=monster->Position();run.charge_last_progress=now;
    run.dash_yaw=run.yaw;run.dash_speed=8.8f; // preserve existing boar charge speed despite faster ordinary run
    run.dash_range=std::clamp(monster->Radius()+.72f,1.2f,2.25f);
    run.dash_power=run.bite_min*run.boar_damage;
    run.dash_end=now+u32((run.boar_range/run.dash_speed+1.f)*1000.f);
    run.attack_end=run.dash_end;run.attack_start=run.ability_impact=0;
    run.dash_jump=false;run.dash_striking=true;
    monster->Center(run.dash_previous);
    run.combat_at=now;attack_voice(*monster);
    return true;
}
void stop_dog_howl()
{
    dog_howl_until.store(0,std::memory_order_relaxed);
    std::unique_lock lock(dog_howl_mutex);
    dog_howl_targets.clear();
    dog_howl_speed=dog_howl_radius=0.f;
}
bool start_dog_howl(float speed,float radius,int duration)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="dog_normal" ||
        run.blocked || dialog_shown() || before(run.attack_end) || before(run.feed_end) ||
        speed<=0.f || radius<=0.f || duration<=0)
        return false;
    stop_dog_howl();
    {
        std::unique_lock lock(dog_howl_mutex);
        dog_howl_speed=std::clamp(speed,0.f,.2f);
        dog_howl_radius=std::clamp(radius,0.f,28.f);
        dog_howl_until.store(Device.dwTimeGlobal+u32(std::clamp(duration,0,10000)),std::memory_order_release);
    }
    play_sound(*monster,"monsters\\dog\\bdog_howl_");
    return true;
}
bool dog_howl_ally(CScriptGameObject* object)
{
    auto* source=resolve();
    auto* ally=as_monster(object);
    if (!source || !ally || ally==source || !ally->g_Alive() || ally->getDestroy() ||
        source->cNameSect()!="dog_normal" || !smart_cast<CAI_Dog*>(ally) || source->is_relation_enemy(ally))
        return false;
    std::unique_lock lock(dog_howl_mutex);
    if (!before(dog_howl_until.load(std::memory_order_acquire)) ||
        source->Position().distance_to_sqr(ally->Position())>dog_howl_radius*dog_howl_radius)
        return false;
    if (std::none_of(dog_howl_targets.begin(),dog_howl_targets.end(),[&](const auto& entry)
        {return entry.id==ally->ID() && entry.identity==ally;}))
        dog_howl_targets.push_back({ally->ID(),ally});
    return true;
}
float dog_howl_factor(const CCustomMonster& monster)
{
    if (!before(dog_howl_until.load(std::memory_order_acquire)) || !monster.g_Alive())
        return 1.f;
    if (!smart_cast<const CAI_Dog*>(&monster))
        return 1.f;
    std::shared_lock lock(dog_howl_mutex);
    if (!before(dog_howl_until.load(std::memory_order_relaxed)))
        return 1.f;
    for (const auto& entry : dog_howl_targets)
        if (entry.id==monster.ID() && entry.identity==&monster)
            return 1.f+dog_howl_speed;
    return 1.f;
}
float dog_howl_value(CScriptGameObject* object)
{
    auto* monster=as_monster(object);
    return monster ? dog_howl_factor(*monster) : 1.f;
}
float dog_actual_speed(CScriptGameObject* object)
{
    auto* monster=as_monster(object);
    if (!monster || !monster->g_Alive()) return -1.f;
    auto* ctrl=movement(*monster);
    if (!ctrl || !ctrl->CharacterExist()) return -1.f;
    Fvector speed;ctrl->GetCharacterVelocity(speed);
    return std::sqrt(speed.x*speed.x+speed.z*speed.z);
}
float predator_grip_factor(const CEntityAlive& target)
{
    if (snork_stagger_target.load(std::memory_order_acquire)==&target &&
        snork_stagger_id.load(std::memory_order_relaxed)==target.ID() &&
        before(snork_stagger_until.load(std::memory_order_relaxed)) && target.g_Alive())
        return 0.f; // brief physical movement interruption, no long boar animation or damage

    if (!target.g_Alive()) return 1.f;
    float polter_factor=polter_balance_factor(target);
    {
        std::shared_lock lock(burer_slow_mutex);
        for (const auto& entry : burer_slow_targets)
            if (entry.id==target.ID() && entry.identity==&target && before(entry.until)) polter_factor=std::min(polter_factor,entry.factor);
    }
    if (before(zombie_grip_until.load(std::memory_order_acquire)))
    {
        std::shared_lock lock(grip_mutex);
        if (zombie_grip.id==target.ID() && zombie_grip.identity==&target && before(zombie_grip.until))
            return 0.f;
    }
    if (!before(grip_until.load(std::memory_order_acquire))) return polter_factor;
    std::shared_lock lock(grip_mutex);
    for (const auto& entry : grip_targets)
        if (entry.id==target.ID() && entry.identity==&target && before(entry.until)) return std::min(entry.factor,polter_factor);
    return polter_factor;
}
float predator_grip_value(CScriptGameObject* object)
{
    auto* target=object?smart_cast<CEntityAlive*>(&object->object()):nullptr;
    return target?predator_grip_factor(*target):1.f;
}
bool fracture_recognition(CCustomMonster* observer,const CGameObject* candidate,bool native_visible)
{
    const auto* owner=fracture_owner.load(std::memory_order_acquire);
    if (!owner || candidate!=owner || !observer || observer==owner || !observer->g_Alive() ||
        observer->getDestroy() || !owner->g_Alive()) return native_visible;
    const bool enemy=observer->is_relation_enemy(const_cast<CEntityAlive*>(owner));
    const auto now=Device.dwTimeGlobal;
    if (!smart_cast<CAI_Stalker*>(observer))
    {
        if (enemy && native_visible) fracture_alert();
        return native_visible;
    }
    std::lock_guard lock(fracture_mutex);
    // Recheck identity after entering the lock: transfer may have replaced
    // the source between worker read and lock acquisition.
    if (fracture_owner.load(std::memory_order_acquire)!=owner) return native_visible;
    auto it=std::find_if(fracture_observers.begin(),fracture_observers.end(),[&](const auto& entry)
        {return entry.id==observer->ID() && entry.identity==observer;});
    if (!native_visible)
    {
        if (it!=fracture_observers.end() && !it->known) it->pending=false;
        return false;
    }
    if (it==fracture_observers.end())
    {
        fracture_observers.push_back({observer->ID(),observer,0,false,false});
        it=std::prev(fracture_observers.end());
    }
    const auto delay=fracture_delay.load(std::memory_order_relaxed);
    const bool quiet=fracture_quiet.load(std::memory_order_acquire) &&
        now-fracture_detected_at.load(std::memory_order_relaxed)>=8000;
    if (enemy && !it->known && quiet && delay)
    {
        if (!it->pending)
        {
            it->pending=true;it->since=now;
            fracture_delay_count.fetch_add(1,std::memory_order_relaxed);
        }
        if (now-it->since<delay) return false;
    }
    // A real threshold passed outside the gate or after delay. Known
    // observers are never delayed again for this body, even if they later
    // forget its location. Friendly/neutral observers also learn familiarity.
    it->known=true;it->pending=false;
    if (enemy) fracture_alert();
    return true;
}
bool configure_fracture_perks(float reach,float leverage,float recovery,int recognition_ms,float sweep_angle,
    float sweep_range,int sweep_targets,float sweep_min,float sweep_max)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="fracture_normal") return false;
    run.fracture_reach=std::clamp(reach,3.f,3.75f);
    run.fracture_leverage=std::clamp(leverage,0.f,.2f);
    run.fracture_recovery=std::clamp(recovery,.65f,1.f);
    run.fracture_recognition_ms=u32(std::clamp(recognition_ms,0,1250));
    fracture_delay.store(run.fracture_recognition_ms,std::memory_order_release);
    run.fracture_sweep_angle=std::clamp(sweep_angle,0.f,130.f);
    run.fracture_sweep_range=std::clamp(sweep_range,0.f,4.f);
    run.fracture_sweep_targets=unsigned(std::clamp(sweep_targets,0,3));
    run.fracture_sweep_min=std::clamp(sweep_min*.01f,0.f,.6f);
    run.fracture_sweep_max=std::clamp(sweep_max*.01f,run.fracture_sweep_min,.9f);
    return true;
}
bool start_fracture_sweep()
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="fracture_normal" ||
        !run.fracture_sweep_targets || run.fracture_sweeping || run.blocked || dialog_shown() ||
        before(run.attack_end) || before(run.feed_end) || before(run.stun_until)) return false;
    const u32 now=Device.dwTimeGlobal;
    const u32 duration=special_animation(*monster,eAnimAttack,1,1000);
    run.attack_start=0;run.attack_end=now+duration;run.ability_impact=now+duration*55/100;
    run.fracture_sweeping=true;run.fracture_last_sweep_hits=0;
    run.combat_at=now;fracture_alert();attack_voice(*monster);
    return true;
}
bool fracture_sweep_active(){return run.fracture_sweeping;}
bool configure_zombie_perks(float stack_bonus,float hit_slow_factor,int grip_ms)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="zombie_normal")
        return false;
    run.zombie_stack_bonus=std::clamp(stack_bonus,0.f,.16f);
    run.zombie_slow_factor=std::clamp(hit_slow_factor,.5f,1.f);
    run.zombie_grip_ms=u32(std::clamp(grip_ms,0,2000));
    return true;
}
bool start_zombie_grip()
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="zombie_normal" ||
        !run.zombie_grip_ms || run.blocked || dialog_shown() || before(run.attack_end) ||
        before(run.feed_end) || before(run.stun_until) || before(zombie_grip_until.load(std::memory_order_acquire)))
        return false;
    Fvector origin,aim;monster->Center(origin);aim.setHP(-run.yaw,run.pitch);
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby,origin,1.6f,monster);
    CEntityAlive* chosen=nullptr;
    float best=1.6f;
    for (auto* object:nearby)
    {
        auto* entity=smart_cast<CEntityAlive*>(object);
        if (!entity || entity==run.actor || !entity->g_Alive() || entity->getDestroy() ||
            !monster->is_relation_enemy(entity))
            continue;
        auto* base=smart_cast<CBaseMonster*>(entity);
        if (!smart_cast<CAI_Stalker*>(entity) &&
            (!base || smart_cast<CPseudoGigant*>(entity) || smart_cast<CChimera*>(entity) ||
             smart_cast<CPoltergeist*>(entity) || entity->Radius()>std::max(1.f,monster->Radius()*1.25f)))
            continue;
        Fvector center,dir;entity->Center(center);dir.sub(center,origin);
        const float distance=dir.magnitude();
        if (distance<.01f || distance>best) continue;
        dir.div(distance);
        if (dir.dotproduct(aim)<.45f) continue;
        collide::rq_result ray;
        if (run.level->ObjectSpace.RayPick(origin,dir,distance,collide::rqtBoth,ray,monster) && ray.O!=entity)
            continue;
        chosen=entity;best=distance;
    }
    if (!chosen) return false;
    const u32 until=Device.dwTimeGlobal+run.zombie_grip_ms;
    {
        std::unique_lock lock(grip_mutex);
        zombie_grip={chosen->ID(),chosen,until,0.f};
        run.zombie_grip_id=chosen->ID();
        zombie_grip_until.store(until,std::memory_order_release);
    }
    return true;
}
int zombie_grip_remaining()
{
    const u32 until=zombie_grip_until.load(std::memory_order_acquire);
    return before(until)?int(until-Device.dwTimeGlobal):0;
}
float zombie_slow_value()
{
    auto* monster=resolve();
    if (!monster || monster->cNameSect()!="zombie_normal") return 0.f;
    // The existing actor HitSlowmo decays at one unit per second. Rank scales
    // this curve's amplitude, not its lifetime. No hit or stun values change.
    return std::max(0.f,run.zombie_slow-float(Device.dwTimeGlobal-run.zombie_slow_at)*.001f)*run.zombie_slow_factor;
}
bool configure_pseudodog_perks(float weak,float grip,int milliseconds,float distance,float multiplier)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="pseudodog_normal") return false;
    run.pseudo_weak=std::clamp(weak,0.f,.3f);
    run.pseudo_grip=std::clamp(grip,0.f,.18f);
    run.pseudo_grip_ms=u32(std::clamp(milliseconds,0,3000));
    run.pseudo_range=std::clamp(distance,0.f,9.f);
    run.pseudo_pounce_power=std::clamp(multiplier,1.f,1.5f);
    return true;
}
bool configure_cat_perks(float step_factor,float ambush,float leap_factor)
{
    auto* monster=resolve();
    if(!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="cat_normal_a") return false;
    run.cat_ambush=std::clamp(ambush,0.f,.6f);run.cat_leap_factor=std::clamp(leap_factor,1.f,1.2f);
    cat_step_power.store(std::clamp(step_factor,.3f,1.f),std::memory_order_relaxed);
    cat_step_body.store(monster,std::memory_order_release);
    return true;
}
float cat_step_volume(const CEntityAlive& source,float nominal)
{
    if(cat_step_body.load(std::memory_order_acquire)!=&source) return nominal;
    cat_step_count.fetch_add(1,std::memory_order_relaxed);
    const float emitted=nominal*cat_step_power.load(std::memory_order_relaxed);
    cat_step_nominal.store(nominal,std::memory_order_relaxed);cat_step_emitted.store(emitted,std::memory_order_relaxed);
    return emitted;
}
bool configure_giant_perks(float turn,int stagger_ms,float range,float factor,int wave_stagger_ms,int cooldown_ms,float recovery,float base_min,float base_max)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="gigant_normal") return false;
    run.giant_turn=std::clamp(turn,1.f,1.3f);
    run.giant_stagger_ms=u32(std::clamp(stagger_ms,0,800));
    run.giant_seismic_range=std::clamp(range,0.f,9.f);
    run.giant_seismic_factor=std::clamp(factor,0.f,.6f);
    run.giant_wave_stagger_ms=u32(std::clamp(wave_stagger_ms,0,1600));
    run.giant_seismic_cooldown=u32(std::clamp(cooldown_ms,0,30000));
    run.giant_recovery=std::clamp(recovery,.8f,1.f);
    run.giant_base_bite_min=std::clamp(base_min*.01f,0.f,100.f);
    run.giant_base_bite_max=std::clamp(base_max*.01f,run.giant_base_bite_min,100.f);
    return true;
}
bool configure_giant_motion(float accel_time_factor,float stagger_time_factor)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="gigant_normal") return false;
    if (!pSettings->line_exist(monster->cNameSect(),"Accel_Calm") ||
        !pSettings->line_exist(monster->cNameSect(),"Accel_Aggressive") ||
        pSettings->r_float(monster->cNameSect(),"Accel_Calm")<=0.f ||
        pSettings->r_float(monster->cNameSect(),"Accel_Aggressive")<=0.f) return false;
    run.giant_accel_factor=std::clamp(accel_time_factor,.65f,1.f);
    run.giant_stun_factor=std::clamp(stagger_time_factor,.7f,1.f);
    return true;
}
float giant_stagger_factor(const CEntityAlive& target)
{
    if (!target.g_Alive()) return 1.f;
    std::shared_lock lock(giant_stagger_mutex);
    for (const auto& entry : giant_stagger_targets)
        if (entry.id==target.ID() && entry.identity==&target && before(entry.until)) return 0.f;
    return 1.f;
}
bool start_giant_stomp()
{
    auto* monster=resolve();
    if (!monster || !monster->g_Alive() || monster->cNameSect()!="gigant_normal" || run.giant_seismic_range<=0.f ||
        run.blocked || dialog_shown() || cooldown_pending(run.ability_ready) || before(run.attack_end) || before(run.feed_end) || before(run.stun_until)) return false;
    auto* control=movement(*monster);
    if (!control || !control->CharacterExist() || !grounded(*monster,*control)) return false;
    const u32 now=Device.dwTimeGlobal;
    const u32 duration=special_animation(*monster,eAnimThreaten,0,1400);
    run.attack_start=0;run.attack_end=now+duration;
    run.ability_impact=now+duration*43/100;
    run.giant_seismic_active=true;
    run.ability_ready=cooldown_deadline(now+run.giant_seismic_cooldown);
    configured_sound(*monster,"sound_threaten_start");
    return true;
}
bool configure_psy_dog_perks(int distract_ms,float bite,float dispersion,int count,int duration,float radius,float speed,int forget_ms,float hearing_radius)
{
    auto* monster=resolve();
    if(!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="psy_dog") return false;
    std::unique_lock lock(psy_mutex);
    if(psy_owner!=monster){psy_effects.clear();psy_owner=monster;}
    psy_distract_ms=std::clamp(distract_ms,0,1400);
    psy_bite=std::clamp(bite,0.f,.2f);psy_scatter=std::clamp(dispersion,0.f,.25f);
    psy_count=std::clamp(count,2,3);psy_duration=std::clamp(duration,5500,6000);
    psy_radius=std::clamp(radius,18.f,21.6f);psy_speed=std::clamp(speed,0.f,.15f);psy_forget_ms=std::clamp(forget_ms,0,1500);psy_hearing=std::clamp(hearing_radius,0.f,14.f);
    return true;
}
bool configure_psy_dog_resist(float factor)
{
    auto* monster=resolve();
    if(!monster || !run.stats_configured || !monster->g_Alive() ||
       (monster->cNameSect()!="psy_dog" && monster->cNameSect()!="m_controller_normal"))return false;
    psy_resist_factor=std::clamp(factor,monster->cNameSect()=="m_controller_normal"?.65f:.7f,1.f);
    return true;
}
void psi_dog_actual_incoming_psi(CEntityAlive& target,const SHit& hit,float health_before,float psy_before)
{
    // Retain the old perk configuration/ranks, but mutant-sourced effects
    // are fully immune in a mutant body irrespective of paid rank.
    if (ignore_monster_psi_hit(target,hit))
        return;
    auto* source=smart_cast<const CController*>(hit.who);
    auto* monster=resolve();
    if(!source || !monster || &target!=monster || !run.actor || !run.stats_configured ||
       (monster->cNameSect()!="psy_dog" && monster->cNameSect()!="m_controller_normal") ||
       (monster->cNameSect()=="m_controller_normal" && run.host) ||
       !monster->g_Alive() || (monster->cNameSect()=="psy_dog" && !monster->is_relation_enemy(source)) ||
       hit.hit_type!=ALife::eHitTypeTelepatic || !(hit.power>0.f))return;
    const float hp_loss=std::max(0.f,health_before-target.GetfHealth());
    const float psi_loss=std::max(0.f,psy_before-target.conditions().GetPsyHealth());
    // Effect begins only on an actual accepted hit; no fabricated damage or
    // duration changes to health, immunity, power, or physical wounds.
    // Canon CController::control_hit applies its postprocess after the real
    // incoming hit independently of immunity. A controller has intrinsic
    // telepatic_immunity=0.0, so its real delivered psi event may not lose HP
    // or psy health yet still have that timed visual effect. Preserve the
    // damage-loss requirement for psi-dog only.
    if(monster->cNameSect()=="psy_dog" && !(hp_loss>0.f || psi_loss>0.f))return;
    const auto& effect=source->evolution_control_effector();
    if(effect.time<=EPS_L || effect.ce_time<=EPS_L)return;
    auto& cameras=run.actor->Cameras();
    cameras.RemovePPEffector(EEffectorPPType(effEvolutionPsi));
    cameras.RemoveCamEffector(eCEEvolutionPsi);
    auto* pp=xr_new<CMonsterEffector>(effect.ppi,effect.time*psy_resist_factor,effect.time_attack,effect.time_release);
    pp->SetType(EEffectorPPType(effEvolutionPsi));
    auto* cam=xr_new<CMonsterEffectorHit>(effect.ce_time*psy_resist_factor,effect.ce_amplitude,
        effect.ce_period_number,effect.ce_power);
    cam->SetType(eCEEvolutionPsi);
    cameras.AddPPEffector(pp);cameras.AddCamEffector(cam);
    psy_incoming_pp_original=effect.time;psy_incoming_cam_original=effect.ce_time;
    psy_incoming_hp_loss=hp_loss;psy_incoming_psy_loss=psi_loss;++psy_incoming_count;
}
bool start_psy_dog_pack()
{
    auto* monster=resolve();
    if(!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="psy_dog"||
       run.blocked || dialog_shown() || cooldown_pending(psy_pack_ready)||cooldown_pending(run.ability_ready)||before(run.attack_end)||before(run.feed_end)) return false;
    start_ability(*monster);
    return before(run.ability_impact) || before(run.attack_end);
}
int psy_dog_pack_count(const CCustomMonster& dog)
{std::shared_lock lock(psy_mutex);return psy_owner==&dog?psy_count:2;}
int psy_dog_pack_duration(const CCustomMonster& dog)
{std::shared_lock lock(psy_mutex);return psy_owner==&dog?psy_duration:5500;}
float psy_dog_search_radius(const CCustomMonster& dog)
{std::shared_lock lock(psy_mutex);return psy_owner==&dog?psy_radius:18.f;}
float psy_dog_phantom_speed(const CCustomMonster& monster)
{
    const auto* phantom=smart_cast<const CPsyDogPhantom*>(&monster);
    if(!phantom) return 1.f;
    std::shared_lock lock(psy_mutex);
    return psy_owner && phantom->BelongsTo(*psy_owner) && phantom->PlayerHasTarget()?1.f+psy_speed:1.f;
}
float psy_dog_shot_factor(const CCustomMonster& victim)
{
    std::shared_lock lock(psy_mutex);
    if(!psy_owner) return 1.f;
    for(const auto& e:psy_effects) if(e.id==victim.ID()&&e.identity==&victim&&psy_time(e.scatter)) return 1.f+psy_scatter;
    return 1.f;
}
void psy_dog_actual_hit(CEntityAlive& victim,const SHit& hit,float health_before)
{
    if(!hit.who || !victim.g_Alive() || !(victim.GetfHealth()<health_before)) return;
    const auto* phantom=smart_cast<const CPsyDogPhantom*>(hit.who);
    if(!phantom) return;
    std::unique_lock lock(psy_mutex);
    if(!psy_owner || !phantom->BelongsTo(*psy_owner) || !psy_owner->is_relation_enemy(&victim)) return;
    auto& e=psy_effect(victim);const u32 now=Device.dwTimeGlobal;
    e.tag=now+2000;
    if(psy_scatter>0.f && !psy_time(e.scatter_ready)){e.scatter=now+1500;e.scatter_ready=now+6000;}
}
bool psy_dog_distraction(const CCustomMonster& observer,const CEntityAlive& previous,const CEntityAlive& candidate)
{
    const auto* phantom=smart_cast<const CPsyDogPhantom*>(&candidate);
    if(!phantom) return false;
    std::unique_lock lock(psy_mutex);
    if(!psy_owner || psy_distract_ms<=0 || &previous!=psy_owner || !phantom->BelongsTo(*psy_owner)) return false;
    auto& e=psy_effect(observer);
    if(psy_time(e.distract_ready)) return false;
    e.distract=Device.dwTimeGlobal+u32(psy_distract_ms);e.distract_ready=Device.dwTimeGlobal+10000;
    return true;
}
bool psy_dog_distraction_holds(const CCustomMonster& observer,const CEntityAlive& candidate)
{
    const auto* phantom=smart_cast<const CPsyDogPhantom*>(&candidate);
    if(!phantom) return false;
    std::shared_lock lock(psy_mutex);
    if(!psy_owner || !phantom->BelongsTo(*psy_owner)) return false;
    for(const auto& e:psy_effects) if(e.id==observer.ID()&&e.identity==&observer&&psy_time(e.distract)) return true;
    return false;
}
void psy_dog_phantom_destroyed(const CCustomMonster& monster,const CEntityAlive& destroyer)
{
    auto* phantom=smart_cast<const CPsyDogPhantom*>(&monster);
    auto* stalker=smart_cast<const CAI_Stalker*>(&destroyer);
    if(!phantom || !stalker) return;
    std::unique_lock lock(psy_mutex);
    if(!psy_owner || !phantom->BelongsTo(*psy_owner) || psy_forget_ms<=0 ||
       !psy_owner->is_relation_enemy(stalker) || stalker->memory().visual().visible_right_now(psy_owner)) return;
    auto& e=psy_effect(destroyer);
    if(psy_time(e.forget_ready)) return;
    const u32 now=Device.dwTimeGlobal;e.forget=now+u32(psy_forget_ms);e.forget_ready=now+10000;
}
bool psy_dog_forget(const CCustomMonster& observer,const CEntityAlive& target)
{
    std::shared_lock lock(psy_mutex);
    if(psy_owner!=&target) return false;
    for(const auto& e:psy_effects) if(e.id==observer.ID()&&e.identity==&observer&&psy_time(e.forget)) return true;
    return false;
}
void psy_dog_hear_step(const CEntityAlive& source,float emitted_volume)
{
    if(!(emitted_volume>0.f) || !smart_cast<const CAI_Stalker*>(&source) || !source.g_Alive()) return;
    std::unique_lock lock(psy_mutex);
    if(!psy_owner || !psy_owner->g_Alive() || psy_hearing<=0.f || !psy_owner->is_relation_enemy(&source)) return;
    Fvector origin,position,direction;psy_owner->Center(origin);source.Center(position);direction.sub(position,origin);
    const float d=direction.magnitude();
    if(d<=EPS_L || d>psy_hearing)return;
    direction.div(d);
    // Audible-direction aid is conservative: refuse even a static wall
    // intersection rather than expose exact actors behind impermeable objects.
    collide::rq_result block;
    if(Level().ObjectSpace.RayPick(origin,direction,d,collide::rqtStatic,block,nullptr))return;
    Fvector fwd=psy_owner->Direction();fwd.y=0.f;direction.y=0.f;
    if(fwd.square_magnitude()<=EPS_L || direction.square_magnitude()<=EPS_L)return;
    fwd.normalize();direction.normalize();
    const float side=direction.x*fwd.z-direction.z*fwd.x;
    const float angle=std::atan2(side,direction.dotproduct(fwd));
    int sector=int(std::floor(angle/(PI/4.f)+.5f));
    sector=(sector+8)%8;
    psy_step_sector=sector+1;psy_step_until=Device.dwTimeGlobal+1000;++psy_step_count;
}
int psy_dog_pack_remaining()
{return cooldown_pending(psy_pack_ready)?int(psy_pack_ready-Device.dwTimeGlobal):0;}
bool restore_psy_dog_pack_cooldown(int milliseconds)
{
    if(!resolve() || !run.stats_configured)return false;
    const auto remain=std::clamp(milliseconds,0,6500);
    if(remain>psy_dog_pack_remaining())psy_pack_ready=cooldown_deadline(Device.dwTimeGlobal+u32(remain));
    return true;
}
bool configure_burer_perks(float gravity, float mass, float slow, int slow_ms, int shield_ms)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="burer_normal") return false;
    run.burer_gravi_factor=std::clamp(gravity,1.f,1.18f);
    run.burer_mass_factor=std::clamp(mass,1.f,1.5f);
    run.burer_slow=std::clamp(slow,0.f,.15f);
    run.burer_slow_ms=u32(std::clamp(slow_ms,0,2500));
    run.burer_shield_bonus_ms=u32(std::clamp(shield_ms,0,1200));
    return true;
}
bool configure_burer_secondary(float push,float grab,float hold,float concentration,float release)
{
    auto* monster=resolve();auto* burer=monster?smart_cast<CBurer*>(monster):nullptr;
    if (!burer || !run.stats_configured || !monster->g_Alive()) return false;
    MotionID hold_motion;float hold_length=0.f;
    if (grab<1.f && !burer_grab_clip_ms(*burer)) return false;
    if (hold>0.f && !burer->anim().get_animation_info(eAnimTelekinesis,1,hold_motion,hold_length)) return false;
    if (release<1.f && (!burer_shield_fade_ms(*burer,false) || !burer_shield_fade_ms(*burer,true) ||
        !burer_shield_fade_ms(*burer,false,false) || !burer_shield_fade_ms(*burer,true,false))) return false;
    run.burer_push_factor=std::clamp(push,1.f,1.25f);
    run.burer_grab_factor=std::clamp(grab,.78f,1.f);
    run.burer_hold_mobility=std::clamp(hold,0.f,.35f);
    run.burer_concentration_factor=std::clamp(concentration,.75f,1.f);
    run.burer_release_factor=std::clamp(release,.65f,1.f);
    return true;
}
float burer_runtime_value(int index)
{
    if (!resolve() || run.profile.ability!=Ability::Shield) return -1.f;
    switch(index)
    {
    case 1:return float(int(run.burer_tele_phase));
    case 2:return float(run.burer_pending_object);
    case 3:return float(run.burer_grab_base_ms);
    case 4:return run.burer_grab_completed?float(run.burer_grab_completed-run.burer_grab_started):0.f;
    case 5:return run.burer_held_kept?1.f:0.f;
    case 6:return run.burer_held_kept?run.burer_hold_mobility:0.f;
    case 7:return float(run.burer_last_recovery_ms);
    case 8:return float(run.burer_release_base_ms);
    case 9:return before(run.burer_release_until)?float(run.burer_release_until-Device.dwTimeGlobal):0.f;
    case 10:return float(run.burer_push_target);
    case 11:return run.burer_push_distance;
    case 12:return before(run.shield_end)?float(run.shield_end-Device.dwTimeGlobal):0.f;
    case 13:return run.burer_push_factor;
    case 14:return run.burer_grab_factor;
    case 15:return run.burer_hold_mobility;
    case 16:return run.burer_concentration_factor;
    case 17:return run.burer_release_factor;
    default:return -1.f;
    }
}
bool start_burer_barrier()
{
    auto* monster=resolve();
    auto* burer=monster ? smart_cast<CBurer*>(monster) : nullptr;
    if (!burer || !monster->g_Alive() || run.blocked || dialog_shown() || cooldown_pending(run.burer_shield_ready) ||
        before(run.shield_end) || before(run.attack_end) || before(run.feed_end) || before(run.stun_until) ||
        run.ability_impact || run.held_object!=u16(-1) || run.burer_tele_phase!=BurerTelePhase::None) return false;
    const u32 now=Device.dwTimeGlobal;
    const u32 duration=std::min(4000u,2800u+run.burer_shield_bonus_ms);
    const u32 start_clip=special_animation(*monster,eAnimShieldStart,0,duration);
    run.burer_shield_continuing=false;
    run.burer_shield_continue_at=now+start_clip;
    run.shield_end=now+duration;
    run.attack_end=run.shield_end;
    run.burer_shield_ready=cooldown_deadline(run.burer_shield_bonus_ms ? run.shield_end+18000 : now+11000);
    run.attack_start=run.ability_impact=0;
    burer->ActivateShield();
    configured_sound(*monster,"sound_gravi_wave");
    return true;
}
float burer_barrier_remaining()
{
    return cooldown_pending(run.burer_shield_ready) ? float(run.burer_shield_ready-Device.dwTimeGlobal) : 0.f;
}
bool pursuit_running()
{
    auto* monster=resolve();
    return monster && monster->cNameSect()=="pseudodog_normal" && monster->g_Alive() &&
        run.current_motion==Motion::Run && run.movement_speed>1.f && !run.pounce_active;
}
bool predator_pounce_active() { return run.pounce_active; }
bool start_predator_pounce()
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="pseudodog_normal" ||
        run.pseudo_range<=0.f || run.pounce_active || run.blocked || dialog_shown() ||
        before(run.attack_end) || before(run.feed_end) || before(run.stun_until)) return false;
    auto* control=movement(*monster);
    if (!control || !control->CharacterExist() || !grounded(*monster,*control)) return false;
    Fvector origin,aim;monster->Center(origin);aim.setHP(-run.yaw,run.pitch);
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby,origin,run.pseudo_range+1.f,monster);
    CEntityAlive* target=nullptr;
    Fvector heading={};
    float best=.92f, target_distance=0.f;
    for (auto* object:nearby)
    {
        auto* entity=smart_cast<CEntityAlive*>(object);
        if (!entity || entity==run.actor || !entity->g_Alive() || entity->getDestroy() ||
            !monster->is_relation_enemy(entity)) continue;
        Fvector center,dir;entity->Center(center);dir.sub(center,origin);
        const float distance=dir.magnitude();
        if (distance<.1f || distance>run.pseudo_range) continue;
        dir.div(distance);
        const float score=dir.dotproduct(aim);
        if (score<best) continue;
        collide::rq_result ray;
        if (run.level->ObjectSpace.RayPick(origin,dir,distance,collide::rqtBoth,ray,monster) && ray.O!=entity) continue;
        target=entity;best=score;target_distance=distance;heading=dir;
    }
    if (!target) return false;
    heading.y=0.f;heading.normalize_safe();
    const u32 now=Device.dwTimeGlobal;
    run.pounce_active=true;run.pounce_target=target->ID();run.pounce_identity=target;
    run.pounce_previous=monster->Position();run.pounce_travel=0.f;run.pounce_stop=0;
    run.dash_yaw=-heading.getH();
    run.dash_speed=std::clamp(run.pseudo_range*1.25f,7.f,12.f);
    run.dash_jump_speed=4.2f;
    run.dash_range=std::clamp(monster->Radius()+.5f,1.2f,2.4f);
    run.dash_power=run.bite_min*run.pseudo_pounce_power;
    const u32 travel_time=u32((std::min(run.pseudo_range,target_distance+.6f)/run.dash_speed+.3f)*1000.f);
    run.dash_end=now+travel_time;run.attack_end=run.dash_end+200;
    run.attack_start=run.ability_impact=0;
    run.dash_jump=run.dash_striking=true;
    monster->Center(run.dash_previous);
    special_animation(*monster,eAnimJumpGlide,0,travel_time);
    attack_voice(*monster);run.combat_at=now;
    return true;
}
float snork_visibility_factor(const CGameObject* target)
{
    return target && snork_visible_source.load(std::memory_order_acquire)==target ?
        snork_visibility.load(std::memory_order_relaxed) : 1.f;
}
bool configure_snork_perks(float detection,float recovery,float reflex,float range,float power,int stagger_ms,float wound,float walk,float grip)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="snork_normal") return false;
    run.snork_detection=std::clamp(detection,.5f,1.f);
    run.snork_recovery=std::clamp(recovery,.7f,1.f);
    run.snork_reflex=std::clamp(reflex,0.f,.26f);
    run.snork_range=std::clamp(range,0.f,12.f);
    run.snork_power=std::clamp(power,1.f,1.85f);
    run.snork_stagger_ms=u32(std::clamp(stagger_ms,0,1000));
    run.snork_wound=std::clamp(wound,0.f,.15f);
    run.snork_walk=std::clamp(walk,1.f,1.2f);
    run.snork_grip=std::clamp(grip,0.f,.15f);
    return true;
}
bool configure_snork_survival(float slow_factor)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="snork_normal") return false;
    run.snork_slow_factor=std::clamp(slow_factor,.7f,1.f);
    return true;
}
bool start_snork_leap()
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="snork_normal" ||
        run.snork_range<=0.f || run.snork_leaping || run.blocked || dialog_shown() ||
        before(run.attack_end) || before(run.feed_end) || before(run.stun_until)) return false;
    auto* ctrl=movement(*monster);
    if (!ctrl || !ctrl->CharacterExist() || !grounded(*monster,*ctrl)) return false;
    // A real static ray, with the player camera's actual aim, selects ground.
    // No target lock, teleport or hit at launch.
    const Fvector cam=Device.vCameraPosition;
    Fvector aim=Device.vCameraDirection;aim.normalize_safe();
    collide::rq_result ray;
    auto& space=run.level->ObjectSpace;
    if (!space.RayPick(cam,aim,run.snork_range+run.camera_size*5.f+3.f,collide::rqtStatic,ray,monster)) return false;
    const auto& tri=space.GetStaticTris()[ray.element];const auto* verts=space.GetStaticVerts();
    Fvector normal;normal.mknormal(verts[tri.verts[0]],verts[tri.verts[1]],verts[tri.verts[2]]);
    if (normal.y<.65f) return false;
    const Fvector destination=Fvector().mad(cam,aim,ray.range);
    Fvector origin;ctrl->GetCharacterPosition(origin);
    Fvector heading;heading.sub(destination,origin);
    const float dy=heading.y;heading.y=0.f;
    const float dist=heading.magnitude(),gravity=physics_world()->Gravity();
    if (dist<1.6f || dist>run.snork_range || gravity<=0.f || std::abs(dy)>2.f) return false;
    heading.div(dist);
    // Use ballistic time; velocity is given to the existing native jump path.
    const float flight=std::clamp(.65f+dist*.035f,.7f,1.1f);
    const float vy=(dy+.5f*gravity*flight*flight)/flight;
    if (vy<2.f || vy>10.f) return false;
    // Reject a static obstruction along sampled arc; final down-facing segment
    // terminates just above the selected floor, which must not count as a wall.
    Fvector prev=origin;prev.y+=.45f;
    for (int i=1;i<=16;++i)
    {
        const float t=flight*float(i)/16.f;
        Fvector next=Fvector().mad(origin,heading,dist*t/flight);
        next.y+=.45f+vy*t-.5f*gravity*t*t;
        Fvector part;part.sub(next,prev);
        const float len=part.magnitude();
        if (len>EPS_L) {part.div(len);if (space.RayPick(prev,part,len,collide::rqtStatic,ray,monster)) return false;}
        prev=next;
    }
    const u32 now=Device.dwTimeGlobal,travel=u32(flight*1000.f);
    run.snork_leaping=true;run.snork_airborne=false;run.snork_blocked=false;
    run.snork_started=now;run.snork_landing=destination;run.snork_previous=origin;run.snork_previous.y+=.45f;
    run.snork_travel=0.f;run.snork_hit=u16(-1);run.snork_next_hit_until=0;
    snork_visibility.store(1.f,std::memory_order_relaxed);
    run.dash_yaw=-heading.getH();run.dash_speed=dist/flight;run.dash_jump_speed=vy;
    run.dash_end=now+travel;run.attack_end=now+travel+2000;
    run.attack_start=run.ability_impact=0;
    run.dash_jump=true;run.dash_striking=false;
    special_animation(*monster,eAnimJumpGlide,0,travel);
    attack_voice(*monster);run.combat_at=now;
    return true;
}
bool configure_bloodsucker_perks(float cloak_noise,float heal,int duration_ms,int cooldown_ms,float first_hit,float wound_resist,float walk_noise)
{
    auto* monster=resolve();
    if(!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="bloodsucker_normal") return false;
    run.blood_cloak_noise=std::clamp(cloak_noise,.5f,1.f);
    run.blood_heal=std::clamp(heal,0.f,.1f);
    run.blood_duration=u32(std::clamp(duration_ms,0,9000));
    run.blood_cooldown_ms=u32(std::clamp(cooldown_ms,0,25000));
    run.blood_first_hit=std::clamp(first_hit,0.f,.22f);
    run.blood_wound_resist=std::clamp(wound_resist,0.f,.15f);
    run.blood_walk_noise=std::clamp(walk_noise,.75f,1.f);
    publish_blood_noise(monster);
    return true;
}
bool start_bloodsucker_cloak()
{
    auto* monster=resolve();
    auto* blood=smart_cast<CAI_Bloodsucker*>(monster);
    if(!blood || !monster->g_Alive() || !run.stats_configured || !run.blood_duration || run.cloak_end ||
       run.blocked || dialog_shown() || cooldown_pending(run.blood_ready) || before(run.attack_end) || before(run.feed_end) || before(run.stun_until))return false;
    run.blood_first_pending=false;run.blood_first_until=0;
    run.cloak_end=Device.dwTimeGlobal+run.blood_duration;
    blood->evolution_player_cloak(true);
    play_sound(*monster,"monsters\\bloodsucker\\invisible");
    publish_blood_noise(monster);
    return true;
}
int bloodsucker_cloak_remaining(){return before(run.cloak_end)?int(run.cloak_end-Device.dwTimeGlobal):0;}
int bloodsucker_cooldown(){return cooldown_pending(run.blood_ready)?int(run.blood_ready-Device.dwTimeGlobal):0;}
bool restore_bloodsucker_cooldown(int remaining_ms){
    run.blood_ready=cooldown_deadline(Device.dwTimeGlobal+u32(std::clamp(remaining_ms,0,25000)));return true;
}
float bloodsucker_since_damage(){return float(Device.dwTimeGlobal-run.blood_last_hit)*.001f;}
void bloodsucker_after_hit(CCustomMonster& monster,float health_before)
{
    if(!possessed(monster)||monster.cNameSect()!="bloodsucker_normal"||monster.GetfHealth()>=health_before)return;
    run.blood_last_hit=Device.dwTimeGlobal;
    stop_cloak(monster);
}
bool bloodsucker_melee_corpse(CScriptGameObject* object)
{
    auto* monster=resolve();
    auto* corpse=object?smart_cast<CEntityAlive*>(&object->object()):nullptr;
    if(!monster || monster->cNameSect()!="bloodsucker_normal" || !corpse || corpse->g_Alive()) return false;
    return std::any_of(run.blood_corpses.begin(),run.blood_corpses.end(),[&](const auto& c){
        return c.id==corpse->ID() && c.identity==corpse && c.name==corpse->cName() && corpse->killer_id()==monster->ID();
    });
}
float bloodsucker_noise_factor(const IGameObject* object){return object&&blood_noise_owner.load()==object?blood_noise.load():1.f;}
bool bloodsucker_cloaked(const IGameObject* object){return object&&blood_cloak_owner.load()==object;}
bool bloodsucker_hidden_from(const IGameObject* object,const IGameObject* observer)
{
    return bloodsucker_cloaked(object) && observer && observer->Position().distance_to_sqr(object->Position())>blood_visible_radius_sq.load();
}
bool configure_chimera_perks(float bleed,float landing_factor,float long_range,float long_power,float ribs,float standing_recovery,float turn_recovery)
{
    auto* monster=resolve();
    if(!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="chimera_normal")return false;
    run.chimera_bleed=std::clamp(bleed,0.f,.3f);
    run.chimera_landing_factor=std::clamp(landing_factor,.65f,1.f);
    run.chimera_long_range=std::clamp(long_range,0.f,13.f);
    run.chimera_long_power=std::clamp(long_power,1.f,1.75f);
    run.chimera_ribs=std::clamp(ribs,0.f,.14f);
    run.chimera_standing_recovery=std::clamp(standing_recovery,.82f,1.f);
    run.chimera_turn_recovery=std::clamp(turn_recovery,.75f,1.f);
    return true;
}
bool start_chimera_long_pounce()
{
    auto* monster=resolve();
    if(!monster || !monster->g_Alive() || monster->cNameSect()!="chimera_normal" ||
       !run.stats_configured || run.chimera_long_range<=0.f || run.blocked || dialog_shown() ||
       before(run.attack_end)||before(run.feed_end)||before(run.stun_until))return false;
    return chimera_pounce(*monster,true);
}
float chimera_since_damage(){return float(Device.dwTimeGlobal-run.chimera_last_hit)*.001f;}
void chimera_after_hit(CCustomMonster& monster,float health_before)
{
    if(possessed(monster)&&monster.cNameSect()=="chimera_normal"&&monster.GetfHealth()<health_before)
        run.chimera_last_hit=Device.dwTimeGlobal;
}
float polter_visibility_range(const CGameObject* target)
{
    return target && polter_owner.load(std::memory_order_acquire)==target ?
        polter_visible_factor.load(std::memory_order_relaxed):1.f;
}
float polter_step_factor(const CEntityAlive* target)
{
    return target && polter_owner.load(std::memory_order_acquire)==target ?
        polter_noise_factor.load(std::memory_order_relaxed):1.f;
}
void polter_record_shot(const Fvector& position,u16 shooter)
{
    if (!polter_owner.load(std::memory_order_acquire)) return;
    std::lock_guard lock(polter_sound_mutex);
    if (polter_listener_radius<=0.f || !polter_listener_duration ||
        position.distance_to_sqr(polter_listener_pos)>polter_listener_radius*polter_listener_radius) return;
    const u32 now=Device.dwTimeGlobal;
    // Multi-pellet firearm shots share one real source position, not one marker per pellet.
    for (auto& s:polter_sounds)
        if (now-s.started<100 && s.position.distance_to_sqr(position)<.04f) return;
    polter_sounds.erase(std::remove_if(polter_sounds.begin(),polter_sounds.end(),[now](const auto& s)
        {return s32(s.until-now)<=0;}),polter_sounds.end());
    if (polter_sounds.size()>=24) polter_sounds.erase(polter_sounds.begin());
    polter_sounds.push_back({position,now,now+polter_listener_duration});
}
xr_vector<PolterShotTrace> polter_shots()
{
    xr_vector<PolterShotTrace> result;
    if (!polter_owner.load(std::memory_order_acquire)) return result;
    std::lock_guard lock(polter_sound_mutex);
    const u32 now=Device.dwTimeGlobal;
    for (const auto& s:polter_sounds)
        if (s32(s.until-now)>0) result.push_back({s.position,float(s.until-now)/float(s.until-s.started)});
    return result;
}
bool configure_polter_perks(float visibility,float shot_radius,int shot_duration,float collision_bonus,float throw_bonus,float capture_factor,float step_factor)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="m_poltergeist_normal_tele") return false;
    run.polter_visibility=std::clamp(visibility,.75f,1.f);
    run.polter_shot_radius=std::clamp(shot_radius,0.f,20.f);
    run.polter_shot_duration=u32(std::clamp(shot_duration,0,2500));
    run.polter_collision_bonus=std::clamp(collision_bonus,0.f,.18f);
    run.polter_throw_bonus=std::clamp(throw_bonus,0.f,.35f);
    run.polter_capture=std::clamp(capture_factor,.8f,1.f);
    run.polter_step=std::clamp(step_factor,.65f,1.f);
    {
        std::lock_guard lock(polter_sound_mutex);polter_listener_pos=monster->Position();
        polter_listener_radius=run.polter_shot_radius;polter_listener_duration=run.polter_shot_duration;
    }
    return true;
}
bool start_polter_enhanced_throw()
{
    // Compatibility export only. Enhancements apply to the automatic proc.
    return false;
}
bool polter_enhanced_active(){return run.polter_enhanced;}
bool take_polter_enhanced_throw(){const bool value=run.polter_throw_event;run.polter_throw_event=false;return value;}
bool configure_polter_remaining(int balance_ms,float inertia,float hold_threshold,float miss_factor)
{
    auto* monster=resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive() || monster->cNameSect()!="m_poltergeist_normal_tele") return false;
    const auto section=monster->cNameSect();
    if (!pSettings->line_exist(section,"Accel_Calm") || !pSettings->line_exist(section,"Accel_Aggressive")) return false;
    const float calm=pSettings->r_float(section,"Accel_Calm"),run_accel=pSettings->r_float(section,"Accel_Aggressive");
    if (calm<=0.f || run_accel<=0.f) return false;
    run.polter_accel_calm=calm;run.polter_accel_run=run_accel;run.polter_motion_configured=true;
    run.polter_balance_ms=u32(std::clamp(balance_ms,0,350));
    run.polter_inertia=std::clamp(inertia,.78f,1.f);
    run.polter_hold_threshold=std::clamp(hold_threshold,1.f,1.2f);
    run.polter_miss_factor=std::clamp(miss_factor,.75f,1.f);
    polter_hold_scale.store(run.polter_hold_threshold,std::memory_order_release);
    return true;
}
float polter_balance_factor(const CEntityAlive& target)
{
    if (!polter_any_balance.load(std::memory_order_acquire) || !target.g_Alive()) return 1.f;
    std::shared_lock lock(polter_balance_mutex);
    const auto now=Device.dwTimeGlobal;
    for (const auto& b:polter_balance)
        if (b.id==target.ID() && b.identity==&target && now-b.started<b.duration)
            return 1.f-b.peak*(1.f-float(now-b.started)/float(b.duration));
    return 1.f;
}
void polter_hold_contact(IPhysicsShellHolder* receiver,float contact_speed,float health_lost,float threshold)
{
    if (!receiver || health_lost<=0.f || threshold<=0.f || !polter_preparing.load(std::memory_order_acquire)) return;
    const auto* owner=polter_owner.load(std::memory_order_acquire);
    if (!owner || receiver->IObject()!=owner) return;
    // CPHMovementControl's actual per-form physical crash threshold, 10m/s
    // for stock tele-poltergeist, controls interruption only, never hit damage.
    if (contact_speed>=threshold*polter_hold_scale.load(std::memory_order_relaxed))
        polter_interrupt_requested.store(true,std::memory_order_release);
}
bool polter_note_surface(CPhysicsShellHolder& object,const SHit& hit)
{
    if (!polter_owner.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(polter_throw_mutex);
    const auto now=Device.dwTimeGlobal,epoch=polter_epoch.load(std::memory_order_relaxed);
    for (auto& t:polter_throws)
        if (t->identity==&object && t->id==object.ID() && t->epoch==epoch && s32(t->until-now)>0)
        {
            // Store an exact actual static collision packet signature. A
            // later bullet, dynamic collision or despawn cannot claim this.
            if (t->surfaces.size()>=24) t->surfaces.erase(t->surfaces.begin());
            t->surfaces.push_back({hit.Time,hit.boneID,hit.power});
            return true;
        }
    return false;
}
void polter_confirm_surface_destroyed(CPhysicsShellHolder& object,const SHit& fatal_hit)
{
    if (!polter_owner.load(std::memory_order_acquire)) return;
    std::lock_guard lock(polter_throw_mutex);
    const auto now=Device.dwTimeGlobal,epoch=polter_epoch.load(std::memory_order_relaxed);
    for (auto& t:polter_throws)
        if (t->identity==&object && t->id==object.ID() && t->epoch==epoch && s32(t->until-now)>0 &&
            t->miss_eligible && !t->hit.load(std::memory_order_acquire))
        {
            // FatalHit data is only inspected after the actual owned prop identity
            // matched; unrelated objects may not have a fatal hit record at all.
            if (fatal_hit.hit_type!=ALife::eHitTypeStrike || fatal_hit.whoID!=object.ID() || fatal_hit.weaponID!=object.ID()) return;
            const bool actual=std::any_of(t->surfaces.begin(),t->surfaces.end(),[&](const auto& q)
                {return q.packet_time==fatal_hit.Time && q.bone==fatal_hit.boneID && std::abs(q.power-fatal_hit.power)<.0001f;});
            if (actual && !t->destroyed.exchange(true,std::memory_order_acq_rel))
            {
                polter_miss_credit.store(true,std::memory_order_release);
                polter_surface_count.fetch_add(1,std::memory_order_relaxed);
                return;
            }
        }
}
bool configure_typed_damage(float bullet, float wound)
{
    auto* monster = resolve();
    if (!monster || !run.stats_configured || !monster->g_Alive())
        return false;
    run.bullet_multiplier = bullet < 0.f ? -1.f : std::clamp(bullet, 0.f, 2.f);
    run.wound_multiplier = wound < 0.f ? -1.f : std::clamp(wound, 0.f, 2.f);
    return true;
}

bool set_health(float health)
{
    auto* monster = resolve();
    if (!monster || !monster->g_Alive())
        return false;
    monster->SetfHealth(std::clamp(health, 0.f, monster->GetMaxHealth()));
    return true;
}

float stat_value(int index)
{
    auto* monster = resolve();
    if (!monster || !run.stats_configured)
        return -1.f;
    switch (index)
    {
    // True currently rendered main-camera near plane from the projection
    // matrix (Q=f/(f-n), _43=-nQ). Read-only optical QA telemetry.
    case 981: return std::abs(Device.mProject._33)>EPS_L ?
        -Device.mProject._43/Device.mProject._33 : -1.f;
    case 982: return run.evolution_camera_pose_valid ? 1.f : 0.f;
    case 1: return monster->GetMaxHealth() * 100.f;
    case 2: return run.bite_min * 100.f;
    case 3: return run.bite_max * 100.f;
    case 4: return run.walk_speed;
    case 5: return run.sprint_speed;
    case 6: return run.damage_resistance;
    case 7: return run.attack_rate;
    case 8: return run.pack_bonus * 100.f;
    case 9: return run.stealth_active ? 1.f : 0.f;
    case 10: return (run.bullet_multiplier >= 0.f ? run.bullet_multiplier : monster->conditions().GetHitImmunity(ALife::eHitTypeFireWound)) * (1.f - run.damage_resistance);
    case 11: return (run.wound_multiplier >= 0.f ? run.wound_multiplier : monster->conditions().GetHitImmunity(ALife::eHitTypeWound)) * (1.f - run.damage_resistance);
    case 12: return float(Device.dwTimeGlobal - run.combat_at) * .001f;
    case 13: return run.boar_stun_factor;
    case 14: return before(run.stun_until) ? float(run.stun_until-Device.dwTimeGlobal) : 0.f;
    case 15: return run.charge_active?1.f:0.f;
    case 16: return run.charge_travel;
    case 17: return float(run.charge_target);
    case 18: return float(run.charge_stop);
    case 19: return run.charge_knockdown?1.f:0.f;
    case 20: return float(run.stun_duration);
    case 24: return run.pseudo_weak;
    case 25: return run.pseudo_grip;
    case 26: return float(run.pseudo_grip_ms);
    case 27: return run.pounce_travel;
    case 28: return float(run.pounce_stop);
    case 29: return float(run.pounce_target);
    case 90: return run.polter_visibility;
    case 91: return run.polter_shot_radius;
    case 92: return float(run.polter_shot_duration);
    case 93: return run.polter_collision_bonus;
    case 94: return run.polter_throw_bonus;
    case 95: return run.polter_capture;
    case 96: return run.polter_step;
    case 97: return run.polter_actual_range;
    case 98: return float(polter_contact_count.load(std::memory_order_relaxed));
    case 99: return polter_last_contact_base.load(std::memory_order_relaxed);
    case 100: return polter_last_contact_scaled.load(std::memory_order_relaxed);
    case 101: return float(run.polter_capture_ms);
    case 70: return run.snork_detection;
    case 71: return run.snork_recovery;
    case 72: return run.snork_reflex;
    case 73: return run.snork_range;
    case 74: return run.snork_power;
    case 75: return float(run.snork_stagger_ms);
    case 76: return run.snork_wound;
    case 77: return run.snork_walk;
    case 78: return run.snork_grip;
    case 79: return run.snork_leaping?1.f:0.f;
    case 80: return run.snork_travel;
    case 81: return float(run.snork_hit);
    case 82: return before(run.snork_next_hit_until)?float(run.snork_next_hit_until-Device.dwTimeGlobal):0.f;
    case 83: return run.snork_slow_factor;
    case 84: return std::max(0.f,run.snork_slow_peak-float(Device.dwTimeGlobal-run.snork_slow_at)*.001f/run.snork_slow_time_factor);
    case 85: return run.snork_slow_time_factor;
    case 30: return cat_step_power.load(std::memory_order_relaxed);
    case 31: return run.cat_ambush;
    case 32: return run.cat_leap_factor;
    case 33: return float(cat_step_count.load(std::memory_order_relaxed));
    case 34: return run.cat_ambush_pending?1.f:0.f;
    case 35: return float(Device.dwTimeGlobal-run.cat_undetected_at)*.001f;
    case 36: return run.cat_leap_travel;
    case 37: return run.cat_leap_active?1.f:0.f;
    case 38: return cat_step_emitted.load(std::memory_order_relaxed);
    case 39: return cat_step_nominal.load(std::memory_order_relaxed);
    case 50: return run.fracture_reach;
    case 51: return run.fracture_leverage;
    case 52: return run.fracture_recovery;
    case 53: return float(run.fracture_recognition_ms);
    case 54: return run.fracture_sweep_angle;
    case 55: return run.fracture_sweep_range;
    case 56: return float(run.fracture_sweep_targets);
    case 57: return run.fracture_sweep_min*100.f;
    case 58: return run.fracture_sweep_max*100.f;
    case 59: return float(run.fracture_last_sweep_hits);
    case 60: return float(run.fracture_last_recovery);
    case 61: return float(run.fracture_last_full_recovery);
    case 62: return run.fracture_last_hit_distance;
    case 63: return run.fracture_last_hit_power;
    case 64: return float(fracture_delay_count.load(std::memory_order_relaxed));
    case 65: return float(Device.dwTimeGlobal-fracture_detected_at.load(std::memory_order_relaxed))*.001f;
    case 140: {std::shared_lock lock(psy_mutex);return float(psy_count);}
    case 141: {std::shared_lock lock(psy_mutex);return float(psy_duration);}
    case 142: {std::shared_lock lock(psy_mutex);return psy_radius;}
    case 143: {std::shared_lock lock(psy_mutex);return psy_bite;}
    case 144: {std::shared_lock lock(psy_mutex);return psy_scatter;}
    case 145: {std::shared_lock lock(psy_mutex);return psy_speed;}
    case 146: {std::shared_lock lock(psy_mutex);return float(psy_distract_ms);}
    case 147: if(auto* dog=smart_cast<CPsyDog*>(resolve())) return float(dog->get_phantoms_count());else return 0.f;
    case 148: if(auto* dog=smart_cast<CPsyDog*>(resolve())) return float(dog->PlayerRemaining());else return 0.f;
    case 149: {std::shared_lock lock(psy_mutex);return psy_hearing;}
    case 150: {std::shared_lock lock(psy_mutex);return psy_time(psy_step_until)?float(psy_step_sector):0.f;}
    case 151: {std::shared_lock lock(psy_mutex);return float(psy_step_count);}
    case 152: {std::shared_lock lock(psy_mutex);return psy_time(psy_step_until)?float(psy_step_until-Device.dwTimeGlobal):0.f;}
    case 153: return psy_resist_factor;
    case 154: if(run.actor)if(auto* e=run.actor->Cameras().GetPPEffector(EEffectorPPType(effEvolutionPsi)))
                  return static_cast<CMonsterEffector*>(e)->Remaining()*1000.f;
              return 0.f;
    case 155: if(run.actor)if(auto* e=run.actor->Cameras().GetCamEffector(eCEEvolutionPsi))
                  return static_cast<CMonsterEffectorHit*>(e)->Remaining()*1000.f;
              return 0.f;
    case 156: return float(psy_incoming_count);
    case 157: return psy_incoming_pp_original*1000.f;
    case 158: return psy_incoming_cam_original*1000.f;
    case 159: return psy_incoming_hp_loss;
    case 160: return psy_incoming_psy_loss;
    case 102: return float(run.polter_balance_ms);
    case 103: return run.polter_inertia;
    case 104: return run.polter_hold_threshold;
    case 105: return run.polter_miss_factor;
    case 106: return float(polter_last_balance_ms.load(std::memory_order_relaxed));
    case 107: return float(polter_break_count.load(std::memory_order_relaxed));
    case 108: return float(polter_surface_count.load(std::memory_order_relaxed));
    case 109: return polter_miss_credit.load(std::memory_order_relaxed)?1.f:0.f;
    case 110: return polter_preparing.load(std::memory_order_relaxed)?1.f:0.f;
    // 190-196: actual player-cloud and automatic-tele QA/HUD telemetry (ms).
    case 190: return polter_lightning_active(*monster)?float(run.polter_lightning_until-Device.dwTimeGlobal):0.f;
    case 191: return cooldown_pending(run.polter_lightning_ready)?float(run.polter_lightning_ready-Device.dwTimeGlobal):0.f;
    case 192: return cooldown_pending(run.polter_auto_ready)?float(run.polter_auto_ready-Device.dwTimeGlobal):0.f;
    case 193: return float(run.polter_lightning_hits);
    case 194: return float(run.polter_auto_starts);
    case 195: return float(run.polter_auto_fires);
    case 196: return float(run.polter_auto_target);
    case 197: return run.polter_flight_requested;
    case 198: return run.polter_flight_actual;
    case 199: return run.polter_accel_key?1.f:0.f;
    case 200: return run.polter_flight_fast?1.f:0.f;
    case 201: return run.polter_contact_min;
    case 202: return float(run.polter_contact_target);
    case 203: return run.polter_contact_loss;
    case 204: return float(run.polter_contact_attempts);
    case 205: return float(run.polter_damage_seq);
    case 206: return run.polter_damage_raw;
    case 207: return run.polter_damage_scaled;
    case 208: return float(run.polter_damage_type);
    case 209: return float(run.held_object);
    case 23:
    {
        const u32 until=charge_stalker_until.load(std::memory_order_relaxed);
        return before(until) ? float(until-Device.dwTimeGlobal) : 0.f;
    }
    case 21:
    case 22:
        if (run.level && run.charge_target!=u16(-1))
        {
            auto* target=run.level->Objects.net_Find(run.charge_target);
            if (auto* stalker=smart_cast<CAI_Stalker*>(target);stalker && stalker->g_Alive())
            {
                auto* visual=smart_cast<IKinematicsAnimated*>(stalker->Visual());
                if (visual && stalker->animation().script().blend())
                {
                    const MotionID current=stalker->animation().script().animation();
                    if (current==visual->ID_Cycle_Safe("idle_to_wounded_1") || current==visual->ID_Cycle_Safe("waunded_1_out"))
                        return 1.f;
                }
                return index==21 ? float(stalker->animation().script_animations().size()) : 0.f;
            }
            if (auto* base=smart_cast<CBaseMonster*>(target);base && knocked_monster(*base))
                return 1.f;
        }
        return 0.f;
    default: return -1.f;
    }
}

void break_stealth()
{
    run.stealth_last_action = Device.dwTimeGlobal;
    if (run.stealth_active)
    {
        if (auto* monster = resolve(); monster && run.previous_visible_for_ai)
            monster->spatial.type |= STYPE_VISIBLEFORAI;
        run.stealth_active = false;
    }
}

void adjust_hit(CEntityAlive& target, SHit& hit)
{
    if (!run.stats_configured || !run.identity)
        return;
    if (hit.who == run.identity && &target != run.identity && hit.power > 0.f)
    {
        run.combat_at = Device.dwTimeGlobal;
        if (run.identity->cNameSect()=="m_poltergeist_normal_tele") polter_loud();
    }
    if (&target == run.identity && target.ID() == run.id)
    {
        if (hit.power > 0.f)
        {
            run.combat_at = Device.dwTimeGlobal;
            if(target.cNameSect()=="cat_normal_a") run.cat_undetected_at=Device.dwTimeGlobal;
            if (target.cNameSect()=="m_poltergeist_normal_tele")
            {
                polter_loud();
                // Direct Wound/Strike uses the legitimate ActorCondition full
                // slow clamp, 1.0, as a strong hit. Rank cannot prevent this.
                if (hit.power>=1.f && (hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeStrike)
                    && polter_preparing.load(std::memory_order_acquire))
                    polter_interrupt_requested.store(true,std::memory_order_release);
            }
            if(target.cNameSect()=="fracture_normal") fracture_alert();
        }
        if (target.cNameSect()=="bloodsucker_normal" && hit.power>0.f)
        {
            // The body callback below observes the actual applied damage after immunity and hit scaling.
            if((hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeWound_2) && smart_cast<CBaseMonster*>(hit.who))
            {
                hit.power*=1.f-run.blood_wound_resist;hit.powerMonster*=1.f-run.blood_wound_resist;
            }
        }
        if(target.cNameSect()=="chimera_normal" &&
           (hit.hit_type==ALife::eHitTypeStrike||hit.hit_type==ALife::eHitTypePhysicStrike||
           ((hit.hit_type==ALife::eHitTypeWound||hit.hit_type==ALife::eHitTypeWound_2)&&smart_cast<CBaseMonster*>(hit.who))))
        {
           hit.power*=1.f-run.chimera_ribs;hit.powerMonster*=1.f-run.chimera_ribs;
        }
        // Same raw Wound/Strike hit-slow baseline as CActorCondition::HitSlowmo;
        // only its decay duration changes, not damage or peak movement loss.
        if (target.cNameSect()=="gigant_normal" &&
            (hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeStrike) && hit.power>0.f)
            run.giant_hit_slow=std::clamp(hit.power,0.f,1.f);
        if (target.cNameSect()=="burer_normal" && run.burer_tele_phase==BurerTelePhase::Preparing && hit.power>0.f)
        {
            const bool heavy=hit.power>=.18f && (hit.hit_type==ALife::eHitTypeStrike ||
                hit.hit_type==ALife::eHitTypePhysicStrike || hit.hit_type==ALife::eHitTypeExplosion);
            if (heavy)
            {
                // A genuine heavy hit always breaks preparation, regardless of rank.
                run.burer_tele_phase=BurerTelePhase::None;run.burer_pending_object=u16(-1);run.burer_object_identity=nullptr;
                run.burer_grab_at=run.burer_recovery_until=0;run.attack_end=Device.dwTimeGlobal;
            }
            else if (hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeStrike)
            {
                // Port the stock ActorCondition::HitSlowmo Wound/Strike recovery duration.
                const u32 now=Device.dwTimeGlobal;
                const u32 delay=u32(std::clamp(hit.power,0.f,1.f)*1000.f*run.burer_concentration_factor);
                const u32 remaining=before(run.burer_recovery_until)?run.burer_recovery_until-now:0;
                if (delay>remaining)
                {
                    run.burer_grab_at+=delay-remaining;run.attack_end=run.burer_grab_at;
                    run.burer_recovery_until=now+delay;
                }
                run.burer_last_recovery_ms=delay;
            }
        }
        // A heavy physical impact causes a finite loss of control; ranks reduce
        // its duration without turning it into immunity.
        if (target.cNameSect()=="boar_normal" && hit.power>=.18f &&
            (hit.hit_type==ALife::eHitTypeStrike || hit.hit_type==ALife::eHitTypePhysicStrike || hit.hit_type==ALife::eHitTypeExplosion))
        {
            run.stun_duration=u32(1200.f*run.boar_stun_factor);
            run.stun_until=Device.dwTimeGlobal+run.stun_duration;
            stop_boar_charge(4);clear_input();
            run.attack_start=run.ability_impact=0;
            run.attack_end=run.stun_until;
        }
        // Possession bypasses CActor::g_Physics and its normal HitSlowmo.
        // Reuse the actor's Wound/Strike damage-derived slowdown, only here.
        if (target.cNameSect()=="zombie_normal")
        {
            run.zombie_slow=(hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeStrike)
                ? std::clamp(hit.damage(),0.f,1.f):0.f;
            run.zombie_slow_at=Device.dwTimeGlobal;
        }
        // Same raw Wound/Strike damage-derived slowdown as ActorCondition::HitSlowmo.
        // On a low-stance hit only, reduce its duration, never its initial peak or actual HP damage.
        if (target.cNameSect()=="snork_normal")
        {
            const bool low=(run.current_motion==Motion::Idle || run.current_motion==Motion::Walk) &&
                !before(run.jump_time) && !run.snork_leaping && !before(run.attack_end);
            run.snork_slow_peak=(hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeStrike)?std::clamp(hit.power,0.f,1.f):0.f;
            run.snork_slow_at=Device.dwTimeGlobal;run.snork_slow_time_factor=low?run.snork_slow_factor:1.f;
        }
        if (target.cNameSect()=="m_controller_normal")
        {
            if (run.host && hit.power>0.f)
            {
                run.controller_candidate_hit_at=Device.dwTimeGlobal;
                Fvector direction=hit.direction();direction.y=0.f;
                if (direction.square_magnitude()>EPS_S)
                    run.controller_candidate_angle=angle_normalize_signed(-direction.getH()+PI-run.return_yaw);
            }
            // Same damage-derived linear slowdown as CActorCondition::HitSlowmo;
            // original body bypasses actor movement, so mirror it here.
            run.controller_slow=(hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeStrike)
                ? std::clamp(hit.damage(),0.f,1.f):0.f;
            run.controller_slow_at=Device.dwTimeGlobal;
        }
        float scale = 1.f - run.damage_resistance;
        if (target.cNameSect()=="snork_normal" && hit.who &&
            smart_cast<CBaseMonster*>(hit.who) &&
            (hit.hit_type==ALife::eHitTypeWound || hit.hit_type==ALife::eHitTypeWound_2))
            scale*=1.f-run.snork_wound;
        const bool bullet = hit.hit_type == ALife::eHitTypeFireWound;
        const bool wound = hit.hit_type == ALife::eHitTypeWound || hit.hit_type == ALife::eHitTypeWound_2;
        const float desired = bullet ? run.bullet_multiplier : wound ? run.wound_multiplier : -1.f;
        if (desired >= 0.f)
        {
            const float natural = target.conditions().GetHitImmunity(bullet ? ALife::eHitTypeFireWound : ALife::eHitTypeWound);
            if (natural > .001f)
                scale *= desired / natural;
        }
        if (auto* polter=smart_cast<CPoltergeist*>(&target))
        {
            if(polter_lightning_active(*polter)) scale*=.05f;
            run.polter_damage_raw=hit.power;run.polter_damage_scaled=hit.power*scale;
            run.polter_damage_type=int(hit.hit_type);++run.polter_damage_seq;
        }
        hit.power *= scale;
        hit.powerMonster *= scale;
    }
    if (!run.rat || run.pack_bonus <= 0.f || hit.hit_type != ALife::eHitTypeWound || !hit.who)
        return;
    auto* source = smart_cast<CEntityAlive*>(hit.who);
    auto* leader = resolve();
    if (!leader || !source || source == leader || &target == leader)
        return;
    if (source->cNameSect() != "gw_evolution_rat_companion" && source->cNameSect() != "gw_evo_den_rat")
        return;
    if (source->Position().distance_to_sqr(leader->Position()) > 25.f * 25.f)
        return;
    if (target.cNameSect() == "gw_evolution_rat_companion" || target.cNameSect() == "gw_evo_den_rat")
        return;
    hit.power += run.pack_bonus;
    hit.powerMonster += run.pack_bonus;
}
bool shielded(const CCustomMonster& monster) { return possessed(monster) && before(run.shield_end); }
Motion motion() { return run.current_motion; }
bool rat_sprint_pose(const CCustomMonster& monster)
{
    return possessed_rat(monster) && (run.movement[4] || run.controller_movement.y<-.95f);
}
bool rat_jump_pose(const CCustomMonster& monster)
{
    return possessed_rat(monster) && before(run.jump_time) && !before(run.feed_end) && !before(run.attack_end);
}
float locomotion_speed(const CCustomMonster& monster)
{
    return possessed(monster) ? run.movement_speed : -1.f;
}

bool key_press(EGameActions key)
{
    if (!run.actor)
        return run.preparing;
    if (key==kQUICK_SAVE && can_player_save()) return false;
    if (key==kQUICK_LOAD && player_saves_unlocked()) return false;
    auto* monster = resolve();
    if (!monster || !monster->g_Alive() || dialog_shown())
        return true;
    if (controller_transition()) return true;
    if (key == kEVOLUTION_CAMERA)
    {
        if (!run.blocked && ready() && !run.camera_key_down)
        {
            bool& first_person = run.host ? run.host_first_person : run.first_person;
            first_person = !first_person;
            // Do not restore an unrelated third-person intent from before
            // entering first-person; next directed movement sets a fresh one.
            if(!run.host)
            {
                run.movement_facing_valid=false;
                run.third_turn_velocity=0.f;
                run.third_turn_frame=u32(-1);run.third_turn_at=0;
            }
            if (run.host && !first_person)
            {
                run.host_zoom = false;
                if (auto* weapon = smart_cast<CWeapon*>(run.actor->inventory().ActiveItem()))
                    weapon->Action(kWPN_ZOOM, CMD_STOP);
            }
        }
        run.camera_key_down = true;
        return true;
    }
    if (run.host)
    {
        if (key == kEVOLUTION_ABILITY)
        {
            // Weapon optics and HUD sights require the first-person view.
            run.host_first_person = true;
            run.host_zoom = true;
            if (auto* weapon = smart_cast<CWeapon*>(run.actor->inventory().ActiveItem()))
                weapon->Action(kWPN_ZOOM, CMD_START);
        }
        else if (key == kEVOLUTION_DEVOUR)
            leave_host(true);
        else if(key==kSPRINT_TOGGLE) run.host_sprint=!run.host_sprint;
        else if(key==kCROUCH || key==kCROUCH_TOGGLE)
        {
            if(key==kCROUCH_TOGGLE || psActorFlags.test(AF_CROUCH_TOGGLE)) run.host_crouch=!run.host_crouch;
            else run.host_crouch=true;
            run.host_sprint=false;
        }
        else if(key>=kWPN_1 && key<=kWPN_6)
        {
            auto& inv=run.actor->inventory();
            const u16 slot=u16(key-kWPN_1+1);
            auto* item=slot<=inv.LastSlot()?inv.ItemFromSlot(slot):nullptr;
            if(item && std::find(run.host_weapons.begin(),run.host_weapons.end(),item->object().ID())!=run.host_weapons.end())
            {
                if(auto* active=smart_cast<CWeapon*>(inv.ActiveItem()))
                {active->Action(kWPN_FIRE,CMD_STOP);active->Action(kWPN_ZOOM,CMD_STOP);}
                run.host_fire=run.host_fire_request=run.host_weapon_driven=run.host_zoom=false;
                run.host_initial_equip=false;
                inv.ActiveWeapon(slot);
            }
        }
        else if (key == kEVOLUTION_ATTACK || key==kWPN_FIRE)
            run.host_fire = run.host_fire_request = run.host_weapon_changed = true;
        else if (key==kWPN_RELOAD)
        {
            if (auto* weapon=smart_cast<CWeapon*>(run.actor->inventory().ActiveItem()))
                weapon->Action(kWPN_RELOAD,CMD_START);
        }
        else
            movement_key(key, true);
        return true;
    }
    if ((key == kEVOLUTION_ATTACK || key==kWPN_FIRE) && run.profile.ability == Ability::Psi && !run.blocked)
    {
        if (!run.selecting_host && !before(run.attack_end) && !before(run.feed_end) &&
            (!cooldown_pending(run.ability_ready) || (run.controller_rank>0 && !cooldown_pending(run.controller_capture_ready))))
        {
            clear_pending_controller_zombie();
            clear_controller_stupor();
            run.selecting_host = true;
            run.selection_started = Device.dwTimeGlobal;
            run.selected_host = u16(-1);run.selected_host_identity=nullptr;run.controller_scan_ready=0;
        }
        return true;
    }
    if (before(run.stun_until) && key!=kEVOLUTION_MENU && key!=kEVOLUTION_MAP)
        return true;
    if (key == kEVOLUTION_MENU)
        run.queued_action = "catalog";
    else if (key == kEVOLUTION_MAP)
        run.queued_action = "map";
    else if (!run.blocked && !movement_key(key, true))
    {
        if (key == kEVOLUTION_DEVOUR)
            run.queued_action = "feed";
        else if (key == kNIGHT_VISION && ready() && !run.selecting_host)
            run.queued_action = "vision";
        else if (key == kEVOLUTION_ABILITY)
        {
            if (run.rat)
            {
                if (!before(run.attack_end) && !before(run.feed_end))
                    run.queued_action = "species_skill";
            }
            else if (monster->cNameSect()=="m_poltergeist_normal_tele")
                start_polter_lightning(*monster);
            // Purchased bloodsucker cloak is handled by the same rank-gated Lua
            // action as the configurable perk bind. Do not silently drop RMB.
            else if (monster->cNameSect()=="bloodsucker_normal" ||
                     (monster->cNameSect()=="gigant_normal" && run.giant_seismic_range>0.f))
                run.queued_action="form_perk";
            else
                start_ability(*monster);
        }
        else if (key == kEVOLUTION_JUMP)
            run.jump_request = Device.dwTimeGlobal + 170;
        else if (key == kEVOLUTION_ATTACK && !before(run.attack_end) && !before(run.feed_end) && !before(run.shield_end) &&
            run.burer_tele_phase==BurerTelePhase::None)
        {
            if (polter_lightning_active(*monster)) return true;
            if (smart_cast<CChimera*>(monster))
            {
                chimera_pounce(*monster, false);
                return true;
            }
            cat_prepare_attack(*monster);
            if (monster->cNameSect()=="zombie_normal") release_zombie_grip();
            run.combat_at = Device.dwTimeGlobal;
            if (monster->cNameSect()=="m_poltergeist_normal_tele") polter_loud();
            stop_cloak(*monster);
            break_stealth();
            run.attack_start = Device.dwTimeGlobal + u32(240.f / run.attack_rate);
            run.attack_end = Device.dwTimeGlobal + (monster->cNameSect()=="gigant_normal" ?
                u32(240.f+500.f*run.giant_recovery) : u32(740.f / run.attack_rate));
            if (run.rat)
            {
                const u32 duration=special_animation(*monster,eAnimAttack,0,733);
                run.attack_start=Device.dwTimeGlobal+u32(float(duration)*.364f/run.attack_rate);
                run.attack_end=Device.dwTimeGlobal+u32(float(duration)/run.attack_rate);
            }
            run.attack_sound = run.rat;
            if (!run.rat)
                attack_voice(*monster);
            if (monster->cNameSect() == "fracture_normal")
            {
                fracture_alert();
                const u32 duration = special_animation(*monster, eAnimAttack, 0, 740);
                run.attack_start = Device.dwTimeGlobal + duration * 35 / 100;
                run.attack_end = Device.dwTimeGlobal + duration;
            }
        }
    }
    return true;
}

bool key_hold(EGameActions key)
{
    if (!run.actor)
        return run.preparing;
    if (!run.blocked && !dialog_shown() && !controller_transition()) movement_key(key,true);
    return true;
}

bool key_release(EGameActions key, bool allow_action)
{
    if (!run.actor)
        return run.preparing;
    if (key == kEVOLUTION_CAMERA)
    {
        run.camera_key_down = false;
        return true;
    }
    if ((key == kEVOLUTION_ATTACK || key==kWPN_FIRE) && run.selecting_host)
    {
        const bool held = Device.dwTimeGlobal - run.selection_started >= 300;
        run.selecting_host = false;
        if (auto* monster = resolve(); allow_action && monster && monster->g_Alive() && !run.blocked && !dialog_shown())
        {
            if (held)
            {
                if (run.controller_rank>0 && !cooldown_pending(run.controller_capture_ready))
                {
                    if (run.controller_mode==1 && take_host(*monster))
                        run.controller_capture_ready=cooldown_deadline(Device.dwTimeGlobal+run.profile.cooldown);
                    else if (run.controller_mode==2 && run.controller_rank>=2)
                        if (auto* target=controller_selected(*monster,true,true);target)
                        {
                            run.controller_pending_zombie=target->ID();
                            run.controller_pending_identity=target;
                            run.controller_pending_until=Device.dwTimeGlobal+500;
                            publish_controller_stupor(target,run.controller_pending_until);
                            run.queued_action="controller_zombify";
                        }
                }
            }
            else
                start_ability(*monster);
        }
        if (run.controller_pending_zombie==u16(-1)) clear_controller_stupor();
        run.selected_host = u16(-1);run.selected_host_identity=nullptr;run.controller_scan_ready=0;
        run.selection_started = 0;
    }
    else if (key == kEVOLUTION_ABILITY && run.host)
    {
        run.host_zoom = false;
        if (auto* weapon = smart_cast<CWeapon*>(run.actor->inventory().ActiveItem()))
            weapon->Action(kWPN_ZOOM, CMD_STOP);
    }
    movement_key(key, false);
    if(run.host && key==kCROUCH && !psActorFlags.test(AF_CROUCH_TOGGLE))run.host_crouch=false;
    if (run.host && (key == kEVOLUTION_ATTACK || key==kWPN_FIRE))
    {
        run.host_fire = false;
        if (!allow_action)
            run.host_fire_request = false;
        run.host_weapon_changed = true;
    }
    return true;
}

bool controller_move(float x, float y)
{
    if (!run.actor)
        return run.preparing;
    run.controller_movement.set(0.f, 0.f);
    if (!run.blocked && !dialog_shown() && !controller_transition())
    {
        run.controller_movement.set(x, y);
        remember_movement_heading(); // zero-stick release leaves heading intact
    }
    return true;
}

bool look(float yaw_delta, float pitch_delta)
{
    if (!run.actor)
        return run.preparing;
    if(controller_transition())return true; // cinematic owns orientation until cut
    if (!dialog_shown())
    {
        run.yaw = angle_normalize_signed(run.yaw + yaw_delta);
        const bool fp=camera_first_person();
        // Mutant bodies need a genuine near-vertical look down. Human hosts
        // retain their former aim range and third-person keeps its old limits.
        run.pitch = std::clamp(run.pitch + pitch_delta,
            fp ? (run.host ? -1.35f : -1.53f) : -1.05f, fp ? 1.35f : .65f);
        run.aiming = true;
        // A camera movement changes direction only when the player is still
        // directing locomotion. Idle third-person look remains independent.
        remember_movement_heading();
    }
    return true;
}

bool mouse(int dx, int dy)
{
    const float sensitivity = psMouseSens * psMouseSensScale * .0075f;
    const float pitch_sign = psMouseInvert.test(1) ? -1.f : 1.f;
    return look(dx * sensitivity, -dy * sensitivity * pitch_sign);
}

float camera_clearance(CCustomMonster& owner,const Fvector& origin,const Fvector& direction,float length,float radius,float skin=.12f)
{
    if(length<=EPS_L) return 0.f;
    Fvector right,up; right.crossproduct(direction,Fvector().set(0.f,1.f,0.f));
    if(right.square_magnitude()<EPS_S) right.set(1.f,0.f,0.f); else right.normalize_safe();
    up.crossproduct(right,direction).normalize_safe();
    float safe=length;
    const auto solid=[](const collide::ray_defs&,IGameObject* object,LPVOID)->bool
    {
        auto* holder=smart_cast<CPhysicsShellHolder*>(object);
        return holder && holder!=run.actor && !holder->getDestroy() && !holder->H_Parent() &&
            holder->PPhysicsShell() && holder->PPhysicsShell()->isActive();
    };
    for(int i=0;i<(radius>EPS_L?5:1);++i)
    {
        Fvector a=origin;
        if(i) {a.mad(right,(i&1)?radius:-radius);a.mad(up,(i&2)?radius:-radius);}
        collide::rq_results hits;
        const collide::ray_defs ray(a,direction,length,CDB::OPT_ONLYNEAREST,collide::rqtBoth);
        if(run.level->ObjectSpace.RayQuery(hits,ray,nullptr,nullptr,solid,&owner))
            safe=std::min(safe,std::max(0.f,hits.r_begin()->range-skin));
    }
    return safe;
}


/* Evolution's camera is not the stock CActor camera (the actor is hidden).
 * Its full visible near volume must fit on the same side of collision triangles
 * as the physical wearer.  VIEWPORT_NEAR=.20; at 16:9/FOV90 its half-width is
 * about .36m, so charging a fixed .10/.14m ray bundle never covered the image.
 * Use a broadphase CDB box and exact continuous SAT of the oriented near box
 * against non-passable static triangles.  No physics-state/camera-owner changes.
 */
struct EvolutionCameraVolume
{
    Fvector axes[3]; // right, corrected up, forward
    Fvector half;
    Fvector offset; // eye -> center of near volume

    Fvector center(const Fvector& eye) const
    {
        return Fvector().add(eye,offset);
    }
    float radius(const Fvector& axis) const
    {
        return std::abs(axis.dotproduct(axes[0]))*half.x+
            std::abs(axis.dotproduct(axes[1]))*half.y+
            std::abs(axis.dotproduct(axes[2]))*half.z;
    }
    Fvector world_half() const
    {
        return Fvector().set(radius(Fvector().set(1.f,0.f,0.f)),
            radius(Fvector().set(0.f,1.f,0.f)),radius(Fvector().set(0.f,0.f,1.f)));
    }
};

EvolutionCameraVolume evolution_camera_volume(const Fvector& direction,const Fvector& up,float fov,float aspect,float near_plane)
{
    EvolutionCameraVolume v;
    v.axes[2]=direction; v.axes[2].normalize_safe();
    v.axes[0].crossproduct(up,v.axes[2]);
    if(v.axes[0].square_magnitude()<EPS_S) v.axes[0].set(1.f,0.f,0.f);
    else v.axes[0].normalize_safe();
    v.axes[1].crossproduct(v.axes[2],v.axes[0]).normalize_safe();
    // Same projection as CameraManager::Update + Fmatrix::build_projection.
    const float hh=near_plane*std::tan(deg2rad(std::clamp(fov,1.f,165.f))*.5f);
    // Fixed skin guards triangulated wall seams even with a reduced near plane.
    constexpr float skin=.035f;
    v.half.set(hh/std::max(.10f,aspect)+skin,hh+skin,near_plane*.5f+skin);
    v.offset.mul(v.axes[2],near_plane*.5f);
    return v;
}

// Exact overlap interval of a translating fixed-orientation box and a
// static triangle (3 box axes, 1 triangle normal, 9 edge cross axes).
// The interval is parametric on center+travel*t, t in [0,1].
bool evolution_camera_triangle_sweep(const EvolutionCameraVolume& volume,
    const Fvector& center,const Fvector& travel,const Fvector* verts,float& enter,float& leave)
{
    Fvector p[3],e[3];
    for(int i=0;i<3;++i) p[i].sub(verts[i],center);
    e[0].sub(p[1],p[0]);e[1].sub(p[2],p[1]);e[2].sub(p[0],p[2]);
    enter=0.f;leave=1.f;
    const auto overlap_axis=[&](Fvector axis)
    {
        const float sq=axis.square_magnitude();
        if(sq<1.e-12f) return true;
        axis.div(std::sqrt(sq));
        const float a=p[0].dotproduct(axis),b=p[1].dotproduct(axis),c=p[2].dotproduct(axis);
        const float r=volume.radius(axis);
        const float low=std::min(a,std::min(b,c))-r,high=std::max(a,std::max(b,c))+r;
        const float speed=travel.dotproduct(axis);
        if(std::abs(speed)<1.e-7f)
            return low<=0.f && high>=0.f;
        const float x=low/speed,y=high/speed;
        enter=std::max(enter,std::min(x,y));leave=std::min(leave,std::max(x,y));
        return enter<=leave;
    };
    for(const auto& axis:volume.axes)
        if(!overlap_axis(axis))return false;
    Fvector n;n.crossproduct(e[0],e[1]);
    if(!overlap_axis(n))return false;
    for(const auto& axis:volume.axes)
        for(const auto& edge:e)
        {
            Fvector cross;cross.crossproduct(axis,edge);
            if(!overlap_axis(cross))return false;
        }
    return true;
}

bool evolution_camera_static_solid(const CDB::RESULT& triangle)
{
    return !GMLib.GetMaterialByIdx(static_cast<u16>(triangle.material))->Flags.is(SGameMtl::flPassable);
}

void evolution_camera_candidates(CDB::COLLIDER& collider,const EvolutionCameraVolume& v,
    const Fvector& a,const Fvector& b)
{
    Fvector middle,delta,half=v.world_half();
    middle.lerp(v.center(a),v.center(b),.5f);
    delta.sub(b,a);
    half.x+=std::abs(delta.x)*.5f+.01f;
    half.y+=std::abs(delta.y)*.5f+.01f;
    half.z+=std::abs(delta.z)*.5f+.01f;
    collider.box_query(0,run.level->ObjectSpace.GetStaticModel(),middle,half);
}

bool evolution_camera_point_path_clear(const Fvector& a,const Fvector& b)
{
    Fvector direction;direction.sub(b,a);
    const float len=direction.magnitude();
    if(len<=EPS_L)return true;
    direction.div(len);
    static thread_local CDB::COLLIDER ray;
    // Explicit no-cull query: cave triangles may have opposite winding.
    ray.ray_query(0,run.level->ObjectSpace.GetStaticModel(),a,direction,len);
    for(const auto& hit:*ray.r_get())
        if(evolution_camera_static_solid(hit) && hit.range>.002f && hit.range<len-.002f)
            return false;
    return true;
}

bool evolution_camera_depenetrate(const EvolutionCameraVolume& v,Fvector& eye,
    const Fvector& body_side,CDB::COLLIDER& collider)
{
    // At an inner corner the initial near box can overlap even when its eye
    // center did not. Push the camera, not the actor, onto the wearer side of
    // each contacted triangle; never push through a thin wall.
    const Fvector original=eye;
    for(int pass=0;pass<8;++pass)
    {
        evolution_camera_candidates(collider,v,eye,eye);
        bool crossed=false;
        Fvector correction;correction.set(0.f,0.f,0.f);
        float deepest=0.f;
        const Fvector center=v.center(eye);
        for(const auto& hit:*collider.r_get())
        {
            if(!evolution_camera_static_solid(hit))continue;
            float enter,leave;
            if(!evolution_camera_triangle_sweep(v,center,Fvector().set(0.f,0.f,0.f),hit.verts,enter,leave))continue;
            crossed=true;
            Fvector ab,ac,n,rel;
            ab.sub(hit.verts[1],hit.verts[0]); ac.sub(hit.verts[2],hit.verts[0]);
            n.crossproduct(ab,ac);
            if(n.square_magnitude()<1.e-12f)continue;
            n.normalize_safe();
            rel.sub(body_side,hit.verts[0]);
            float side=rel.dotproduct(n);
            if(std::abs(side)<.004f)
            {
                rel.sub(eye,hit.verts[0]);side=rel.dotproduct(n);
            }
            if(side<0.f)n.invert();
            rel.sub(center,hit.verts[0]);
            const float push=v.radius(n)-rel.dotproduct(n)+.012f;
            if(push>deepest) {deepest=push;correction.mul(n,push);}
        }
        if(!crossed)
            return evolution_camera_point_path_clear(body_side,eye);
        if(deepest<.001f || deepest>.85f)break;
        eye.add(correction);
        if(eye.distance_to_sqr(original)>.90f*.90f)break;
    }
    return false;
}

float evolution_camera_sweep(const EvolutionCameraVolume& v,const Fvector& a,
    const Fvector& b,CDB::COLLIDER& collider)
{
    Fvector travel;travel.sub(b,a);
    const float length=travel.magnitude();
    if(length<=EPS_L)return 1.f;
    // Normal shoulder camera is short. During a controller transfer the
    // total displacement may instead be tens of metres; query sequential
    // local AABBs (no huge diagonal broadphase or unchecked teleport).
    constexpr float max_segment=3.f;
    constexpr int max_segments=32;
    const int segments=std::min(max_segments,
        std::max(1,static_cast<int>(std::ceil(length/max_segment))));
    for(int i=0;i<segments;++i)
    {
        const float t0=std::min(1.f,i*max_segment/length);
        const float t1=std::min(1.f,(i+1)*max_segment/length);
        Fvector begin,end,step;
        begin.lerp(a,b,t0);end.lerp(a,b,t1);step.sub(end,begin);
        const float segment_length=step.magnitude();
        if(segment_length<=EPS_L)return t1;
        evolution_camera_candidates(collider,v,begin,end);
        const Fvector center=v.center(begin);
        float safe=1.f;
        for(const auto& hit:*collider.r_get())
        {
            if(!evolution_camera_static_solid(hit))continue;
            float enter,leave;
            if(evolution_camera_triangle_sweep(v,center,step,hit.verts,enter,leave))
                safe=std::min(safe,std::max(0.f,enter-.012f/segment_length));
        }
        if(safe<1.f)return t0+(t1-t0)*safe;
        if(t1>=1.f)return 1.f;
    }
    return std::min(1.f,segments*max_segment/length);
}

// A collision placement is explicitly valid or failed. A finite tiny near
// plane is used only if a full-size near rectangle cannot fit at any bounded
// local anchor, never as an ordinary camera setting or human camera change.
struct EvolutionCameraPlacement
{
    Fvector eye;
    float near_plane;
    bool valid;
};

bool evolution_camera_valid(const EvolutionCameraVolume& volume,const Fvector& eye,
    const Fvector& side,CDB::COLLIDER& collider)
{
    if(!evolution_camera_point_path_clear(side,eye))return false;
    evolution_camera_candidates(collider,volume,eye,eye);
    const Fvector center=volume.center(eye), stationary=Fvector().set(0.f,0.f,0.f);
    for(const auto& hit:*collider.r_get())
    {
        if(!evolution_camera_static_solid(hit))continue;
        float enter,leave;
        if(evolution_camera_triangle_sweep(volume,center,stationary,hit.verts,enter,leave))return false;
    }
    return true;
}

EvolutionCameraPlacement evolution_camera_constrain(const Fvector& body_side,const Fvector& focus,
    const Fvector& wanted,const Fvector& previous,const Fvector& dir,const Fvector& up,
    float fov,float aspect,float max_near=VIEWPORT_NEAR)
{
    static thread_local CDB::COLLIDER collider;
    const float near_planes[]={max_near,std::min(max_near,.10f),std::min(max_near,.05f),std::min(max_near,.025f)};
    for(int plane=0;plane<4;++plane)
    {
        const float near_plane=near_planes[plane];
        if(plane && near_plane==near_planes[plane-1])continue;
        const auto volume=evolution_camera_volume(dir,up,fov,aspect,near_plane);
        Fvector start=focus;
        if(!evolution_camera_depenetrate(volume,start,body_side,collider))
        {
            // Every anchor, including focus and the previous eye, is tested
            // on the wearer's side. Search actual reachable space, not void.
            bool found=false;
            Fvector seeds[12];
            seeds[0]=previous;seeds[1]=wanted;
            seeds[2].mad(focus,volume.axes[2],-.22f);
            seeds[3].add(focus,Fvector().set(0.f,.22f,0.f));
            seeds[4].add(body_side,Fvector().set(0.f,.24f,0.f));
            seeds[5].add(seeds[2],Fvector().set(0.f,.22f,0.f));
            seeds[6].mad(focus,volume.axes[2],-.48f);
            seeds[7].mad(focus,volume.axes[0],.30f);
            seeds[8].mad(focus,volume.axes[0],-.30f);
            seeds[9].lerp(body_side,focus,.50f);
            seeds[10].add(body_side,Fvector().set(0.f,.08f,0.f));
            seeds[11]=body_side;
            for(auto candidate:seeds)
            {
                if(candidate.distance_to_sqr(focus)>.90f*.90f &&
                    candidate.distance_to_sqr(body_side)>.42f*.42f)continue;
                if(!evolution_camera_point_path_clear(body_side,candidate))continue;
                if(!evolution_camera_depenetrate(volume,candidate,body_side,collider))continue;
                if(!evolution_camera_valid(volume,candidate,body_side,collider))continue;
                start=candidate;found=true;break;
            }
            if(!found)continue;
        }
        Fvector result; result.lerp(start,wanted,evolution_camera_sweep(volume,start,wanted,collider));
        // A sweep around a concave corner can be clear while the direct
        // body-to-eye line crosses the wall. Validate the final eye as well.
        if(evolution_camera_valid(volume,result,body_side,collider))
            return {result,near_plane,true};
        if(evolution_camera_valid(volume,start,body_side,collider))
            return {start,near_plane,true};
    }
    // Never return the unchecked original focus (V5). In pathological
    // geometry this is an explicitly invalid emergency eye at the wearer.
    return {body_side,.025f,false};
}


struct FirstPersonEyeGeometry
{
    const char* section;
    const char* head;
    const char* eye_left;
    const char* eye_right;
    Fvector local_eye;
    Fvector bind_model_eye; // fallback only transformed by owner.XFORM(); never camera yaw projection
    float max_lag_m;       // geometry-specific conservative starting values; runtime QA required
};
static const FirstPersonEyeGeometry fp_eye_geometry[] = {
    {"rat_normal", "bip01_head", nullptr,nullptr, {.045f,0.f,-.035f}, {0.f,.281f,-.520f}, .025f},
    {"tushkano_normal", "bip01_head", nullptr,nullptr, {.058f,0.f,-.032f}, {0.f,.580f,.205f}, .030f},
    {"flesh_normal", "bip01_head", nullptr,nullptr, {.137f,0.f,-.003f}, {0.f,1.140f,.470f}, .045f},
    {"boar_normal", "bip01_head", nullptr,nullptr, {0.f,.075f,-.199f}, {0.f,.810f,1.450f}, .045f},
    {"dog_normal", "bip01_head", nullptr,nullptr, {.093f,0.f,.066f}, {0.f,.895f,.460f}, .035f},
    {"pseudodog_normal", "bip01_head", nullptr,nullptr, {.115f,-.002f,.011f}, {0.f,.710f,.640f}, .035f},
    {"cat_normal_a", "bip01_head", nullptr,nullptr, {.099f,.001f,.092f}, {0.f,.790f,.640f}, .035f},
    {"zombie_normal", "bip01_head", nullptr,nullptr, {.131f,0.f,.041f}, {0.f,1.755f,-.100f}, .050f},
    {"fracture_normal", "bip01_head", nullptr,nullptr, {.094f,.006f,.058f}, {.040f,1.850f,.300f}, .050f},
    {"snork_normal", "bip01_head", nullptr,nullptr, {0.f,.086f,-.132f}, {0.f,1.780f,.160f}, .045f},
    {"bloodsucker_normal", "bip01_head", nullptr,nullptr, {.121f,-.002f,-.010f}, {0.f,1.780f,.035f}, .050f},
    {"burer_normal", "head", "left_eye","right_eye", {.001f,.103f,-.123f}, {.001f,1.240f,.150f}, .045f},
    {"chimera_normal", "head_boss", "eye_l","eye_r", {.003f,.318f,.005f}, {.131f,.737f,.633f}, .045f},
    {"gigant_normal", "head", "lefteye","righteye", {-.001f,-.189f,.285f}, {-.001f,1.560f,.563f}, .050f},
    {"psy_dog", "bip01_head", nullptr,nullptr, {.115f,-.002f,.011f}, {0.f,.710f,.640f}, .035f},
    {"m_poltergeist_normal_tele", "bip01_head", nullptr,nullptr, {.123f,0.f,.031f}, {0.f,1.270f,-.110f}, .040f},
    {"m_controller_normal", "bip01_head", nullptr,nullptr, {.098f,0.f,.125f}, {0.f,1.750f,.065f}, .050f},
};

// These are authored head-local offsets, not camera-yaw or world offsets.
// Named eye pairs use their actual live positions; a guessed offset is only
// used on the matching original visual, with finite anatomical bounds guards.
bool anatomical_first_person_eye(CCustomMonster& owner,const Fvector& view_direction,Fvector& world)
{
    const auto* entry=first_person_model(owner);
    if (!entry) {run.fp_eye_valid=false;return false;}
    const FirstPersonEyeGeometry* geom=nullptr;
    for (const auto& candidate:fp_eye_geometry)
        if(xr_strcmp(entry->section,candidate.section)==0){geom=&candidate;break;}
    if (!geom) {run.fp_eye_valid=false;return false;}
    auto* bones=smart_cast<IKinematics*>(owner.Visual());
    Fvector desired{};
    bool sampled=false;
    if (bones && bones->LL_BoneCount()>0 && bones->LL_BoneCount()<=64)
    {
        const u16 head=bones->LL_BoneID(geom->head);
        if (head<bones->LL_BoneCount())
        {
            const u16 l=geom->eye_left?bones->LL_BoneID(geom->eye_left):u16(-1);
            const u16 r=geom->eye_right?bones->LL_BoneID(geom->eye_right):u16(-1);
            // Poltergeist only: authored attack turns the live neck/head away
            // from the player (QA dot as low as -0.983). Other forms remain unchanged.
            const u16 reverse_neck=xr_strcmp(entry->section,"m_poltergeist_normal_tele")==0 ?
                bones->LL_BoneID("bip01_neck") : u16(-1);
            bones->CalculateBones(TRUE);
            const void* token{};
            if (bones->LockBones(token))
            {
                const auto& head_pose=bones->LL_GetTransform(head);
                const Fvector head_p=head_pose.c;
                head_pose.transform_tiny(desired,geom->local_eye);
                if(l<bones->LL_BoneCount() && r<bones->LL_BoneCount() && l!=r)
                {
                    const Fvector le=bones->LL_GetTransform(l).c;
                    const Fvector re=bones->LL_GetTransform(r).c;
                    // A valid authored pair must be close to the head, not
                    // an invalid/zero matrix at the model origin.
                    const float eye_span=le.distance_to_sqr(re);
                    const float head_span=geom->local_eye.magnitude()+.25f;
                    if(_valid(le)&&_valid(re)&&eye_span>.000001f&&eye_span<.50f&&
                        le.distance_to_sqr(head_p)<head_span*head_span&&
                        re.distance_to_sqr(head_p)<head_span*head_span)
                        desired.lerp(le,re,.5f);
                }
                if(reverse_neck<bones->LL_BoneCount())
                {
                    const Fmatrix& body_transform=owner.XFORM();
                    Fvector neck_axis,face,view=view_direction;
                    neck_axis.sub(head_p,bones->LL_GetTransform(reverse_neck).c);
                    body_transform.transform_dir(face,neck_axis);
                    face.y=0.f;view.y=0.f;
                    if(_valid(face)&&_valid(view)&&face.square_magnitude()>.000001f&&
                        view.square_magnitude()>.000001f)
                    {
                        face.normalize_safe();view.normalize_safe();
                        const float dot=face.dotproduct(view);
                        // Same horizontal eye distance and vertical offset as
                        // the authored live pose; only turn that displacement
                        // toward the controlled view when the neck turns away.
                        float blend=std::clamp((.25f-dot)/.9f,0.f,1.f);
                        blend=blend*blend*(3.f-2.f*blend);
                        if(blend>EPS_L)
                        {
                            Fvector local_displacement,world_displacement;
                            local_displacement.sub(desired,head_p);
                            body_transform.transform_dir(world_displacement,local_displacement);
                            const float horizontal=std::sqrt(world_displacement.x*world_displacement.x+
                                world_displacement.z*world_displacement.z);
                            if(_valid(world_displacement)&&horizontal>.005f&&horizontal<.18f)
                            {
                                const float from=std::atan2(world_displacement.x,world_displacement.z);
                                const float to=std::atan2(view.x,view.z);
                                const float heading=from+angle_normalize_signed(to-from)*blend;
                                Fvector corrected_world;
                                corrected_world.set(std::sin(heading)*horizontal,world_displacement.y,
                                    std::cos(heading)*horizontal);
                                Fvector corrected_local;
                                corrected_local.set(corrected_world.dotproduct(body_transform.i),
                                    corrected_world.dotproduct(body_transform.j),
                                    corrected_world.dotproduct(body_transform.k));
                                if(_valid(corrected_local))
                                    desired.add(head_p,corrected_local);
                            }
                        }
                    }
                }
                bones->UnlockBones(token);
                const float allowed=std::max(geom->bind_model_eye.magnitude()+.8f,run.camera_size*2.f+.5f);
                const float offset_limit=geom->local_eye.magnitude()+.25f;
                sampled=_valid(head_p)&&_valid(desired)&&
                    head_p.square_magnitude()<allowed*allowed&&
                    desired.square_magnitude()<allowed*allowed&&
                    desired.distance_to_sqr(head_p)<offset_limit*offset_limit;
            }
        }
    }
    // Unknown, unloaded or malformed live rig never forces a new eye position.
    // During one same-form transient lock miss, keep the last local sample.
    if (!sampled)
    {
        if (!run.fp_eye_valid) return false;
        desired=run.fp_eye_local;
    }
    if (!run.fp_eye_valid)
    {
        run.fp_eye_local=desired;
        run.fp_eye_valid=true;
    }
    else
    {
        const float blend=1.f-std::exp(-22.f*std::clamp(Device.fTimeDelta,0.f,.05f));
        run.fp_eye_local.lerp(run.fp_eye_local,desired,blend);
        Fvector lag;lag.sub(run.fp_eye_local,desired);
        const float length=lag.magnitude();
        if(length>geom->max_lag_m)
            run.fp_eye_local.mad(desired,lag,geom->max_lag_m/length);
    }
    owner.XFORM().transform_tiny(world,run.fp_eye_local);
    return _valid(world);
}

// Render-only body eye clearance. The head subtree is absent from the FP
// clone, but the live neck and torso are not. An eye pulled backward by an
// animated pose or closely-followed wall can start inside that retained skin.
// Use only the exact rig's central authored bone OBBs (never head boxes or
// fingers that swing past the face), and cap the displacement at anatomical
// scale. This is conservative clearance, not a physical monster change.
struct FirstPersonBodyClearance
{
    std::array<Fobb,16> boxes{};
    unsigned count=0;
    float margin=.012f, limit=.06f;
    Fvector anatomical_anchor{};
    bool anchor_valid=false;
    Fvector fp_forward_head{},fp_forward_face{};
    float fp_forward_goal=.055f,fp_forward_limit=.16f;
    bool fp_forward_valid=false;

    void snapshot(CCustomMonster& owner,const Fvector& desired_eye)
    {
        if(!first_person_model(owner))return;
        auto* bones=smart_cast<IKinematics*>(owner.Visual());
        if(!bones || bones->LL_BoneCount()>64)return;
        margin=std::clamp(run.camera_size*.018f,.008f,.025f);
        limit=std::clamp(run.camera_size*.18f,.045f,.22f);
        anatomical_anchor=desired_eye;
        anchor_valid=_valid(desired_eye);
        // Flesh has an exceptionally broad neck box despite the real
        // narrow head-to-eye offset. A .22m conservative OBB ejection
        // raised observed head distance from .14m to .34m in open air.
        // Keep the native anatomical eye and bound just this approximation.
        if(owner.cNameSect()=="flesh_normal")limit=std::min(limit,.10f);
        constexpr pcstr core[]={"bip01_pelvis","bip01_spine","bip01_spine1",
            "bip01_spine2","bip01_spine3","bip01_neck","bip01_neck1",
            "spine","spine_1","chest","chest_1","neck","neck_l","neck_r"};
        if(!bones->BonesPrepass_Done())bones->CalculateBones(TRUE);
        const void* token{};
        if(!bones->LockBones(token))return;
        for(const auto* name:core)
        {
            const u16 id=bones->LL_BoneID(name);
            if(id>=bones->LL_BoneCount() || count>=boxes.size())continue;
            const auto& original=bones->GetBoneData(id).get_obb();
            const auto& half=original.m_halfsize;
            if(!_valid(original) || std::min({half.x,half.y,half.z})<.004f ||
               std::max({half.x,half.y,half.z})>std::max(1.5f,run.camera_size*1.6f))
                continue;
            Fmatrix world;
            world.mul_43(owner.XFORM(),bones->LL_GetTransform(id));
            if(!_valid(world))continue;
            Fobb box;box.transform(original,world);
            if(_valid(box))boxes[count++]=box;
        }
        // Only the two visually failed rigs: genuine live head/neck pivot
        // identifies backward camera placement on steep sprint poses.
        // Tushkano uses its distinct bip01_neck1 joint (QA matches this).
        // Never synthesize this axis when the rig is unloaded or malformed.
        const bool blood=owner.cNameSect()=="bloodsucker_normal";
        const bool tushkano=owner.cNameSect()=="tushkano_normal";
        if(blood || tushkano)
        {
            fp_forward_goal=tushkano?.035f:.055f;
            fp_forward_limit=tushkano?.11f:.16f;
            const u16 head=bones->LL_BoneID("bip01_head");
            const u16 neck=bones->LL_BoneID(tushkano?"bip01_neck1":"bip01_neck");
            if(head<bones->LL_BoneCount() && neck<bones->LL_BoneCount() && head!=neck)
            {
                Fvector neck_world;
                owner.XFORM().transform_tiny(fp_forward_head,bones->LL_GetTransform(head).c);
                owner.XFORM().transform_tiny(neck_world,bones->LL_GetTransform(neck).c);
                fp_forward_face.sub(fp_forward_head,neck_world);
                fp_forward_face.y=0.f;
                const float span=fp_forward_face.magnitude();
                if(_valid(fp_forward_head) && _valid(neck_world) && _valid(fp_forward_face) &&
                    std::isfinite(span) && span>.02f && span<.30f &&
                    fp_forward_head.distance_to_sqr(desired_eye)<.40f*.40f)
                {
                    fp_forward_face.div(span);
                    fp_forward_valid=true;
                }
            }
        }
        bones->UnlockBones(token);
    }

    // OBB point tests alone miss a retained torso crossing the actual near
    // rectangle at steep pitch/roll. Use the same oriented camera basis,
    // without the static-world 35mm safety expansion. The projection bounds
    // are conservative per bone axis, so avoid larger corrective offsets.
    float near_overlap(const Fvector& eye,const EvolutionCameraVolume& volume) const
    {
        float overlap=0.f;
        const Fvector center=volume.center(eye);
        for(unsigned k=0;k<count;++k)
        {
            const auto& box=boxes[k];
            Fvector delta;delta.sub(center,box.m_translate);
            const Fvector axes[]={box.m_rotate.i,box.m_rotate.j,box.m_rotate.k};
            const float depth[]={box.m_halfsize.x+volume.radius(axes[0])-std::abs(delta.dotproduct(axes[0])),
                box.m_halfsize.y+volume.radius(axes[1])-std::abs(delta.dotproduct(axes[1])),
                box.m_halfsize.z+volume.radius(axes[2])-std::abs(delta.dotproduct(axes[2]))};
            const float d=std::min({depth[0],depth[1],depth[2]});
            if(d>0.f)overlap+=d*d;
        }
        return overlap;
    }

    Fvector outside(Fvector origin,const EvolutionCameraVolume* projection=nullptr) const
    {
        Fvector eye=origin;
        // Both the pre-placement and post-effector calls use the SAME
        // anatomical budget. If the static world already retracted the
        // final eye farther from the anchor, allow only corrections that
        // do not increase that displacement. Never weaken the world SAT.
        const float total_limit_sq=anchor_valid?
            std::max(limit*limit,origin.distance_to_sqr(anatomical_anchor)):limit*limit;
        // A few bounded passes cover adjoining neck and chest boxes without
        // frame-to-frame growing offsets. Arms/attack animation are unmodified.
        for(unsigned pass=0;pass<3;++pass)
        {
            bool adjusted=false;
            for(unsigned k=0;k<count;++k)
            {
                const auto& box=boxes[k];
                Fvector delta;delta.sub(projection?projection->center(eye):eye,box.m_translate);
                const Fvector axes[]={box.m_rotate.i,box.m_rotate.j,box.m_rotate.k};
                const float extent[]={projection?projection->radius(axes[0]):0.f,
                    projection?projection->radius(axes[1]):0.f,projection?projection->radius(axes[2]):0.f};
                const float p[]={delta.dotproduct(axes[0]),delta.dotproduct(axes[1]),
                    delta.dotproduct(axes[2])};
                const float depth[]={box.m_halfsize.x+margin+extent[0]-std::abs(p[0]),
                    box.m_halfsize.y+margin+extent[1]-std::abs(p[1]),
                    box.m_halfsize.z+margin+extent[2]-std::abs(p[2])};
                if(depth[0]<=0.f || depth[1]<=0.f || depth[2]<=0.f)continue;
                // Do not chase approximate OBBs by more than this small
                // anatomical budget; camera world collision wins near walls.
                const unsigned axis=depth[0]<depth[1]?(depth[0]<depth[2]?0:2):
                    (depth[1]<depth[2]?1:2);
                const float sign=p[axis]<0.f?-1.f:1.f;
                Fvector next;next.mad(eye,axes[axis],sign*(depth[axis]+.002f));
                if(!_valid(next) || next.distance_to_sqr(origin)>limit*limit ||
                   (anchor_valid && next.distance_to_sqr(anatomical_anchor)>total_limit_sq))continue;
                eye=next;adjusted=true;
            }
            if(!adjusted)break;
        }
        return eye;
    }
};

// Exact rat rig: head and upper spine track the actual native animation.
// The bind-pose head is on model -Z, not behind the player's view; applying
// its signed coordinate along view yaw (old camera) can put the eye in the tail.
// Transform the actual model-local animated head through the original body's
// own XFORM. The camera direction stays player-controlled, not bone-controlled.
Fvector rat_first_person_eye(CCustomMonster& owner)
{
    auto* bones=smart_cast<IKinematics*>(owner.Visual());
    Fvector desired=run.eye_offset;
    bool sampled=false;
    if (bones)
    {
        const u16 head=bones->LL_BoneID("bip01_head");
        const u16 neck=bones->LL_BoneID("bip01_spine1");
        if (head<bones->LL_BoneCount() && neck<bones->LL_BoneCount())
        {
            // Complete the current native pose before obtaining the per-model lock.
            bones->CalculateBones(TRUE);
            const void* token{};
            if (bones->LockBones(token))
            {
                const Fvector head_p=bones->LL_GetTransform(head).c;
                const Fvector neck_p=bones->LL_GetTransform(neck).c;
                bones->UnlockBones(token);
                if (_valid(head_p) && _valid(neck_p) &&
                    head_p.square_magnitude()<4.f && neck_p.square_magnitude()<4.f)
                {
                    Fvector muzzle; muzzle.sub(head_p,neck_p);
                    muzzle.normalize_safe();
                    // The rig has no named eyes. The eye is just ahead and
                    // above the actual head pivot, not at the body centre.
                    desired.mad(head_p,muzzle,.045f);
                    desired.y+=.035f;
                    sampled=_valid(desired);
                }
            }
        }
    }
    if (!sampled && run.fp_eye_valid)
        desired=run.fp_eye_local;
    if (!run.fp_eye_valid)
    {
        run.fp_eye_local=desired;
        run.fp_eye_valid=true;
    }
    else
    {
        const float blend=1.f-std::exp(-22.f*std::clamp(Device.fTimeDelta,0.f,.05f));
        run.fp_eye_local.lerp(run.fp_eye_local,desired,blend);
        // Keep sub-centimetre-ish gait smoothing without ever letting a
        // dramatic lunge drag the eye back into the body or tail.
        Fvector lag;lag.sub(run.fp_eye_local,desired);
        const float length=lag.magnitude();
        if (length>.025f)
            run.fp_eye_local.mad(desired,lag,.025f/length);
    }
    Fvector world;
    owner.XFORM().transform_tiny(world,run.fp_eye_local);
    return world;
}

bool camera(CActor& actor, float fov)
{
    const auto* monster = resolve();
    if (!anchor(actor) || !monster)
        return false;
    const float size = run.camera_size;
    Fvector focus = monster->Position(), direction, up, back, camera_position;
    focus.y += size * .82f + .2f;
    float yaw = run.yaw;
    if (run.awakening_start)
    {
        const auto progress = std::clamp(float(Device.dwTimeGlobal - run.awakening_start) / 5000.f, 0.f, 1.f);
        yaw += 1.35f * progress * progress * (3.f - 2.f * progress);
    }
    direction.setHP(-yaw, run.pitch);
    back.invert(direction);
    up.set(0.f, 1.f, 0.f);
    auto* host = resolve_host();
    if (host && host->g_Alive() && monster->g_Alive())
        focus = host->eye_matrix.c;
    float distance = host ? 2.8f : 1.8f + size * 1.2f;
    auto& owner=host && host->g_Alive()?static_cast<CCustomMonster&>(*host):*const_cast<CCustomMonster*>(monster);
    // Avoid placing focus above a ceiling in cramped passages or when a
    // large mutant's rest-pose eye lies outside the physical capsule.
    Fvector safe_origin=owner.Position();safe_origin.y+=.12f;
    Fvector center_offset;center_offset.sub(focus,safe_origin);
    const float center_length=center_offset.magnitude();
    if(center_length>EPS_L)
    {
        center_offset.div(center_length);
        focus.mad(safe_origin,center_offset,camera_clearance(owner,safe_origin,center_offset,center_length,0.f));
    }
    FirstPersonBodyClearance fp_body;
    if (camera_first_person())
    {
        if (host)
        {
            run.fp_eye_valid=false;
            // Animated human eye stays the aim reference; only rendered camera
            // retracts when its forward near-plane overlaps nearby geometry.
            camera_position=focus;
            const float clearance=camera_clearance(owner,focus,direction,.18f,.08f);
            const float wanted=std::max(0.f,.18f-clearance);
            if(wanted>EPS_L)
                camera_position.mad(focus,back,camera_clearance(owner,focus,back,wanted,.08f));
        }
        else
        {
            Fvector head;
            bool anatomical=false;
            if (run.rat)
            {
                head=rat_first_person_eye(owner);
                anatomical=_valid(head);
            }
            else
                anatomical=anatomical_first_person_eye(owner,direction,head);
            if (anatomical)
            {
                // The true eye must be reachable from the real physical body
                // side. Keep the final V6 frustum and post-effector checks.
                // The foot-side ray bundle starts inside rising ground on slopes;
                // keep its validated side, but lift the anchor vertically into
                // the body's actual height before sweeping to the animated eye.
                // This does not move the actor and never crosses static geometry.
                const float anchor_rise=std::clamp(head.y-safe_origin.y-.06f,0.f,
                    std::max(.06f,size*.70f));
                if(anchor_rise>EPS_L)
                {
                    const Fvector world_up=Fvector().set(0.f,1.f,0.f);
                    Fvector raised;raised.mad(safe_origin,world_up,
                        camera_clearance(owner,safe_origin,world_up,anchor_rise,0.f,.015f));
                    if(evolution_camera_point_path_clear(safe_origin,raised))safe_origin=raised;
                }
                focus=safe_origin;
                fp_body.snapshot(owner,head);
                head=fp_body.outside(head);
            }
            else
            {
                // Unsupported/malformed live visual: retain the original
                // game-camera fallback rather than guessing a new anchor.
                Fvector forward;
                forward.setHP(-yaw,0.f);
                head.mad(monster->Position(),forward,run.eye_offset.z);
                head.y+=run.eye_offset.y;
            }
            // Keep a long snout/head offset on the near side of walls.
            Fvector offset;
            offset.sub(head, focus);
            const float length = offset.magnitude();
            if (length > EPS_L)
            {
                offset.div(length);
                // The old fixed 10cm bundle plus 12cm stand-off displaced
                // small eyes back into their own torso near obstacles. Keep
                // actual shell-ray protection, matched to anatomical scale;
                // the later full near-frustum CFORM SAT is still authoritative.
                const float radius=anatomical?std::clamp(size*.10f,.025f,.10f):.10f;
                const float skin=anatomical?std::clamp(size*.04f,.02f,.06f):.12f;
                head.mad(focus,offset,camera_clearance(owner,focus,offset,length,radius,skin));
            }
            camera_position = head;
            if (anatomical)
                focus=head; // precise safe anatomical focus for V6 near-volume sweep
        }
    }
    else
    {
        run.fp_eye_valid=false;
        distance=camera_clearance(owner,focus,back,distance,.14f);
        camera_position.mad(focus,back,distance);
    }

    Fvector camera_anchor=focus, camera_side=safe_origin;
    bool capture_cut_frame=false;
    Fvector capture_cut_contact{};
    // Fast physical camera transfer. The host's AI and normal controls are
    // blocked while entering, but its health stays vulnerable. No HUD on flight.
    if (controller_transition())
    {
        camera_anchor=actor.Cameras().Position();
        camera_side=camera_anchor;
        const float t=std::clamp(float(Device.dwTimeGlobal-run.controller_transition_start)/
            std::max(1.f,float(run.controller_transition_until-run.controller_transition_start)),0.f,1.f);
        Fvector goal=camera_position;
        Fvector contact=focus;
        float blend=controller_cinematic_ease(0.f,1.f,t);
        Fvector candidate;
        if (run.controller_transition_kind==1 && host)
        {
            // Approved reference v2 default: violent approach, short pause,
            // then close on the actual upper head. The final dark cut masks
            // the change from an external view to the captured human eyes.
            contact=host->eye_matrix.c;contact.y+=.08f;
            Fvector approach;approach.sub(contact,run.controller_transition_from).normalize_safe();
            Fvector near_face,end_face;
            near_face.mad(contact,approach,-1.05f);
            // The real hood/mask has thickness and a stock .20m near plane.
            // Stop the external contact shot outside it; blackout hides the
            // final jump to the true first-person eye rather than slicing skin.
            end_face.mad(contact,approach,-.55f);
            candidate.lerp(run.controller_transition_from,near_face,controller_cinematic_ease(.015f,.23f,t));
            candidate.lerp(candidate,end_face,controller_cinematic_ease(.35f,.91f,t));
            if(t>=.96f) candidate=end_face;
            const float decay=1.f-controller_cinematic_ease(.88f,.96f,t);
            const float shake=(.026f*controller_cinematic_bell(t,.19f,.13f)+
                .014f*controller_cinematic_bell(t,.58f,.24f))*decay;
            Fvector right;right.crossproduct(approach,Fvector().set(0.f,1.f,0.f)).normalize_safe();
            candidate.mad(right,std::sin(t*181.f)*shake);
            candidate.y+=std::sin(t*143.f+1.f)*shake*.65f;
            fov=std::max(40.f,fov+20.f*controller_cinematic_bell(t,.12f,.09f)-
                10.f*controller_cinematic_ease(.35f,.91f,t));
            // A successful line-of-sight capture does not guarantee that the
            // wider camera frustum can traverse the same portal. If the rapid
            // first approach truly stalls, retain collision and mask a
            // destination-side cut with a short, intentional blackout.
            if(!run.controller_cinematic_cut && t>=.30f && t<.35f &&
                camera_anchor.distance_to_sqr(contact)>3.f*3.f)
            {
                run.controller_cinematic_cut=true;
#ifndef MASTER_GOLD
                Msg("[EvolutionController] CINE_OCCLUSION_CUT scheduled host=%u distance=%.3f",
                    u32(host->ID()),camera_anchor.distance_to(contact));
#endif
            }
            if(run.controller_cinematic_cut && !run.controller_cinematic_cut_done && t>=.40f && t<=.48f)
            {
                capture_cut_frame=true;capture_cut_contact=contact;
                // The normal host camera already resolved focus from the
                // actual physical owner's side. A cut is not a swept flight:
                // the near-volume solver still validates that destination
                // independently, while full black masks the discrete change.
                camera_anchor=focus;camera_side=safe_origin;
                candidate=near_face;
            }
        }
        else
        {
            if (run.controller_transition_kind==3)
            {
                goal=run.controller_zombie_focus;contact=goal;
                blend=t<.5f?controller_cinematic_ease(0.f,.5f,t):1.f-controller_cinematic_ease(.5f,1.f,t);
                blend=.82f*blend;
            }
            else if(run.controller_transition_kind==2)
                blend=controller_cinematic_ease(0.f,.8f,t);
            candidate.lerp(run.controller_transition_from,goal,blend);
        }
        if(!capture_cut_frame)
        {
            // Capture follows the validated current camera waypoint rather
            // than recasting an immutable launch ray after every movement.
            // Keep the five-ray clearance and the full near-volume solver.
            const Fvector from=run.controller_transition_kind==1?camera_anchor:run.controller_transition_from;
            Fvector travel;travel.sub(candidate,from);
            const float len=travel.magnitude();
            if (len>EPS_L)
            {
                travel.div(len);
                candidate.mad(from,travel,camera_clearance(owner,from,travel,len,.12f));
            }
        }
        camera_position=candidate;
        if (run.controller_transition_kind==1 || run.controller_transition_kind==3)
            direction.sub(contact,camera_position).normalize_safe();
        else
            direction.lerp(run.controller_transition_dir,direction,blend).normalize_safe();
        const float shake=(run.controller_transition_kind==1?
            (.026f*controller_cinematic_bell(t,.19f,.13f)+.014f*controller_cinematic_bell(t,.58f,.24f))*
            (1.f-controller_cinematic_ease(.88f,.96f,t)):(1.f-t)*.035f);
        direction.y+=std::sin(t*73.f)*shake;
        direction.x+=std::cos(t*51.f)*shake;
        direction.normalize_safe();
        if(run.controller_transition_kind!=1) fov+=std::sin(t*PI)*8.f;
    }
    // The FOV/aspect are inertial even with rigid position/direction: use the
    // larger current/destination frustum and the narrower aspect so the entire
    // actual near rectangle fits during resize, mode switches and psi flight.
    const float collision_fov=std::max(fov,actor.Cameras().Fov());
    const float viewport_aspect=Device.fHeight_2/std::max(1.f,Device.fWidth_2);
    const float collision_aspect=std::min(viewport_aspect,actor.Cameras().Aspect());
    const Fvector previous_eye=actor.Cameras().Position();
    const Fvector previous_dir=actor.Cameras().Direction(), previous_up=actor.Cameras().Up();
    // Stock 20cm near plane slices through animal neck/chest geometry
    // even in open air. A scale-appropriate 3.5--6cm near plane is scoped
    // to the actual render-only mutant body; human HUD/3P/transfer unchanged.
    // The SAT receives the SAME near value as the rendered projection.
    const bool native_body_fp=camera_first_person() && !host && !controller_transition() &&
        first_person_model(owner);
    const float optical_near=native_body_fp?std::clamp(size*.06f,.035f,.06f):VIEWPORT_NEAR;
    auto placement=evolution_camera_constrain(camera_side,camera_anchor,camera_position,
        previous_eye,direction,up,collision_fov,collision_aspect,optical_near);
    if(capture_cut_frame && (!placement.valid || placement.eye.distance_to_sqr(capture_cut_contact)>2.5f*2.5f))
    {
        // Never publish an invalid target-side pose. Retry only while full
        // black is active; otherwise the original safe path continues.
        capture_cut_frame=false;
        camera_side=previous_eye;camera_anchor=previous_eye;
        direction=previous_dir;up=previous_up;
        placement=evolution_camera_constrain(camera_side,camera_anchor,previous_eye,
            previous_eye,direction,up,collision_fov,collision_aspect,optical_near);
    }
    camera_position=placement.eye;
    auto& level_camera = run.level->Cameras();
    const float far_plane = g_pGamePersistent->Environment().CurrentEnv.far_plane;
    // Keep the neutral aspect multiplier across frames. Update() derives
    // the screen aspect directly from the viewport.
    constexpr auto flags = CCameraBase::flPositionRigid | CCameraBase::flDirectionRigid;
    actor.Cameras().Update(camera_position, direction, up, fov, 1.f, far_plane, flags);
    level_camera.Update(camera_position, direction, up, fov, 1.f, far_plane, flags);
    if (!level_camera.GetCamEffector(cefDemo) && !level_camera.GetCamEffector(cefAnsel))
    {
        // The camera manager has now processed all camera effectors. They can
        // translate and rotate the actual rendered eye after our first sweep.
        // Correct this final pose using the real roll, FOV and viewport aspect.
        auto& actual=actor.Cameras();
        Fvector actual_dir=actual.Direction(), actual_up=actual.Up();
        const auto actual_volume=evolution_camera_volume(actual_dir,actual_up,actual.Fov(),actual.Aspect(),placement.near_plane);
        static thread_local CDB::COLLIDER final_collider;
        EvolutionCameraPlacement final_pose={actual.Position(),placement.near_plane,
            evolution_camera_valid(actual_volume,actual.Position(),camera_side,final_collider)};
        if(!final_pose.valid)
            final_pose=evolution_camera_constrain(camera_side,camera_anchor,actual.Position(),
                previous_eye,actual_dir,actual_up,actual.Fov(),actual.Aspect(),placement.near_plane);
        if(capture_cut_frame && (!final_pose.valid || final_pose.eye.distance_to_sqr(capture_cut_contact)>2.5f*2.5f))
        {
            // Post-effectors can also change the pose. Commit the cut only if
            // the FINAL real camera is valid on the selected target side.
            capture_cut_frame=false;camera_side=previous_eye;camera_anchor=previous_eye;
            actual_dir=previous_dir;actual_up=previous_up;
            final_pose=evolution_camera_constrain(camera_side,camera_anchor,previous_eye,
                previous_eye,actual_dir,actual_up,actual.Fov(),actual.Aspect(),placement.near_plane);
        }
        if(capture_cut_frame && final_pose.valid)
        {
            run.controller_cinematic_cut_done=true;
#ifndef MASTER_GOLD
            Msg("[EvolutionController] CINE_OCCLUSION_CUT applied host=%u valid destination distance=%.3f",
                host?u32(host->ID()):u32(-1),final_pose.eye.distance_to(capture_cut_contact));
#endif
        }
        if(!final_pose.valid && !controller_transition())
        {
            // If all current poses fail, retain a still-valid previous view
            // rather than showing the back side of the wall for one frame.
            const auto prior_volume=evolution_camera_volume(previous_dir,previous_up,actual.Fov(),actual.Aspect(),.025f);
            if(evolution_camera_valid(prior_volume,previous_eye,camera_side,final_collider))
            {
                final_pose={previous_eye,.025f,true};
                actual_dir=previous_dir; actual_up=previous_up;
            }
        }
        if(native_body_fp && final_pose.valid && fp_body.count)
        {
            // An effector or a wall retraction may move the final camera
            // inside retained skin. Correct only when the replacement and
            // its entire swept near volume stay on the physical body side.
            // Try the eye point first, then the real near volume. Prefer a
            // locally smaller near plane over a conspicuous camera displacement.
            // Only choose a pose which reduces self overlap AND passes the
            // existing world SAT and swept-volume tests with that same near.
            const auto body_volume=[&](float near_plane)
            {
                auto v=evolution_camera_volume(actual_dir,actual_up,actual.Fov(),actual.Aspect(),near_plane);
                v.half.x-=.035f;v.half.y-=.035f;v.half.z-=.035f;
                return v;
            };
            for(const float near_plane:{final_pose.near_plane,std::min(final_pose.near_plane,.025f)})
            {
                const auto world_volume=evolution_camera_volume(actual_dir,actual_up,
                    actual.Fov(),actual.Aspect(),near_plane);
                const auto own_volume=body_volume(near_plane);
                const Fvector point=fp_body.outside(final_pose.eye);
                const Fvector expanded=fp_body.outside(point,&own_volume);
                const float original_overlap=fp_body.near_overlap(final_pose.eye,body_volume(final_pose.near_plane));
                Fvector best=final_pose.eye;
                float best_score=original_overlap;
                bool accepted=false;
                for(const auto& proposal:{final_pose.eye,point,expanded})
                {
                    const float score=fp_body.near_overlap(proposal,own_volume);
                    if(score>best_score || !_valid(proposal))continue;
                    if(!evolution_camera_valid(world_volume,proposal,camera_side,final_collider) ||
                        evolution_camera_sweep(world_volume,final_pose.eye,proposal,final_collider)<.999f)continue;
                    if(score+1.e-7f<best_score || (!accepted && proposal.distance_to_sqr(final_pose.eye)<.000001f))
                    {best=proposal;best_score=score;accepted=true;}
                }
                if(accepted && (best_score+1.e-7f<original_overlap || near_plane==final_pose.near_plane))
                {final_pose.eye=best;final_pose.near_plane=near_plane;}
                if(best_score<1.e-7f)break;
            }
        }
        // Keep nearly vertical view in front of the live head pivot instead
        // of looking from behind the retained neckline, for the two proved
        // failures only: bloodsucker -6.3cm (earlier -10cm), tushkano
        // -4.8/-6.7cm during uphill sprint. Other forms unchanged.
        if(native_body_fp && final_pose.valid && fp_body.fp_forward_valid && actual_dir.y<-.90f)
        {
            Fvector horizontal=actual_dir;
            horizontal.y=0.f;
            const float length=horizontal.magnitude();
            if(std::isfinite(length) && length>.005f)
            {
                horizontal.div(length);
                if(horizontal.dotproduct(fp_body.fp_forward_face)>.60f)
                {
                    Fvector relative;relative.sub(final_pose.eye,fp_body.fp_forward_head);
                    const float forward=relative.dotproduct(fp_body.fp_forward_face);
                    const float weight=std::clamp((-actual_dir.y-.90f)/.08f,0.f,1.f);
                    const float correction=std::clamp(fp_body.fp_forward_goal-forward,0.f,fp_body.fp_forward_limit)*weight;
                    if(correction>EPS_L)
                    {
                        const auto world_volume=evolution_camera_volume(actual_dir,actual_up,
                            actual.Fov(),actual.Aspect(),final_pose.near_plane);
                        auto own_volume=world_volume;
                        own_volume.half.x-=.035f;own_volume.half.y-=.035f;own_volume.half.z-=.035f;
                        const float self_overlap=fp_body.near_overlap(final_pose.eye,own_volume);
                        const float anchor_budget=std::max(fp_body.limit*fp_body.limit,
                            final_pose.eye.distance_to_sqr(fp_body.anatomical_anchor));
                        // Both full and reduced proposals must independently
                        // pass exactly the existing world SAT and swept-volume
                        // gates; wall safety wins if there is no safe space.
                        for(const float fraction:{1.f,.5f,.25f})
                        {
                            Fvector proposed;proposed.mad(final_pose.eye,fp_body.fp_forward_face,correction*fraction);
                            if(!_valid(proposed) ||
                                proposed.distance_to_sqr(fp_body.anatomical_anchor)>anchor_budget ||
                                fp_body.near_overlap(proposed,own_volume)>self_overlap+1.e-7f)
                                continue;
                            if(!evolution_camera_valid(world_volume,proposed,camera_side,final_collider) ||
                                evolution_camera_sweep(world_volume,final_pose.eye,proposed,final_collider)<.999f)
                                continue;
                            final_pose.eye=proposed;
                            break;
                        }
                    }
                }
            }
        }
        run.evolution_camera_pose_valid=final_pose.valid;
        actual.ApplyEvolutionCollision(final_pose.eye,actual_dir,actual_up,final_pose.near_plane);
        actual.ApplyDevice();
    }
    return true;
}

void update_body(CCustomMonster& monster)
{
    if ((!possessed(monster) && !controlled_stalker(monster)) || !monster.g_Alive())
        return;
    auto* control = movement(monster);
    if (!control || !control->CharacterExist())
        return;
    if (ph_step_defer::DeferForObject(ph_step_defer::Kind::Object, monster.ID(), [](IGameObject& owner)
    {
        if (auto* body = smart_cast<CCustomMonster*>(&owner))
            update_body(*body);
    }))
        return;

    if (auto* host = smart_cast<CAI_Stalker*>(&monster); host && controlled_stalker(monster))
    {
        Fvector forward, right, direction, velocity, position;
        float host_body_yaw=run.yaw;
        if(controller_transition_impl()==1 && run.controller_cinematic_face_turn)
        {
            const float q=std::clamp(float(Device.dwTimeGlobal-run.controller_transition_start)/
                float(controller_capture_flight_ms),0.f,1.f);
            host_body_yaw=run.controller_cinematic_initial_yaw+
                angle_normalize_signed(run.yaw-run.controller_cinematic_initial_yaw)*controller_cinematic_ease(0.f,.20f,q);
        }
        forward.setHP(-host_body_yaw, 0.f);
        right.set(forward.z, 0.f, -forward.x);
        direction.set(0.f, 0.f, 0.f);
        if (!dialog_shown() && !controller_transition())
        {
            direction.mad(forward, float(run.movement[0]) - float(run.movement[1]) - run.controller_movement.y);
            direction.mad(right, float(run.movement[3]) - float(run.movement[2]) + run.controller_movement.x);
        }
        const bool moving = direction.square_magnitude() > EPS_S;
        const bool transition=controller_transition()!=0;
        const u32 wanted_box=run.host_crouch && !transition?1:0;
        if(control->BoxID()!=wanted_box && !transition)control->ActivateBoxDynamic(wanted_box);
        const bool crouched=control->BoxID()==1;
        const bool walking=run.host_walk || run.host_zoom || crouched;
        bool running=!walking && (run.host_sprint || run.movement[4] || run.controller_movement.y<-.95f);
        // Adapt the existing actor condition settings to the actual STALKER's
        // real power, weight and sprint thresholds (never the hidden actor).
        auto& condition=host->conditions();
        const pcstr cfg=READ_IF_EXISTS(pSettings,r_string,"actor","condition_sect","actor_condition");
        const float dt=std::clamp(Device.fTimeDelta,0.f,.1f);
        const float power=condition.GetPower();
        const float begin=READ_IF_EXISTS(pSettings,r_float,cfg,"cant_sprint_power_begin",.1f);
        const float end=READ_IF_EXISTS(pSettings,r_float,cfg,"cant_sprint_power_end",.3f);
        if (power<=begin) run.controller_host_exhausted=true;
        else if (power>=end) run.controller_host_exhausted=false;
        running=running && !run.controller_host_exhausted;
        if (moving && running)
        {
            float weight=host->inventory().TotalWeight();
            if (auto* weapon=smart_cast<CWeapon*>(run.level->Objects.net_Find(run.host_weapon));
                weapon && weapon->H_Parent()==run.actor)
                weight+=weapon->Weight();
            for (u16 id:run.controller_ammo)
                if(auto* ammo=smart_cast<CWeaponAmmo*>(run.level->Objects.net_Find(id));ammo && ammo->H_Parent()==run.actor)
                    weight+=ammo->Weight();
            const float capacity=host->inventory().GetMaxWeight()>1.f?host->inventory().GetMaxWeight():
                READ_IF_EXISTS(pSettings,r_float,cfg,"max_walk_weight",50.f);
            const float ratio=weight/std::max(1.f,capacity);
            const float overweight=ratio>1.f?READ_IF_EXISTS(pSettings,r_float,cfg,"overweight_walk_k",1.f):1.f;
            const float spend=(READ_IF_EXISTS(pSettings,r_float,cfg,"walk_power",0.f)+
                READ_IF_EXISTS(pSettings,r_float,cfg,"walk_weight_power",0.f)*ratio*overweight)*
                READ_IF_EXISTS(pSettings,r_float,cfg,"sprint_k",1.f)*dt*run.controller_host_power;
            condition.SetPower(power-spend);
        }
        else
            condition.SetPower(power-READ_IF_EXISTS(pSettings,r_float,cfg,"stand_power",0.f)*dt);
        // W = ordinary run, Shift = walk; rebindable sprint action toggles sprint.
        const float walk=2.f;
        const float run_speed=walk*READ_IF_EXISTS(pSettings,r_float,"actor","run_coef",1.9f);
        const float sprint_speed=run_speed*READ_IF_EXISTS(pSettings,r_float,"actor","sprint_koef",2.2f);
        const float speed=moving?(running?sprint_speed:walking?walk:run_speed)*
            (crouched?READ_IF_EXISTS(pSettings,r_float,"actor","crouch_coef",.45f):1.f)*
            std::min(direction.magnitude(),1.f):0.f;
        direction.normalize_safe();
        // Velocity alone leaves the AI capsule's acceleration stale, so the
        // physics solver treats a walking host as uncontrolled and applies
        // idle friction. Use the same directional motor as a human actor;
        // Calculate derives velocity limit from |accel| / 10 and keeps real
        // slope normals, collisions, gravity and inertia in the physics solver.
        Fvector acceleration;acceleration.mul(direction,10.f*speed);
        control->Calculate(acceleration,forward,0.f,0.f,dt,false);
        if(transition || !moving)
        {
            // No residual cinematic or released-input drift. Keep gravity.
            control->GetCharacterVelocity(velocity);
            control->SetVelocity(0.f,velocity.y,0.f);
        }
        control->EnableCharacter();
        control->GetCharacterPosition(position);
        host->XFORM().setHPB(-host_body_yaw, 0.f, 0.f);
        host->XFORM().translate_over(position);
        auto& head = host->movement().m_head;
        head.current.yaw = head.target.yaw = host_body_yaw;
        head.current.pitch = head.target.pitch = -run.pitch;
        host->eye_matrix.setHPB(-host_body_yaw, run.pitch, 0.f);
        host->eye_matrix.c.set(position.x,position.y+(crouched?1.05f:1.6f),position.z);
        auto* bones = smart_cast<IKinematics*>(host->Visual());
        if (bones && host->eye_bone >= 0 && host->eye_bone < bones->LL_BoneCount())
        {
            Fvector eye;
            host->XFORM().transform_tiny(eye, bones->LL_GetTransform(u16(host->eye_bone)).c);
            if (eye.distance_to_sqr(position) < 4.5f)
            {
                // The old standing eye bone is still visible during the first
                // frames of the crouch animation. Never put the camera above
                // the new fitted capsule before bone animation catches up.
                if(crouched)eye.y=std::clamp(eye.y,position.y+.70f,position.y+1.12f);
                host->eye_matrix.c = eye;
            }
        }
        // Actor-driven NPC bypasses AI movement; synchronize both animation states.
        auto& move=host->movement();
        const auto body_state=crouched?MonsterSpace::eBodyStateCrouch:MonsterSpace::eBodyStateStand;
        const auto move_type=!moving?MonsterSpace::eMovementTypeStand:
            walking?MonsterSpace::eMovementTypeWalk:MonsterSpace::eMovementTypeRun;
        move.SetEvolutionPlayerMotion(body_state,move_type,speed);
        move.m_body.current.yaw=move.m_body.target.yaw=host_body_yaw;
        move.set_desirable_speed(speed);
        host->m_fCurSpeed = speed;
        host->SelectAnimation(forward, direction, speed);
        // Hidden anchor remains stationary; only HUD movement state mirrors host.
        u32 state=crouched?u32(mcCrouch):0u;
        if(walking)state|=mcAccel;
        if(running && moving)state|=mcSprint;
        if(moving)
        {
            const float f=direction.dotproduct(forward),r=direction.dotproduct(right);
            if(f>.1f)state|=mcFwd;else if(f<-.1f)state|=mcBack;
            if(r>.1f)state|=mcRStrafe;else if(r<-.1f)state|=mcLStrafe;
        }
        const u32 prev=run.actor->GetBodyState();
        run.actor->SetBodyState(state);run.actor->SetWishfulBodyState(state);
        if(prev!=state)
        {
            if(g_player_hud[0])g_player_hud[0]->OnMovementChanged(state&mcSprint?mcSprint:(state&mcAnyMove)?mcAnyMove:ACTOR_DEFS::EMoveCommand(0));
            if(g_player_hud[1])g_player_hud[1]->OnMovementChanged(state&mcSprint?mcSprint:(state&mcAnyMove)?mcAnyMove:ACTOR_DEFS::EMoveCommand(0));
        }
        return;
    }

    if (run.polter_lightning_until && !polter_lightning_active(monster))
        stop_polter_lightning(monster);
    if (polter_lightning_active(monster))
    {
        // Real physics character remains collidable. Looking up/down steers
        // altitude. No SetPosition, disabled collisions or mesh teleport.
        const bool allowed=!run.blocked && !dialog_shown() && !before(run.feed_end);
        Fvector forward,right,flat,desired,velocity,position;
        forward.setHP(-run.yaw,run.pitch);
        flat.setHP(-run.yaw,0.f);right.set(flat.z,0.f,-flat.x);
        desired.set(0.f,0.f,0.f);
        if (allowed)
        {
            desired.mad(forward,float(run.movement[0])-float(run.movement[1])-run.controller_movement.y);
            desired.mad(right,float(run.movement[3])-float(run.movement[2])+run.controller_movement.x);
        }
        const float amount=std::min(1.f,desired.magnitude());
        const bool fast=run.movement[4] || run.polter_accel_key || run.controller_movement.y<-.95f;
        desired.normalize_safe();desired.mul(amount*(fast?polter_lightning_sprint:polter_lightning_speed));
        control->GetCharacterPosition(position);
        // Keep the cloud near terrain: ascend and descend at will in a finite
        // corridor, without soaring above the map or permanent hovering.
        collide::rq_result floor;
        Fvector origin=position;origin.y+=.4f;
        const bool ground=run.level && run.level->ObjectSpace.RayPick(origin,Fvector().set(0.f,-1.f,0.f),
            4.8f,collide::rqtStatic,floor,&monster);
        if(allowed && (!ground || floor.range>=4.5f)) desired.y=std::min(desired.y,-1.5f);
        else desired.y=std::clamp(desired.y,-3.0f,3.0f);
        if(!allowed) desired.set(0.f,0.f,0.f);
        run.polter_flight_fast=fast;
        run.polter_flight_requested=std::sqrt(desired.x*desired.x+desired.z*desired.z);
        control->GetCharacterVelocity(velocity);
        run.polter_flight_actual=std::sqrt(velocity.x*velocity.x+velocity.z*velocity.z);
        control->EnableCharacter();
        control->SetVelocity(desired);
        control->GetCharacterVelocity(velocity);
        run.movement_speed=std::sqrt(velocity.x*velocity.x+velocity.z*velocity.z);
        control->GetCharacterPosition(position);
        if(_valid(position))
        {
            monster.XFORM().setHPB(-run.yaw,0.f,0.f);
            monster.XFORM().translate_over(position);
            // Flight is an explicit aim-led ability, not ordinary locomotion.
            // Retain its final orientation when returning to grounded idle.
            if(!run.first_person)
            {
                run.movement_facing_heading=-run.yaw;
                run.movement_facing_valid=true;
            }
        }
        run.current_motion=amount>EPS_L?(fast?Motion::Run:Motion::Walk):Motion::Idle;
        return;
    }

    const bool burer_holding=run.burer_tele_phase==BurerTelePhase::Held;
    const bool can_move = !controller_transition() && !run.host && !run.blocked && !dialog_shown() && !before(run.feed_end) && !before(run.stun_until) &&
        !before(run.burer_release_until) && run.burer_tele_phase!=BurerTelePhase::AwaitPrepare && run.burer_tele_phase!=BurerTelePhase::Preparing;
    const bool attacking = before(run.attack_end) && !burer_holding;
    const bool dashing = can_move && before(run.dash_end);
    Fvector forward, right, direction, velocity, position;
    forward.setHP(-run.yaw, 0.f);
    right.set(forward.z, 0.f, -forward.x);
    direction.set(0.f, 0.f, 0.f);
    if (can_move && !attacking)
    {
        direction.mad(forward, float(run.movement[0]) - float(run.movement[1]) - run.controller_movement.y);
        direction.mad(right, float(run.movement[3]) - float(run.movement[2]) + run.controller_movement.x);
    }
    if (dashing)
        direction.setHP(-run.dash_yaw, 0.f);
    if (burer_holding && (!run.burer_held_kept || run.burer_hold_mobility<=0.f)) direction.set(0.f,0.f,0.f);
    const bool moving = direction.square_magnitude() > EPS_S;
    const bool running = moving && (run.movement[4] || run.controller_movement.y < -.95f);
    if (burer_holding)
        if (auto* burer=smart_cast<CBurer*>(&monster))
        {
            if (moving && run.special_animation) {burer->anim().clear_override_animation();run.special_animation=false;}
            else if (!moving && !run.special_animation) special_animation(monster,eAnimTelekinesis,1,900);
        }
    const float movement_scale = std::min(direction.magnitude(), 1.f);
    float heading = 0.f, pitch = 0.f, bank = 0.f;
    monster.XFORM().getHPB(heading, pitch, bank);
    float target_heading = heading;
    bool directed=false;
    if (dashing)
    {target_heading=-run.dash_yaw;directed=true;}
    else if (attacking || (!moving && ((run.first_person && (run.aiming || run.rat)) ||
        run.selecting_host || (burer_holding && run.aiming))))
    {
        // Explicit combat/aim and first-person retain the existing view-led
        // orientation; ordinary third-person mouse look is not combat aim.
        target_heading=-run.yaw;directed=true;
    }
    else if (moving)
    {target_heading=direction.getH();directed=true;}
    else if (!run.first_person && can_move && run.movement_facing_valid)
        target_heading=run.movement_facing_heading;
    if(!run.first_person && directed)
    {
        // Keep the most recent real locomotion/explicit combat direction,
        // never the intermediate heading on the final released-input frame.
        run.movement_facing_heading=target_heading;
        run.movement_facing_valid=true;
    }
    // Keep the original rapid combat/FP/dash step AND the original step
    // consumed by chimera speed recovery below. Only ordinary TP body-facing
    // is eased; the requested physical movement vector is never interpolated.
    const float turn_factor=monster.cNameSect()=="gigant_normal" && !attacking ? run.giant_turn : 1.f;
    const float turn_step=11.f*std::clamp(Device.fTimeDelta,0.f,.05f)*turn_factor;
    const float turn=angle_normalize_signed(target_heading-heading);
    const bool fresh_turn_frame=run.third_turn_frame!=Device.dwFrame;
    float turn_dt=0.f;
    if(fresh_turn_frame)
    {
        // Use the elapsed frame clock rather than smoothed game delta. A
        // deferred physics update may re-enter this frame; it may not turn
        // twice. Clamp long stalls rather than skipping a visual pose.
        turn_dt=run.third_turn_frame==u32(-1)?std::clamp(Device.fTimeDeltaReal,0.f,.05f):
            std::clamp(float(Device.dwTimeGlobal-run.third_turn_at)*.001f,0.f,.05f);
        run.third_turn_frame=Device.dwFrame;run.third_turn_at=Device.dwTimeGlobal;
    }
    const bool ordinary_tp=can_move && !run.first_person && !dashing && !attacking &&
        !run.selecting_host && !burer_holding;
    if(ordinary_tp)
    {
        if(_abs(turn)<.0005f)
        {
            heading=target_heading;run.third_turn_velocity=0.f;
        }
        else if(turn_dt>0.f)
        {
            // Accelerate gently into each turn, brake as the requested yaw
            // approaches, and reverse through zero when zigzagging. Ordinary
            // movement remains immediate; only anatomical yaw has inertia.
            const float max_speed=7.5f*turn_factor;
            const float acceleration=72.f*turn_factor;
            const float deceleration=85.f*turn_factor;
            const float direction_sign=turn>=0.f?1.f:-1.f;
            const float desired_speed=direction_sign*std::min(max_speed,_sqrt(2.f*deceleration*_abs(turn)));
            const float previous=run.third_turn_velocity;
            const bool braking=previous*desired_speed<0.f || _abs(desired_speed)<_abs(previous);
            const float budget=(braking?deceleration:acceleration)*turn_dt;
            run.third_turn_velocity=previous+std::clamp(desired_speed-previous,-budget,budget);
            const float step=(previous+run.third_turn_velocity)*.5f*turn_dt;
            if(step*turn>0.f && _abs(step)>=_abs(turn))
            {heading=target_heading;run.third_turn_velocity=0.f;}
            else heading=angle_normalize_signed(heading+step);
        }
    }
    else
    {
        run.third_turn_velocity=0.f;
        heading=angle_normalize_signed(heading+std::clamp(turn,-turn_step,turn_step));
    }
    direction.normalize_safe();
    const float base_speed = std::clamp(monster.Radius() * 1.6f + 1.f, 1.4f, 3.6f);
    float speed = base_speed * (dashing ? 2.9f : running ? 1.85f : 1.f);
    if (dashing && run.dash_speed > 0.f)
        speed = run.dash_speed;
    if(dashing && run.chimera_jump_kind)
        speed=std::min(speed,std::max(0.f,run.chimera_limit-run.chimera_travel)/std::max(.001f,Device.fTimeDelta));
    if (!run.rat && !dashing)
        if (auto* base = smart_cast<CBaseMonster*>(&monster))
        {
            const auto gait = running ? MonsterMovement::eVelocityParameterRunNormal :
                MonsterMovement::eVelocityParameterWalkNormal;
            const float natural_speed = base->move().get_velocity(gait).velocity.linear;
            if (natural_speed > .1f)
                speed = natural_speed;
        }
    control->GetCharacterVelocity(velocity);
    if (run.stats_configured && !dashing)
        speed = running ? run.sprint_speed : run.walk_speed;
    if (run.rat && !dashing)
    {
        const float walk=run.stats_configured?run.walk_speed:.54f;
        const float sprint=run.stats_configured?run.sprint_speed:5.f;
        speed=running?sprint:run.rat_slow_walk?walk:walk*(1.45f/.54f);
    }
    if (monster.cNameSect()=="snork_normal" && !dashing)
    {
        if (!attacking && moving && !running && grounded(monster,*control)) speed*=run.snork_walk;
        const float slow=std::max(0.f,run.snork_slow_peak-float(Device.dwTimeGlobal-run.snork_slow_at)*.001f/run.snork_slow_time_factor);
        speed*=1.f-slow;
    }
    if (!(run.stats_configured && !dashing) && run.profile.ability == Ability::Stomp)
        speed = std::min(speed, running ? 2.6f : 1.4f);
    if (monster.cNameSect()=="zombie_normal" && !dashing)
        speed*=1.f-zombie_slow_value();
    if (monster.cNameSect()=="m_controller_normal" && !dashing)
    {
        const float elapsed=float(Device.dwTimeGlobal-run.controller_slow_at)*.001f;
        const float slow=std::max(0.f,run.controller_slow-elapsed/std::max(.01f,run.controller_slow_time));
        speed*=1.f-slow;
    }
    speed *= movement_scale;
    if(monster.cNameSect()=="chimera_normal")
    {
        const auto now=Device.dwTimeGlobal;
        if(!running||dashing||attacking||!can_move)
        {
            run.chimera_run_since=0;run.chimera_turn_accel=false;run.chimera_turn_requested_speed=0.f;run.chimera_turn_factor=1.f;
        }
        else
        {
            if(!run.chimera_run_since)run.chimera_run_since=now;
            const float projected=std::clamp(velocity.dotproduct(direction),0.f,speed);
            // Real heading change leaves a smaller forward component along the new heading.
            // Recover from that measured physical component with the original native
            // chimera Accel_Aggressive (9.5 m/s^2) rather than snapping velocity.
            if(_abs(turn)>turn_step && projected<speed-.05f && !run.chimera_turn_accel)
            {
                run.chimera_turn_accel=true;
                run.chimera_turn_requested_speed=projected;
                run.chimera_turn_factor=now-run.chimera_run_since>=2000?run.chimera_turn_recovery:1.f;
            }
            if(run.chimera_turn_accel)
            {
                const float accel=pSettings->r_float(monster.cNameSect(),"Accel_Aggressive");
                if(accel>.001f)
                {
                    const float base_target_speed=speed;
                    // Accumulate commanded acceleration, not one frame of
                    // measured velocity. At rest on uneven terrain friction
                    // can keep projected near zero; the old feedback cap
                    // therefore locked the chimera in place at high FPS.
                    run.chimera_turn_requested_speed=std::min(speed,
                        run.chimera_turn_requested_speed+accel*std::clamp(Device.fTimeDelta,0.f,.05f)/run.chimera_turn_factor);
                    speed=run.chimera_turn_requested_speed;
                    if(speed>=base_target_speed-.01f)
                    {
                        run.chimera_turn_accel=false;run.chimera_turn_factor=1.f;
                        run.chimera_turn_requested_speed=0.f;
                    }
                }
            }
        }
    }
    if (burer_holding) speed*=run.burer_held_kept?run.burer_hold_mobility:0.f;
    run.movement_speed = std::clamp(velocity.dotproduct(direction), 0.f, speed);
    direction.mul(speed);
    if (monster.cNameSect()=="gigant_normal" && run.stats_configured)
    {
        // Controlled giant follows the stock creature Accel_Calm/Aggressive rate,
        // matching CControlMovement::update_frame rather than snapping velocity.
        const float dt=std::max(0.f,Device.fTimeDelta);
        const bool gait=running || (!moving && run.giant_last_running);
        if (moving) run.giant_last_running=running;
        if (!can_move || attacking)
            run.giant_drive_velocity.set(0.f,0.f,0.f);
        else
        {
            const float stock_accel=pSettings->r_float(monster.cNameSect(),gait?"Accel_Aggressive":"Accel_Calm");
            const float accel=(gait?stock_accel:std::max(stock_accel,3.8f))/run.giant_accel_factor;
            if(!gait && moving && direction.square_magnitude()>EPS_S)
            {
                // A heavy walk retains its stock longitudinal acceleration,
                // but turning must not spend that budget reversing the entire
                // velocity vector. Bound angular steering independently so
                // repeated player turns can actually change course.
                const float target_speed=direction.magnitude();
                const float current_speed=run.giant_drive_velocity.magnitude();
                const float target_angle=direction.getH();
                const float current_angle=current_speed>EPS_L?run.giant_drive_velocity.getH():target_angle;
                const float angle_delta=angle_normalize_signed(target_angle-current_angle);
                const float angular_step=5.f*std::clamp(dt,0.f,.05f);
                const float new_angle=angle_normalize_signed(current_angle+
                    std::clamp(angle_delta,-angular_step,angular_step));
                const float speed_delta=std::clamp(target_speed-current_speed,-accel*dt,accel*dt);
                run.giant_drive_velocity.setHP(new_angle,0.f);
                run.giant_drive_velocity.mul(current_speed+speed_delta);
            }
            else
            {
                Fvector delta;delta.sub(direction,run.giant_drive_velocity);
                const float distance=delta.magnitude();
                if (distance<=accel*dt || distance<=EPS_L) run.giant_drive_velocity=direction;
                else run.giant_drive_velocity.mad(delta,accel*dt/distance);
            }
        }
        direction=run.giant_drive_velocity;
        // Native Actor.cpp decays hit-slow linearly by dt; the perk changes only duration.
        run.giant_hit_slow=std::max(0.f,run.giant_hit_slow-dt/run.giant_stun_factor);
        direction.mul(1.f-run.giant_hit_slow);
        run.movement_speed=std::sqrt(velocity.x*velocity.x+velocity.z*velocity.z);
    }
    if (monster.cNameSect()=="m_poltergeist_normal_tele" && run.polter_motion_configured)
    {
        // CControlMovement::update_frame uses stock velocity_lerp with configured
        // Accel_Calm/Aggressive. Mirror the bounded delta for the horizontal
        // drive vector, so direction changes also require braking/reacceleration.
        const float dt=std::max(0.f,Device.fTimeDelta);
        const bool gait=running || (!moving && run.polter_last_running);
        if (moving) run.polter_last_running=running;
        if (!can_move || attacking)
            run.polter_drive_velocity.set(0.f,0.f,0.f);
        else
        {
            const float accel=(gait?run.polter_accel_run:run.polter_accel_calm)/run.polter_inertia;
            Fvector delta;delta.sub(direction,run.polter_drive_velocity);
            const float len=delta.magnitude();
            if (len<=accel*dt || len<=EPS_L) run.polter_drive_velocity=direction;
            else run.polter_drive_velocity.mad(delta,accel*dt/len);
        }
        direction=run.polter_drive_velocity;
        run.movement_speed=std::sqrt(velocity.x*velocity.x+velocity.z*velocity.z);
    }
    direction.y = velocity.y;
    Fvector ground_assist_floor;
    bool ground_assist_floor_valid=false;
    if (can_move && !burer_holding)
    {
        Fvector& ground=ground_assist_floor;
        const bool jump_requested = before(run.jump_request) || (dashing && run.dash_jump);
        const bool step_possible = moving && !dashing && !before(run.step_time);
        if ((jump_requested || step_possible) && (ground_assist_floor_valid=ground_under_feet(monster,*control,ground,!jump_requested && !dashing)))
        {
            if (jump_requested && !before(run.jump_time))
            {
                // In-place V14 jump pose, physical height from JumpV.
                direction.y = dashing ? run.dash_jump_speed : run.rat ?
                    std::clamp(physics_world()->Gravity()*.32f,2.f,6.25f) : 6.25f;
                control->JumpV(direction);
                run.jump_time = Device.dwTimeGlobal + (run.rat?1067u:450u);
                run.jump_request = 0;
                run.dash_jump = false;
            }
            else if (step_possible && !jump_requested && !attacking &&
                !before(run.jump_time) && !before(run.step_probe_at))
            {
                // A short throttling interval keeps added side/clearance rays
                // out of every render frame. At ordinary running speeds this
                // is shorter than one wheel radius of physical travel.
                run.step_probe_at=Device.dwTimeGlobal+25u;
                const float rise=step_rise(monster,*control,ground,direction);
                if(rise>0.f)
                {
                    // Automatic movement aids need only clear the actual
                    // small step. Manual jump and dash retain their V15 height.
                    direction.y=_sqrt(2.f*physics_world()->Gravity()*(rise+.08f));
                    control->JumpV(direction);
                    run.step_time=Device.dwTimeGlobal+350u;
                }
            }
        }
    }
    if (!dashing)
        run.dash_jump = false;
    control->EnableCharacter();
    const bool burer_mobile_hold=burer_holding && run.burer_held_kept &&
        run.burer_hold_mobility>0.f && can_move;
    if (!burer_mobile_hold)
        restore_burer_hold_drive(monster);
    // Keep ordinary air, jump, charge, attack, shield/telekinesis and Burer
    // TS_Keep paths untouched. Existing speed/perk/inertia computation above
    // remains the only source of requested horizontal speed.
    const bool ground_assist_eligible=can_move && moving && !attacking && !dashing &&
        !run.charge_active && !run.pounce_active && !run.chimera_jump_kind && !run.snork_leaping &&
        !burer_holding && run.burer_tele_phase==BurerTelePhase::None && !before(run.shield_end) &&
        !before(run.jump_time) && !before(run.jump_request) && !before(run.step_time);
    // Wheel-ground contact can remain valid on a slope when the center ray
    // misses. For the boar let the motor's own strict physics contact guards
    // decide; the probe floor is still required for actual riser/jump logic.
    const bool boar_drive=monster.cNameSect()=="boar_normal" && ground_assist_eligible;
    const bool ground_assisted=assist_stalled_ground_motor(monster,*control,direction,
        ground_assist_eligible && (ground_assist_floor_valid || boar_drive));
    if (!ground_assisted && (!burer_mobile_hold || !drive_burer_hold(*control,direction)))
        control->SetVelocity(direction);
    control->GetCharacterPosition(position);
    if (_valid(position))
    {
        monster.XFORM().setHPB(heading, 0.f, 0.f);
        monster.XFORM().translate_over(position);
    }
    const bool giant_braking=monster.cNameSect()=="gigant_normal" && run.giant_drive_velocity.square_magnitude()>.01f;
    const bool polter_braking=monster.cNameSect()=="m_poltergeist_normal_tele" && run.polter_drive_velocity.square_magnitude()>.01f;
    run.current_motion = run.charge_active && dashing ? Motion::Run : attacking ? Motion::Attack : before(run.feed_end) ? Motion::Feed :
        running || (run.rat&&moving&&!run.rat_slow_walk) || (giant_braking && run.giant_last_running) || (polter_braking && run.polter_last_running) ? Motion::Run : moving || giant_braking || polter_braking ? Motion::Walk : Motion::Idle;
    if (monster.cNameSect()=="snork_normal")
        snork_visibility.store(run.current_motion==Motion::Walk && !dashing && !attacking &&
            !before(run.jump_time) && grounded(monster,*control) ? run.snork_detection : 1.f,std::memory_order_release);
    if (monster.cNameSect()=="fracture_normal" && (running || attacking))
        fracture_quiet.store(false,std::memory_order_release);
}

void frame(CLevel& level)
{
    if (run.level != &level)
        return;
    clear_god_cooldowns();
    tick_charge_down();
    if (controller_allies_count.load(std::memory_order_relaxed) && Device.dwFrame%120==0)
    {
        std::unique_lock lock(controller_mutex);
        controller_allies.erase(std::remove_if(controller_allies.begin(),controller_allies.end(),[&](const auto& a)
        {
            auto* o=smart_cast<CEntityAlive*>(level.Objects.net_Find(a.id));
            return o!=a.identity || !o || !o->g_Alive() || o->getDestroy();
        }),controller_allies.end());
        controller_allies_count.store(unsigned(controller_allies.size()),std::memory_order_release);
    }
    tick_polter_callbacks(false);
    tick_polter_extra(false);
    if (dialog_shown())
        clear_input();
    auto* monster = resolve();
    if (run.zombie_grip_id!=u16(-1))
    {
        bool valid=false;
        if (monster && monster->g_Alive() && monster->cNameSect()=="zombie_normal" &&
            before(zombie_grip_until.load(std::memory_order_acquire)))
        {
            auto* target=smart_cast<CEntityAlive*>(level.Objects.net_Find(run.zombie_grip_id));
            const CEntityAlive* identity;
            {std::shared_lock lock(grip_mutex);identity=zombie_grip.identity;}
            if (target && target==identity && target->g_Alive() && !target->getDestroy())
            {
                Fvector a,b;monster->Center(a);target->Center(b);
                valid=a.distance_to_sqr(b)<=1.6f*1.6f && monster->is_relation_enemy(target);
            }
        }
        if (!valid) release_zombie_grip();
    }
    if (!monster)
    {
        stop_controller_wave_visual();stop_controller_cinematic_sounds();clear_pending_controller_zombie();clear_controller_stupor();return;
    }
    if (!monster->g_Alive()) {stop_controller_cinematic_sounds();run.controller_transition_until=0;clear_pending_controller_zombie();clear_controller_stupor();}
    if (run.controller_pending_zombie!=u16(-1) && !before(run.controller_pending_until)) clear_pending_controller_zombie();
    update_controller_wave_visual(*monster);
    cat_scan(*monster);
    if (monster->cNameSect()=="fracture_normal")
    {
        const auto now=Device.dwTimeGlobal;
        if (!before(run.fracture_next_scan))
        {
            run.fracture_next_scan=now+200;
            xr_vector<IGameObject*> nearby_entities;level.ObjectSpace.GetNearest(nearby_entities,monster->Position(),100.f,monster);
            for (auto* object:nearby_entities)
            {
                auto* observer=smart_cast<CCustomMonster*>(object);
                if (observer && observer!=monster && observer->g_Alive() && !observer->getDestroy() &&
                    observer->is_relation_enemy(monster) && observer->memory().enemy().selected()==monster)
                {fracture_alert();break;}
            }
        }
        const bool quiet=monster->g_Alive() && !run.blocked && !before(run.attack_end) && !before(run.feed_end) &&
            (run.current_motion==Motion::Idle || run.current_motion==Motion::Walk) &&
            now-fracture_detected_at.load(std::memory_order_relaxed)>=8000 && now-run.combat_at>=8000;
        fracture_quiet.store(quiet,std::memory_order_release);
    }
    if (run.host)
    {
        auto* host = resolve_host();
        if(host && host->g_Alive() && monster->g_Alive() && before(run.host_until))
            tick_controller_host_psi(*host);
        else clear_controller_host_psi();
        const float hp=monster->GetfHealth();
        if (hp<run.controller_source_last_hp && run.controller_candidate_hit_at &&
            Device.dwTimeGlobal-run.controller_candidate_hit_at<1000)
        {
            run.controller_source_hit_at=Device.dwTimeGlobal;
            run.controller_hit_angle=run.controller_candidate_angle;
        }
        run.controller_source_last_hp=hp;
        for(u16 id:run.host_weapons)
        if(auto* weapon=smart_cast<CWeapon*>(run.level->Objects.net_Find(id));weapon && weapon->H_Parent()==run.actor)
        {
            auto& inventory=run.actor->inventory();
            // The trade event can leave a borrowed holstered weapon in the
            // rucksack. Use a valid free normal slot; never replace another item.
            if (!inventory.InSlot(weapon))
            {
                const u16 base=weapon->BaseSlot();
                if (base!=NO_ACTIVE_SLOT && base<=inventory.LastSlot() && inventory.CanPutInSlot(weapon,base))
                    inventory.Slot(base,weapon,true);
                else if (base==INV_SLOT_2 || base==INV_SLOT_3)
                {
                    const u16 alternate=base==INV_SLOT_2?INV_SLOT_3:INV_SLOT_2;
                    if (alternate<=inventory.LastSlot() && inventory.CanPutInSlot(weapon,alternate))
                        inventory.Slot(alternate,weapon,true);
                }
            }
            if(inventory.InSlot(weapon) && id==run.host_weapon && run.host_initial_equip)
            {
                inventory.Activate(weapon->CurrSlot(),true);
                if(inventory.ActiveItem()==weapon)run.host_initial_equip=false;
            }
        }
        if(auto* active=smart_cast<CWeapon*>(run.actor->inventory().ActiveItem());active &&
            std::find(run.host_weapons.begin(),run.host_weapons.end(),active->ID())!=run.host_weapons.end())
            controller_weapon.store(active->ID(),std::memory_order_release);
        else controller_weapon.store(u16(-1),std::memory_order_release);
        if (!host || !host->g_Alive() || !monster->g_Alive())
            leave_host();
        else if (!before(run.host_until))
        {
            leave_host(false,true);
        }
        else if (run.host_weapon_changed)
        {
            auto* active = smart_cast<CWeapon*>(run.actor->inventory().ActiveItem());
            const bool firing = run.host_fire || run.host_fire_request;
            if (firing && active && !active->IsPending() && active->GetState() == CWeapon::eIdle)
            {
                run.host_weapon_driven = true;
                run.host_fire_request = false;
                run.host_weapon_changed = !run.host_fire;
                active->Action(kWPN_FIRE, CMD_START);
            }
            else if (!firing)
            {
                if (active && run.host_weapon_driven)
                    active->Action(kWPN_FIRE, CMD_STOP);
                run.host_weapon_driven = false;
                run.host_weapon_changed = false;
            }
        }
    }
    if (run.controller_transition_kind && !controller_transition())
    {
        stop_controller_cinematic_sounds();
        run.controller_transition_kind=0;
        run.controller_transition_zombie_id=u16(-1);run.controller_transition_zombie_identity=nullptr;
        clear_controller_stupor();
        if (auto* ui=CurrentGameUI())
        {
            const bool human=resolve_host() && resolve_host()->g_Alive() && monster->g_Alive();
            ui->ShowGameIndicators(human);
            ui->ShowCrosshair(human);
        }
    }
    if (monster->cNameSect()=="m_poltergeist_normal_tele")
    {
        if(run.polter_lightning_until && (!polter_lightning_active(*monster) ||
            run.blocked || dialog_shown() || before(run.feed_end)))
            stop_polter_lightning(*monster);
        if(polter_lightning_active(*monster)) polter_lightning_contact(*monster);
        polter_auto_tick(*monster);
        if (polter_preparing.load(std::memory_order_acquire))
        {
            bool interrupt=polter_interrupt_requested.exchange(false,std::memory_order_acq_rel) || !monster->g_Alive() || run.blocked || dialog_shown() || before(run.feed_end);
            auto* polter=smart_cast<CPoltergeist*>(monster);
            CPhysicsShellHolder* prop=nullptr;
            if (run.held_object!=u16(-1))
            {
                prop=smart_cast<CPhysicsShellHolder*>(level.Objects.net_Find(run.held_object));
                if (!prop || prop->getDestroy() || !prop->PPhysicsShell() || !prop->PPhysicsShell()->isActive()) interrupt=true;
                else
                {
                    Fvector from,to,dir;monster->Center(from);prop->Center(to);dir.sub(to,from);
                    const float distance=dir.magnitude();
                    collide::rq_result block;
                    if (distance>EPS_L)
                    {
                        dir.div(distance);
                        if (level.ObjectSpace.RayPick(from,dir,distance,collide::rqtBoth,block,monster) && block.O!=prop)
                            interrupt=true;
                    }
                }
            }
            if (interrupt)
            {
                if (prop && polter && polter->is_active_object(prop))
                    polter->CTelekinesis::deactivate(prop);
                run.held_object=u16(-1);run.ability_impact=0;
                run.polter_enhanced=run.polter_miss_preparing=false;
                polter_preparing.store(false,std::memory_order_release);
                polter_break_count.fetch_add(1,std::memory_order_relaxed);
            }
        }
        const auto now=Device.dwTimeGlobal;
        const bool quiet=monster->g_Alive() && !run.blocked && !before(run.attack_end) &&
            !polter_lightning_active(*monster) && run.held_object==u16(-1) && now-run.combat_at>=4000;
        polter_visible_factor.store(quiet?run.polter_visibility:1.f,std::memory_order_release);
        const bool moving=run.current_motion==Motion::Walk || run.current_motion==Motion::Run;
        polter_noise_factor.store(quiet && moving?run.polter_step:1.f,std::memory_order_release);
        std::lock_guard lock(polter_sound_mutex);
        polter_listener_pos=monster->Position();
    }
    if (run.selecting_host && !run.host && Device.dwTimeGlobal - run.selection_started >= 300)
    {
        auto* selected=run.controller_rank>0 && monster->g_Alive() && !run.blocked && !dialog_shown() &&
            !cooldown_pending(run.controller_capture_ready) ?
            looked_stalker(*monster):nullptr;
        run.selected_host=selected?selected->ID():u16(-1);
        run.selected_host_identity=selected;
        // Neutral/ally indicators are informational only, never stun targets.
        auto* hostile=selected && monster->is_relation_enemy(selected) && !controller_is_ally(*selected) ? selected : nullptr;
        publish_controller_stupor(hostile,Device.dwTimeGlobal+150);
    }
    else if (controller_transition_impl()!=3 && run.controller_pending_zombie==u16(-1))
        clear_controller_stupor();
    const auto* camera_body = resolve_host() ? static_cast<CCustomMonster*>(resolve_host()) : monster;
    if (run.actor && run.actor->Position().distance_to_sqr(camera_body->Position()) > .04f)
    {
        // ALife's online radius follows the invisible actor. Move its controller after the physics step.
        if (!ph_step_defer::DeferForObject(ph_step_defer::Kind::Teleport, run.actor->ID(), [](IGameObject& owner)
        {
            if (auto* actor = smart_cast<CActor*>(&owner))
                follow_anchor(*actor);
        }))
            follow_anchor(*run.actor);
    }
    if (run.rat && run.stats_configured && run.stealth_rank > 0)
    {
        const bool moving = run.current_motion == Motion::Walk || run.current_motion == Motion::Run;
        const bool attacking_now = before(run.attack_end);
        if (!monster->g_Alive() || attacking_now || (moving && run.stealth_rank < 4))
            break_stealth();
        else if (!run.stealth_active)
        {
            const u32 delays[] = {0, 10000, 5000, 3000, 5000};
            if (Device.dwTimeGlobal - run.stealth_last_action >= delays[run.stealth_rank])
            {
                monster->spatial.type.fetch_and(~STYPE_VISIBLEFORAI, std::memory_order_relaxed);
                run.stealth_active = true;
            }
        }
    }
    if (run.cloak_end && (!monster->g_Alive() || !before(run.cloak_end)))
        stop_cloak(*monster);
    if(monster->cNameSect()=="bloodsucker_normal")
    {
        if(run.blood_first_pending && !before(run.blood_first_until))run.blood_first_pending=false;
        publish_blood_noise(monster);
    }
    if (run.special_animation && (!monster->g_Alive() || !before(run.attack_end)))
    {
        if (auto* base = smart_cast<CBaseMonster*>(monster))
            base->anim().clear_override_animation();
        run.special_animation = false;
    }
    if (auto* burer=smart_cast<CBurer*>(monster))
    {
        burer_tick_tele(*burer);
        if (run.shield_end && before(run.shield_end) && run.burer_shield_continue_at && !before(run.burer_shield_continue_at))
        {
            run.burer_shield_continue_at=0;run.burer_shield_continuing=true;
            special_animation(*monster,eAnimShieldContinue,0,2800);
        }
    }
    if (run.shield_end && (!monster->g_Alive() || !before(run.shield_end)))
    {
        if (auto* burer = smart_cast<CBurer*>(monster))
        {
            burer->DeactivateShield();
            if (monster->g_Alive())
            {
                run.burer_release_base_ms=burer_shield_fade_ms(*burer,run.movement[4] || run.controller_movement.y<-.95f,run.burer_shield_continuing);
                run.burer_release_until=Device.dwTimeGlobal+u32(float(run.burer_release_base_ms)*run.burer_release_factor);
            }
        }
        run.burer_shield_continue_at=run.shield_end=0;run.burer_shield_continuing=false;
    }
    const bool attacking = monster->g_Alive() && !run.blocked && !dialog_shown();
    if (run.snork_leaping)
    {
        auto* ctrl=movement(*monster);
        const u32 now=Device.dwTimeGlobal;
        Fvector pos=monster->Position(),center=pos;center.y+=.45f;
        Fvector part;part.sub(center,run.snork_previous);
        const float length=part.magnitude();
        const float dx=center.x-run.snork_previous.x,dz=center.z-run.snork_previous.z;
        run.snork_travel+=std::sqrt(dx*dx+dz*dz);
        collide::rq_result obstruction;
        if (length>EPS_L) {part.div(length);if (run.level->ObjectSpace.RayPick(run.snork_previous,part,length,collide::rqtStatic,obstruction,monster)) run.snork_blocked=true;}
        run.snork_previous=center;
        const bool on_ground=ctrl && ctrl->CharacterExist() && grounded(*monster,*ctrl);
        if (!on_ground && now-run.snork_started>30) run.snork_airborne=true;
        const bool landed=run.snork_airborne && on_ground;
        if (!attacking || !ctrl || (now-run.snork_started>2300) || landed)
        {
            // Damage is evaluated exactly once, only on the physical landing.
            // A blocked/missed/aborted leap never strikes while airborne.
            if (landed && attacking && !run.snork_blocked &&
                pos.distance_to(run.snork_landing)<=1.5f)
            {
                xr_vector<IGameObject*> nearby_entities;
                run.level->ObjectSpace.GetNearest(nearby_entities,pos,2.f,monster);
                CEntityAlive* target=nullptr;
                float best=1.5f*1.5f;
                for (auto* object:nearby_entities)
                {
                    auto* entity=smart_cast<CEntityAlive*>(object);
                    if (!entity || entity==run.actor || entity==monster || !entity->g_Alive() || entity->getDestroy() ||
                        !monster->is_relation_enemy(entity)) continue;
                    const float d=entity->Position().distance_to_sqr(pos);
                    if (d>=best) continue;
                    Fvector from,to,dir;monster->Center(from);entity->Center(to);dir.sub(to,from);
                    const float raylen=dir.magnitude();
                    if (raylen>EPS_L) {dir.div(raylen);if (run.level->ObjectSpace.RayPick(from,dir,raylen,collide::rqtBoth,obstruction,monster) && obstruction.O!=entity) continue;}
                    target=entity;best=d;
                }
                if (target)
                {
                    Fvector dir;dir.sub(target->Position(),pos);dir.normalize_safe();
                    const float damage=::Random.randF(run.bite_min,run.bite_max)*run.snork_power;
                    const float hp=target->GetfHealth();
                    SHit hit(damage,damage,dir,monster,BI_NONE,Fvector().set(0.f,0.f,0.f),0.f,ALife::eHitTypeWound,0.f,false);
                    target->Hit(&hit);
                    if (target->GetfHealth()<hp)
                    {
                        run.snork_hit=target->ID();
                        if (run.snork_reflex>0.f) run.snork_next_hit_until=now+3000;
                        if (target->g_Alive() && run.snork_stagger_ms>0 &&
                            (smart_cast<CAI_Stalker*>(target) || charge_small_hostile(*monster,*target)))
                        {
                            snork_stagger_until.store(now+run.snork_stagger_ms,std::memory_order_relaxed);
                            snork_stagger_id.store(target->ID(),std::memory_order_relaxed);
                            snork_stagger_target.store(target,std::memory_order_release);
                        }
                        if (target->g_Alive() || target->killer_id()==monster->ID())
                            run.hitmark={target->g_Alive()?HitmarkKind::Normal:HitmarkKind::Kill,target->Position()};
                    }
                }
            }
            run.snork_leaping=false;run.dash_end=0;run.dash_jump=false;
            run.attack_end=now+u32(500.f*run.snork_recovery);
            if (run.special_animation)
                if (auto* base=smart_cast<CBaseMonster*>(monster)) base->anim().clear_override_animation();
            run.special_animation=false;
        }
    }
    if (run.charge_active)
    {
        const auto now=Device.dwTimeGlobal;
        const Fvector p=monster->Position();
        const float dx=p.x-run.charge_previous.x,dz=p.z-run.charge_previous.z;
        const float progress=std::sqrt(dx*dx+dz*dz);
        run.charge_travel+=progress;run.charge_previous=p;
        if (progress>.01f) run.charge_last_progress=now;
        if (!attacking || before(run.stun_until)) stop_boar_charge(4);
        else if (run.charge_travel>=run.boar_range) stop_boar_charge(3);
        else if (!before(run.dash_end) || now-run.charge_last_progress>300) stop_boar_charge(2);
        else
        {
            Fvector center,aim;monster->Center(center);aim.setHP(-run.dash_yaw,0.f);
            collide::rq_result obstacle;
            if (run.level->ObjectSpace.RayPick(center,aim,monster->Radius()+.15f,collide::rqtStatic,obstacle,monster))
                stop_boar_charge(2);
        }
    }
    if (run.pounce_active)
    {
        const Fvector pos=monster->Position();
        const float dx=pos.x-run.pounce_previous.x,dz=pos.z-run.pounce_previous.z;
        run.pounce_travel+=std::sqrt(dx*dx+dz*dz);run.pounce_previous=pos;
        auto* target=smart_cast<CEntityAlive*>(run.level->Objects.net_Find(run.pounce_target));
        if (!attacking || !target || target!=run.pounce_identity || !target->g_Alive()) stop_predator_pounce(4);
        else if (run.pounce_travel>=run.pseudo_range || !before(run.dash_end)) stop_predator_pounce(3);
        else
        {
            Fvector center,aim;monster->Center(center);aim.setHP(-run.dash_yaw,0.f);
            collide::rq_result obstacle;
            if (run.level->ObjectSpace.RayPick(center,aim,monster->Radius()+.12f,collide::rqtStatic,obstacle,monster))
                stop_predator_pounce(2);
        }
    }
    if(run.cat_leap_active)
    {
        const Fvector pos=monster->Position();
        const float dx=pos.x-run.cat_leap_previous.x,dz=pos.z-run.cat_leap_previous.z;
        run.cat_leap_travel+=std::sqrt(dx*dx+dz*dz);run.cat_leap_previous=pos;
        if(!before(run.dash_end) || !attacking)
        {run.cat_leap_active=false;run.cat_ambush_pending=false;}
    }
    if(monster->cNameSect()=="chimera_normal")
    {
        tick_chimera_bleed(*monster);
        tick_chimera_jump(*monster,attacking);
    }
    if (run.dash_striking)
    {
        Fvector center, aim;
        monster->Center(center);
        aim.setHP(-run.dash_yaw, 0.f);
        auto* hit = attacking ? strike(*monster, aim, run.dash_range, run.dash_power, ALife::eHitTypeWound,
            run.charge_active?.45f:.18f, false, &run.dash_previous,run.charge_active,run.chimera_jump_kind==1,run.pounce_active?run.pounce_target:u16(-1)) : nullptr;
        run.dash_previous = center;
        if (run.charge_active && hit)
        {
            run.charge_target=hit->ID();run.charge_knockdown=charge_knock_down(*monster,*hit);
            stop_boar_charge(1);
        }
        if (run.pounce_active && hit) stop_predator_pounce(1);
        run.dash_striking = attacking && !hit && (before(run.dash_end)||
            (run.chimera_jump_kind&&!run.chimera_landed_at));
        if(run.cat_leap_active && hit) run.cat_ambush_pending=false;
    }
    if (run.attack_start && !before(run.attack_start))
    {
        run.attack_start = 0;
        if (attacking)
        {
            const float radius = monster->Radius();
            Fvector aim;
            aim.setHP(-run.yaw, 0.f);
            const float bite_power = run.stats_configured ? ::Random.randF(run.bite_min, run.bite_max) :
                std::clamp(radius * .32f, .13f, .6f);
            const bool fracture=monster->cNameSect()=="fracture_normal";
            if (fracture) {run.fracture_last_hit_distance=run.fracture_last_hit_power=0.f;}
            auto* contacted=strike(*monster,aim,fracture?run.fracture_reach:std::clamp(radius*1.4f+.5f,1.f,3.4f),
                bite_power,ALife::eHitTypeWound,.45f,false,nullptr,false,true);
            if (monster->cNameSect()=="snork_normal") run.snork_next_hit_until=0;
            if (fracture)
            {
                const auto now=Device.dwTimeGlobal;
                const u32 full=before(run.attack_end)?run.attack_end-now:0;
                run.fracture_last_full_recovery=full;
                run.fracture_last_recovery=contacted?full:u32(full*run.fracture_recovery+.5f);
                if (!contacted) run.attack_end=now+run.fracture_last_recovery;
            }
            if(monster->cNameSect()=="cat_normal_a") run.cat_ambush_pending=false;
        }
    }
    if (run.ability_impact && !before(run.ability_impact))
    {
        run.ability_impact = 0;
        if (attacking)
            apply_ability(*monster);
        else if (monster->cNameSect()=="fracture_normal") run.fracture_sweeping=false;
    }
}

void disconnect(CLevel& level)
{
    if (run.preparing && (!run.level || run.level == &level))
    {
        const bool departing = travel == Travel::Departing;
        const bool first_person = run.first_person;
        end();
        if (departing)
        {
            run.preparing = true;
            run.first_person = first_person;
            travel = Travel::Departing;
        }
    }
}
}
