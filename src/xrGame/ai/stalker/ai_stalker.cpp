////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_stalker.cpp
//	Created 	: 25.02.2003
//  Modified 	: 25.02.2003
//	Author		: Dmitriy Iassenev
//	Description : AI Behaviour for monster "Stalker"
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "xrCore/Profiling/StalkerUpdateProfile.hpp"
#include <atomic>
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
#include <xmmintrin.h>
#endif
#include "ai_stalker.h"
#include "WorldCommandBuffer.h"
#include <xrCore/Threading/ParallelFor.hpp>
#include "MutantEvolution.h"
#include "ai/ai_monsters_misc.h"
#include "Weapon.h"
#include "Hit.h"
#include "PHDestroyable.h"
#include "CharacterPhysicsSupport.h"
#include "script_entity_action.h"
#include "xrAICore/Navigation/game_level_cross_table.h"
#include "xrAICore/Navigation/game_graph.h"
#include "Inventory.h"
#include "Artefact.h"
#include "PHMovementControl.h"
#include "xrServerEntities/xrServer_Objects_ALife_Monsters.h"
#include "cover_evaluators.h"
#include "xrServer.h"
#include "xrEngine/xr_level_controller.h"
#include "Include/xrRender/Kinematics.h"
#include "xrServerEntities/character_info.h"
#include "Actor.h"
#include "relation_registry.h"
#include "stalker_animation_manager.h"
#include "stalker_planner.h"
#include "script_game_object.h"
#include "detail_path_manager.h"
#include "agent_manager.h"
#include "agent_corpse_manager.h"
#include "object_handler_planner.h"
#include "object_handler_space.h"
#include "memory_manager.h"
#include "sight_manager.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "xrAICore/Navigation/ai_object_location_impl.h"
#include "stalker_movement_manager_smart_cover.h"
#include "EntityCondition.h"
#include "xrScriptEngine/script_engine.hpp"
#include "ai_stalker_impl.h"
#include "sound_player.h"
#include "xrSound/SoundRender.h"
#include "stalker_sound_data.h"
#include "stalker_sound_data_visitor.h"
#include "ai_stalker_space.h"
#include "mt_config.h"
#include <tracy/Tracy.hpp>
#include "EffectorShot.h"
#include "visual_memory_manager.h"
#include "enemy_manager.h"
#include "hit_memory_manager.h"
#include "xrServerEntities/alife_human_brain.h"
#include "xrEngine/profiler.h"
#include "npc_cpp_profile.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "performance_cvars.h"
#include "BoneProtections.h"
#include "stalker_animation_names.h"
#include "stalker_decision_space.h"
#include "agent_member_manager.h"
#include "location_manager.h"
#include "smart_cover_animation_selector.h"
#include "smart_cover_animation_planner.h"
#include "smart_cover_planner_target_selector.h"
#include "Level.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "stalker_animation_data_storage.h"
#include "stalker_animation_data.h"

#ifdef DEBUG
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "Level.h"
#include "map_location.h"
#include "map_manager.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#endif // DEBUG

using namespace StalkerSpace;

namespace
{
constexpr float STALKER_LOD_NEAR_DIST_SQR = 35.f * 35.f;
constexpr float STALKER_LOD_MEDIUM_DIST_SQR = 80.f * 80.f;
constexpr u32 STALKER_THINK_INTERVAL_NEAR_IDLE_MS = 75;
constexpr u32 STALKER_THINK_INTERVAL_MEDIUM_MS = 120;
constexpr u32 STALKER_THINK_INTERVAL_FAR_MS = 280;
// VIS intervals from npc_perf_stalker_vis_interval_* (user.ltx)
constexpr u32 STALKER_AGENT_MANAGER_INTERVAL_MEDIUM_MS = 150;
constexpr u32 STALKER_AGENT_MANAGER_INTERVAL_FAR_MS = 400;
constexpr u32 STALKER_MEMORY_UPDATE_INTERVAL_MEDIUM_MS = 175;
constexpr u32 STALKER_MEMORY_UPDATE_INTERVAL_FAR_MS = 600;
// P6-opt: feel_touch_update throttle for FAR/MEDIUM (NPC_OPTIMIZATION_TECHNICAL_BRIEF_2026-03-17)
constexpr u32 STALKER_FEEL_TOUCH_INTERVAL_MEDIUM_MS = 200;
constexpr u32 STALKER_FEEL_TOUCH_INTERVAL_FAR_MS = 450;

// P1-opt: separate longer interval for enemy-scan phase of memory update for
// non-combat FAR NPCs. When combat starts (memory().enemy().selected()),
// LOD switches to Near and interval drops to 0 automatically.
constexpr u32 STALKER_ENEMY_SCAN_INTERVAL_FAR_MS   = 900;
constexpr u32 STALKER_ENEMY_SCAN_INTERVAL_MEDIUM_MS = 250;

IC u32 stalker_lod_offset(const u16 object_id, const u32 interval_ms)
{
    if (!interval_ms)
        return 0;

    constexpr u32 bucket_count = 8;
    const u32 buckets = _min(bucket_count, interval_ms);
    return (interval_ms * (object_id % buckets)) / buckets;
}

IC EStalkerUpdateLod get_stalker_update_lod(const CAI_Stalker& stalker, bool animation = false)
{
#ifdef DEBUG
    if (stalker.ShouldProcessOnRender())
        return EStalkerUpdateLod::Near;
#endif

    if (stalker.memory().enemy().selected())
        return EStalkerUpdateLod::Near;

    CActor* actor = smart_cast<CActor*>(Level().CurrentEntity());
    if (!actor)
        return EStalkerUpdateLod::Near;

    float dist_sqr;
    if (!animation || !npc_motion::animationDistance(stalker, actor->Position(), dist_sqr))
        dist_sqr = stalker.Position().distance_to_sqr(actor->Position());
    else
    {
        static const bool verify = strstr(Core.Params, "-ucl_position_verify") != nullptr;
        if (verify && dist_sqr != stalker.Position().distance_to_sqr(actor->Position()))
            Msg("! [ucl_position] mismatch animation id=%u", u32(stalker.ID()));
    }
    if (dist_sqr <= STALKER_LOD_NEAR_DIST_SQR)
        return EStalkerUpdateLod::Near;
    if (dist_sqr <= STALKER_LOD_MEDIUM_DIST_SQR)
        return EStalkerUpdateLod::Medium;

    return EStalkerUpdateLod::Far;
}

IC u32 get_stalker_think_interval(const CAI_Stalker& stalker, const EStalkerUpdateLod lod)
{
    if (lod == EStalkerUpdateLod::Near && stalker.is_nearby_idle_state_optimization_candidate())
        return STALKER_THINK_INTERVAL_NEAR_IDLE_MS;

    switch (lod)
    {
    case EStalkerUpdateLod::Near: return 0;
    case EStalkerUpdateLod::Medium: return STALKER_THINK_INTERVAL_MEDIUM_MS;
    case EStalkerUpdateLod::Far: return STALKER_THINK_INTERVAL_FAR_MS;
    default: return 0;
    }
}

IC u32 get_stalker_visibility_interval(const CAI_Stalker& stalker, const EStalkerUpdateLod lod)
{
    switch (lod)
    {
    case EStalkerUpdateLod::Near:
        if (stalker.memory().enemy().selected())
            return 0;
        return npc_perf_stalker_vis_interval_near_ms;
    case EStalkerUpdateLod::Medium: return npc_perf_stalker_vis_interval_medium_ms;
    case EStalkerUpdateLod::Far: return npc_perf_stalker_vis_interval_far_ms;
    default: return 0;
    }
}

IC u32 get_stalker_agent_manager_interval(const EStalkerUpdateLod lod)
{
    switch (lod)
    {
    case EStalkerUpdateLod::Near: return 0;
    case EStalkerUpdateLod::Medium: return STALKER_AGENT_MANAGER_INTERVAL_MEDIUM_MS;
    case EStalkerUpdateLod::Far: return STALKER_AGENT_MANAGER_INTERVAL_FAR_MS;
    default: return 0;
    }
}

IC u32 get_stalker_memory_update_interval(const EStalkerUpdateLod lod)
{
    switch (lod)
    {
    case EStalkerUpdateLod::Near: return 0;
    case EStalkerUpdateLod::Medium: return STALKER_MEMORY_UPDATE_INTERVAL_MEDIUM_MS;
    case EStalkerUpdateLod::Far: return STALKER_MEMORY_UPDATE_INTERVAL_FAR_MS;
    default: return 0;
    }
}

IC u32 get_stalker_feel_touch_interval(const EStalkerUpdateLod lod)
{
    switch (lod)
    {
    case EStalkerUpdateLod::Near: return 0;
    case EStalkerUpdateLod::Medium: return STALKER_FEEL_TOUCH_INTERVAL_MEDIUM_MS;
    case EStalkerUpdateLod::Far: return STALKER_FEEL_TOUCH_INTERVAL_FAR_MS;
    default: return 0;
    }
}

IC u32 get_stalker_enemy_scan_interval(const CAI_Stalker& stalker, const EStalkerUpdateLod lod)
{
    // Enemy scan is cheap only when there are no enemies; throttle far/medium non-combat NPCs.
    if (stalker.memory().enemy().selected())
        return 0;

    switch (lod)
    {
    case EStalkerUpdateLod::Near: return 0;
    case EStalkerUpdateLod::Medium: return STALKER_ENEMY_SCAN_INTERVAL_MEDIUM_MS;
    case EStalkerUpdateLod::Far: return STALKER_ENEMY_SCAN_INTERVAL_FAR_MS;
    default: return 0;
    }
}

IC bool should_run_stalker_lod_stage(
    const CAI_Stalker& stalker, u32& next_update_time, u32& current_interval, const u32 new_interval, const u32 now_ms)
{
    if (!new_interval)
    {
        current_interval = 0;
        next_update_time = now_ms;
        return true;
    }

    if (current_interval != new_interval)
    {
        current_interval = new_interval;
        next_update_time = now_ms + stalker_lod_offset(stalker.ID(), new_interval);
        return next_update_time <= now_ms;
    }

    if (next_update_time > now_ms)
        return false;

    next_update_time = now_ms + new_interval;
    return true;
}
} // namespace

IC EStalkerUpdateLod CAI_Stalker::get_cached_update_lod() const
{
    if (m_cached_lod_frame != Device.dwFrame)
    {
        m_cached_lod = get_stalker_update_lod(*this);
        m_cached_lod_frame = Device.dwFrame;
    }
    return m_cached_lod;
}

extern int g_AI_inactive_time;

CAI_Stalker::CAI_Stalker()
    : m_sniper_update_rate(false), m_sniper_fire_mode(false), m_take_items_enabled(true), m_death_sound_enabled(true)
{
    m_sound_user_data_visitor = 0;
    m_movement_manager = 0;
    m_group_behaviour = true;
    m_boneHitProtection = NULL;
    m_power_fx_factor = flt_max;
    m_wounded = false;
#ifdef DEBUG
    m_debug_planner = 0;
    m_dbg_hud_draw = false;
#endif // DEBUG
    m_registered_in_combat_on_migration = false;
}

CAI_Stalker::~CAI_Stalker()
{
    xr_delete(m_pPhysics_support);
    xr_delete(m_animation_manager);
    xr_delete(m_brain);
    xr_delete(m_sight_manager);
    xr_delete(m_weapon_shot_effector);
    xr_delete(m_sound_user_data_visitor);
}

void CAI_Stalker::reinit()
{
    CObjectHandler::reinit(this);
    sight().reinit();
    CCustomMonster::reinit();
    animation().reinit();
    //	movement().reinit				();

    //загрузка спецевической звуковой схемы для сталкера согласно m_SpecificCharacter
    sound().sound_prefix(SpecificCharacter().sound_voice_prefix());

    // A client-only or newly selected profile may not have had an ALife hint.
    if (!load_screen_renderer.IsActive() && !Device.dwPrecacheFrame)
        snd_prefetch_voice(sound().sound_prefix().c_str());
    {
        PERF_SCOPE(spawn_stalker_load_sounds);
        LoadSounds(cNameSect().c_str());
    }

    m_pPhysics_support->in_Init();

    m_best_item_to_kill = 0;
    m_best_item_value = 0.f;
    m_best_ammo = 0;
    m_best_found_item_to_kill = 0;
    m_best_found_ammo = 0;
    m_item_actuality = false;
    m_sell_info_actuality = false;

    m_ce_close = xr_new<CCoverEvaluatorCloseToEnemy>(&movement().restrictions());
    m_ce_far = xr_new<CCoverEvaluatorFarFromEnemy>(&movement().restrictions());
    m_ce_best = xr_new<CCoverEvaluatorBest>(&movement().restrictions());
    m_ce_angle = xr_new<CCoverEvaluatorAngle>(&movement().restrictions());
    m_ce_safe = xr_new<CCoverEvaluatorSafe>(&movement().restrictions());
    m_ce_ambush = xr_new<CCoverEvaluatorAmbush>(&movement().restrictions());

    m_ce_close->set_inertia(3000);
    m_ce_far->set_inertia(3000);
    m_ce_best->set_inertia(1000);
    m_ce_angle->set_inertia(5000);
    m_ce_safe->set_inertia(1000);
    m_ce_ambush->set_inertia(3000);

    m_can_kill_enemy = false;
    m_can_kill_member = false;
    m_pick_distance = 0.f;
    m_pick_frame_id = 0;
    m_pick_time = 0;
    m_object_handler_lod_last_time = 0;
    m_object_handler_lod_skips = u32(-1);
    m_dead_shed_lod_applied = false;

    m_weapon_shot_random_seed = s32(Level().timeServer_Async());

    m_best_cover = 0;
    m_best_cover_actual = false;
    m_best_cover_value = flt_max;

    m_throw_actual = false;
    m_computed_object_position = Fvector().set(flt_max, flt_max, flt_max);
    m_computed_object_direction = Fvector().set(flt_max, flt_max, flt_max);

    m_throw_target_position = Fvector().set(flt_max, flt_max, flt_max);
    m_throw_ignore_object = 0;
    m_throw_ignore_object_id = 0;

    m_throw_position = Fvector().set(flt_max, flt_max, flt_max);
    m_throw_velocity = Fvector().set(flt_max, flt_max, flt_max);

    m_throw_collide_position = Fvector().set(flt_max, flt_max, flt_max);
    m_throw_enabled = false;

    m_last_throw_time = 0;

    m_can_throw_grenades = true;
    m_throw_time_interval = 20000;

    brain().CStalkerPlanner::m_storage.set_property(StalkerDecisionSpace::eWorldPropertyCriticallyWounded, false);

    {
        m_critical_wound_weights.clear();
        //		LPCSTR							weights = pSettings->r_string(cNameSect(),"critical_wound_weights");
        LPCSTR weights = SpecificCharacter().critical_wound_weights();
        string16 temp;
        for (int i = 0, n = _GetItemCount(weights); i < n; ++i)
            m_critical_wound_weights.push_back((float)atof(_GetItem(weights, i, temp)));
    }

    m_update_rotation_on_frame = false;

    // Initialize LOD throttling timers
    m_next_agent_manager_update_time = 0;
    m_agent_manager_update_interval = 0;
    m_next_memory_update_time = 0;
    m_memory_update_interval = 0;
    m_next_process_enemies_update_time = 0;
    m_process_enemies_update_interval = 0;

}

void CAI_Stalker::LoadSounds(LPCSTR section)
{
    LPCSTR head_bone_name = pSettings->r_string(section, "bone_head");
    sound().add(pSettings->r_string(section, "sound_death"), 100, SOUND_TYPE_MONSTER_DYING, 0,
        u32(eStalkerSoundMaskDie), eStalkerSoundDie, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_anomaly_death"), 100, SOUND_TYPE_MONSTER_DYING, 0,
        u32(eStalkerSoundMaskDieInAnomaly), eStalkerSoundDieInAnomaly, head_bone_name, 0);
    sound().add(pSettings->r_string(section, "sound_hit"), 100, SOUND_TYPE_MONSTER_INJURING, 1,
        u32(eStalkerSoundMaskInjuring), eStalkerSoundInjuring, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_friendly_fire"), 100, SOUND_TYPE_MONSTER_INJURING, 1,
        u32(eStalkerSoundMaskInjuringByFriend), eStalkerSoundInjuringByFriend, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_panic_human"), 100, SOUND_TYPE_MONSTER_TALKING, 2,
        u32(eStalkerSoundMaskPanicHuman), eStalkerSoundPanicHuman, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_panic_monster"), 100, SOUND_TYPE_MONSTER_TALKING, 2,
        u32(eStalkerSoundMaskPanicMonster), eStalkerSoundPanicMonster, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_grenade_alarm"), 100, SOUND_TYPE_MONSTER_TALKING, 3,
        u32(eStalkerSoundMaskGrenadeAlarm), eStalkerSoundGrenadeAlarm, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_friendly_grenade_alarm"), 100, SOUND_TYPE_MONSTER_TALKING, 3,
        u32(eStalkerSoundMaskFriendlyGrenadeAlarm), eStalkerSoundFriendlyGrenadeAlarm, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_tolls"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
        u32(eStalkerSoundMaskTolls), eStalkerSoundTolls, head_bone_name, xr_new<CStalkerSoundData>(this));
    if (pSettings->line_exist(section, "sound_wounded"))
    {
        sound().add(pSettings->r_string(section, "sound_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
            u32(eStalkerSoundMaskWounded), eStalkerSoundWounded, head_bone_name, xr_new<CStalkerSoundData>(this));
    }
    else
    {
        sound().add(pSettings->r_string(section, "sound_tolls"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
            u32(eStalkerSoundMaskWounded), eStalkerSoundWounded, head_bone_name, xr_new<CStalkerSoundData>(this));
    }
    sound().add(pSettings->r_string(section, "sound_alarm"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskAlarm), eStalkerSoundAlarm, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_attack_no_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskAttackNoAllies), eStalkerSoundAttackNoAllies, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_attack_allies_single_enemy"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskAttackAlliesSingleEnemy), eStalkerSoundAttackAlliesSingleEnemy, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_attack_allies_several_enemies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskAttackAlliesSeveralEnemies), eStalkerSoundAttackAlliesSeveralEnemies, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_backup"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskBackup), eStalkerSoundBackup, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_detour"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskDetour), eStalkerSoundDetour, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_search1_no_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskSearch1NoAllies), eStalkerSoundSearch1NoAllies, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_search1_with_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskSearch1WithAllies), eStalkerSoundSearch1WithAllies, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    if (pSettings->line_exist(section, "sound_enemy_lost_no_allies"))
    {
        sound().add(pSettings->r_string(section, "sound_enemy_lost_no_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
            u32(eStalkerSoundMaskEnemyLostNoAllies), eStalkerSoundEnemyLostNoAllies, head_bone_name,
            xr_new<CStalkerSoundData>(this));
    }
    else
    {
        sound().add(pSettings->r_string(section, "sound_search1_no_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
            u32(eStalkerSoundMaskEnemyLostNoAllies), eStalkerSoundEnemyLostNoAllies, head_bone_name,
            xr_new<CStalkerSoundData>(this));
    }
    if (pSettings->line_exist(section, "sound_enemy_lost_with_allies"))
    {
        sound().add(pSettings->r_string(section, "sound_enemy_lost_with_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
            u32(eStalkerSoundMaskEnemyLostWithAllies), eStalkerSoundEnemyLostWithAllies, head_bone_name,
            xr_new<CStalkerSoundData>(this));
    }
    else
    {
        sound().add(pSettings->r_string(section, "sound_search1_with_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
            u32(eStalkerSoundMaskEnemyLostWithAllies), eStalkerSoundEnemyLostWithAllies, head_bone_name,
            xr_new<CStalkerSoundData>(this));
    }
    sound().add(pSettings->r_string(section, "sound_humming"), 100, SOUND_TYPE_MONSTER_TALKING, 6,
        u32(eStalkerSoundMaskHumming), eStalkerSoundHumming, head_bone_name, 0);
    sound().add(pSettings->r_string(section, "sound_need_backup"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
        u32(eStalkerSoundMaskNeedBackup), eStalkerSoundNeedBackup, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_running_in_danger"), 100, SOUND_TYPE_MONSTER_TALKING, 6,
        u32(eStalkerSoundMaskMovingInDanger), eStalkerSoundRunningInDanger, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    //	sound().add						(pSettings->r_string(section,"sound_walking_in_danger"),			100,
    // SOUND_TYPE_MONSTER_TALKING,	6, u32(eStalkerSoundMaskMovingInDanger),			eStalkerSoundWalkingInDanger,
    // head_bone_name, new CStalkerSoundData(this));
    sound().add(pSettings->r_string(section, "sound_kill_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
        u32(eStalkerSoundMaskKillWounded), eStalkerSoundKillWounded, head_bone_name, xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_enemy_critically_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
        u32(eStalkerSoundMaskEnemyCriticallyWounded), eStalkerSoundEnemyCriticallyWounded, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    sound().add(pSettings->r_string(section, "sound_enemy_killed_or_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
        u32(eStalkerSoundMaskEnemyKilledOrWounded), eStalkerSoundEnemyKilledOrWounded, head_bone_name,
        xr_new<CStalkerSoundData>(this));
    if (pSettings->line_exist(section, "sound_throw_grenade"))
    {
        sound().add(pSettings->r_string(section, "sound_throw_grenade"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
            u32(eStalkerSoundMaskKillWounded), eStalkerSoundThrowGrenade, head_bone_name, xr_new<CStalkerSoundData>(this));
    }
    else
    {
        sound().add(pSettings->r_string(section, "sound_grenade_alarm"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
            u32(eStalkerSoundMaskKillWounded), eStalkerSoundThrowGrenade, head_bone_name, xr_new<CStalkerSoundData>(this));
    }
}

void CAI_Stalker::reload(LPCSTR section)
{
    brain().setup(this);

    CCustomMonster::reload(section);
    CStepManager::reload(section);
    CObjectHandler::reload(section);
    sight().reload(section);
    movement().reload(section);

    m_disp_walk_stand = pSettings->r_float(section, "disp_walk_stand");
    m_disp_walk_crouch = pSettings->r_float(section, "disp_walk_crouch");
    m_disp_run_stand = pSettings->r_float(section, "disp_run_stand");
    m_disp_run_crouch = pSettings->r_float(section, "disp_run_crouch");
    m_disp_stand_stand = pSettings->r_float(section, "disp_stand_stand");
    m_disp_stand_crouch = pSettings->r_float(section, "disp_stand_crouch");
    m_disp_stand_stand_zoom = pSettings->r_float(section, "disp_stand_stand_zoom");
    m_disp_stand_crouch_zoom = pSettings->r_float(section, "disp_stand_crouch_zoom");
    m_disp_scope_k = READ_IF_EXISTS(pSettings, r_float, section, "disp_scope_k", 1.f);
    m_disp_pistol_k = READ_IF_EXISTS(pSettings, r_float, section, "disp_pistol_k", 1.f);
    if (!_valid(m_disp_pistol_k) || m_disp_pistol_k < 0.f)
        m_disp_pistol_k = 1.f;

    m_can_select_weapon = true;

    LPCSTR queue_sect = READ_IF_EXISTS(pSettings, r_string, cNameSect().c_str(), "fire_queue_section", nullptr);

    if (!queue_sect || xr_strcmp(queue_sect, "") != 0 || !pSettings->section_exist(queue_sect))
    {
        queue_sect = cNameSect().c_str();
    }

    const auto tryToRead = [&](pcstr lineToRead, u32 defaultValue) -> u32
    {
        const u32 value = pSettings->read_if_exists<u32>(queue_sect, lineToRead, u32(-1));
        if (value != u32(-1))
            return value;
        return defaultValue;
    };

    {
        m_pstl_min_queue_size_far = tryToRead("pstl_min_queue_size_far", 1);
        m_pstl_max_queue_size_far = tryToRead("pstl_max_queue_size_far", 1);
        m_pstl_min_queue_interval_far = tryToRead("pstl_min_queue_interval_far", 1000);
        m_pstl_max_queue_interval_far = tryToRead("pstl_max_queue_interval_far", 1250);

        m_pstl_min_queue_size_medium = tryToRead("pstl_min_queue_size_medium", 2);
        m_pstl_max_queue_size_medium = tryToRead("pstl_max_queue_size_medium", 4);
        m_pstl_min_queue_interval_medium = tryToRead("pstl_min_queue_interval_medium", 750);
        m_pstl_max_queue_interval_medium = tryToRead("pstl_max_queue_interval_medium", 1000);

        m_pstl_min_queue_size_close = tryToRead("pstl_min_queue_size_close", 3);
        m_pstl_max_queue_size_close = tryToRead("pstl_max_queue_size_close", 5);
        m_pstl_min_queue_interval_close = tryToRead("pstl_min_queue_interval_close", 500);
        m_pstl_max_queue_interval_close = tryToRead("pstl_max_queue_interval_close", 750);
    }
    {
        m_shtg_min_queue_size_far = tryToRead("shtg_min_queue_size_far", 1);
        m_shtg_max_queue_size_far = tryToRead("shtg_max_queue_size_far", 1);
        m_shtg_min_queue_interval_far = tryToRead("shtg_min_queue_interval_far", 1250);
        m_shtg_max_queue_interval_far = tryToRead("shtg_max_queue_interval_far", 1500);

        m_shtg_min_queue_size_medium = tryToRead("shtg_min_queue_size_medium", 1);
        m_shtg_max_queue_size_medium = tryToRead("shtg_max_queue_size_medium", 1);
        m_shtg_min_queue_interval_medium = tryToRead("shtg_min_queue_interval_medium", 750);
        m_shtg_max_queue_interval_medium = tryToRead("shtg_max_queue_interval_medium", 1250);

        m_shtg_min_queue_size_close = tryToRead("shtg_min_queue_size_close", 1);
        m_shtg_max_queue_size_close = tryToRead("shtg_max_queue_size_close", 1);
        m_shtg_min_queue_interval_close = tryToRead("shtg_min_queue_interval_close", 500);
        m_shtg_max_queue_interval_close = tryToRead("shtg_max_queue_interval_close", 1000);
    }
    {
        m_snp_min_queue_size_far = tryToRead("snp_min_queue_size_far", 1);
        m_snp_max_queue_size_far = tryToRead("snp_max_queue_size_far", 1);
        m_snp_min_queue_interval_far = tryToRead("snp_min_queue_interval_far", 3000);
        m_snp_max_queue_interval_far = tryToRead("snp_max_queue_interval_far", 4000);

        m_snp_min_queue_size_medium = tryToRead("snp_min_queue_size_medium", 1);
        m_snp_max_queue_size_medium = tryToRead("snp_max_queue_size_medium", 1);
        m_snp_min_queue_interval_medium = tryToRead("snp_min_queue_interval_medium", 3000);
        m_snp_max_queue_interval_medium = tryToRead("snp_max_queue_interval_medium", 4000);

        m_snp_min_queue_size_close = tryToRead("snp_min_queue_size_close", 1);
        m_snp_max_queue_size_close = tryToRead("snp_max_queue_size_close", 1);
        m_snp_min_queue_interval_close = tryToRead("snp_min_queue_interval_close", 3000);
        m_snp_max_queue_interval_close = tryToRead("snp_max_queue_interval_close", 4000);
    }
    {
        m_mchg_min_queue_size_far = tryToRead("mchg_min_queue_size_far", 1);
        m_mchg_max_queue_size_far = tryToRead("mchg_max_queue_size_far", 6);
        m_mchg_min_queue_interval_far = tryToRead("mchg_min_queue_interval_far", 500);
        m_mchg_max_queue_interval_far = tryToRead("mchg_max_queue_interval_far", 1000);

        m_mchg_min_queue_size_medium = tryToRead("mchg_min_queue_size_medium", 4);
        m_mchg_max_queue_size_medium = tryToRead("mchg_max_queue_size_medium", 6);
        m_mchg_min_queue_interval_medium = tryToRead("mchg_min_queue_interval_medium", 500);
        m_mchg_max_queue_interval_medium = tryToRead("mchg_max_queue_interval_medium", 750);

        m_mchg_min_queue_size_close = tryToRead("mchg_min_queue_size_close", 4);
        m_mchg_max_queue_size_close = tryToRead("mchg_max_queue_size_close", 10);
        m_mchg_min_queue_interval_close = tryToRead("mchg_min_queue_interval_close", 300);
        m_mchg_max_queue_interval_close = tryToRead("mchg_max_queue_interval_close", 500);
    }
    {
        const u32 min_queue_size_far = pSettings->read_if_exists<u32>(queue_sect, "weapon_min_queue_size_far", 1);
        const u32 max_queue_size_far = pSettings->read_if_exists<u32>(queue_sect, "weapon_max_queue_size_far", 6);
        const u32 min_queue_interval_far = pSettings->read_if_exists<u32>(queue_sect, "weapon_min_queue_interval_far", 500);
        const u32 max_queue_interval_far = pSettings->read_if_exists<u32>(queue_sect, "weapon_max_queue_interval_far", 1000);

        const u32 min_queue_size_medium = pSettings->read_if_exists<u32>(queue_sect, "weapon_min_queue_size_medium", 4);
        const u32 max_queue_size_medium = pSettings->read_if_exists<u32>(queue_sect, "weapon_max_queue_size_medium", 6);
        const u32 min_queue_interval_medium = pSettings->read_if_exists<u32>(queue_sect, "weapon_min_queue_interval_medium", 500);
        const u32 max_queue_interval_medium = pSettings->read_if_exists<u32>(queue_sect, "weapon_max_queue_interval_medium", 750);

        const u32 min_queue_size_close = pSettings->read_if_exists<u32>(queue_sect, "weapon_min_queue_size_close", 4);
        const u32 max_queue_size_close = pSettings->read_if_exists<u32>(queue_sect, "weapon_max_queue_size_close", 10);
        const u32 min_queue_interval_close = pSettings->read_if_exists<u32>(queue_sect, "weapon_min_queue_interval_close", 300);
        const u32 max_queue_interval_close = pSettings->read_if_exists<u32>(queue_sect, "weapon_max_queue_interval_close", 500);

        m_auto_min_queue_size_far = tryToRead("auto_min_queue_size_far", min_queue_size_far);
        m_auto_max_queue_size_far = tryToRead("auto_max_queue_size_far", max_queue_size_far);
        m_auto_min_queue_interval_far = tryToRead("auto_min_queue_interval_far", min_queue_interval_far);
        m_auto_max_queue_interval_far = tryToRead("auto_max_queue_interval_far", max_queue_interval_far);

        m_auto_min_queue_size_medium = tryToRead("auto_min_queue_size_medium", min_queue_size_medium);
        m_auto_max_queue_size_medium = tryToRead("auto_max_queue_size_medium", max_queue_size_medium);
        m_auto_min_queue_interval_medium = tryToRead("auto_min_queue_interval_medium", min_queue_interval_medium);
        m_auto_max_queue_interval_medium = tryToRead("auto_max_queue_interval_medium", max_queue_interval_medium);

        m_auto_min_queue_size_close = tryToRead("auto_min_queue_size_close", min_queue_size_close);
        m_auto_max_queue_size_close = tryToRead("auto_max_queue_size_close", max_queue_size_close);
        m_auto_min_queue_interval_close = tryToRead("auto_min_queue_interval_close", min_queue_interval_close);
        m_auto_max_queue_interval_close = tryToRead("auto_max_queue_interval_close", max_queue_interval_close);
    }

    {
        // m_pstl_queue_fire_dist_close = READ_IF_EXISTS(pSettings, r_float, queue_sect, "pstl_queue_fire_dist_close", 15.0f);
        m_pstl_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "pstl_queue_fire_dist_med", 15.0f);
        m_pstl_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "pstl_queue_fire_dist_far", 30.0f);
    }
    {
        // m_shtg_queue_fire_dist_close = READ_IF_EXISTS(pSettings, r_float, queue_sect, "shtg_queue_fire_dist_close", 15.0f);
        m_shtg_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "shtg_queue_fire_dist_med", 15.0f);
        m_shtg_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "shtg_queue_fire_dist_far", 30.0f);
    }
    {
        // m_snp_queue_fire_dist_close = READ_IF_EXISTS(pSettings, r_float, queue_sect, "snp_queue_fire_dist_close", 15.0f);
        m_snp_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "snp_queue_fire_dist_med", 15.0f);
        m_snp_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "snp_queue_fire_dist_far", 30.0f);
    }
    {
        // m_mchg_queue_fire_dist_close = READ_IF_EXISTS(pSettings, r_float, queue_sect, "mchg_queue_fire_dist_close", 15.0f);
        m_mchg_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "mchg_queue_fire_dist_med", 15.0f);
        m_mchg_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "mchg_queue_fire_dist_far", 30.0f);
    }
    {
        // m_auto_queue_fire_dist_close = READ_IF_EXISTS(pSettings,r_float,queue_sect,"auto_queue_fire_dist_close", 15.0f);
        m_auto_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "auto_queue_fire_dist_med", 15.0f);
        m_auto_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "auto_queue_fire_dist_far", 30.0f);
    }

    m_power_fx_factor = pSettings->r_float(section, "power_fx_factor");
}

void CAI_Stalker::Die(IGameObject* who)
{
    if (npc_combat_stats::enabled())
        npc_combat_stats::sample(npc_combat_stats::Event::Death);
    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerDie);
#if XR_PERF_METRICS
    if (m_first_phase == FirstUpdatePhase::WaitingForUpdate)
        PERF_INC(stk_first_died);
    m_first_phase = FirstUpdatePhase::Inactive;
    m_first_cl_pending = false;
    // 30-game-events.md: death/stalker_pre - everything here before inherited::Die
    const u64 perf_pre_t0 = xray::perf::g_perf_metrics_active ? xray::perf::Ticks() : 0;
#endif
    movement().on_death();

    notify_on_wounded_or_killed(who);

    SelectAnimation(XFORM().k, movement().detail().direction(), movement().speed());

    bool bDieSoundEnable = !!READ_IF_EXISTS(pSettingsOpenXRay, r_bool, "gameplay", "death_sound", false);

    if (bDieSoundEnable)
        sound().set_sound_mask(0);
    else
        sound().set_sound_mask((u32)eStalkerSoundMaskDie);

    if (is_special_killer(who))
        sound().play(eStalkerSoundDieInAnomaly);
    else
        sound().play(eStalkerSoundDie);

    m_hammer_is_clutched = m_clutched_hammer_enabled &&
        !CObjectHandler::planner().m_storage.property(ObjectHandlerSpace::eWorldPropertyStrapped) &&
        !::Random.randI(0, 2);

#if XR_PERF_METRICS
    if (perf_pre_t0)
        xray::perf::AddTimeSlow(xray::perf::Metric::death_stalker_pre, xray::perf::Ticks() - perf_pre_t0);
#endif
    inherited::Die(who);

    //запретить использование слотов в инвенторе
    inventory().SetSlotsUseful(false);

    if (inventory().GetActiveSlot() == NO_ACTIVE_SLOT)
        return;

    CInventoryItem* active_item = inventory().ActiveItem();
    if (!active_item)
        return;

    if (CWeapon* weapon = active_item->cast_weapon())
    {
        inventory().Action(kWPN_FIRE, CMD_STOP);
        if (weapon->GetState() == CWeapon::eFire || weapon->GetState() == CWeapon::eFire2 ||
            weapon->GetNextState() == CWeapon::eFire || weapon->GetNextState() == CWeapon::eFire2)
            weapon->SwitchState(CWeapon::eIdle);
    }

    // CWeapon* weapon = smart_cast<CWeapon*>(active_item);
    // if (!weapon)
    //     return;

    // {
    //     TIItemContainer::iterator I = inventory().m_all.begin();
    //     TIItemContainer::iterator E = inventory().m_all.end();
    //     for (; I != E; ++I)
    //     {
    //         if (std::find(weapon->m_ammoTypes.begin(), weapon->m_ammoTypes.end(), (*I)->object().cNameSect()) ==
    //             weapon->m_ammoTypes.end())
    //             continue;

    //         NET_Packet packet;
    //         u_EventGen(packet, GE_DESTROY, (*I)->object().ID());
    //         u_EventSend(packet);
    //     }
    // }
}

void CAI_Stalker::Load(LPCSTR section)
{
    CCustomMonster::Load(section);
    CObjectHandler::Load(section);
    sight().Load(section);

    if (strstr(NameSection.c_str(), "trader"))
        m_is_trader = true;

    // skeleton physics
    m_pPhysics_support->in_Load(section);

    m_can_select_items = !!pSettings->r_bool(section, "can_select_items");
}

bool CAI_Stalker::net_Spawn(CSE_Abstract* DC)
{
    CSE_Abstract* e = (CSE_Abstract*)(DC);
    CSE_ALifeHumanStalker* tpHuman = smart_cast<CSE_ALifeHumanStalker*>(e);
    R_ASSERT(tpHuman);

    // static bool first_time			= true;
    // if ( first_time ) {
    //	tpHuman->o_Position.z		-= 3.f;
    //	first_time					= false;
    //}

    m_group_behaviour = !!tpHuman->m_flags.test(CSE_ALifeObject::flGroupBehaviour);

    // ChangeVisual: until the end of the spawn a new model is only set, the rest is done below
    m_net_spawn_complete = false;
    m_visual_swapped_on_spawn = false;

    if (!CObjectHandler::net_Spawn(DC) || !inherited::net_Spawn(DC))
        return (false);

    // Spawn stage 0 (plans/spawn_optimization/SPEC.md): own part (animations, sight, locations, character physics)
    PERF_STEP("cls_spawn/stalker", spawn_cls_stalker);
    set_money(tpHuman->m_dwMoney, false);

    animation().reload();

    movement().m_head.current.yaw = movement().m_head.target.yaw = movement().m_body.current.yaw =
        movement().m_body.target.yaw = angle_normalize_signed(-tpHuman->o_torso.yaw);
    movement().m_body.current.pitch = movement().m_body.target.pitch = 0;

    if (ai().get_game_graph())
    {
        // 50y (plans/optimization_mt/50y-invalid-dest-level-vertex.md): not a game vertex of another level, as in
        // CCustomMonster::net_Spawn (it reports the case): the vertex of the cross table stays
        if (ai().game_graph().valid_vertex_id(tpHuman->m_tGraphID) &&
            (!ai().get_level_graph() ||
                ai().game_graph().vertex(tpHuman->m_tGraphID)->level_id() == ai().level_graph().level_id()))
            ai_location().game_vertex(tpHuman->m_tGraphID);

        if (ai().game_graph().valid_vertex_id(tpHuman->m_tNextGraphID))
            movement().set_game_dest_vertex(tpHuman->m_tNextGraphID);
    }

    R_ASSERT2(ai().get_game_graph() && ai().get_level_graph() && ai().get_cross_table() &&
            (ai().level_graph().level_id() != u32(-1)),
        "There is no AI-Map, level graph, cross table, or graph is not compiled into the game graph!");

    setEnabled(TRUE);

    if (!Level().CurrentViewEntity())
        Level().SetEntity(this);

    if (!g_Alive())
        sound().set_sound_mask(u32(eStalkerSoundMaskDie));

    //загрузить иммунитеты из модельки сталкера
    IKinematics* pKinematics = smart_cast<IKinematics*>(Visual());
    VERIFY(pKinematics);
    CInifile* ini = pKinematics->LL_UserData();
    if (ini)
    {
        if (ini->section_exist("immunities"))
        {
            LPCSTR imm_sect = ini->r_string("immunities", "immunities_sect");
            conditions().LoadImmunities(imm_sect, pSettings);
        }

        if (ini->line_exist("bone_protection", "bones_protection_sect"))
        {
            m_boneHitProtection = xr_new<SBoneProtections>();
            m_boneHitProtection->reload(ini->r_string("bone_protection", "bones_protection_sect"), pKinematics);
        }
    }

    //вычислить иммунета в зависимости от ранга
    static float novice_rank_immunity = pSettings->r_float("ranks_properties", "immunities_novice_k");
    static float expirienced_rank_immunity = pSettings->r_float("ranks_properties", "immunities_experienced_k");

    static float novice_rank_visibility = pSettings->r_float("ranks_properties", "visibility_novice_k");
    static float expirienced_rank_visibility = pSettings->r_float("ranks_properties", "visibility_experienced_k");

    static float novice_rank_dispersion = pSettings->r_float("ranks_properties", "dispersion_novice_k");
    static float expirienced_rank_dispersion = pSettings->r_float("ranks_properties", "dispersion_experienced_k");

    CHARACTER_RANK_VALUE rank = Rank();
    clamp(rank, 0, 100);
    float rank_k = float(rank) / 100.f;
    m_fRankImmunity = novice_rank_immunity + (expirienced_rank_immunity - novice_rank_immunity) * rank_k;
    m_fRankVisibility = novice_rank_visibility + (expirienced_rank_visibility - novice_rank_visibility) * rank_k;
    m_fRankDisperison =
        expirienced_rank_dispersion + (novice_rank_dispersion - expirienced_rank_dispersion) * (1 - rank_k);

    // Global War: ranks of the mod go up to ~15000 (game_relations.ltx [rating]), and the clamp to 0..100 above gave
    // every NPC from rank 100 up the same accuracy. With [ranks_properties] rank_scale the dispersion goes from
    // dispersion_low_rank_k (rank 0) to dispersion_high_rank_k (rank_scale and above); without it - as before.
    static const float rank_scale = READ_IF_EXISTS(pSettings, r_float, "ranks_properties", "rank_scale", 0.f);
    static const float low_rank_dispersion =
        READ_IF_EXISTS(pSettings, r_float, "ranks_properties", "dispersion_low_rank_k", novice_rank_dispersion);
    static const float high_rank_dispersion =
        READ_IF_EXISTS(pSettings, r_float, "ranks_properties", "dispersion_high_rank_k", expirienced_rank_dispersion);
    if (rank_scale > 0.f)
    {
        float scaled_rank_k = float(Rank()) / rank_scale;
        clamp(scaled_rank_k, 0.f, 1.f);
        m_fRankDisperison = low_rank_dispersion + (high_rank_dispersion - low_rank_dispersion) * scaled_rank_k;
    }

    apply_faction_editor_immunities();

    if (!fis_zero(SpecificCharacter().panic_threshold()))
        m_panic_threshold = SpecificCharacter().panic_threshold();

    sight().setup(CSightAction(SightManager::eSightTypeCurrentDirection));

#ifdef _DEBUG
    if (ai().get_alife() && !Level().MapManager().HasMapLocation("debug_stalker", ID()))
    {
        CMapLocation* map_location = Level().MapManager().AddMapLocation("debug_stalker", ID());

        map_location->SetHint(cName());
    }
#endif // _DEBUG

    if (SpecificCharacter().terrain_sect().size())
    {
        movement().locations().Load(SpecificCharacter().terrain_sect().c_str());
    }

    sight().update();
    Exec_Look(.001f);

    m_pPhysics_support->in_NetSpawn(e);

    m_net_spawn_complete = true;
    // A model set by the Lua net_spawn (set_visual_name / set_visual in the binder): the animations, physics, immunities,
    // particles and the eye bone above already took it; the bone ids taken before the binder are taken again
    if (m_visual_swapped_on_spawn)
    {
        m_visual_swapped_on_spawn = false;
        on_visual_swapped(true);
    }

#if XR_PERF_METRICS
    m_first_spawn_ms = Device.dwTimeGlobal;
    m_first_cl_pending = g_Alive() && !getDestroy();
    m_first_phase = m_first_cl_pending ? FirstUpdatePhase::WaitingForUpdate : FirstUpdatePhase::Inactive;
    if (m_first_cl_pending)
        PERF_INC(stk_first_ready);
#endif
    return (true);
}

#if XR_PERF_METRICS
extern void OhDepQueue(CAI_Stalker&, void (*)(CAI_Stalker&, u32*));
extern void OhDepDrop(CAI_Stalker&);
extern bool OhDepBegin(CAI_Stalker&);
extern void OhDepEnd();
#endif

void CAI_Stalker::net_Destroy()
{
#if XR_PERF_METRICS
    OhDepDrop(*this);
#endif
    // 37-destroy-relcase-smooth.md: net_Destroy of a stalker (~54 us an object in the offline wave, objects/net_destroy/*)
    ZoneScopedN("stalker_net_Destroy");
    PERF_SCOPE(stalker_net_destroy);
#if XR_PERF_METRICS
    if (m_first_phase == FirstUpdatePhase::WaitingForUpdate)
        PERF_INC(stk_first_left);
    m_first_phase = FirstUpdatePhase::Inactive;
    m_first_cl_pending = false;
#endif
    m_net_spawn_complete = false; // ChangeVisual from now on: the model only, nothing is rebuilt for a leaving object
    inherited::net_Destroy();
    {
        ZoneScopedN("stalker_net_Destroy/inventory");
        PERF_SCOPE(stalker_net_destroy_inventory);
        CInventoryOwner::net_Destroy();
    }
    {
        ZoneScopedN("stalker_net_Destroy/physics");
        PERF_SCOPE(stalker_net_destroy_physics);
        m_pPhysics_support->in_NetDestroy();
    }

    // XXX: task scheduler
    //TaskScheduler->RemoveTask({ this, &CAI_Stalker::update_object_handler });
    Device.remove_from_seq_parallel(fastdelegate::FastDelegate0<>(this, &CAI_Stalker::update_object_handler));
    Device.remove_from_seq_parallel(fastdelegate::FastDelegate0<>(this, &CCustomMonster::Exec_Visibility));

#ifdef DEBUG
    fastdelegate::FastDelegate0<> f = fastdelegate::FastDelegate0<>(this, &CAI_Stalker::update_object_handler);
    xr_vector<fastdelegate::FastDelegate0<>>::const_iterator I;
    I = std::find(Device.seqParallel.begin(), Device.seqParallel.end(), f);
    VERIFY(I == Device.seqParallel.end());
    fastdelegate::FastDelegate0<> fv = fastdelegate::FastDelegate0<>(this, &CCustomMonster::Exec_Visibility);
    I = std::find(Device.seqParallel.begin(), Device.seqParallel.end(), fv);
    VERIFY(I == Device.seqParallel.end());
#endif

    xr_delete(m_ce_close);
    xr_delete(m_ce_far);
    xr_delete(m_ce_best);
    xr_delete(m_ce_angle);
    xr_delete(m_ce_safe);
    xr_delete(m_ce_ambush);
    xr_delete(m_boneHitProtection);
}

void CAI_Stalker::net_Save(NET_Packet& P)
{
    inherited::net_Save(P);
    m_pPhysics_support->in_NetSave(P);
}

bool CAI_Stalker::net_SaveRelevant() { return (inherited::net_SaveRelevant() || (PPhysicsShell() != NULL)); }
void CAI_Stalker::net_Export(NET_Packet& P)
{
    R_ASSERT(Local());

    // export last known packet
    R_ASSERT(!NET.empty());
    net_update& N = NET.back();
    //	P.w_float						(inventory().TotalWeight());
    //	P.w_u32							(m_dwMoney);

    P.w_float(GetfHealth());

    P.w_u32(N.dwTimeStamp);
    P.w_u8(0);
    P.w_vec3(N.p_pos);
    P.w_float /*w_angle8*/ (N.o_model);
    P.w_float /*w_angle8*/ (N.o_torso.yaw);
    P.w_float /*w_angle8*/ (N.o_torso.pitch);
    P.w_float /*w_angle8*/ (N.o_torso.roll);
    P.w_u8(u8(g_Team()));
    P.w_u8(u8(g_Squad()));
    P.w_u8(u8(g_Group()));

    float f1 = 0;
    GameGraph::_GRAPH_ID l_game_vertex_id = ai_location().game_vertex_id();
    P.w(&l_game_vertex_id, sizeof(l_game_vertex_id));
    P.w(&l_game_vertex_id, sizeof(l_game_vertex_id));
    //	P.w						(&f1,						sizeof(f1));
    //	P.w						(&f1,						sizeof(f1));
    if (ai().get_game_graph() && ai().game_graph().valid_vertex_id(l_game_vertex_id))
    {
        f1 = Position().distance_to(ai().game_graph().vertex(l_game_vertex_id)->level_point());
        P.w(&f1, sizeof(f1));
        f1 = Position().distance_to(ai().game_graph().vertex(l_game_vertex_id)->level_point());
        P.w(&f1, sizeof(f1));
    }
    else
    {
        P.w(&f1, sizeof(f1));
        P.w(&f1, sizeof(f1));
    }

    P.w_stringZ(m_sStartDialog);
}

void CAI_Stalker::net_Import(NET_Packet& P)
{
    R_ASSERT(Remote());
    net_update N;

    u8 flags;

    P.r_float();
    set_money(P.r_u32(), false);

    float health;
    P.r_float(health);
    SetfHealth(health);
    //	fEntityHealth = health;

    P.r_u32(N.dwTimeStamp);
    P.r_u8(flags);
    P.r_vec3(N.p_pos);
    P.r_float /*r_angle8*/ (N.o_model);
    P.r_float /*r_angle8*/ (N.o_torso.yaw);
    P.r_float /*r_angle8*/ (N.o_torso.pitch);
    P.r_float /*r_angle8*/ (N.o_torso.roll);
    id_Team = P.r_u8();
    id_Squad = P.r_u8();
    id_Group = P.r_u8();

    GameGraph::_GRAPH_ID graph_vertex_id = movement().game_dest_vertex_id();
    P.r(&graph_vertex_id, sizeof(GameGraph::_GRAPH_ID));
    graph_vertex_id = ai_location().game_vertex_id();
    P.r(&graph_vertex_id, sizeof(GameGraph::_GRAPH_ID));

    if (NET.empty() || (NET.back().dwTimeStamp < N.dwTimeStamp))
    {
        NET.push_back(N);
        NET_WasInterpolating = TRUE;
    }

    P.r_float();
    P.r_float();

    P.r_stringZ(m_sStartDialog);

    setVisible(TRUE);
    setEnabled(TRUE);
}

void CAI_Stalker::update_object_handler()
{
    if (mutant_evolution::controlled_stalker(*this) || mutant_evolution::knocked_stalker(*this))
    {
        // The HUD weapon belongs to the actor; a knocked stalker also cannot fire autonomously. The host's remaining inventory has no autonomous trigger.
        if (auto* weapon = smart_cast<CWeapon*>(inventory().ActiveItem()); weapon && weapon->H_Parent() == this)
            weapon->Action(kWPN_FIRE, CMD_STOP);
        return;
    }
    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerObjectHandlerUpdate);
    PERF_SCOPE(pseq_object_handler); // 22-game-thread.md: a seqParallel delegate (mt_object_handler)
    PERF_FF_CALLER(xray::perf::ff_caller::ObjectHandler); // 24-critical-path.md, M11: npc/ff/pick_oh
    if (!g_Alive())
        return;

#if XR_PERF_METRICS
    const bool measuring = OhDepBegin(*this);
#endif
    try
    {
        try
        {
            CObjectHandler::update();
        }
#if defined(DEBUG) && !defined(LUABIND_NO_EXCEPTIONS)
        catch (const luabind::cast_failed& message)
        {
            Msg("! Expression \"%s\" from luabind::object to %s", message.what(), message.info().name());
            throw;
        }
#endif
        catch (const std::exception& message)
        {
            Msg("! Expression \"%s\"", message.what());
            throw;
        }
        catch (...)
        {
            throw;
        }
    }
    catch (...)
    {
        CObjectHandler::set_goal(eObjectActionIdle);
        CObjectHandler::update();
    }
#if XR_PERF_METRICS
    if (measuring)
        OhDepEnd();
#endif
}

bool CAI_Stalker::mt_object_handler_update_allowed() const
{
    return m_client_updated &&
        (g_pGameLevel->WorldRendered() || g_pGamePersistent->IsMainMenuActive())
#ifdef DEBUG
        && !ShouldProcessOnRender()
#endif
    ;
}

void CAI_Stalker::create_anim_mov_ctrl(CBlend* b, Fmatrix* start_pose, bool local_animation)
{
    inherited::create_anim_mov_ctrl(b, start_pose, local_animation);
}

void CAI_Stalker::destroy_anim_mov_ctrl()
{
    inherited::destroy_anim_mov_ctrl();

    if (!g_Alive())
        return;

    if (getDestroy())
        return;

    movement().m_head.current.yaw = movement().m_body.current.yaw;
    movement().m_head.current.pitch = movement().m_body.current.pitch;
    movement().m_head.target.yaw = movement().m_body.current.yaw;
    movement().m_head.target.pitch = movement().m_body.current.pitch;

    movement().cleanup_after_animation_selector();
    {
        ZoneScopedN("CAI_Stalker::movement_update_destroy_anim");
        movement().update(0);
    }
}

// Stage 3, U1' of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md (always on in single player): UpdateCL
// rate LOD by the distance to the camera, on screen too. In a crowd 650-750 stalkers pass UpdateCL every frame (all of
// them within 30 m or seen within 60 m - the crow rules of CGameObject::UpdateCL), 12-29 ms a frame; those off
// screen are mostly crows already. At 30+ m a step of the position every 2nd-3rd frame is hardly seen.
//
// Why here (an early return at the top of the UpdateCL chain) and not in CObjectList::SingleUpdate: no change of the
// engine interface IGameObject, the decision needs the AI state anyway (enemy, hit memory, the weapon, the physics
// movement control), and the children are not skipped blindly: the parent is updated before its children
// (SingleUpdate recurses into H_Parent() first), so the weapon in the hands sees ucl_lod_skipped_this_frame() of
// its owner and skips itself only when idle (CWeapon::TrySkipNpcUpdateCL, its skip_owner_lod reason); a torch or any other child item
// keeps its full UpdateCL.
//
// What a skipped frame leaves out, and why it can wait:
//  - the movement along the path, the look (Exec_Look), the sound player: they run on m_client_update_delta, the
//    time since the last full UpdateCL. The next full one gets all of it (CCustomMonster::UpdateCL lifts its 100 ms
//    clamp after a skip), so the NPC walks the same distance - in steps of 2-3 frames;
//  - the animation tracks: not here at all - a stalker on screen gets them from the render every frame
//    (CKinematics::CalculateBones -> OnCalculateBones -> UpdateTracks); the animation selection (SelectAnimation),
//    the end callbacks checked in UpdateCL and the switch of animations come a skip later;
//  - the step manager: steps by absolute time, a skip delays a step; no sound or particles beyond 20 m anyway;
//  - the object handler (weapon planner, pushed to seqParallel), the sight manager, IK (it has its own interval):
//    a frame or two later;
//  - the bone particles: their life time counts Device.dwTimeDelta per UpdateCL - never skipped while they play.
// The spatial DB and the update list are kept by UpdateCLSkippedRoot(), the DEBUG check of SingleUpdate as well.

// K8 of plans/optimization_mt/26-framemove-game-next.md (package 2-B), temporary A/B switches, not saved, 0 = as before:
// - npc_ucl_lod_combat_seen_dist N (m): the combat tier also takes a fighting stalker drawn in the main pass last frame
//   if it is at least N m from the camera, the distance shrunk by the zoom like all the tiers here (a target in a 2D
//   scope or binoculars comes near and stays every frame; a second viewport - a 3D scope - keeps everybody every
//   frame). Every 2nd frame, whatever npc_ucl_lod_combat says (the combat tier itself must be on, N >= 2);
// - K8c (always on since 2026-10-18, its switch npc_oh_lod_combat 2 removed, 41-cvar-cleanup.md): the object handler
//   (the fire planner) of a fighting stalker farther than npc_perf_object_handler_lod_dist m (see
//   TrySkipObjectHandlerCombatLod): of one not drawn last frame on every 2nd UpdateCL, of one drawn last frame on every
//   2nd frame.
int npc_ucl_lod_combat_seen_dist = 50; // a tunable, not saved (the default since 2026-10-16)
// 26-framemove-game-next.md (FrameMove after the pipelined prepass), a temporary A/B switch, not saved, 0 = as before:
// npc_ucl_lod_combat_actor_dist N (m, try 20): the combat tier also takes a stalker whose enemy is the actor if nobody
// sees it (not drawn in the main pass last frame, no shadow within npc_perf_ucl_lod_dist, no second viewport) and it is
// N m or more from the camera (zoom-scaled), with no hit in the last UCL_LOD_COMBAT_HIT_MS and none of the every-frame
// cases. Every 2nd frame, like K8a. Heavy fight (s_r): ~67 such full UpdateCL a frame (stalker/ucl_lod/combat/
// deny_actor). What lags a frame: its movement step and look (it is off screen), the fire planner (the object handler
// runs on the full frames only - the start and stop of a burst); the shots themselves come from the weapon's own
// UpdateCL every frame, the hit reaction keeps every frame, turning the camera to it brings it back the next frame
int npc_ucl_lod_combat_actor_dist = 20; // a tunable, not saved (the default since 2026-10-16, 41-cvar-cleanup.md)

namespace
{
// A hit taken within this time counts as a fight
constexpr u32 UCL_LOD_RECENT_HIT_MS = 5000;
// The first frames after the spawn run in full: the net state, the physics movement control and the animation
// get settled there
constexpr u32 UCL_LOD_SPAWN_FRAMES = 30;
// The combat tier (F2 of plans/optimization_mt/24-critical-path.md): a hit taken within this time keeps every frame
constexpr u32 UCL_LOD_COMBAT_HIT_MS = 1500;
} // namespace

namespace world_commands
{
namespace
{
enum class AnimationOp : u8 { Select, Hold, ScheduleAndSelect };
struct AnimationPacket
{
    Fvector position;
    u32 previous, next;
    AnimationOp op;
};

struct EquipmentInput
{
    const CInventoryItem* active{};
    u32 current{}, next{};
    u16 slot{};
    bool weapon{}, hud{}, pending{};
};

struct WeaponInput
{
    const CWeapon* weapon{};
    const CAI_Stalker* owner{};
    u32 current{}, next{}, link{};
    float shotTime{};
    bool empty{};
};

struct EquipmentPlan
{
    bool combat{}, busy{}, hudBusy{};
};

static EquipmentInput readEquipment(const CAI_Stalker& npc)
{
    EquipmentInput result;
    result.slot = npc.inventory().GetActiveSlot();
    auto* active = npc.inventory().ActiveItem();
    result.active = active;
    if (active)
    {
        result.weapon = active->cast_weapon() != nullptr;
        if (auto* hud = active->cast_hud_item())
        {
            result.hud = true;
            result.current = hud->GetState();
            result.next = hud->GetNextState();
            result.pending = hud->IsPending() != FALSE;
        }
    }
    return result;
}

// The input list is built by PreUpdateCL, traversed only after its join.
// A weapon may be updated much later than its owner, so it has its own command.
struct HandlerInput
{
    const CObjectHandlerPlanner* planner{};
    bool initialized{}, empty{};
    u32 current{}, first{}, second{};
    bool hasSecond{};
};

static HandlerInput readHandler(const CObjectHandlerPlanner& planner)
{
    HandlerInput h;
    h.planner = &planner;
    h.initialized = planner.initialized();
    h.empty = planner.solution().empty();
    if (h.initialized)
        h.current = planner.current_action_id();
    if (!h.empty)
        h.first = planner.solution().front();
    if (planner.solution().size() > 1)
    {
        h.hasSecond = true;
        h.second = planner.solution()[1];
    }
    return h;
}

struct HandlerPlan
{
    PlannerTransition first, successor;
};

struct EquipmentFrame
{
    HandlerInput handlers[65536]{};
    WorldCommandBuffer<HandlerPlan> actions;
    WorldCommandBuffer<FireTransition> fire;
    u32 fireUsed{}, fireExpired{}, fireChanged{};
    WorldCommandBuffer<MagazineTransition> magazines;
    bool transitions{}, checkTransitions{};
    float dt{};
    u32 magazineUsed{}, magazineStale{}, decays{}, fires{}, misfires{};
    std::atomic<u32> handlerUsed{}, handlerChanged{}, replaced{};
    struct Chain { std::atomic<u32> head{0}; };
    Chain heads[65536];
    WeaponInput weapons[65536]{};
    EquipmentInput active[65536]{};
    WorldCommandBuffer<WeaponUpdate> commands;
    u32 valid{}, stale{}, full{}, hidden{}, idle{}, missing{}, frames{};
    bool verify{};
};
std::unique_ptr<EquipmentFrame> equipment;

struct StalkerSnapshot
{
    const CAI_Stalker* owner{};
    AnimationPacket animation{};
    u32 frame{}, last{}, row{u32(-1)};
    bool moving{};
};

struct StalkerCommands
{
    AnimationPacket animation;
    u32 row;
    bool moving, mandatory, capped;
    float distance;
    EquipmentPlan equipmentPlan{};
};

struct AnimationState
{
    WorldCommandBuffer<AnimationPacket> commands;
    WorldCommandBuffer<StalkerCommands> updates;
    std::unique_ptr<StalkerSnapshot[]> inputs;
    std::unique_ptr<u16[]> ids;
    std::atomic<u32> count{0};
    bool graph{};
    Fvector camera;
    float fov{}, baseFov{};
    u32 frame{}, delta{}, jobFrames{}, taken{}, full{}, movements{}, missingJobs{};
    int nearDist{}, farDist{}, combat{}, seen{}, actorDist{}, cap{};
    bool jobs{};
    Fvector actorPosition{};
    u32 now{}, interval{}, frames{}, requests{}, missing{}, stale{}, selects{}, holds{}, schedules{}, errors{};
    bool active{}, hasActor{}, verify{};
};

AnimationState state;

bool enabled()
{
    static const bool on = strstr(Core.Params, "-wcb_anim") != nullptr;
    return on;
}
}

bool StalkerUpdateJob::enabled()
{
    static const bool on = strstr(Core.Params, "-stalker_job") && strstr(Core.Params, "-npc_world_intents");
    return on;
}

void StalkerUpdateJob::snapshotWeapon(const CAI_Stalker& npc, CWeapon& weapon)
{
    if (!state.jobs || !equipment || weapon.ID() == u16(-1) || npc.ID() == u16(-1) ||
        g_pGameLevel->Objects.net_Find(weapon.ID()) != &weapon || !equipment->commands.reserve(weapon.ID()))
        return;
    auto& w = equipment->weapons[weapon.ID()];
    w = {&weapon, &npc, weapon.GetState(), weapon.GetNextState(), 0};
    if (equipment->transitions)
    {
        w.shotTime = weapon.fShotTimeCounter;
        w.empty = weapon.GetAmmoElapsed() == 0;
    }
    w.link = equipment->heads[npc.ID()].head.exchange(u32(weapon.ID()) + 1, std::memory_order_relaxed);
}

bool StalkerUpdateJob::takeWeapon(CWeapon& weapon, WeaponUpdate& update)
{
    if (!state.jobs || !equipment)
        return false;
    auto& f = *equipment;
    if (!f.commands.take(weapon.ID(), &weapon, update))
    {
        ++f.missing;
        return false;
    }
    const auto& w = f.weapons[weapon.ID()];
    if (weapon.H_Parent() != w.owner || weapon.GetState() != w.current || weapon.GetNextState() != w.next)
    {
        ++f.stale;
        return false;
    }
    if (f.verify)
    {
        const auto expected = weapon.GetState() != weapon.GetNextState() ? WeaponUpdate::Full :
            weapon.GetState() == CHUDState::eHidden ? WeaponUpdate::Hidden :
            weapon.GetState() == CHUDState::eIdle ? WeaponUpdate::Idle : WeaponUpdate::Full;
        if (expected != update)
        {
            Msg("! [equipment] mismatch weapon=%u", u32(weapon.ID()));
            return false;
        }
    }
    if (update == WeaponUpdate::Hidden)
        ++f.hidden;
    else if (update == WeaponUpdate::Idle)
        ++f.idle;
    else
        ++f.full;
    return true;
}

PlannerTransition StalkerUpdateJob::selectHandler(u16 id, CObjectHandlerPlanner& planner)
{
    const auto live = [&]()
    {
        if (planner.solution().empty())
            return PlannerTransition::Empty;
        if (!planner.initialized())
            return PlannerTransition::Start;
        return planner.current_action_id() == planner.solution().front() ?
            PlannerTransition::Continue : PlannerTransition::Replace;
    };
    static const bool enabled = strstr(Core.Params, "-job_transitions") != nullptr;
    if (!enabled || !equipment || !equipment->transitions || state.frame != Device.dwFrame)
        return live();
    auto& f = *equipment;
    HandlerPlan plan;
    if (!f.actions.take(id, &planner, plan))
        return live();
    const auto& input = f.handlers[id];
    const auto now = readHandler(planner);
    // solve() can advance the goal. Only consume the precomputed successor
    // when the new head is exactly the second action in the captured plan.
    const bool advanced = !now.empty && input.hasSecond && now.first == input.second;
    const auto op = advanced ? plan.successor : plan.first;
    if (now.initialized != input.initialized || now.current != input.current ||
        (!advanced && (now.empty != input.empty || now.first != input.first)))
    {
        ++f.handlerChanged;
        return live();
    }
    if (f.checkTransitions && op != live())
    {
        Msg("! [job_transitions] mismatch handler=%u", u32(id));
        return live();
    }
    ++f.handlerUsed;
    if (op == PlannerTransition::Replace)
        ++f.replaced;
    return op;
}

bool StalkerUpdateJob::takeFire(CWeapon& weapon, float dt, FireTransition& command)
{
    if (!state.jobs || !equipment || !equipment->transitions ||
        !equipment->fire.take(weapon.ID(), &weapon, command))
        return false;
    auto& f = *equipment;
    if (weapon.H_Parent() != f.weapons[weapon.ID()].owner || weapon.GetState() != CWeapon::eFire ||
        weapon.GetNextState() != CWeapon::eFire || dt != command.dt ||
        weapon.fShotTimeCounter != command.before || (weapon.GetAmmoElapsed() == 0) != command.empty)
    {
        ++f.fireChanged;
        return false;
    }
    if (f.checkTransitions && (command.expired != (weapon.fShotTimeCounter < 0) ||
        command.notifyEmpty != (weapon.fShotTimeCounter < 0 && weapon.GetAmmoElapsed() == 0) ||
        (!command.expired && command.after != weapon.fShotTimeCounter - dt)))
    {
        Msg("! [job_transitions] mismatch fire=%u", u32(weapon.ID()));
        return false;
    }
    ++f.fireUsed;
    f.fireExpired += command.expired;
    return true;
}

bool StalkerUpdateJob::takeMagazine(CWeapon& weapon, MagazineTransition& cmd)
{
    if (!state.jobs || !equipment || !equipment->transitions ||
        !equipment->magazines.take(weapon.ID(), &weapon, cmd))
        return false;
    auto& f = *equipment;
    if (weapon.H_Parent() != f.weapons[weapon.ID()].owner || weapon.GetState() != cmd.current ||
        weapon.GetNextState() != cmd.next || cmd.dt != Device.fTimeDelta ||
        (cmd.op == MagazineOp::Decay && cmd.before != weapon.fShotTimeCounter))
    {
        ++f.magazineStale;
        return false;
    }
    if (f.checkTransitions)
    {
        MagazineOp expected = MagazineOp::None;
        float timer = weapon.fShotTimeCounter;
        if (weapon.GetState() == weapon.GetNextState())
        {
            switch (weapon.GetState())
            {
            case CWeapon::eShowing: case CWeapon::eHiding: case CWeapon::eReload: case CWeapon::eIdle:
                expected = MagazineOp::Decay;
                timer -= Device.fTimeDelta;
                clamp(timer, 0.f, flt_max);
                break;
            case CWeapon::eFire: expected = MagazineOp::Fire; break;
            case CWeapon::eMisfire: expected = MagazineOp::Misfire; break;
            case CWeapon::eMagEmpty: expected = MagazineOp::Empty; break;
            }
        }
        if (cmd.op != expected || (expected == MagazineOp::Decay && timer != cmd.after))
        {
            Msg("! [job_transitions] mismatch magazine=%u", u32(weapon.ID()));
            return false;
        }
    }
    ++f.magazineUsed;
    f.decays += cmd.op == MagazineOp::Decay;
    f.fires += cmd.op == MagazineOp::Fire;
    f.misfires += cmd.op == MagazineOp::Misfire;
    return true;
}

static void computePacket(u16 id, u32 row, bool moving)
{
    if (!state.jobs)
        return;
    const auto& input = state.inputs[id];
    if (!input.owner || input.frame != state.frame || !state.updates.reserve(id))
        return;
    StalkerCommands cmd{};
    if (equipment)
    {
        ZoneScopedN("StalkerUpdateJob/Equipment");
        auto& f = *equipment;
        if (f.transitions)
        {
            const auto& h = f.handlers[id];
            if (h.planner && f.actions.reserve(id))
            {
                const auto op = h.empty ? PlannerTransition::Empty : !h.initialized ? PlannerTransition::Start :
                    h.current != h.first ? PlannerTransition::Replace : PlannerTransition::Continue;
                const auto successor = !h.initialized ? PlannerTransition::Start :
                    h.current == h.second ? PlannerTransition::Continue : PlannerTransition::Replace;
                f.actions.publish(id, h.planner, {op, successor});
                if (!state.graph)
                    StalkerUpdateJob::solveHandler(id, *h.planner);
            }
        }
        const auto& item = f.active[id];
        const u32 value = item.current;
        const bool changing = value != item.next || (value != CHUDState::eIdle && value != CHUDState::eHidden);
        cmd.equipmentPlan.combat = item.weapon && (value == CWeapon::eFire || value == CWeapon::eFire2 ||
            value == CWeapon::eMisfire || value == CWeapon::eMagEmpty);
        cmd.equipmentPlan.busy = item.weapon && changing && !cmd.equipmentPlan.combat;
        cmd.equipmentPlan.hudBusy = item.hud && (changing || item.pending);
        for (u32 link = f.heads[id].head.load(std::memory_order_relaxed); link; )
        {
            const u16 key = u16(link - 1);
            const auto& w = f.weapons[key];
            link = w.link;
            if (w.owner != input.owner)
                continue;
            auto op = WeaponUpdate::Full;
            if (w.current == w.next)
            {
                if (w.current == CHUDState::eHidden)
                    op = WeaponUpdate::Hidden;
                else if (w.current == CHUDState::eIdle)
                    op = WeaponUpdate::Idle;
            }
            f.commands.publish(key, w.weapon, op);
            if (f.transitions && f.magazines.reserve(key))
            {
                MagazineTransition transition{w.current, w.next, w.shotTime, f.dt};
                if (w.current == w.next)
                {
                    if (w.current == CWeapon::eShowing || w.current == CWeapon::eHiding ||
                        w.current == CWeapon::eIdle || w.current == CWeapon::eReload)
                    {
                        transition.op = MagazineOp::Decay;
                        transition.after = w.shotTime - f.dt;
                        clamp(transition.after, 0.f, flt_max);
                    }
                    else if (w.current == CWeapon::eFire)
                    {
                        transition.op = MagazineOp::Fire;
                        if (f.fire.reserve(key))
                        {
                            const bool expired = w.shotTime < 0.f;
                            f.fire.publish(key, w.weapon, {w.shotTime, f.dt, w.shotTime - f.dt,
                                w.empty, expired, expired && w.empty});
                        }
                    }
                    else if (w.current == CWeapon::eMisfire)
                        transition.op = MagazineOp::Misfire;
                    else if (w.current == CWeapon::eMagEmpty)
                        transition.op = MagazineOp::Empty;
                }
                f.magazines.publish(key, w.weapon, transition);
            }
        }
    }
    cmd.row = row;
    cmd.moving = moving;
    cmd.animation = input.animation;
    auto& anim = cmd.animation;
    if (state.hasActor && !(anim.position.distance_to_sqr(state.actorPosition) <= STALKER_LOD_MEDIUM_DIST_SQR))
    {
        anim.op = state.now < anim.previous ? AnimationOp::Hold : AnimationOp::ScheduleAndSelect;
        anim.next = state.now + state.interval;
    }
    cmd.distance = anim.position.distance_to(state.camera);
    if (state.fov > EPS && state.baseFov > EPS && state.fov < state.baseFov)
        cmd.distance *= std::tan(deg2rad(state.fov) * 0.5f) / std::tan(deg2rad(state.baseFov) * 0.5f);
    const bool farTier = cmd.distance >= float(state.nearDist) && state.farDist > 0 &&
        cmd.distance >= float(_max(state.nearDist, state.farDist));
    const u32 phase = state.frame + id;
    const u32 combat = state.combat >= 2 ? u32(state.combat) : 0;
    const bool period2 = !farTier || (combat && (state.seen > 0 || state.actorDist > 0));
    cmd.mandatory = (!period2 || !(phase & 1u)) && (!farTier || phase % 3 == 0) &&
        (combat <= (farTier ? 3u : 2u) || phase % combat == 0);
    cmd.capped = state.now - input.last + state.delta > u32(state.cap);
    state.updates.publish(id, input.owner, cmd);
}

void StalkerUpdateJob::publish(u16 id, u32 row, bool moving)
{
    if (!state.graph)
        return computePacket(id, row, moving);
    auto& input = state.inputs[id];
    input.row = row;
    input.moving = moving;
}

void StalkerUpdateJob::dispatch()
{
    if (!state.graph)
        return;
    const u32 count = state.count.load(std::memory_order_relaxed);
    if (!count)
        return;
    // The live planner may only be read before the first UpdateCL.
    if (equipment && equipment->transitions && strstr(Core.Params, "-job_solve"))
    {
        ZoneScopedN("ol_Graph/ReadWorld");
        xr_parallel_for(TaskRange<u32>(0, count, 32), true, [](const TaskRange<u32>& range)
        {
            ZoneScopedN("ol_Graph/Plan");
            for (u32 i = range.begin(); i != range.end(); ++i)
            {
                const u16 id = state.ids[i];
                if (auto* planner = equipment->handlers[id].planner)
                    StalkerUpdateJob::solveHandler(id, *planner);
            }
        });
    }
    CObjectList::submit_snapshot_jobs(count, [](u32 begin, u32 end)
    {
        for (u32 i = begin; i < end; ++i)
        {
            const u16 id = state.ids[i];
            const auto& input = state.inputs[id];
            computePacket(id, input.row, input.moving);
        }
    });
}

// A nested UpdateCL gets a separate binding, including when its command is missing.
struct StalkerApply
{
    static thread_local StalkerApply* current;
    StalkerApply* previous{};
    const CAI_Stalker* owner{};
    StalkerCommands cmd{};
    bool animationTaken{};
    explicit StalkerApply(const CAI_Stalker& npc)
    {
        if (!state.jobs)
            return;
        previous = current;
        current = this;
        if (state.updates.take(npc.ID(), &npc, cmd))
        {
            owner = &npc;
            ++state.taken;
        }
        else
            ++state.missingJobs;
    }
    ~StalkerApply()
    {
        if (current == this)
            current = previous;
    }
    static const EquipmentPlan* items(const CAI_Stalker& npc)
    {
        if (!equipment || !current || current->owner != &npc)
            return nullptr;
        const auto& input = equipment->active[npc.ID()];
        const auto live = readEquipment(npc);
        if (input.active != live.active || input.slot != live.slot || input.current != live.current ||
            input.next != live.next || input.pending != live.pending || input.hud != live.hud ||
            input.weapon != live.weapon || (live.weapon && !live.hud))
        {
            ++equipment->stale;
            return nullptr;
        }
        ++equipment->valid;
        return &current->cmd.equipmentPlan;
    }
    bool validLod(const CAI_Stalker& npc) const
    {
        return owner == &npc && state.frame == Device.dwFrame && state.now == Device.dwTimeGlobal &&
            state.delta == Device.dwTimeDelta && state.inputs[npc.ID()].last == npc.last_client_update_time() &&
            !std::memcmp(&cmd.animation.position, &npc.Position(), sizeof(Fvector)) &&
            !std::memcmp(&state.camera, &Device.vCameraPosition, sizeof(Fvector)) &&
            state.fov == Device.fFOV && state.baseFov == g_fov &&
            state.nearDist == npc_perf_ucl_lod_dist && state.farDist == npc_perf_ucl_lod_dist2 &&
            state.combat == npc_ucl_lod_combat && state.cap == npc_perf_ucl_lod_max_delta_ms &&
            state.seen == npc_ucl_lod_combat_seen_dist && state.actorDist == npc_ucl_lod_combat_actor_dist;
    }
};
thread_local StalkerApply* StalkerApply::current{};

bool StalkerUpdateJob::acceptMovement(u16 id, u32 row)
{
    auto* entry = StalkerApply::current;
    if (!entry || !entry->owner || entry->owner->ID() != id)
        return true;
    if (!entry->cmd.moving || entry->cmd.row != row)
        return false;
    entry->cmd.moving = false;
    ++state.movements;
    return true;
}
} // namespace world_commands

bool CAI_Stalker::TrySkipUpdateCLLod()
{
    if (!IsGameTypeSingle())
        return false;
    // The dead have their own path (the ragdoll, the corpse sleep); one on the way out has nothing to save
    if (!g_Alive() || getDestroy() || H_Parent())
        return false;

    // The tier by the distance to the camera. A zoomed camera without a second viewport (a 2D scope, binoculars)
    // shows far NPCs as big as near ones: shrink the distance by the zoom (the ratio of the half-angle tangents)
    auto* entry = world_commands::StalkerApply::current;
    const bool planned = entry && entry->validLod(*this);
    static const bool checkJob = strstr(Core.Params, "-stalker_job_verify") != nullptr;
    if (planned && !checkJob && !npc_cpp_profile::enabled() && (entry->cmd.mandatory || entry->cmd.capped))
    {
        ++world_commands::state.full;
        if (entry->cmd.mandatory)
            PERF_INC(stk_ucl_lod_full);
        else
            PERF_INC(stk_ucl_lod_deny_timecap);
        return false;
    }
    float dist;
    if (planned && !checkJob)
        dist = entry->cmd.distance;
    else
    {
        float squared;
        const bool preparedDistance = preparedCameraDistance(Position(), squared);
        dist = preparedDistance ? _sqrt(squared) : Position().distance_to(Device.vCameraPosition);
        static const bool verifyDistance = strstr(Core.Params, "-ucl_compute_verify") != nullptr;
        if (verifyDistance && preparedDistance && dist != Position().distance_to(Device.vCameraPosition))
            Msg("! [ucl_compute_diff] lod id=%u", u32(ID()));
        if (Device.fFOV > EPS && g_fov > EPS && Device.fFOV < g_fov)
            dist *= std::tan(deg2rad(Device.fFOV) * 0.5f) / std::tan(deg2rad(g_fov) * 0.5f);
        if (planned && dist != entry->cmd.distance)
            Msg("! [stalker_job] mismatch distance id=%u", u32(ID()));
    }
    const bool near_tier = dist < float(npc_perf_ucl_lod_dist);

    // F2 of plans/optimization_mt/24-critical-path.md: the combat tier (always on; npc_ucl_lod_combat N = 2..4, saved,
    // default 2; 0 / 1 = every frame) also takes the near and the fighting stalkers nobody looks at - see below. While
    // perf_metrics runs, it is checked with N < 2 too (stalker/ucl_lod/combat/*: how many it would take)
    const u32 combat_interval = npc_ucl_lod_combat >= 2 ? u32(npc_ucl_lod_combat) : 0;
#if XR_PERF_METRICS
    const bool measure = xray::perf::g_perf_metrics_active;
#else
    constexpr bool measure = false;
#endif
    if (near_tier && !combat_interval && !measure)
        return false; // near: every frame
    const bool far_tier = !near_tier && npc_perf_ucl_lod_dist2 > 0 &&
        dist >= float(_max(npc_perf_ucl_lod_dist2, npc_perf_ucl_lod_dist));

    const bool profile = npc_cpp_profile::enabled();

    // A full tick is mandatory if every possible cadence fires. Seen and actor
    // combat overrides use 2 even in the far tier. Other guards can only veto
    // skipping. Never predict a skip or move state reads across an UpdateCL.
    static const bool gate = strstr(Core.Params, "-ucl_gate") != nullptr;
    static const bool dueFast = gate || strstr(Core.Params, "-ucl_due") != nullptr;
    static const bool dueVerify = strstr(Core.Params, "-ucl_due_verify") != nullptr ||
        strstr(Core.Params, "-ucl_gate_verify") != nullptr;
    bool mandatory = false;
    if (dueFast && !profile)
    {
        const u32 phase = Device.dwFrame + ID();
        const u32 base = far_tier ? 3u : 2u;
        // A far combatant can use period 2 only with a configured override.
        const bool period2 = !gate || !far_tier || (combat_interval &&
            (npc_ucl_lod_combat_seen_dist > 0 || npc_ucl_lod_combat_actor_dist > 0));
        const bool due = (!period2 || (phase & 1u) == 0) && (!far_tier || phase % 3 == 0) &&
            (combat_interval <= base || phase % combat_interval == 0);
        // No skip is legal beyond the time cap, regardless of weapon or combat
        // state. Leave the original check below as the verification reference.
        mandatory = due || (gate && Device.dwTimeGlobal - last_client_update_time() +
            Device.dwTimeDelta > u32(npc_perf_ucl_lod_max_delta_ms));
        if (planned && checkJob && gate && mandatory != (entry->cmd.mandatory || entry->cmd.capped))
            Msg("! [stalker_job] mismatch cadence id=%u", u32(ID()));
        if (mandatory && !dueVerify)
        {
            if (due)
                PERF_INC(stk_ucl_lod_full);
            else
                PERF_INC(stk_ucl_lod_deny_timecap);
            return false;
        }
        if (dueVerify && mandatory)
        {
            static u32 checks = 0, capped = 0;
            capped += !due;
            if (++checks % 65536 == 0)
                Msg("* [ucl_due] checked=%u capped=%u", checks, capped);
        }
    }

    // A fight: the target, the hit reaction, the shots and the recoil need every frame (and the fight is what the
    // player looks at, at any distance)
    // Near stalkers take the combat branch unconditionally. Both tiers use the same
    // enemy and hit timestamp below, before any callbacks can change them.
    const CEntityAlive* enemy = memory().enemy().selected();
    const u32 last_hit = memory().hit().last_hit_time();
    bool use_combat_tier = near_tier || enemy ||
        (last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_RECENT_HIT_MS) || weapon_shot_effector().IsActive();
    // The weapon in the hands: firing - a fight; switching, reloading - its state machine runs from the UpdateCL of
    // the weapon, keep the owner (and the hands) in step with it
    bool weapon_busy = false;
    if (!use_combat_tier)
    {
        UCL_PROFILE_SCOPE(Game, LodWeapon);
        const auto* plan = world_commands::StalkerApply::items(*this);
        if (plan && !world_commands::equipment->verify)
        {
            use_combat_tier = plan->combat;
            weapon_busy = plan->busy;
        }
        else
        {
            CInventoryItem* active_item = inventory().ActiveItem();
            CWeapon* weapon = active_item ? active_item->cast_weapon() : nullptr;
            if (weapon)
            {
                const u32 state = weapon->GetState();
                if (state == CWeapon::eFire || state == CWeapon::eFire2 || state == CWeapon::eMisfire ||
                    state == CWeapon::eMagEmpty)
                    use_combat_tier = true;
                else if (state != CWeapon::eIdle && state != CWeapon::eHidden)
                    weapon_busy = true;
                else if (weapon->GetNextState() != state)
                    weapon_busy = true;
            }
            if (plan && (plan->combat != use_combat_tier || plan->busy != weapon_busy))
                Msg("! [equipment] mismatch combat=%u", u32(ID()));
        }
    }

    // Everything else that needs every frame:
    //  - the current (view) entity: the camera sits in it;
    //  - a second viewport (a 3D scope, binoculars): far NPCs are big in it;
    //  - the first frames after the spawn;
    //  - a jump, a lost footing, an external impulse, a forced physics control: the physics movement control
    //    drives the body there, a 2-3 frame step would snap it (the same rules as should_force_far_kinematic);
    //  - the movement driven by the animation (animation_movement_controlled: smart covers, animpoints, scripted
    //    animations with a root motion): the XFORM follows the animation in update_animation_movement_controller;
    //  - the animated collision body after a hit, an interactive motion or animation;
    //  - bone particles (their life time counts the frame delta per UpdateCL);
    //  - a busy weapon (see above; not in the combat tier: the weapon runs its own UpdateCL every frame anyway)
    const auto needs_every_frame = [this]() {
        UCL_PROFILE_SCOPE(Game, LodGuards);
        CInventoryItem* active_item = inventory().ActiveItem();
        CWeapon* weapon = active_item ? active_item->cast_weapon() : nullptr;
        if (weapon)
        {
            const u32 wstate = weapon->GetState();
            const u32 wnext = weapon->GetNextState();
            if (wstate == CWeapon::eFire || wstate == CWeapon::eFire2 ||
                wnext == CWeapon::eFire || wnext == CWeapon::eFire2)
                return true;
        }
        CPHMovementControl* movement_control = character_physics_support()->movement();
        return this == Level().CurrentEntity() || this == Level().CurrentViewEntity() ||
            Device.m_SecondViewport.IsSVPActive() || Device.dwFrame - spawn_time() < UCL_LOD_SPAWN_FRAMES ||
            (movement_control &&
                (movement_control->JumpState() || movement_control->ForcedPhysicsControl() ||
                    movement_control->bExernalImpulse || movement_control->IsLosingControl())) ||
            animation_movement_controlled() || character_physics_support()->animation_collision() ||
            character_physics_support()->is_interactive_motion() ||
            character_physics_support()->interactive_animation_running() || CParticlesPlayer::IsPlaying();
    };

    u32 interval = far_tier ? 3 : 2;
    bool combat_tier = false;
    bool seen_far = false; // K8a: taken by the combat tier while on screen
    bool actor_far = false; // npc_ucl_lod_combat_actor_dist: taken while the actor is its enemy
    if (use_combat_tier)
    {
        // The combat tier (F2): a near or fighting stalker the player does not see - not drawn in the main pass last
        // frame (the render flags of the previous frame; no second viewport), not drawn in shadows or lights while
        // within npc_perf_ucl_lod_dist (its shadow would step), the actor is not its enemy, no hit in the last
        // UCL_LOD_COMBAT_HIT_MS (the hit reaction), and none of the every-frame cases above. Runs every
        // npc_ucl_lod_combat-th frame (every 3rd at least beyond npc_perf_ucl_lod_dist2): the movement, the look and
        // the sound player get the whole time since the last full UpdateCL as in the distance tiers (the 100 ms clamp
        // of CCustomMonster::UpdateCL is lifted after a skip); the animation tracks come from whoever computes the
        // bones, as for the distance tiers; the weapon in the hands keeps its own UpdateCL unless idle (shots, reload);
        // the object handler (the fire planner) runs on the full frames only
        bool combat_ok = false;
        if (combat_interval || measure)
        {
            const CActor* actor = Actor();
            const bool svp = Device.m_SecondViewport.IsSVPActive();
            if (svp || rendered_in_main_pass())
            {
                // K8a (npc_ucl_lod_combat_seen_dist): a far fighter on screen, under the same refusals as the unseen
                // ones. While perf_metrics runs with the switch off, counted against 50 m (take_seen_far: how many it
                // would take), deny_seen as before
                const int seen_dist = npc_ucl_lod_combat_seen_dist > 0 ? npc_ucl_lod_combat_seen_dist :
                                                                          (measure ? 50 : 0);
                if (seen_dist > 0 && !svp && !near_tier && dist >= float(seen_dist) &&
                    !(enemy && actor && enemy->ID() == actor->ID()) &&
                    !(last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_COMBAT_HIT_MS) && !needs_every_frame())
                {
                    PERF_INC(stk_ucl_lod_combat_seen_far);
                    if (npc_ucl_lod_combat_seen_dist > 0)
                    {
                        combat_ok = combat_interval != 0;
                        seen_far = true;
                    }
                    else
                        PERF_INC(stk_ucl_lod_combat_seen);
                }
                else
                {
                    PERF_INC(stk_ucl_lod_combat_seen);
#if XR_PERF_METRICS
                    // 28-updatecl-main.md: deny_seen_{lt30,30_40,40_50} = of them, the ones refused by the distance
                    // alone (closer than 50 m and than the switch; every other condition of the take holds) - what
                    // npc_ucl_lod_combat_seen_dist 40 / 30 would add
                    if (measure && !svp && !near_tier && dist < 50.f &&
                        !(enemy && actor && enemy->ID() == actor->ID()) &&
                        !(last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_COMBAT_HIT_MS) && !needs_every_frame())
                    {
                        if (dist < 30.f)
                            PERF_INC(stk_ucl_lod_combat_seen_lt30);
                        else if (dist < 40.f)
                            PERF_INC(stk_ucl_lod_combat_seen_30_40);
                        else
                            PERF_INC(stk_ucl_lod_combat_seen_40_50);
                    }
#endif
                }
            }
            else if (near_tier && rendered_in_any_pass())
                PERF_INC(stk_ucl_lod_combat_shadow);
            else if (enemy && actor && enemy->ID() == actor->ID())
            {
                // npc_ucl_lod_combat_actor_dist: a fighter of the actor nobody sees (not drawn last frame, no shadow
                // near) N m or more from the camera, no hit within UCL_LOD_COMBAT_HIT_MS, none of the every-frame
                // cases. While perf_metrics runs with the switch off, counted against 20 m (take_actor_far: how many
                // it would take), deny_actor as before
                const int actor_dist = npc_ucl_lod_combat_actor_dist > 0 ? npc_ucl_lod_combat_actor_dist :
                                                                            (measure ? 20 : 0);
                if (actor_dist > 0 && dist >= float(actor_dist) &&
                    !(last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_COMBAT_HIT_MS) && !needs_every_frame())
                {
                    PERF_INC(stk_ucl_lod_combat_actor_far);
                    if (npc_ucl_lod_combat_actor_dist > 0)
                    {
                        combat_ok = combat_interval != 0;
                        actor_far = true;
                    }
                    else
                        PERF_INC(stk_ucl_lod_combat_actor);
                }
                else
                    PERF_INC(stk_ucl_lod_combat_actor);
            }
            else if (last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_COMBAT_HIT_MS)
                PERF_INC(stk_ucl_lod_combat_hit);
            else if (needs_every_frame())
                PERF_INC(stk_ucl_lod_combat_other);
            else
            {
                PERF_INC(stk_ucl_lod_combat_cand);
                combat_ok = combat_interval != 0;
            }
        }
        if (!combat_ok)
        {
            if (near_tier)
                PERF_INC(stk_ucl_lod_near); // near: every frame, not counted by npc_cpp_profile
            else
            {
                PERF_INC(stk_ucl_lod_deny_combat);
                if (profile)
                    npc_cpp_profile::count(ENpcCppProfileStage::UclLodDenyCombat);
            }
            return false;
        }
        combat_tier = true;
        // K8a: a fighter on screen every 2nd frame (a step of 3 frames would show), the unseen by npc_ucl_lod_combat;
        // a fighter of the actor every 2nd frame too (its aim and fire planner lag one frame at most)
        interval = (seen_far || actor_far) ? 2 : _max(interval, combat_interval);
    }
    else if (weapon_busy || needs_every_frame())
    {
        PERF_INC(stk_ucl_lod_deny_other);
        if (profile)
            npc_cpp_profile::count(ENpcCppProfileStage::UclLodDenyOther);
        return false;
    }

    // The own frame of the tier: by frames, not by time - at 80 ms a frame any "not before N ms" rule below the frame
    // time would never skip. The ID spreads the NPCs of a tier evenly over the frames
    if ((Device.dwFrame + ID()) % interval == 0)
    {
        PERF_INC(stk_ucl_lod_full);
        if (profile)
            npc_cpp_profile::count(ENpcCppProfileStage::UclLodFull);
        return false;
    }

    // The time cap: the next full UpdateCL comes a frame later at the earliest; do not let the time it gets grow
    // past npc_perf_ucl_lod_max_delta_ms (this frame's delta predicts the next one). At 80 ms a frame both tiers
    // fit into 250 ms; at 130+ ms a frame the cap turns the LOD off by itself
    const u32 elapsed = Device.dwTimeGlobal - last_client_update_time();
    if (elapsed + Device.dwTimeDelta > u32(npc_perf_ucl_lod_max_delta_ms))
    {
        PERF_INC(stk_ucl_lod_deny_timecap);
        if (profile)
            npc_cpp_profile::count(ENpcCppProfileStage::UclLodDenyTimeCap);
        return false;
    }

    // The combat tier: the recoil relaxes by the frame delta of each call (CWeaponShotEffector::Relax) - keep its pace
    // on the skipped frames, the shots of the weapon (its own UpdateCL) read it
    {
        if (dueVerify && mandatory)
            Msg("! [ucl_due] mismatch frame=%u id=%u", Device.dwFrame, u32(ID()));
        UCL_PROFILE_SCOPE(Game, Skip);
        PERF_SCOPE(stk_ucl_lod_skip_path); // 26-framemove-game-next.md: the skipped frame itself, inside lod_decide
        if (combat_tier && weapon_shot_effector().IsActive())
            weapon_shot_effector().Update();

        UpdateCLSkippedRoot();
    }
    if (combat_tier)
    {
        PERF_INC(stk_ucl_lod_skip_combat);
        if (seen_far)
            PERF_INC(stk_ucl_lod_skip_seen_far); // K8a: of them on screen
        if (actor_far)
            PERF_INC(stk_ucl_lod_skip_actor_far); // of them fighting the actor
    }
    else if (far_tier)
        PERF_INC(stk_ucl_lod_skip_d2);
    else
        PERF_INC(stk_ucl_lod_skip_d1);
    if (profile)
        npc_cpp_profile::count(far_tier ? ENpcCppProfileStage::UclLodSkipD2 : ENpcCppProfileStage::UclLodSkipD1);
    return true;
}

// Step 1 of plans/optimization_mt/22-game-thread.md: the object handler LOD (always on in single
// player). Session 2026-10-14 18:42 (~1000 NPCs around the player): game/pseq/object_handler 12 ms a frame, ~820
// runs a frame - every living stalker with a full UpdateCL runs its object handler (CObjectHandler::update ->
// CObjectHandlerPlanner::update, a seqParallel delegate) every frame. A run costs ~1.2 us in a quiet scene and 16-25 us
// in a fight: the fire actions ask can_kill_member() every frame, i.e. the friendly-fire pick of update_can_kill_info
// (up to 5 ObjectSpace ray queries against a crowd, spatial/q_ray ~600 a frame with ~47 results a ray).
//
// What a run does: the GOAP planner of the weapon / missile in the hands. solve() checks the evaluators of the current
// world state (the item state, ammo, the queue, aim timers...) and re-plans when one changed or the target changed
// (set_goal from the brain or a scheme, an item taken or dropped); then the current action executes: show / hide /
// strap, aim (inertia timers by absolute time), fire (inventory Action kWPN_FIRE start / stop, the friendly-fire
// check), queue wait, reload. The weapon's own state machine (shots, reload animation, switching) runs from the
// UpdateCL of the weapon, not here. The planner uses no frame delta: its timers are Device.dwTimeGlobal stamps, so a
// later run sees the real elapsed time.
//
// Skipped: an idle stalker farther than npc_perf_object_handler_lod_dist from the camera -
// the planner is initialized, nothing changed since its last solve (solution_actual_flag), the goal is reached (one
// action in the solution) and that action is idle / strapped / aiming-ready; the item in the hands (if any) is idle or
// hidden with no pending or next state; no enemy, no hit in the last 5 s, no recoil. Such a run only re-checks the
// evaluators and executes an idle action; skipping it delays the reaction to a world change the planner does not hear
// of (the item state changed by someone else) by at most npc_perf_object_handler_lod_max_ms. A new goal, a new or
// dropped item reset the actuality and run at once; everything mid-action (fire, queue wait, aim, reload, show, hide,
// strapping, switch, throw) runs every UpdateCL as before. Never skipped: the view entity, the first frames after the
// spawn. On screen (or with a second viewport): every npc_perf_object_handler_lod_every_seen-th UpdateCL; off screen:
// every npc_perf_object_handler_lod_every_unseen-th one (the counter counts UpdateCL passes, so it stacks with the
// UpdateCL LOD; the time cap bounds both). The per-NPC counter starts at ID % N to spread the runs over the frames.
// update_sound_player is not included: 0.1 us a run, 0.06-0.1 ms a frame in all.
namespace
{
// The camera distance of the object handler LOD, shrunk by a zoomed camera the way TrySkipUpdateCLLod does
float ai_stalker_oh_lod_camera_distance(const CAI_Stalker& stalker)
{
    float dist = stalker.Position().distance_to(Device.vCameraPosition);
    if (Device.fFOV > EPS && g_fov > EPS && Device.fFOV < g_fov)
        dist *= std::tan(deg2rad(Device.fFOV) * 0.5f) / std::tan(deg2rad(g_fov) * 0.5f);
    return dist;
}
} // namespace

static bool activeHudBusy(const CAI_Stalker& npc)
{
    const auto* plan = world_commands::StalkerApply::items(npc);
    if (plan && !world_commands::equipment->verify)
        return plan->hudBusy;
    auto* active = npc.inventory().ActiveItem();
    auto* hud = active ? active->cast_hud_item() : nullptr;
    const bool busy = hud && (hud->IsPending() || hud->GetState() != hud->GetNextState() ||
        (hud->GetState() != CHUDState::eIdle && hud->GetState() != CHUDState::eHidden));
    if (plan && plan->hudBusy != busy)
        Msg("! [equipment] mismatch hud=%u", u32(npc.ID()));
    return busy;
}

bool CAI_Stalker::TrySkipObjectHandlerLod()
{
    // Every run stamps its time: the time cap below counts from it
    const auto run = [this]() {
        m_object_handler_lod_last_time = Device.dwTimeGlobal;
        m_object_handler_lod_last_frame = Device.dwFrame;
        m_object_handler_lod_combat_skipped = false;
        PERF_INC(npc_oh_full);
        return false;
    };
    if (!IsGameTypeSingle())
        return run();

    // Near: the view entity, the first frames after the spawn, within the distance
    if (this == Level().CurrentEntity() || this == Level().CurrentViewEntity() ||
        Device.dwFrame - spawn_time() < UCL_LOD_SPAWN_FRAMES ||
        ai_stalker_oh_lod_camera_distance(*this) < float(npc_perf_object_handler_lod_dist))
    {
        PERF_INC(npc_oh_keep_near);
        m_object_handler_lod_skips = 0;
        return run();
    }

    // A fight: the enemy, a recent hit, the recoil
    bool fight = memory().enemy().selected() != nullptr || weapon_shot_effector().IsActive();
    if (!fight)
    {
        const u32 last_hit = memory().hit().last_hit_time();
        fight = last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_RECENT_HIT_MS;
    }
    if (fight)
    {
        if (TrySkipObjectHandlerCombatLod())
            return true;
        PERF_INC(npc_oh_keep_fight);
        m_object_handler_lod_skips = 0;
        return run();
    }

    // Busy: the planner is about to re-plan or mid-way to its goal, its action is not an idle one, or the item in
    // the hands is not settled
    CObjectHandlerPlanner& oh_planner = CObjectHandler::planner();
    bool busy = !oh_planner.initialized() || !oh_planner.solution_actual_flag() || oh_planner.solution().size() != 1;
    if (!busy)
    {
        switch (oh_planner.current_action_state_id())
        {
        case ObjectHandlerSpace::eWorldOperatorIdle: // eWorldOperatorNoItemsIdle too (the same state id)
        case ObjectHandlerSpace::eWorldOperatorStrapped: break;
        case ObjectHandlerSpace::eWorldOperatorAimingReady1:
        case ObjectHandlerSpace::eWorldOperatorAimingReady2:
        {
            // Aiming ready (CObjectActionAim): its execute sets the aimed property once the aim time is over - idle
            // only after a run past that moment did it
            const auto& action = oh_planner.current_action();
            const u32 start = action.start_level_time();
            busy = m_object_handler_lod_last_time < start ||
                m_object_handler_lod_last_time - start < action.inertia_time();
            break;
        }
        default: busy = true;
        }
    }
    if (!busy)
    {
        busy = activeHudBusy(*this);
    }
    if (busy)
    {
        PERF_INC(npc_oh_keep_busy);
        m_object_handler_lod_skips = 0;
        return run();
    }

    // Idle and far: every N-th UpdateCL, at least once in npc_perf_object_handler_lod_max_ms (this frame's delta
    // predicts the next one)
    const bool seen = Device.m_SecondViewport.IsSVPActive() || rendered_in_main_pass();
    const u32 every =
        u32(_max(1, seen ? npc_perf_object_handler_lod_every_seen : npc_perf_object_handler_lod_every_unseen));
    if (m_object_handler_lod_skips == u32(-1))
        m_object_handler_lod_skips = u32(ID()) % every;
    const u32 elapsed = Device.dwTimeGlobal - m_object_handler_lod_last_time;
    if (m_object_handler_lod_skips + 1 >= every ||
        elapsed + Device.dwTimeDelta > u32(npc_perf_object_handler_lod_max_ms))
    {
        m_object_handler_lod_skips = 0;
        return run();
    }

    ++m_object_handler_lod_skips;
    PERF_INC(npc_oh_skipped);
    return true;
}

// K8c of plans/optimization_mt/26-framemove-game-next.md (always on since 2026-10-18): the object handler
// of a fighting stalker farther than npc_perf_object_handler_lod_dist from the camera (checked by the caller). Called
// from TrySkipObjectHandlerLod for a fight only. A run of the fire planner between two shot queues re-checks the
// evaluators (ammo, the queue, aim timers - absolute time stamps, so a later run sees the real elapsed time) and
// executes the aim / queue wait action; skipping it starts the next queue, a switch of the target or a reload a frame
// later. Never skipped (the run goes on as before):
//  - the weapon or missile in the hands is not settled: firing (eFire - the friendly-fire stop of CObjectActionFire
//    keeps its pace), a misfire, an empty magazine, reloading, showing, hiding, a pending or next state;
//  - the planner is not initialized or its world state changed since its last solve (a new goal from the brain, a new
//    item): it re-plans at once;
//  - the actor is the enemy, a hit in the last UCL_LOD_COMBAT_HIT_MS, a second viewport;
//  - npc_perf_object_handler_lod_max_ms since the last run would pass by the next frame.
// Not drawn in the main pass last frame: every 2nd UpdateCL pass - it stacks with the combat tier of the
// UpdateCL LOD (a run in 4 frames with npc_ucl_lod_combat 2; the time cap bounds it). Drawn: every 2nd frame by frames - a
// stalker whose UpdateCL runs every 2nd frame anyway (the distance tiers, K8a) is not slowed down more.
// Stats: npc/object_handler/combat/{cand_unseen, cand_seen} - runs it could thin out, {skip_unseen, skip_seen} - runs
// skipped.
bool CAI_Stalker::TrySkipObjectHandlerCombatLod()
{
    if (Device.m_SecondViewport.IsSVPActive())
        return false;
    const CEntityAlive* enemy = memory().enemy().selected();
    const CActor* actor = Actor();
    if (enemy && actor && enemy->ID() == actor->ID())
        return false;
    const u32 last_hit = memory().hit().last_hit_time();
    if (last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_COMBAT_HIT_MS)
        return false;

    if (activeHudBusy(*this))
        return false;

    CObjectHandlerPlanner& oh_planner = CObjectHandler::planner();
    if (!oh_planner.initialized() || !oh_planner.solution_actual_flag())
        return false;

    const bool seen = rendered_in_main_pass();
    if (seen)
        PERF_INC(npc_oh_combat_cand_seen);
    else
        PERF_INC(npc_oh_combat_cand_unseen);

    // The time cap (this frame's delta predicts the next one)
    const u32 elapsed = Device.dwTimeGlobal - m_object_handler_lod_last_time;
    if (elapsed + Device.dwTimeDelta > u32(npc_perf_object_handler_lod_max_ms))
        return false;
    if (seen)
    {
        if (Device.dwFrame - m_object_handler_lod_last_frame >= 2)
            return false;
        PERF_INC(npc_oh_combat_skip_seen);
    }
    else
    {
        if (m_object_handler_lod_combat_skipped)
            return false;
        PERF_INC(npc_oh_combat_skip_unseen);
    }
    m_object_handler_lod_combat_skipped = true;
    return true;
}

// The friendly-fire pick LOD (with the object handler LOD above): update_can_kill_info casts up to 5 ray queries
// from the muzzle every frame for every stalker whose fire action, sight or fire_make_sense asks can_kill_member /
// can_kill_enemy / pick_distance. A stalker nobody sees (off screen, no second viewport, farther than
// npc_perf_object_handler_lod_dist from the camera, not the view entity, not fighting the actor) keeps its last pick
// for up to npc_perf_object_handler_lod_pick_ms: it fires at the same rate, but stops for a friend crossing its line of
// fire (or starts again) up to that much later. The actor's fight is never affected.
bool CAI_Stalker::can_kill_pick_lod_reuse() const
{
    if (npc_perf_object_handler_lod_pick_ms <= 0 || !IsGameTypeSingle())
        return false;
    if (!m_pick_frame_id || m_ff_cache_item == u16(-1) ||
        Device.dwTimeGlobal - m_pick_time >= u32(npc_perf_object_handler_lod_pick_ms))
        return false;
    if (Device.m_SecondViewport.IsSVPActive() || rendered_in_main_pass())
        return false;
    if (this == Level().CurrentEntity() || this == Level().CurrentViewEntity())
        return false;
    if (angle_difference(movement().m_body.current.yaw, movement().m_body.target.yaw) > 0.02f ||
        angle_difference(movement().m_head.current.yaw, movement().m_head.target.yaw) > 0.02f)
        return false;
    const CEntityAlive* enemy = memory().enemy().selected();
    if (enemy && Position().distance_to_sqr(enemy->Position()) < _sqr(10.f))
        return false;
    const CActor* actor = Actor();
    if (enemy && actor && enemy->ID() == actor->ID())
        return false;
    return ai_stalker_oh_lod_camera_distance(*this) >= float(npc_perf_object_handler_lod_dist);
}

// Step 1 of 22-game-thread.md, part B: corpses in the scheduler (always on).
// A dead stalker stays registered with the living interval (100..625 ms, CCustomMonster::net_Spawn). Its update
// (session 2026-10-14 18:42: stalker/shed/dead 2-14 a frame, i.e. a count, not ms; dead_think 2-12 us) does:
// the NET queue, the forget-killer event after FORGET_KILLER_TIME, the corpse render tier and the pose freeze
// (UpdateDeadNpcRenderTier), fire particles and blood drops, KillEntity once, the dead Think (CStalkerActionDead:
// fire on death, then the drop of the items in the slots once the ragdoll allows it), UpdateInventoryOwner (the
// actual drop), the physics support (the collision activation delay, CPHDestroyable, the movement control), and the
// Lua binder only for the first npc_perf_long_dead_skip_binder_ms (5 s). Measured cost of all of it: a few us an update,
// ~0.1-0.2 ms a frame. What the corpses cost is scheduler steps: the scheduler runs a fixed 128 steps a frame and
// every object is ~14 s late, so each corpse update takes a step from a living stalker or an item.
// A corpse that is settled - dead for more than 10 s (the death handling and the binder are done), the ragdoll
// asleep or gone, nothing in the hands (the weapon dropped by the dead action) - gets
// npc_perf_dead_shed_interval_ms instead; the next update after it sees the whole elapsed time (DT is clamped to
// t_max by the scheduler). Late by that much: the forget-killer event, the pose freeze, burn particles and blood
// drops of the corpse. Not affected: a corpse that still holds an item (the drop keeps its pace), searching the
// corpse (the use callback is set by the binder in the first seconds). Note: the steps freed go to other objects,
// living stalkers among them - the AI reacts sooner, but the scheduler time a frame may grow, not shrink.
// A corpse that stops being settled (the ragdoll woken by a hit or a push, an item put in its hands, revived) gets
// the living interval back at its next update.
namespace
{
constexpr u32 AI_STALKER_DEAD_SHED_SETTLE_MS = 10000;
// CCustomMonster::net_Spawn
constexpr u32 AI_STALKER_SHED_T_MIN = 100;
constexpr u32 AI_STALKER_SHED_T_MAX = 250;
} // namespace

void CAI_Stalker::UpdateDeadShedLod()
{
    bool settled = false;
    if (!g_Alive() && !getDestroy())
    {
        const u32 death_time = GetLevelDeathTime();
        const CPhysicsShell* shell = PPhysicsShell();
        settled = death_time && Device.dwTimeGlobal > death_time &&
            Device.dwTimeGlobal - death_time > AI_STALKER_DEAD_SHED_SETTLE_MS && (!shell || !shell->isEnabled()) &&
            !inventory().ActiveItem();
    }

    if (settled)
    {
        // The scheduler takes dwMin = t_min, dwMax = (1000 + t_max) / 2 (xrSheduler.cpp): t_max = 2 * t - 1000 gives
        // dwMax = t. 14-bit fields: t <= 8000 (the cvar range)
        const u32 interval = u32(_max(1000, _min(npc_perf_dead_shed_interval_ms, 8000)));
        shedule.t_min = interval;
        shedule.t_max = 2 * interval - 1000;
        m_dead_shed_lod_applied = true;
        PERF_INC(stk_shed_dead_lod);
        return;
    }

    if (m_dead_shed_lod_applied)
    {
        shedule.t_min = AI_STALKER_SHED_T_MIN;
        shedule.t_max = AI_STALKER_SHED_T_MAX;
        m_dead_shed_lod_applied = false;
    }
}

// 28-plan.md S4 (-ucl_workers 1): the worker half of the UpdateCL dispatcher for the LOD tier "full" - a root stalker
// far from the camera, not drawn in the last frame, not in a fight: the whole CAI_Stalker::UpdateCL runs on a task worker
// in place (its own state: LOD timers, movement, XFORM, animation pairs, own skeleton under the model lock, step timers).
// The effects that belong to the owner (main's seqParallel list, sounds, the spatial DB, the physics body moves) are
// events of the thread-local UclWorkerScope, applied by CAI_Stalker::UclWorkerApplyEvent in the drain at the object's
// position. Everything the gate is not sure about stays the owner's (the serial SingleUpdate).
namespace
{
bool ucl_worker_sight_safe(const CAI_Stalker& npc)
{
    using namespace SightManager;
    // One action only (setup_manager::select_action uses ::Random with several) and a direction-like target: no object
    // lookups of other objects' fields, no cover/search level graph scans
    if (npc.sight().actions().size() != 1)
        return false;
    switch (npc.sight().current_action().sight_type())
    {
    case eSightTypeCurrentDirection:
    case eSightTypePathDirection:
    case eSightTypeDirection:
    case eSightTypePosition:
    case eSightTypeAnimationDirection: return true;
    default: return false;
    }
}
} // namespace

bool CAI_Stalker::UclWorkerClassify()
{
    // Read-only gate, called in the parallel PreUpdateCL pass (before any UpdateCL of the frame). No writes here: the
    // tile task repeats it right before the first write and falls back to the owner if it says no.
    // Each refusal keeps the object the owner's (the serial SingleUpdate in the drain); nothing is written here
    const auto reject = [](u32) -> bool { return false; };
    if (!IsGameTypeSingle() || !g_Alive() || getDestroy() || H_Parent() || !processing_enabled())
        return reject(1);
    if (ID() == u16(-1) || !g_pGameLevel || g_pGameLevel->Objects.net_Find(ID()) != this)
        return reject(2);
    if (this == Level().CurrentEntity() || this == Level().CurrentViewEntity() || Device.m_SecondViewport.IsSVPActive())
        return reject(3);
    // not in the main pass of the last frame: the shadow/light passes do not exclude (they are the far crowd of
    // 27-tiers.csv "full" rendered=0; the bones of a shadow-only object are still its own model under the model lock)
    if (rendered_in_main_pass())
        return reject(4);
    if (Device.dwFrame - spawn_time() < UCL_LOD_SPAWN_FRAMES)
        return reject(5);
    // the plan's queues: main's seqParallel push is an event, the object handler must be ready to take the delegate
    if (!g_mt_config.test(mtSoundPlayer) || !g_mt_config.test(mtObjectHandler) || !CObjectHandler::planner().initialized())
        return reject(6);
    // 28-plan.md S5: the distance tier is no longer a refusal - the near (off screen) stalkers that pass every check
    // below run on a worker too (the movement gate keeps the ones that would need ODE or a nearest query the owner's)
    // no fight: no enemy, no recent hit, no recoil, the weapon in the hands is not firing / switching / reloading
    if (memory().enemy().selected())
        return reject(8);
    const u32 last_hit = memory().hit().last_hit_time();
    if (last_hit && Device.dwTimeGlobal - last_hit < UCL_LOD_RECENT_HIT_MS)
        return reject(9);
    if (weapon_shot_effector().IsActive())
        return reject(10);
    if (CInventoryItem* const active_item = inventory().ActiveItem())
    {
        if (const CWeapon* const weapon = active_item->cast_weapon())
        {
            const u32 state = weapon->GetState();
            if (state == CWeapon::eFire || state == CWeapon::eFire2 || state == CWeapon::eMisfire ||
                state == CWeapon::eMagEmpty)
                return reject(11);
            if (state != CWeapon::eIdle && state != CWeapon::eHidden)
                return reject(11);
            if (weapon->GetNextState() != state)
                return reject(11);
        }
    }
    // An inactive controller is destroyed by UpdateCL. Its teardown can queue
    // a level path on Device.seqParallel, which only the owner may mutate.
    if (animation_movement() || character_physics_support()->animation_collision() ||
        character_physics_support()->is_interactive_motion() ||
        character_physics_support()->interactive_animation_running() || CParticlesPlayer::IsPlaying())
        return reject(12);
    CPHMovementControl* const movement_control = character_physics_support()->movement();
    if (!movement_control || movement_control->JumpState() || movement_control->ForcedPhysicsControl() ||
        movement_control->bExernalImpulse || movement_control->IsLosingControl())
        return reject(13);
    if (PPhysicsShell())
        return reject(14);
    if (mutant_evolution::possessed(*this) || mutant_evolution::controlled_stalker(*this))
        return reject(15);
    if (GetScriptControl() || bfScriptAnimation())
        return reject(16);
    // animation manager: own pairs and own skeleton only; smart cover is not this pilot
    if (movement().in_smart_cover() || !animation().ucl_worker_safe())
        return reject(17);
    if (!ucl_worker_sight_safe(*this))
        return reject(18);
    // movement: the frame stays in the idle / kinematic branches (no path build, no nearest query, no ODE step)
    if (!movement().ucl_worker_frame_safe())
        return reject(19);
    return true;
}

bool CAI_Stalker::UclWorkerUpdate()
{
    // The gate again on the worker side, before any write (the classification saw the same pre-state; a disagreement
    // falls back to the owner's serial path - nothing has been touched then).
    if (!UclWorkerClassify())
        return false;
    // The sequence of CAI_Stalker::UpdateCL (the PERF_SCOPE / START_PROFILE macros are main-only, the counters are
    // per-thread; the worker phase is timed by the dispatcher)
    bool lod_skip = TrySkipUpdateCLLod(); // the skip path (UpdateCLSkippedRoot) is worker-safe under the same scope
    if (lod_skip)
        return true;
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
    _mm_prefetch(reinterpret_cast<const char*>(m_sight_manager), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(m_movement_manager), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(m_weapon_shot_effector), _MM_HINT_T0);
#endif
    if (g_Alive())
    {
        if (TrySkipObjectHandlerLod())
        {
            // not this UpdateCL (npc/object_handler/skipped)
        }
        else
        {
            // g_mt_config.test(mtObjectHandler) && CObjectHandler::planner().initialized() held by the gate: the delegate
            // goes to main's seqParallel list on the owner
            ucl_worker_event(ucl_event_object_handler);
        }
        if (movement().movement_type() != eMovementTypeStand && movement().mental_state() == eMentalStateDanger &&
            movement().speed(character_physics_support()->movement()) > EPS_L)
        {
            if ((eBodyStateStand == movement().body_state()) && (eMovementTypeRun == movement().movement_type()))
                ucl_worker_event(ucl_event_danger_sound);
        }
    }
    inherited::UpdateCL();
    character_physics_support()->in_UpdateCL();
    if (g_Alive())
    {
        VERIFY(!m_pPhysicsShell);
        try
        {
            if (!mutant_evolution::controlled_stalker(*this))
                sight().update();
        }
        catch (...)
        {
            sight().setup(CSightAction(SightManager::eSightTypeCurrentDirection));
            sight().update();
        }
        Exec_Look(client_update_fdelta());
        CStepManager::update(false);
        // the gate keeps weapon_shot_effector().IsActive() false: its Update() is the owner's and nothing to do here
    }
    return true;
}

void CAI_Stalker::UclWorkerApplyEvent(const UclWorkerEvent& event)
{
    // The owner's half of one worker event, at the object's position in the drain (the order of the serial walk)
    switch (static_cast<EUclWorkerEvent>(event.kind))
    {
    case ucl_event_object_handler:
        Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(this, &CAI_Stalker::update_object_handler));
        break;
    case ucl_event_sound_player:
        Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(this, &CCustomMonster::update_sound_player));
        break;
    case ucl_event_danger_sound: sound().play(eStalkerSoundRunningInDanger); break;
    case ucl_event_spatial_move: spatial_move(); break;
    case ucl_event_set_position:
    {
        Fvector position;
        position.set(event.x, event.y, event.z);
        character_physics_support()->movement()->SetPosition(position);
        break;
    }
    case ucl_event_disable_character: character_physics_support()->movement()->DisableCharacter(); break;
    case ucl_event_character_velocity:
    {
        Fvector velocity;
        velocity.set(event.x, event.y, event.z);
        character_physics_support()->movement()->SetCharacterVelocity(velocity);
        break;
    }
    case ucl_event_step:
        // 28-plan.md S5 fixes: the step effects of a worker UpdateCL (the material pick under the foot, the step sound,
        // the collision particles, event_on_step) - the owner's, at this object's position in the drain
        CStepManager::apply_worker_step(u32(event.x), event.y != 0.f);
        break;
    default: break;
    }
}

bool CAI_Stalker::UclWorkerCheckState()
{
    // -ucl_workers_verify: the post-conditions of the worker UpdateCL in the drain (cheap field checks; the reference
    // comparison of the values is the verify run itself, see the report)
    if (GetUpdateFrame() != Device.dwFrame)
        return false;
    if (!_valid(Position()) || !_valid(XFORM().c))
        return false;
    if (!_valid(NET_Last.p_pos))
        return false;
    return true;
}

void CAI_Stalker::UpdateCL()
{
    UCL_PROFILE_ROOT(Game, ID());
    ZoneScopedN("ucl_CAI_Stalker");
    world_commands::StalkerApply applyJob(*this);
    // 39-ucl-stalker-spike.md: every piece of UpdateCL is in a subzone (lod_decide, prologue and the stages below), so
    // the own time of ucl_CAI_Stalker is only the zone edges and the few compares between them. A long own time then
    // means main stood still between the subzones (preempted / suspended, see the "! [ucl-stall]" line with offcpu),
    // not code of UpdateCL.
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
    // The LOD decision touches several distant parts of the stalker even on a skipped frame.
    _mm_prefetch(reinterpret_cast<const char*>(&m_pPhysics_support), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(&m_weapon_shot_effector), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(&m_main_pass_frame), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(&PositionStack), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(&m_sight_manager), _MM_HINT_T0);
#endif
    bool lod_skip;
    {
        ZoneScopedN("ucl_stalker_lod_decide");
        UCL_PROFILE_SCOPE(Game, Lod);
        PERF_SCOPE(stk_ucl_lod_decide); // 26-framemove-game-next.md: the rest of ucl/stalker
        lod_skip = TrySkipUpdateCLLod();
    }
    if (lod_skip)
        return;
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
    // Overlap the first reads of the full update with the prologue.
    _mm_prefetch(reinterpret_cast<const char*>(m_sight_manager), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(m_movement_manager), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(m_weapon_shot_effector), _MM_HINT_T0);
#endif
#if XR_PERF_METRICS
    if (m_first_cl_pending && g_Alive() && !getDestroy())
    {
        m_first_cl_pending = false;
        const u32 wait = Device.dwTimeGlobal - m_first_spawn_ms;
        PERF_INC(stk_first_cl_n);
        PERF_ADD(stk_first_cl_ms, wait);
        if (xray::perf::g_perf_metrics_active)
            xray::perf::UpdateMax(xray::perf::Metric::stk_first_cl_max_ms, wait);
    }
#endif
    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCL);
    PERF_SCOPE_IF(!g_Alive(), stk_ucl_dead);
    {
        ZoneScopedN("ucl_stalker_prologue");
#if XR_PERF_METRICS
        // 24-critical-path.md, M1: the full UpdateCL runs by what the render did with this stalker last frame
        if (xray::perf::g_perf_metrics_active)
        {
            if (!g_Alive())
                PERF_INC(stk_ucl_n_dead);
            else if (rendered_in_main_pass())
                PERF_INC(stk_ucl_n_onscreen);
            else if (rendered_in_any_pass())
                PERF_INC(stk_ucl_n_shadow_only);
            else
                PERF_INC(stk_ucl_n_offscreen);
        }
#endif
        // -npc_cpp_profile only (stage 0 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md): updates of a
        // living NPC off screen, and of those also farther than 25 m from the camera without an enemy - what an
        // update-rate LOD could skip (not seen in the last main pass; never while a second viewport renders)
        if (g_Alive() && npc_cpp_profile::enabled() && !Device.m_SecondViewport.IsSVPActive() && !rendered_in_main_pass())
        {
            npc_cpp_profile::count(ENpcCppProfileStage::UclLodOffscreen);
            if (!memory().enemy().selected() && this != Level().CurrentEntity() &&
                Position().distance_to_sqr(Device.vCameraPosition) > 25.f * 25.f)
                npc_cpp_profile::count(ENpcCppProfileStage::UclLodCandidate);
        }
    }
    START_PROFILE("stalker")
    START_PROFILE("stalker/client_update")
    VERIFY2(PPhysicsShell() || getEnabled(), cName().c_str());

    if (g_Alive())
    {
        {
            ZoneScopedN("ucl_stalker_object_handler");
            UCL_PROFILE_SCOPE(Game, Handler);
            PERF_SCOPE(stk_ucl_object_handler); // 24-critical-path.md, M2: stalker/ucl/* - the stages of UpdateCL
            // 22-game-thread.md, step 1: the object handler LOD of idle far stalkers (TrySkipObjectHandlerLod)
            if (TrySkipObjectHandlerLod())
            {
                // not this UpdateCL (npc/object_handler/skipped)
            }
            else if (g_mt_config.test(mtObjectHandler) && CObjectHandler::planner().initialized())
            {
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLObjectHandlerDispatch);
                // XXX: task scheduler
                //TaskScheduler->AddTask("CAI_Stalker::update_object_handler",
                //    { this, &CAI_Stalker::update_object_handler },
                //    { this, &CAI_Stalker::mt_object_handler_update_allowed });

#ifdef DEBUG
                fastdelegate::FastDelegate0<> f = fastdelegate::FastDelegate0<>(this, &CAI_Stalker::update_object_handler);
                xr_vector<fastdelegate::FastDelegate0<>>::const_iterator I;
                I = std::find(Device.seqParallel.begin(), Device.seqParallel.end(), f);
                VERIFY(I == Device.seqParallel.end());
#endif
                if (ucl_worker_active())
                    ucl_worker_event(ucl_event_object_handler); // 28-plan.md S4: main's seqParallel list is the owner's
                else
                    Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(this, &CAI_Stalker::update_object_handler));
#if XR_PERF_METRICS
                // The speculative aim / dependency queues are main-side experiments (-pseq/-oh_ keys): not from a worker
                if (!ucl_worker_active())
                {
                    OhDepQueue(*this, [](CAI_Stalker& npc, u32* values)
                    {
                        values[0] = npc.m_pick_frame_id;
                        values[1] = npc.m_pick_time;
                        values[2] = npc.m_ff_cache_reused;
                        values[3] = npc.m_can_kill_member;
                        values[4] = npc.m_can_kill_enemy;
                    });
                    extern void QueueObjectHandlerAim(u16, const Fvector&);
                    // Only speculate for recent full picks. A cold shooter always uses the normal path.
                    if (m_pick_time && Device.dwTimeGlobal - m_pick_time <= 500u)
                    {
                        QueueObjectHandlerAim(ID(), eye_matrix.k);
#if defined(XR_ARCHITECTURE_X64)
                        queue_weapon_ray_geometry();
#endif
                    }
                }
#endif
            }
            else
            {
                START_PROFILE("stalker/client_update/object_handler")
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLObjectHandlerDispatch);
                update_object_handler();
                STOP_PROFILE
            }
        }

        // Check the movement state before fetching the physics controller and its velocity.
        if (movement().movement_type() != eMovementTypeStand && movement().mental_state() == eMentalStateDanger &&
            movement().speed(character_physics_support()->movement()) > EPS_L)
        {
            ZoneScopedN("ucl_stalker_danger_movement_sound");
            UCL_PROFILE_SCOPE(Game, DangerSound);
            PERF_SCOPE(stk_ucl_danger_sound);
            if ((eBodyStateStand == movement().body_state()) && (eMovementTypeRun == movement().movement_type()))
            {
                if (ucl_worker_active())
                    ucl_worker_event(ucl_event_danger_sound); // 28-plan.md S4: the sound plays on the owner in the drain
                else
                    sound().play(eStalkerSoundRunningInDanger);
            }
            else
            {
                //				sound().play	(eStalkerSoundWalkingInDanger);
            }
        }
    }

    START_PROFILE("stalker/client_update/inherited")
    {
        ZoneScopedN("ucl_stalker_inherited");
        UCL_PROFILE_SCOPE(Game, Inherited);
        PERF_SCOPE(stk_ucl_inherited);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLInherited);
        inherited::UpdateCL();
    }
    STOP_PROFILE

    START_PROFILE("stalker/client_update/physics")
    {
        ZoneScopedN("ucl_stalker_physics");
        UCL_PROFILE_SCOPE(Game, Support);
        PERF_SCOPE(stk_ucl_physics);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLPhysics);
        m_pPhysics_support->in_UpdateCL();
    }
    STOP_PROFILE

    if (g_Alive())
    {
        VERIFY(!m_pPhysicsShell);

        START_PROFILE("stalker/client_update/sight_manager")
        {
            ZoneScopedN("ucl_stalker_sight_update");
            UCL_PROFILE_SCOPE(Game, Sight);
            PERF_SCOPE(stk_ucl_sight);
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLSightManager);
            try
            {
                if (!mutant_evolution::controlled_stalker(*this) && !mutant_evolution::knocked_stalker(*this))
                    sight().update();
            }
            catch (...)
            {
                sight().setup(CSightAction(SightManager::eSightTypeCurrentDirection));
                sight().update();
            }
        }
        STOP_PROFILE

        START_PROFILE("stalker/client_update/exec_look")
        {
            ZoneScopedN("ucl_stalker_exec_look");
            UCL_PROFILE_SCOPE(Game, Look);
            PERF_SCOPE(stk_ucl_exec_look);
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLExecLook);
            Exec_Look(client_update_fdelta());
        }
        STOP_PROFILE

        START_PROFILE("stalker/client_update/step_manager")
        {
            ZoneScopedN("ucl_stalker_step_manager");
            UCL_PROFILE_SCOPE(Game, Steps);
            PERF_SCOPE(stk_ucl_step_manager);
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLStepManager);
            CStepManager::update(false);
        }
        STOP_PROFILE

        START_PROFILE("stalker/client_update/weapon_shot_effector")
        {
            ZoneScopedN("ucl_stalker_weapon_shot_effector");
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerUpdateCLWeaponEffector);
            if (weapon_shot_effector().IsActive())
            {
                UCL_PROFILE_SCOPE(Game, Effector);
                PERF_SCOPE(stk_ucl_shot_effector);
                weapon_shot_effector().Update();
            }
        }
        STOP_PROFILE
    }
#ifdef DEBUG
    debug_text();
#endif
    STOP_PROFILE
    STOP_PROFILE
}

void CAI_Stalker::PHHit(SHit& H) { m_pPhysics_support->in_Hit(H, false); }
CPHDestroyable* CAI_Stalker::ph_destroyable() { return smart_cast<CPHDestroyable*>(character_physics_support()); }

u32 CAI_Stalker::vision_rays_budget() const
{
    const u32 base = static_cast<u32>(npc_perf_vision_rays_per_npc);
    if (base == 0)
        return 0;

    const EStalkerUpdateLod lod = get_cached_update_lod();
    switch (lod)
    {
    case EStalkerUpdateLod::Near: return base;
    case EStalkerUpdateLod::Medium: return _max(1u, (base * 2) / 3);
    case EStalkerUpdateLod::Far: return _max(1u, base / 4);
    default: return base;
    }
}

float CAI_Stalker::memory_collect_budget_multiplier() const
{
    const EStalkerUpdateLod lod = get_cached_update_lod();
    switch (lod)
    {
    case EStalkerUpdateLod::Near: return 1.0f;
    case EStalkerUpdateLod::Medium: return 0.75f;
    case EStalkerUpdateLod::Far: return 0.33f;
    default: return 1.0f;
    }
}

#if XR_PERF_METRICS
void CAI_Stalker::sample_first_update_wait() const
{
    // Called for living stalkers by the existing level scan, including those never scheduled.
    if (m_first_phase == FirstUpdatePhase::WaitingForUpdate)
    {
        PERF_INC(stk_first_pending);
        xray::perf::UpdateMax(xray::perf::Metric::stk_first_oldest_ms, Device.dwTimeGlobal - m_first_spawn_ms);
    }
    else if (m_first_phase == FirstUpdatePhase::WaitingForDecision)
        PERF_INC(stk_first_after_update);
}

void CAI_Stalker::record_first_decision(bool scripted)
{
    // Entry into the live AI branch, not necessarily a change of action or the start of motion.
    m_first_phase = FirstUpdatePhase::Inactive;
    const u32 wait = Device.dwTimeGlobal - m_first_spawn_ms;
    if (scripted)
        PERF_INC(stk_first_script);
    else
        PERF_INC(stk_first_think);
    PERF_ADD(stk_first_decision_ms, wait);
    if (xray::perf::g_perf_metrics_active)
        xray::perf::UpdateMax(xray::perf::Metric::stk_first_decision_max_ms, wait);
}
#endif

void CAI_Stalker::shedule_Update(u32 DT)
{
    ZoneScopedN("sh_CAI_Stalker");
    ZoneTextF("%s", cName().c_str());
    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleUpdate);
#if XR_PERF_METRICS
    const bool first_update = m_first_phase == FirstUpdatePhase::WaitingForUpdate && g_Alive() && !getDestroy();
    PERF_SCOPE_IF(first_update, stk_first_update_cost);
    if (first_update)
    {
        m_first_phase = FirstUpdatePhase::WaitingForDecision;
        if (xray::perf::g_perf_metrics_active)
        {
            // The scheduler clamps DT. Use the same unclamped clock as alive_period_ms.
            const u32 wait = Device.dwTimeGlobal - m_first_spawn_ms;
            PERF_INC(stk_first_update_n);
            PERF_ADD(stk_first_update_ms, wait);
            xray::perf::UpdateMax(xray::perf::Metric::stk_first_update_max_ms, wait);
            using M = xray::perf::Metric;
            static_assert(u32(M::stk_first_ge60000) == u32(M::stk_first_lt250) + 6);
            const u32 bucket = (wait >= 250) + (wait >= 1000) + (wait >= 5000) + (wait >= 15000) +
                (wait >= 30000) + (wait >= 60000);
            xray::perf::AddHist(M::stk_first_lt250, bucket);
        }
    }
#endif
    // 22-game-thread.md, step 1: the whole update of a corpse (stalker/shed/dead counts them)
    PERF_SCOPE_IF(!g_Alive(), stk_shed_dead_total);
    START_PROFILE("stalker")
    START_PROFILE("stalker/schedule_update")
    VERIFY2(getEnabled() || PPhysicsShell(), cName().c_str());

    if (!CObjectHandler::planner().initialized())
    {
        ZoneScopedN("sh_stalker_object_handler_planner_gate");
        START_PROFILE("stalker/client_update/object_handler")
        update_object_handler();
        STOP_PROFILE
    }
    //	if (Position().distance_to(Level().CurrentEntity()->Position()) <= 50.f)
    //		Msg				("[%6d][SH][%s]",Device.dwTimeGlobal,*cName());
    // Queue shrink
    VERIFY(_valid(Position()));
    u32 dwTimeCL = Level().timeServer() - NET_Latency;
    VERIFY(!NET.empty());
    {
        ZoneScopedN("sh_stalker_net_queue_shrink");
        while ((NET.size() > 2) && (NET[1].dwTimeStamp < dwTimeCL))
            NET.pop_front();
    }

    Fvector vNewPosition = Position();
    VERIFY(_valid(Position()));
    // *** general stuff
    float dt = float(DT) / 1000.f;
    const u32 now_ms = Device.dwTimeGlobal;
    const EStalkerUpdateLod update_lod = get_stalker_update_lod(*this);
    const bool run_visibility = should_run_stalker_lod_stage(
        *this, m_next_visibility_update_time, m_visibility_update_interval, get_stalker_visibility_interval(*this, update_lod), now_ms);
    const bool run_think = should_run_stalker_lod_stage(
        *this, m_next_think_update_time, m_think_update_interval, get_stalker_think_interval(*this, update_lod), now_ms);
    // 22-game-thread.md (diagnostics only): the LOD tier of this update and the interval it covers (DT, the scheduler
    // lateness included): stalker/shed/dt_ms / (lod_near + lod_medium + lod_far + dead) = the real update period
    PERF_ADD(stk_shed_dt_ms, DT);
    // DT is clamped by the scheduler to max(t_max, 1000) ms (xrSheduler.cpp), so dt_ms tops out at 1 s a stalker under
    // overload; the real gap between two updates of a live stalker comes from its own timestamp:
    // stalker/shed/alive_period_ms / alive_period_n = the real update period of live stalkers
    if (g_Alive())
    {
        if (npc_combat_stats::enabled())
            npc_combat_stats::sample(npc_combat_stats::Event::Schedule, ID(), spawn_time());
        if (m_shed_alive_last_ms)
        {
            PERF_ADD(stk_shed_alive_period_ms, now_ms - m_shed_alive_last_ms);
            PERF_INC(stk_shed_alive_period_n);
        }
        m_shed_alive_last_ms = now_ms;
    }
    if (!g_Alive())
        PERF_INC(stk_shed_dead);
    else if (update_lod == EStalkerUpdateLod::Near)
        PERF_INC(stk_shed_lod_near);
    else if (update_lod == EStalkerUpdateLod::Medium)
        PERF_INC(stk_shed_lod_medium);
    else
        PERF_INC(stk_shed_lod_far);

    if (g_Alive())
    {
        ZoneScopedN("sh_stalker_alive_precalc");
        START_PROFILE("stalker/schedule_update/precalc")
        {
            ZoneScopedN("sh_stalker_anim_delayed_callbacks");
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerSchedulePrecalc);
            PERF_SCOPE(stk_shed_anim_callbacks);
            animation().play_delayed_callbacks();
        }

#ifndef USE_SCHEDULER_IN_AGENT_MANAGER
        // Optimization: throttle agent_manager updates based on LOD
        {
            ZoneScopedN("sh_stalker_agent_manager");
            const bool run_agent_manager = should_run_stalker_lod_stage(*this,
                m_next_agent_manager_update_time, m_agent_manager_update_interval,
                get_stalker_agent_manager_interval(update_lod), now_ms);

            if (run_agent_manager)
            {
                // calls = the stalkers whose throttle let it through; CAgentManager::update itself runs the group
                // update (agent_enemy/distribute and the rest) at most once per its update rate
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleAgentManager);
                PERF_SCOPE(stk_shed_agent_manager);
                agent_manager().update();
            }
        }
#endif // USE_SCHEDULER_IN_AGENT_MANAGER

//		bool			check = !!memory().enemy().selected();
#if 0 // def DEBUG
		memory().visual().check_visibles();
#endif
        if (run_visibility)
        {
            ZoneScopedN("sh_stalker_Exec_Visibility");
            START_PROFILE("stalker/schedule_update/vision")
            {
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleVisibility);
                PERF_SCOPE(stk_shed_vision);
                // the shared vision batch, as in CCustomMonster::shedule_Update
                Exec_Visibility_Prepare();
            }
            STOP_PROFILE
        }

        START_PROFILE("stalker/schedule_update/memory")

        {
            ZoneScopedN("sh_stalker_process_enemies");
            START_PROFILE("stalker/schedule_update/memory/process")
            const bool run_process_enemies = should_run_stalker_lod_stage(*this,
                m_next_process_enemies_update_time, m_process_enemies_update_interval,
                get_stalker_enemy_scan_interval(*this, update_lod), now_ms);
            if (run_process_enemies)
            {
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleProcessEnemies);
                PERF_SCOPE(stk_shed_process_enemies);
                process_enemies();
            }
            STOP_PROFILE
        }

        {
            ZoneScopedN("sh_stalker_memory_update");
            START_PROFILE("stalker/schedule_update/memory/update")
            {
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemoryUpdate);
                // Optimization: throttle memory updates based on LOD
                const bool run_memory_update = should_run_stalker_lod_stage(*this,
                    m_next_memory_update_time, m_memory_update_interval,
                    get_stalker_memory_update_interval(update_lod), now_ms);

                if (run_memory_update)
                {
                    PERF_SCOPE(stk_shed_memory);
                    memory().update(dt);
                }
            }
            STOP_PROFILE
        }

        STOP_PROFILE
        STOP_PROFILE
    }

    {
        ZoneScopedN("sh_stalker_CEntityAlive_shedule_Update");
        START_PROFILE("stalker/schedule_update/inherited")
        // CEntityAlive -> ... -> CGameObject::shedule_Update: the script binder (the Lua update of the NPC:
        // script_binder/update/stalker) and the rest of the base chain
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleInherited);
        PERF_SCOPE(stk_shed_inherited);
        CEntityAlive::shedule_Update(DT);
        STOP_PROFILE
    }

    if (Remote())
    {
    }
    else if (!g_Alive())
    {
        {
            ZoneScopedN("sh_stalker_dead_net_update");
            START_PROFILE("stalker/schedule_update/net_update")
            net_update uNext;
            uNext.dwTimeStamp = Level().timeServer();
            uNext.o_model = movement().m_body.current.yaw;
            uNext.o_torso = movement().m_head.current;
            uNext.p_pos = vNewPosition;
            uNext.fHealth = GetfHealth();
            NET.push_back(uNext);
            STOP_PROFILE
        }

        // BUGFIX: мёртвый сталкер должен вызывать Think(), чтобы
        // CStalkerActionDead::execute() мог вызвать SetDropManual(TRUE) через
        // can_drop_active_weapon(). Без этого оружие навсегда прилипает к руке.
        //
        // ИСПРАВЛЕНО: было "if (!GetScriptControl())" — условие было инвертировано!
        // В CoC/GlobalWar все НПС под скрипт-контролем (xr_motivator вызывает
        // SetScriptControl(true)). С отрицанием Think() никогда не запускался
        // для мёртвых script-controlled НПС. Убрали условие — Think() теперь
        // вызывается для ВСЕХ мёртвых сталкеров независимо от GetScriptControl().
        m_fTimeUpdateDelta = dt;
        Level().AIStats.Think.Begin();
        {
            ZoneScopedN("sh_stalker_dead_Think");
#ifdef DEBUG
            if (Device.dwFrame > (spawn_time() + g_AI_inactive_time))
#endif
            {
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleThinkApply);
                PERF_SCOPE(stk_shed_dead_think);
                Think();
                m_dwLastUpdateTime = Device.dwTimeGlobal;
            }
        }
        Level().AIStats.Think.End();
    }
    else
    {
        ZoneScopedN("sh_stalker_alive_ai_apply");
        // here is monster AI call
        VERIFY(_valid(Position()));
        m_fTimeUpdateDelta = dt;
        Level().AIStats.Think.Begin();
        START_PROFILE("stalker/schedule_update/apply")
        const bool controlled = mutant_evolution::controlled_stalker(*this) || mutant_evolution::knocked_stalker(*this);
        if (!controlled && GetScriptControl())
        {
            ZoneScopedN("sh_stalker_ProcessScripts");
            START_PROFILE("stalker/schedule_update/script_control")
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleScriptControl);
            PERF_SCOPE(stk_shed_script_control);
#if XR_PERF_METRICS
            if (m_first_phase == FirstUpdatePhase::WaitingForDecision)
                record_first_decision(true);
#endif
            ProcessScripts();
            m_dwLastUpdateTime = Device.dwTimeGlobal;
            STOP_PROFILE
        }
        else if (!controlled)
#ifdef DEBUG
            if (Device.dwFrame > (spawn_time() + g_AI_inactive_time))
#endif
            if (run_think)
            {
                ZoneScopedN("sh_stalker_Think_apply");
                START_PROFILE("stalker/schedule_update/think_apply")
                {
                    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleThinkApply);
                    PERF_SCOPE(stk_shed_think);
#if XR_PERF_METRICS
                    if (m_first_phase == FirstUpdatePhase::WaitingForDecision)
                        record_first_decision(false);
#endif
                    Think();
                }
                m_dwLastUpdateTime = Device.dwTimeGlobal;
                STOP_PROFILE
            }
        STOP_PROFILE
        Level().AIStats.Think.End();
        VERIFY(_valid(Position()));

        // Look and action streams
        float temp = conditions().health();
        if (temp > 0)
        {
            // P6-opt: throttle feel_touch_update for FAR/MEDIUM LOD
            const bool run_feel_touch = should_run_stalker_lod_stage(*this,
                m_next_feel_touch_update_time, m_feel_touch_update_interval,
                get_stalker_feel_touch_interval(update_lod), now_ms);
            if (run_feel_touch)
            {
                ZoneScopedN("sh_stalker_feel_touch_update");
                START_PROFILE("stalker/schedule_update/feel_touch")
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleFeelTouch);
                PERF_SCOPE(stk_shed_feel_touch);
                Fvector C;
                float R;
                Center(C);
                R = Radius();
                feel_touch_update(C, R);
                STOP_PROFILE
            }

            {
                ZoneScopedN("sh_stalker_net_update_alive");
                START_PROFILE("stalker/schedule_update/net_update")
                net_update uNext;
                uNext.dwTimeStamp = Level().timeServer();
                uNext.o_model = movement().m_body.current.yaw;
                uNext.o_torso = movement().m_head.current;
                uNext.p_pos = vNewPosition;
                uNext.fHealth = GetfHealth();
                NET.push_back(uNext);
                STOP_PROFILE
            }
        }
        else
        {
            ZoneScopedN("sh_stalker_net_update_low_health");
            START_PROFILE("stalker/schedule_update/net_update")
            net_update uNext;
            uNext.dwTimeStamp = Level().timeServer();
            uNext.o_model = movement().m_body.current.yaw;
            uNext.o_torso = movement().m_head.current;
            uNext.p_pos = vNewPosition;
            uNext.fHealth = GetfHealth();
            NET.push_back(uNext);
            STOP_PROFILE
        }
    }
    VERIFY(_valid(Position()));

    // BUGFIX: UpdateInventoryOwner должен вызываться и для мёртвых сталкеров,
    // чтобы обработать флаг SetDropManual(TRUE), выставленный CStalkerActionDead.
    // Без этого предмет никогда не дропается из инвентаря трупа.
    {
        ZoneScopedN("sh_stalker_UpdateInventoryOwner");
        START_PROFILE("stalker/schedule_update/inventory_owner")
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerScheduleInventoryOwner);
        PERF_SCOPE(stk_shed_inventory_owner);
        UpdateInventoryOwner(DT);
        STOP_PROFILE
    }

    //#ifdef DEBUG
    //	if (psAI_Flags.test(aiALife)) {
    //		smart_cast<CSE_ALifeHumanStalker*>(ai().alife().objects().object(ID()))->check_inventory_consistency();
    //	}
    //#endif

    {
        ZoneScopedN("sh_stalker_physics_in_shedule_Update");
        START_PROFILE("stalker/schedule_update/physics")
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerSchedulePhysics);
        PERF_SCOPE(stk_shed_physics);
        VERIFY(_valid(Position()));
        m_pPhysics_support->in_shedule_Update(DT);
        VERIFY(_valid(Position()));
        STOP_PROFILE
    }

    // 22-game-thread.md, step 1: the scheduler interval of a settled corpse (UpdateDeadShedLod), after the dead Think
    // and UpdateInventoryOwner above have had their say this update; a revived stalker with the corpse interval gets
    // the living one back
    if (!g_Alive() || m_dead_shed_lod_applied)
        UpdateDeadShedLod();
    STOP_PROFILE
    STOP_PROFILE
}

float CAI_Stalker::Radius() const
{
    float R = inherited::Radius();
    CWeapon* W = smart_cast<CWeapon*>(inventory().ActiveItem());
    if (W)
        R += W->Radius();
    return R;
}

void CAI_Stalker::spawn_supplies()
{
    inherited::spawn_supplies();
    CObjectHandler::spawn_supplies();
}

void CAI_Stalker::Think()
{
    ZoneScopedN("CAI_Stalker::Think");
    ZoneTextF("%s", cName().c_str());
    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerThink);
    PERF_FF_CALLER(xray::perf::ff_caller::Think); // 24-critical-path.md, M11: npc/ff/pick_think
    START_PROFILE("stalker/schedule_update/think")
    const u32 update_delta = (m_dwLastUpdateTime == u32(-1)) ? 0 : (Device.dwTimeGlobal - m_dwLastUpdateTime);

    {
        ZoneScopedN("sh_stalker_brain_update");
        START_PROFILE("stalker/schedule_update/think/brain")
        {
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerBrainUpdate);
            PERF_SCOPE(stk_think_brain);
            //	try {
            //		try {
            brain().update(update_delta);
        }
//		}
#ifdef DEBUG
//		catch (const luabind::cast_failed &message) {
//			Msg						("! Expression \"%s\" from luabind::object to
//%s",message.what(),message.info().name());
// throw;
//		}
#endif
//		catch (const std::exception &message) {
//			Msg						("! Expression \"%s\"",message.what());
//			throw;
//		}
//		catch (...) {
//			Msg						("! unknown exception occured");
//			throw;
//		}
//	}
//	catch(...) {
#ifdef DEBUG
//		Msg						("! Last action being executed : %s",brain().current_action().m_action_name);
#endif
    //		brain().setup			(this);
    //		brain().update			(update_delta);
    //	}
        STOP_PROFILE
    }

    START_PROFILE("stalker/schedule_update/think/movement")
    if (!g_Alive())
        return;

    //	try {
    {
        ZoneScopedN("sh_stalker_movement_update");
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerThinkMovementUpdate);
        PERF_SCOPE(stk_think_movement);
        movement().update(update_delta);
    }
//	}
#if 0 // def DEBUG
	catch (const luabind::cast_failed& message) {
		Msg						("! Expression \"%s\" from luabind::object to %s",message.what(),message.info().name());
		movement().initialize	();
		movement().update		(update_delta);
		throw;
	}
	catch (const std::exception& message) {
		Msg						("! Expression \"%s\"",message.what());
		movement().initialize	();
		movement().update		(update_delta);
		throw;
	}
	catch (...) {
		Msg						("! unknown exception occured");
		movement().initialize	();
		movement().update		(update_delta);
		throw;
	}
#endif // DEBUG

    STOP_PROFILE
    STOP_PROFILE
}

void CAI_Stalker::SelectAnimation(const Fvector& view, const Fvector& move, float speed)
{
    if (!Device.Paused())
        animation().update();
}

namespace world_commands
{
AnimationFrame::AnimationFrame()
{
    if (!enabled() || state.active || !IsGameTypeSingle() || !g_pGameLevel)
        return;
    state.commands.begin();
    if (StalkerUpdateJob::enabled())
    {
        state.jobs = true;
        state.graph = strstr(Core.Params, "-ol_graph") != nullptr;
        state.count.store(0, std::memory_order_relaxed);
        if (state.graph && !state.ids)
            state.ids = std::make_unique<u16[]>(65536);
        state.updates.begin();
        if (strstr(Core.Params, "-job_equipment"))
        {
            if (!equipment)
                equipment = std::make_unique<EquipmentFrame>();
            equipment->commands.begin();
            equipment->transitions = strstr(Core.Params, "-job_transitions") != nullptr;
            if (equipment->transitions)
            {
                equipment->checkTransitions = strstr(Core.Params, "-job_transitions_verify") != nullptr;
                equipment->dt = Device.fTimeDelta;
                equipment->actions.begin();
                StalkerUpdateJob::beginSolve();
                equipment->magazines.begin();
                equipment->fire.begin();
            }
            equipment->verify = strstr(Core.Params, "-job_equipment_verify") != nullptr;
            for (auto& chain : equipment->heads)
                chain.head.store(0, std::memory_order_relaxed);
        }
        if (!state.inputs)
            state.inputs = std::make_unique<StalkerSnapshot[]>(65536);
        state.camera = Device.vCameraPosition;
        state.fov = Device.fFOV;
        state.baseFov = g_fov;
        state.frame = Device.dwFrame;
        state.delta = Device.dwTimeDelta;
        state.nearDist = npc_perf_ucl_lod_dist;
        state.farDist = npc_perf_ucl_lod_dist2;
        state.combat = npc_ucl_lod_combat;
        state.seen = npc_ucl_lod_combat_seen_dist;
        state.actorDist = npc_ucl_lod_combat_actor_dist;
        state.cap = npc_perf_ucl_lod_max_delta_ms;
    }
    const auto* actor = smart_cast<CActor*>(Level().CurrentEntity());
    state.hasActor = actor != nullptr;
    if (actor)
        state.actorPosition = actor->Position();
    state.now = Device.dwTimeGlobal;
    state.interval = u32(_max(1, npc_anim_lod_far_interval_ms));
    state.verify = strstr(Core.Params, "-wcb_anim_verify") != nullptr;
    owns = state.active = true;
}

AnimationFrame::~AnimationFrame()
{
    if (!owns)
        return;
    state.active = false;
    if (state.jobs && ++state.jobFrames == 32)
    {
        Msg("* [stalker_job] taken=%u missing=%u full=%u movement=%u", state.taken, state.missingJobs, state.full, state.movements);
        state.jobFrames = state.taken = state.missingJobs = state.full = state.movements = 0;
    }
    if (equipment && ++equipment->frames == 32)
    {
        auto& f = *equipment;
        if (f.transitions)
        {
            Msg("* [job_transitions] used=%u changed=%u replace=%u magazines=%u stale=%u decay=%u fire=%u misfire=%u",
                f.handlerUsed.exchange(0), f.handlerChanged.exchange(0), f.replaced.exchange(0),
                f.magazineUsed, f.magazineStale, f.decays, f.fires, f.misfires);
            Msg("* [fire_transition] accepted=%u expired=%u changed=%u", f.fireUsed, f.fireExpired, f.fireChanged);
            f.fireUsed = f.fireExpired = f.fireChanged = 0;
            f.magazineUsed = f.magazineStale = f.decays = f.fires = f.misfires = 0;
        }
        Msg("* [equipment] active=%u stale=%u full=%u hidden=%u idle=%u missing=%u",
            f.valid, f.stale, f.full, f.hidden, f.idle, f.missing);
        f.valid = f.stale = f.full = f.hidden = f.idle = f.missing = f.frames = 0;
    }
    state.graph = false;
    state.jobs = false;
    if (++state.frames >= 32 && state.requests)
    {
        Msg("* [wcb_anim] requests=%u missing=%u stale=%u select=%u hold=%u schedule=%u errors=%u",
            state.requests, state.missing, state.stale, state.selects, state.holds, state.schedules, state.errors);
        state.frames = state.requests = state.missing = state.stale = 0;
        state.selects = state.holds = state.schedules = state.errors = 0;
    }
}

void AnimationFrame::prepare(const CAI_Stalker& npc)
{
    if (!state.active || npc.ID() == u16(-1) || g_pGameLevel->Objects.net_Find(npc.ID()) != &npc)
        return;
    if (!state.commands.reserve(npc.ID()))
        return;
    // Enemy selection and script ownership remain live decisions at consumption.
    AnimationPacket packet{npc.Position(), npc.m_next_animation_update_time, 0, AnimationOp::Select};
    if (state.jobs)
    {
        if (equipment)
        {
            equipment->active[npc.ID()] = readEquipment(npc);
            if (equipment->transitions)
                equipment->handlers[npc.ID()] = npc.g_Alive() ? readHandler(npc.CObjectHandler::planner()) : HandlerInput{};
        }
        state.inputs[npc.ID()] = {&npc, packet, state.frame, npc.last_client_update_time()};
        if (state.graph)
            state.ids[state.count.fetch_add(1, std::memory_order_relaxed)] = npc.ID();
        return;
    }
    if (state.hasActor && !(packet.position.distance_to_sqr(state.actorPosition) <= STALKER_LOD_MEDIUM_DIST_SQR))
    {
        packet.op = state.now < packet.previous ? AnimationOp::Hold : AnimationOp::ScheduleAndSelect;
        packet.next = state.now + state.interval;
    }
    state.commands.publish(npc.ID(), &npc, packet);
}

bool AnimationFrame::apply(CAI_Stalker& npc, u32 now, bool& select)
{
    if (!state.active)
        return false;
    ++state.requests;
    AnimationPacket packet;
    auto* entry = StalkerApply::current;
    if (entry && entry->owner == &npc && !entry->animationTaken)
    {
        packet = entry->cmd.animation;
        entry->animationTaken = true;
    }
    else if (!state.commands.take(npc.ID(), &npc, packet))
    {
        ++state.missing;
        return false;
    }
    const auto* actor = smart_cast<CActor*>(Level().CurrentEntity());
    if (now != state.now || packet.previous != npc.m_next_animation_update_time ||
        state.interval != u32(_max(1, npc_anim_lod_far_interval_ms)) ||
        state.hasActor != (actor != nullptr) ||
        (actor && (std::memcmp(&actor->Position(), &state.actorPosition, sizeof(Fvector)) ||
            std::memcmp(&npc.Position(), &packet.position, sizeof(Fvector)))))
    {
        ++state.stale;
        return false;
    }
#ifdef DEBUG
    if (npc.ShouldProcessOnRender())
        packet.op = AnimationOp::Select;
#endif
    if (npc.memory().enemy().selected())
        packet.op = AnimationOp::Select;

    if (state.verify)
    {
        const bool isFar = get_stalker_update_lod(npc) == EStalkerUpdateLod::Far;
        const auto expected = !isFar ? AnimationOp::Select :
            now < npc.m_next_animation_update_time ? AnimationOp::Hold : AnimationOp::ScheduleAndSelect;
        if (packet.op != expected || (expected == AnimationOp::ScheduleAndSelect &&
                packet.next != now + u32(_max(1, npc_anim_lod_far_interval_ms))))
        {
            ++state.errors;
            Msg("! [wcb_anim_diff] id=%u frame=%u", u32(npc.ID()), Device.dwFrame);
            return false;
        }
    }
    select = packet.op != AnimationOp::Hold;
    switch (packet.op)
    {
    case AnimationOp::ScheduleAndSelect:
        npc.m_next_animation_update_time = packet.next;
        ++state.schedules;
        break;
    case AnimationOp::Hold: ++state.holds; break;
    case AnimationOp::Select: ++state.selects; break;
    }
    return true;
}
} // namespace world_commands

bool CAI_Stalker::should_update_animation(u32 now_ms)
{
    bool select;
    if (world_commands::AnimationFrame::apply(*this, now_ms, select))
        return select;
    // Animation LOD: full-rate for Near/Medium and any combat NPC (get_stalker_update_lod() -> Near when
    // an enemy is selected). Only far, non-combat NPCs are throttled; movement().on_frame still runs every
    // frame, so position/path stay correct -- only animation blending updates at a lower rate (imperceptible
    // at >80m). On Far->Near the interval drops to 0 and animation resumes immediately.
    if (get_stalker_update_lod(*this, true) != EStalkerUpdateLod::Far)
        return true;
    if (now_ms < m_next_animation_update_time)
        return false;
    m_next_animation_update_time = now_ms + u32(_max(1, npc_anim_lod_far_interval_ms));
    return true;
}

const SRotation CAI_Stalker::Orientation() const { return (movement().m_head.current); }
const MonsterSpace::SBoneRotation& CAI_Stalker::head_orientation() const { return (movement().head_orientation()); }
void CAI_Stalker::net_Relcase(IGameObject* O)
{
    // R5 (32-frame-spikes.md): per stalker x destroyed object - hidden with perf_metrics bit 4
    PERF_HOT_ZONE("CAI_Stalker::net_Relcase");
    inherited::net_Relcase(O);

    {
        PERF_HOT_ZONE("CAI_Stalker::net_Relcase sight_movement");
        sight().remove_links(O);
        movement().remove_links(O);
        const IGameObject* single = O;
        remove_cover_links(RelcaseBatch{ &O, 1, &single });
    }

    if (!g_Alive())
        return;

    {
        PERF_HOT_ZONE("CAI_Stalker::net_Relcase agent_physics");
        // P17 (plans/optimization_mt/12-relcase.md): the agent manager belongs to the whole group - inside the batched
        // relcase its first alive member cleans it of every object destroyed this frame (back to front, as the
        // per-object relcase did), the other members skip it. Outside a batch (a direct net_Relcase): per object.
        const RelcaseBatch* batch = Level().Objects.relcase_batch();
        if (batch && batch->contains(O))
        {
            if (Level().Objects.relcase_first_visit(&agent_manager()))
            {
                for (u32 it = batch->count; it-- > 0;)
                    agent_manager().remove_links(batch->objects[it]);
            }
            else
                PERF_INC(relcase_agent_skips);
        }
        else
            agent_manager().remove_links(O);
        m_pPhysics_support->in_NetRelcase(O);
    }
}

// R1 (32-frame-spikes.md, always on since 2026-10-18): the whole net_Relcase chain of a stalker (CGameObject - empty,
// CEntityAlive - conditions, CCustomMonster - memory, CAI_Stalker - sight, movement, agent manager, physics) once for
// the batch, each list walked once with batch.contains / contains_id, instead of the chain once per destroyed object
// (~1865 stalkers x D destroyed objects, each with a few virtual calls and finds in the group-list visited set).
// The same end state: no part of the chain re-selects anything or reads what another part removes (see the
// remove_links_batch of each manager), so the order of the objects and of the parts does not matter. Kept per object:
// the agent manager (a group list: the first alive member walks the batch as net_Relcase does) and the physics
// support (fields of one object each, a capture may be deactivated - at most once). Only inside the relcase pass of
// CObjectList (relcase_first_visit), else per object as before.
// The parallel relcase (32-frame-spikes.md): in the active pass the own part is put off to CObjectList's parallel phase that follows the
// pass (once per batch - a callback may move the object to the other list, the second call does the shared part
// again, as the whole chain was repeated before), the shared part is done here. The parallel phase gives every
// stalker's own part the state it would see at the end of the active list: the classes left in the serial pass do not
// read the stalkers' lists (the only Lua there - the zone exit callback of CScriptZone - then sees them not yet
// cleaned, as for a stalker after the zone), and the own parts of the stalkers do not read each other's lists.
void CAI_Stalker::net_RelcaseBatch(const RelcaseBatch& batch)
{
    CObjectList& objects = Level().Objects;
    if (!batch.count || objects.relcase_batch() != &batch)
    {
        inherited::net_RelcaseBatch(batch);
        return;
    }
    if (objects.relcase_parallel_accepting())
    {
        if (m_relcase_parallel_stamp != objects.relcase_batch_stamp())
        {
            m_relcase_parallel_stamp = objects.relcase_batch_stamp();
            objects.relcase_defer_parallel(this, &CAI_Stalker::net_RelcaseBatchOwnDeferred);
        }
        net_RelcaseBatchShared(batch);
        return;
    }
    PERF_HOT_ZONE("CAI_Stalker::net_RelcaseBatch");
    PERF_SCOPE(relcase_npc_batch);
    net_RelcaseBatchOwn(batch);
    net_RelcaseBatchShared(batch);
}

// The parallel relcase: the own part on a task worker (or on the main thread for a small batch), see net_RelcaseBatch.
// objects/relcase/npc_batch is then the sum over the threads and does not hold the shared part.
void CAI_Stalker::net_RelcaseBatchOwnDeferred(void* self, const RelcaseBatch& batch)
{
    PERF_HOT_ZONE("CAI_Stalker::net_RelcaseBatch own");
    PERF_SCOPE(relcase_npc_batch);
    static_cast<CAI_Stalker*>(self)->net_RelcaseBatchOwn(batch);
}

// The own lists of the stalker (R1). The group memory lists (visual / sound / hit) are cleaned by the first member that
// reaches them (relcase_first_visit; lock free in the parallel phase). Nothing here calls Lua, the sound or the physics,
// or allocates beyond freeing the selected sound / hit (xrMemory is thread safe).
void CAI_Stalker::net_RelcaseBatchOwn(const RelcaseBatch& batch)
{
    // CEntityAlive::net_Relcase: the last hitter (one pointer)
    if (IGameObject* const who = conditions().GetWhoHitLastTime(); who && batch.contains(who))
        conditions().remove_links(who);

    // CCustomMonster::net_Relcase
    memory().remove_links_batch(batch);

    // CAI_Stalker::net_Relcase
    sight().remove_links_batch(batch);
    movement().remove_links_batch(batch);
}

// The agent manager of the group (the first alive member walks the batch) and the physics support (a capture may be
// deactivated - ODE): always on the thread of the relcase pass.
void CAI_Stalker::net_RelcaseBatchShared(const RelcaseBatch& batch)
{
    // Keep cover exit finalization on the serial thread; Own may run on a worker.
    movement().remove_smart_cover_links(batch);
    remove_cover_links(batch);

    if (!g_Alive())
        return;

    if (Level().Objects.relcase_first_visit(&agent_manager()))
    {
        for (u32 it = batch.count; it-- > 0;)
            agent_manager().remove_links(batch.objects[it]);
    }
    else
        PERF_INC(relcase_agent_skips);
    for (u32 it = batch.count; it-- > 0;)
        m_pPhysics_support->in_NetRelcase(batch.objects[it]);
}

CMovementManager* CAI_Stalker::create_movement_manager()
{
    return (m_movement_manager = xr_new<stalker_movement_manager_smart_cover>(this));
}

CSound_UserDataVisitor* CAI_Stalker::create_sound_visitor()
{
    return (m_sound_user_data_visitor = xr_new<CStalkerSoundDataVisitor>(this));
}

CMemoryManager* CAI_Stalker::create_memory_manager() { return (xr_new<CMemoryManager>(this, create_sound_visitor())); }
IFactoryObject* CAI_Stalker::_construct()
{
    m_pPhysics_support = xr_new<CCharacterPhysicsSupport>(CCharacterPhysicsSupport::etStalker, this);
    CCustomMonster::_construct();
    CObjectHandler::_construct();
    CStepManager::_construct();

    m_actor_relation_flags.zero();
    m_animation_manager = xr_new<CStalkerAnimationManager>(this);
    m_brain = xr_new<CStalkerPlanner>();
    m_sight_manager = xr_new<CSightManager>(this);
    m_weapon_shot_effector = xr_new<CWeaponShotEffector>();

    return (this);
}

bool CAI_Stalker::use_center_to_aim() const { return (!wounded() && (movement().body_state() != eBodyStateCrouch)); }
void CAI_Stalker::UpdateCamera()
{
    float new_range = eye_range, new_fov = eye_fov;
    Fvector temp = eye_matrix.k;
    if (g_Alive())
    {
        update_range_fov(
            new_range, new_fov, memory().visual().current_state().m_max_view_distance * eye_range, eye_fov);
        if (weapon_shot_effector().IsActive())
            temp = weapon_shot_effector_direction(temp);
    }

    g_pGameLevel->Cameras().Update(eye_matrix.c, temp, eye_matrix.j, new_fov, .75f, new_range, 0);
}

bool CAI_Stalker::can_attach(const CInventoryItem* inventory_item) const
{
    return (CObjectHandler::can_attach(inventory_item));
}

void CAI_Stalker::save(NET_Packet& packet)
{
    inherited::save(packet);
    CInventoryOwner::save(packet);
    brain().save(packet);
}

void CAI_Stalker::load(IReader& packet)
{
    inherited::load(packet);
    CInventoryOwner::load(packet);
    brain().load(packet);
}

void CAI_Stalker::load_critical_wound_bones()
{
    fill_bones_body_parts("head", critical_wound_type_head);
    fill_bones_body_parts("torso", critical_wound_type_torso);
    fill_bones_body_parts("hand_left", critical_wound_type_hand_left);
    fill_bones_body_parts("hand_right", critical_wound_type_hand_right);
    fill_bones_body_parts("leg_left", critical_wound_type_leg_left);
    fill_bones_body_parts("leg_right", critical_wound_type_leg_right);
}

void CAI_Stalker::fill_bones_body_parts(LPCSTR bone_id, const ECriticalWoundType& wound_type)
{
    LPCSTR body_parts_section_id = pSettings->r_string(cNameSect(), "body_parts_section_id");
    VERIFY(body_parts_section_id);

    LPCSTR body_part_section_id = pSettings->r_string(body_parts_section_id, bone_id);
    VERIFY(body_part_section_id);

    IKinematics* kinematics = smart_cast<IKinematics*>(Visual());
    VERIFY(kinematics);

    CInifile::Sect& body_part_section = pSettings->r_section(body_part_section_id);
    auto I = body_part_section.Data.cbegin();
    auto E = body_part_section.Data.cend();
    for (; I != E; ++I)
        m_bones_body_parts.emplace(kinematics->LL_BoneID((*I).first), u32(wound_type));
}

void CAI_Stalker::on_before_change_team()
{
    m_registered_in_combat_on_migration = agent_manager().member().registered_in_combat(this);
}

void CAI_Stalker::on_after_change_team()
{
    if (!m_registered_in_combat_on_migration)
        return;

    agent_manager().member().register_in_combat(this);
}

float CAI_Stalker::shedule_Scale() const
{
    if (!sniper_update_rate())
        return (inherited::shedule_Scale());

    return (0.f);
}

void CAI_Stalker::aim_bone_id(shared_str const& bone_id)
{
    //	IKinematics				*kinematics = smart_cast<IKinematics*>(Visual());
    //	VERIFY2					(kinematics->LL_BoneID(bone_id) != BI_NONE, make_string("Cannot find bone %s",bone_id));
    m_aim_bone_id = bone_id;
}

shared_str const& CAI_Stalker::aim_bone_id() const { return (m_aim_bone_id); }
void aim_target(shared_str const& aim_bone_id, Fvector& result, const CGameObject* object)
{
    IKinematics* kinematics = smart_cast<IKinematics*>(object->Visual());
    VERIFY(kinematics);

    u16 bone_id = kinematics->LL_BoneID(aim_bone_id);
    VERIFY2(bone_id != BI_NONE, make_string("Cannot find bone %s", bone_id));

    Fmatrix const& bone_matrix = kinematics->LL_GetTransform(bone_id);
    Fmatrix final;
    final.mul_43(object->XFORM(), bone_matrix);
    result = final.c;
}

void CAI_Stalker::aim_target(Fvector& result, const CGameObject* object)
{
    VERIFY(m_aim_bone_id.size());

    ::aim_target(m_aim_bone_id, result, object);
}

bool CAI_Stalker::AlwaysTheCrow()
{
    VERIFY(character_physics_support());
    // inherited: CGameObject::m_force_client_update (game_object:set_update_always), false unless a script sets it
    return inherited::AlwaysTheCrow() || character_physics_support()->is_interactive_motion();
}

smart_cover::cover const* CAI_Stalker::get_current_smart_cover()
{
    if (movement().current_params().cover_id() != movement().target_params().cover_id())
        return 0;

    return movement().current_params().cover();
}

smart_cover::loophole const* CAI_Stalker::get_current_loophole()
{
    if (movement().current_params().cover_id() != movement().target_params().cover_id())
        return 0;

    if (movement().current_params().cover_loophole_id() != movement().target_params().cover_loophole_id())
        return 0;

    return movement().current_params().cover_loophole();
}

bool CAI_Stalker::can_fire_right_now()
{
    if (!ready_to_kill())
        return (false);

    CInventoryItem* const best_item = this->best_weapon(); // 45-engine-ai-audit.md, N12: one call
    VERIFY(best_item);
    CWeapon& best_weapon = smart_cast<CWeapon&>(*best_item);
    return best_weapon.GetAmmoElapsed() > 0;
}

bool CAI_Stalker::unlimited_ammo() { return infinite_ammo() && CObjectHandler::planner().object().g_Alive(); }

void CAI_Stalker::ResetBoneProtections(pcstr imm_sect, pcstr bone_sect)
{
    IKinematics* pKinematics = smart_cast<IKinematics*>(Visual());
    CInifile* ini = pKinematics->LL_UserData();
    if (ini)
    {
        if (imm_sect || ini->section_exist("immunities"))
        {
            imm_sect = imm_sect ? imm_sect : ini->r_string("immunities", "immunities_sect");
            conditions().LoadImmunities(imm_sect, pSettings);
        }

        if (bone_sect || ini->line_exist("bone_protection", "bones_protection_sect"))
        {
            bone_sect = ini->r_string("bone_protection", "bones_protection_sect");
            m_boneHitProtection->reload(bone_sect, pKinematics);
        }
    }
}

// Faction-editor immunity overrides per (faction, rank) and leader: on spawn and after the immunities of a new model
void CAI_Stalker::apply_faction_editor_immunities()
{
    if (pSettingsFE)
    {
        LPCSTR fe_faction = CharacterInfo().Community().id().c_str();
        LPCSTR fe_rank    = CharacterInfo().Rank().id().c_str();
        if (fe_faction && xr_strlen(fe_faction) && fe_rank && xr_strlen(fe_rank))
        {
            string_path fe_sec;
            strconcat(sizeof(fe_sec), fe_sec, fe_faction, "_", fe_rank);
            if (pSettingsFE->section_exist(fe_sec))
            {
                if (pSettingsFE->line_exist(fe_sec, "fire_wound_immunity"))
                {
                    float coef = pSettingsFE->r_float(fe_sec, "fire_wound_immunity");
                    conditions().SetHitImmunity(ALife::eHitTypeFireWound, coef);
                }
                if (pSettingsFE->line_exist(fe_sec, "explosion_immunity"))
                {
                    float coef = pSettingsFE->r_float(fe_sec, "explosion_immunity");
                    conditions().SetHitImmunity(ALife::eHitTypeExplosion, coef);
                }
            }
            if (SpecificCharacter().IsLeader() && pSettingsFE->section_exist(fe_faction))
            {
                if (pSettingsFE->line_exist(fe_faction, "fire_wound_immunity_leader"))
                {
                    float coef = pSettingsFE->r_float(fe_faction, "fire_wound_immunity_leader");
                    conditions().SetHitImmunity(ALife::eHitTypeFireWound, coef);
                }
                if (pSettingsFE->line_exist(fe_faction, "explosion_immunity_leader"))
                {
                    float coef = pSettingsFE->r_float(fe_faction, "explosion_immunity_leader");
                    conditions().SetHitImmunity(ALife::eHitTypeExplosion, coef);
                }
            }
        }
    }

}

// ---------------------------------------------------------------------------------------------------------------------
// Model change online (plans/addon_companion_extended/npc_visual.md)
// ---------------------------------------------------------------------------------------------------------------------
// cNameVisual_set alone replaces only the model: the managers keep what they took from the old one - the blends of the
// animation pairs (so nothing plays on the new model and it "rolls into a ball"), the bone callbacks of the head and
// spine, the bone ids of the weapon, feet, sounds and particles, the hit factors stored in the bones, the IK controller
// and the death / hit animations. ChangeVisual swaps the model and takes all of it again (on_visual_swapped).

// A model a stalker can live with: animated, with the bones its managers look up by name and with stalker animations
bool CAI_Stalker::visual_fits_stalker() const
{
    IKinematicsAnimated* const animated = smart_cast<IKinematicsAnimated*>(Visual());
    IKinematics* const kinematics = smart_cast<IKinematics*>(Visual());
    if (!animated || !kinematics || !animated->LL_MotionsSlotCount())
        return false;

    // The sight (head, shoulder, spine callbacks), the weapon in the hands, the sounds (the head)
    static constexpr pcstr bone_lines[] = {
        "bone_head", "bone_shoulder", "bone_spin", "weapon_bone0", "weapon_bone1", "weapon_bone2"};
    for (pcstr line : bone_lines)
    {
        if (kinematics->LL_BoneID(pSettings->r_string(cNameSect().c_str(), line)) == BI_NONE)
            return false;
    }

    // The first head animation is read by every start of the animation manager (CStalkerAnimationManager::reload)
    const CStalkerAnimationData* const data = stalker_animation_data_storage().object(animated);
    return data && !data->m_head_animations.A.empty() && data->m_head_animations.A.front().valid();
}

// As a spawn with this model: the immunities of the section, of the model, of the faction editor; the bone armour of
// the model (no bone_protection in the model - no armour, as a stalker spawned with it)
void CAI_Stalker::reload_visual_protections()
{
    conditions().LoadImmunities(pSettings->r_string(cNameSect().c_str(), "immunities_sect"), pSettings);

    IKinematics* const kinematics = smart_cast<IKinematics*>(Visual());
    VERIFY(kinematics);
    CInifile* const ini = kinematics->LL_UserData();
    if (ini && ini->section_exist("immunities"))
        conditions().LoadImmunities(ini->r_string("immunities", "immunities_sect"), pSettings);

    apply_faction_editor_immunities();

    if (ini && ini->line_exist("bone_protection", "bones_protection_sect"))
    {
        if (!m_boneHitProtection)
            m_boneHitProtection = xr_new<SBoneProtections>();
        m_boneHitProtection->reload(ini->r_string("bone_protection", "bones_protection_sect"), kinematics);
    }
    else
        xr_delete(m_boneHitProtection);
}

// The model was replaced: everything taken from the old one is taken again. spawn_in_progress - the end of net_Spawn
// after a model set by the Lua net_spawn: only what was taken before the binder (reinit / reload), the rest of the
// spawn (animations, physics, immunities, particles, the eye bone) already used the new model
void CAI_Stalker::on_visual_swapped(bool spawn_in_progress)
{
    IKinematics* const kinematics = smart_cast<IKinematics*>(Visual());
    VERIFY(kinematics);
    LPCSTR const section = cNameSect().c_str();

    // The bones of the weapon in the hands (CWeapon::UpdateXForm asks them every frame)
    CObjectHandler::on_visual_changed();
    // The feet and the step sounds; the blend of the step animation is set again when the legs start below
    CStepManager::reload(section);
    // The hit factors live in the bones of the model (CDamageManager::init_bones): as CEntity::reload and net_Spawn,
    // without them a hit in the new model deals no damage
    CDamageManager::reload(section, "damage", pSettings);
    if (CInifile* const ini = kinematics->LL_UserData(); ini && ini->section_exist("damage_section"))
        CDamageManager::reload(pSettings->r_string("damage_section", "damage"), ini);
    // Critical wounds: the bones of the body parts
    m_bones_body_parts.clear();
    if (m_critical_wound_threshold >= 0)
        load_critical_wound_bones();
    // Attached items (a torch...) by the bone name; a sound playing from the head follows the new bone
    reattach_items();
    sound().on_visual_changed();

    if (spawn_in_progress)
        return;

    // The eyes (vision)
    eye_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_head"));
    // Immunities and bone armour of the new model
    reload_visual_protections();
    // Particles on the bones (blood, burning): the bones are listed by the model, the running effects are stopped
    if (CParticlesPlayer::IsPlaying())
    {
        CParticlesPlayer::net_DestroyParticles();
        CParticlesPlayer::net_SpawnParticles();
    }
    CParticlesPlayer::LoadParticles(kinematics);
    // IK, death and hit animations, the ragdoll prebuilt for the old model (a live stalker has no shell); before the
    // animations: the start of the legs animation passes its blend to the new IK controller
    m_pPhysics_support->in_ChangeVisual();
    // A script-controlled stalker (script_entity actions) starts its animation again on the new model
    m_tpScriptAnimation.invalidate();
    // The animations: the pairs drop the blends of the old model, the current animations start on the new one now
    animation().on_visual_changed();
    // The pose of the new model at once, before its first draw
    kinematics->CalculateBones_Invalidate();
    kinematics->CalculateBones(TRUE);
}

namespace
{
// The server object of a stalker keeps its model: the save, going offline and coming online (CSE_Visual::visual_name)
void StalkerVisualToServer(u16 id, shared_str const& visual)
{
    if (!ai().get_alife())
        return;
    CSE_Abstract* const server = ai().alife().objects().object(id, true);
    if (CSE_Visual* const server_visual = server ? smart_cast<CSE_Visual*>(server) : nullptr)
        server_visual->set_visual(visual.c_str());
}
} // namespace

bool CAI_Stalker::ChangeVisual(shared_str const& visual, bool save_to_server)
{
    if (!visual.size())
        return false;

    // B2.2 (plans/optimization_mt/16-b2-overlap-races.md): Lua or a plugin on the Game thread runs beside the render,
    // which draws the model now - the whole change is done at the end of the frame (as CActor::ChangeVisual). The server
    // object is written then too: only a model that was really set gets into the save
    if (ShouldDeferToPostJoin())
    {
        PostJoinForObject(ID(), [visual, save_to_server](CGameObject& obj) {
            if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&obj))
                stalker->ChangeVisual(visual, save_to_server);
        });
        return true;
    }

    if (cNameVisual() == visual)
    {
        if (save_to_server)
            StalkerVisualToServer(ID(), visual); // set online only before (set_visual_name)
        return true;
    }

    const shared_str previous = cNameVisual();
    IRenderVisual* const before = Visual();

    if (!m_net_spawn_complete)
    {
        // Inside net_Spawn (the Lua net_spawn of the binder): the rest of the spawn sets the model up, the bone ids
        // taken before it are taken again at its end (on_visual_swapped(true) there)
        cNameVisual_set(visual);
        if (Visual() == before)
            return false; // model_Create failed (logged), the old model stays
        m_visual_swapped_on_spawn = true;
        if (!visual_fits_stalker())
        {
            Msg("! [visual] stalker [%s]: the model [%s] has not the bones or the animations of a stalker, [%s] is put "
                "back",
                cName().c_str(), visual.c_str(), previous.c_str());
            cNameVisual_set(previous);
            return false;
        }
        if (save_to_server)
            StalkerVisualToServer(ID(), visual);
        return true;
    }

    if (!g_Alive() || PPhysicsShell() || !Visual() || getDestroy())
    {
        Msg("! [visual] stalker [%s]: only a live stalker without a physics shell changes its model online, [%s] refused",
            cName().c_str(), visual.c_str());
        return false;
    }

    // The pipelined bones tasks may still compute the old model (CCharacterPhysicsSupport::in_ChangeVisual does the same)
    CLevel::BonesPrepassEarlyJoin();
    // Pending entry motions and active blends belong to the previous skeleton.
    if (movement().in_smart_cover() || movement().target_params().cover())
        movement().abort_smart_cover();
    // A root-mover animation (smart cover, wounded, script) holds the root bone of the old model: let go while the
    // model is ours (CGameObject::OnChangeVisual would do it after the old model is deleted); the movement comes back
    if (animation_movement())
        destroy_anim_mov_ctrl();

    cNameVisual_set(visual);
    if (Visual() == before)
        return false; // model_Create failed (logged), the old model stays and nothing was replaced

    bool result = true;
    if (!visual_fits_stalker())
    {
        Msg("! [visual] stalker [%s]: the model [%s] has not the bones or the animations of a stalker, [%s] is put back",
            cName().c_str(), visual.c_str(), previous.c_str());
        // A new instance of the old model: set up below like any other
        cNameVisual_set(previous);
        result = false;
    }

    on_visual_swapped(false);
    if (result && save_to_server)
        StalkerVisualToServer(ID(), visual);
    return result;
}
