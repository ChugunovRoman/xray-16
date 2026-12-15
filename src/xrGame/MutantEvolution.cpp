#include "pch_script.h"
#include "MutantEvolution.h"
#include "CommandMode.h"
#include "Level.h"
#include "Actor.h"
#include "CharacterPhysicsSupport.h"
#include "entity_alive.h"
#include "xrEngine/Environment.h"
#include "xrEngine/IGame_Persistent.h"
#include "xrEngine/CameraManager.h"
#include "xrEngine/CameraBase.h"
#include "CustomMonster.h"
#include "PHMovementControl.h"
#include "Hit.h"
#include "PhysicsShellHolder.h"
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
#include "ai/monsters/burer/burer.h"
#include "ai/monsters/pseudogigant/pseudo_gigant.h"
#include "ai/monsters/control_animation_base.h"
#include "ai/monsters/control_movement_base.h"
#include "ai/monsters/control_path_builder_base.h"
#include "ai/monsters/monster_velocity_space.h"
#include "ai/stalker/ai_stalker.h"
#include "Include/xrRender/Kinematics.h"
#include "stalker_movement_manager_smart_cover.h"
#include "Inventory.h"
#include "Weapon.h"
#include "EntityCondition.h"
#include "xrEngine/Render.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "xrServer_Objects_ALife.h"
#include "ai/monsters/chimera/chimera.h"
#include "xrEngine/IInputReceiver.h"

namespace mutant_evolution
{
namespace
{
enum class Ability { None, Pounce, Charge, Sweep, Cloak, Shield, Stomp, Psi, PhantomPsi, Telekinesis };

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

struct Possession
{
    CLevel* level = nullptr;
    CActor* actor = nullptr;
    CCustomMonster* identity = nullptr;
    u16 id = u16(-1);
    CAI_Stalker* host = nullptr;
    u16 host_id = u16(-1);
    bool host_force_update = false;
    bool host_fire = false;
    bool host_fire_request = false;
    bool host_weapon_changed = false;
    bool host_weapon_driven = false;
    u32 host_until = 0;
    bool source_offline_allowed = true;
    u16 host_weapon = u16(-1);
    bool selecting_host = false;
    u32 selection_started = 0;
    u16 selected_host = u16(-1);
    bool host_zoom = false;
    bool first_person = false;
    bool host_first_person = true;
    bool camera_key_down = false;
    Fvector eye_offset{0.f, .4f, 0.f};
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
    bool rat = false;
    float movement_speed = 0.f;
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
    u32 awakening_start = 0;
    bool dash_jump = false;
    bool movement[5]{};
    Fvector2 controller_movement{};
    const char* queued_action = nullptr;
    Motion current_motion = Motion::Idle;
};

Possession run;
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

bool ground_under_feet(CCustomMonster& monster, CPHMovementControl& control, Fvector& ground)
{
    Fvector position, velocity;
    control.GetCharacterPosition(position);
    control.GetCharacterVelocity(velocity);
    if (_abs(velocity.y) > .8f)
        return false;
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
    if (!run.level->ObjectSpace.RayQuery(hits, ray, nullptr, nullptr, support, &monster))
        return false;
    ground = position;
    ground.y -= hits.r_begin()->range;
    return true;
}

bool grounded(CCustomMonster& monster, CPHMovementControl& control)
{
    Fvector ground;
    return ground_under_feet(monster, control, ground);
}

float step_rise(CCustomMonster& monster, CPHMovementControl& control, const Fvector& ground, Fvector forward)
{
    auto& space = run.level->ObjectSpace;
    constexpr float max_rise = .32f;
    constexpr float tread_depth = .12f;
    forward.y = 0.f;
    forward.normalize_safe();
    Fvector origin = ground;
    origin.y += .07f;
    collide::rq_result riser, tread;
    const float reach = control.FootRadius() + .16f;
    if (!space.RayPick(origin, forward, reach, collide::rqtStatic, riser, &monster))
        return 0.f;

    origin.y = ground.y + max_rise + .02f;
    const float tread_distance = riser.range + tread_depth;
    if (space.RayPick(origin, forward, tread_distance, collide::rqtStatic, tread, &monster))
        return 0.f;

    origin.mad(forward, tread_distance);
    if (!space.RayPick(origin, Fvector().set(0.f, -1.f, 0.f), max_rise, collide::rqtStatic, tread, &monster))
        return 0.f;

    const auto& triangle = space.GetStaticTris()[tread.element];
    const auto* vertices = space.GetStaticVerts();
    Fvector normal;
    normal.mknormal(vertices[triangle.verts[0]], vertices[triangle.verts[1]], vertices[triangle.verts[2]]);
    const float rise = origin.y - tread.range - ground.y;
    return normal.y > .85f && rise >= .07f && rise <= max_rise ? rise : 0.f;
}

bool dialog_shown()
{
    auto* ui = CurrentGameUI();
    return Device.Paused() || (ui && ui->TopInputReceiver());
}

void clear_input()
{
    run.selecting_host = false;
    run.selection_started = 0;
    run.selected_host = u16(-1);
    for (auto& key : run.movement)
        key = false;
    run.controller_movement.set(0.f, 0.f);
    run.jump_request = 0;
    run.camera_key_down = false;
    if (run.host_fire || run.host_fire_request || run.host_weapon_driven)
        run.host_weapon_changed = true;
    run.host_fire = run.host_fire_request = false;
}

void select(CCustomMonster& monster)
{
    run.identity = &monster;
    run.id = monster.ID();
    run.attack_start = run.attack_end = run.feed_end = run.jump_time = run.step_time = 0;
    run.awakening_start = 0;
    run.current_motion = Motion::Idle;
    run.profile = ability_profile(monster.cNameSect().c_str());
    run.rat = xr_strcmp(monster.cNameSect().c_str(), "rat_normal") == 0;
    run.movement_speed = 0.f;
    // Animated visual bounds expand and shrink during idle/run clips.
    // Keep the third-person framing independent of those per-frame bounds.
    run.camera_size = std::clamp(monster.Radius(), .25f, 1.75f);
    run.eye_offset.set(0.f, run.camera_size * .82f + .2f, 0.f);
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
    clear_input();
}

bool movement_key(EGameActions key, bool down)
{
    switch (key)
    {
    case kFWD: run.movement[0] = down; return true;
    case kBACK: run.movement[1] = down; return true;
    case kL_STRAFE: run.movement[2] = down; return true;
    case kR_STRAFE: run.movement[3] = down; return true;
    case kEVOLUTION_SPRINT: run.movement[4] = down; return true;
    default: return false;
    }
}

bool before(u32 deadline)
{
    return deadline && static_cast<s32>(deadline - Device.dwTimeGlobal) > 0;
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

void leave_host(bool early = false)
{
    if (run.host && ai().get_alife())
        if (auto* source = ai().alife().objects().object(run.id, true))
            source->can_switch_offline(run.source_offline_allowed);
    if (auto* host = resolve_host())
    {
        if (run.host_weapon != u16(-1))
        {
            auto* item = smart_cast<CWeapon*>(run.level->Objects.net_Find(run.host_weapon));
            if (item && item->H_Parent() == run.actor)
            {
                item->Action(kWPN_FIRE, CMD_STOP);
                item->Action(kWPN_ZOOM, CMD_STOP);
                transfer_host_weapon(run.actor->ID(), host->ID(), item->ID());
            }
        }
        host->force_client_update(run.host_force_update);
        if (host->g_Alive())
        {
            if (auto* weapon = smart_cast<CWeapon*>(host->inventory().ActiveItem()))
                weapon->Action(kWPN_FIRE, CMD_STOP);
            host->CObjectHandler::set_goal(MonsterSpace::eObjectActionIdle);
            if (early)
                host->conditions().ChangeHealth(.08f - host->GetfHealth());
        }
    }
    if (!run.host)
        return;
    run.host = nullptr;
    run.host_id = u16(-1);
    run.host_weapon_driven = false;
    run.host_until = 0;
    run.host_weapon = u16(-1);
    run.host_zoom = false;
    run.yaw = run.return_yaw;
    run.pitch = run.return_pitch;
    clear_input();
}

CAI_Stalker* pick_host(CCustomMonster& monster)
{
    Fvector origin, aim;
    monster.Center(origin);
    if (run.first_person)
        origin = run.actor->Cameras().Position();
    aim.setHP(-run.yaw, run.pitch);
    collide::rq_result hit;
    if (!run.level->ObjectSpace.RayPick(origin, aim, run.profile.range, collide::rqtBoth, hit, &monster))
        return nullptr;
    auto* host = smart_cast<CAI_Stalker*>(hit.O);
    if (!host || !host->g_Alive() || host->getDestroy() ||
        !movement(*host) || !movement(*host)->CharacterExist())
        return nullptr;
    return host;
}

bool take_host(CCustomMonster& monster)
{
    auto* host = pick_host(monster);
    if (!host || host->ID() != run.selected_host)
        return false;
    run.host = host;
    run.host_id = host->ID();
    run.host_force_update = host->CGameObject::AlwaysTheCrow();
    run.host_first_person = true;
    run.return_yaw = run.yaw;
    run.return_pitch = run.pitch;
    run.host_weapon_changed = true;
    run.host_until = Device.dwTimeGlobal + 30000;
    if (ai().get_alife())
        if (auto* source = ai().alife().objects().object(monster.ID(), true))
        {
            run.source_offline_allowed = source->can_switch_offline();
            source->can_switch_offline(false);
        }
    if (auto* weapon = smart_cast<CWeapon*>(host->inventory().ActiveItem()))
    {
        // A fighter can be captured in the middle of an AI-owned firing burst.
        weapon->Action(kWPN_FIRE, CMD_STOP);
        weapon->Action(kWPN_ZOOM, CMD_STOP);
        run.host_weapon = weapon->ID();
        host->CObjectHandler::set_goal(MonsterSpace::eObjectActionIdle);
        transfer_host_weapon(host->ID(), run.actor->ID(), weapon->ID());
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

void stop_cloak(CCustomMonster& monster, bool play_exit_sound = true)
{
    if (run.cloak_end)
        if (auto* bloodsucker = smart_cast<CAI_Bloodsucker*>(&monster))
        {
            bloodsucker->stop_invisible_predator();
            if (play_exit_sound && monster.g_Alive())
                play_sound(monster, "monsters\\bloodsucker\\invisible_2");
        }
    run.cloak_end = 0;
}

void clear_abilities(CCustomMonster& monster)
{
    run.melee_sound.destroy();
    leave_host();
    stop_cloak(monster, false);
    monster.force_client_update(run.previous_force_update);
    if (auto* base = smart_cast<CBaseMonster*>(&monster))
        if (run.special_animation)
            base->anim().clear_override_animation();
    run.special_animation = false;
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
}

CEntityAlive* strike(CCustomMonster& monster, const Fvector& aim, float range, float power, ALife::EHitType type,
    float cone, bool area, const Fvector* previous = nullptr)
{
    Fvector origin;
    monster.Center(origin);
    Fvector segment = {};
    if (previous)
        segment.sub(origin, *previous);
    const float travel_length = segment.magnitude();
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby, origin, range + travel_length, &monster);
    CEntityAlive* target = nullptr;
    Fvector attack_direction = {};
    std::optional<Fvector> target_impact;
    float best_distance = range;
    const auto hit_target = [&](CEntityAlive& entity, Fvector direction, const std::optional<Fvector>& impact)
    {
        float damage = power;
        float impulse = 0.f;
        if (type == ALife::eHitTypeStrike)
        {
            if (run.profile.ability == Ability::Stomp)
                damage *= std::clamp(1.f - monster.Position().distance_to(entity.Position()) / range, 0.f, 1.f);
            if (auto* physics = entity.character_physics_support())
                impulse = physics->movement()->GetMass() * damage * 8.f;
        }
        SHit hit(damage, damage, direction, &monster, BI_NONE, Fvector().set(0.f, 0.f, 0.f), impulse, type, 0.f, false);
        const auto* phantom = smart_cast<const CPsyDogPhantom*>(&entity);
        const bool is_own_phantom = phantom && phantom->BelongsTo(monster);
        const float health_before = entity.GetfHealth();
        entity.Hit(&hit);
        // Classify this direct strike while the target's before and after health are both known.
        if (is_own_phantom || !(entity.GetfHealth() < health_before))
            return;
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
        if (candidate->cNameSect() == "gw_evolution_rat_companion")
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
        // Other bodies in the area must not shield one another from a ground wave.
        if (distance > EPS_L && run.level->ObjectSpace.RayPick(contact_origin, direction, distance,
                area ? collide::rqtStatic : collide::rqtBoth, hit, &monster))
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

void chimera_pounce(CCustomMonster& monster, bool strong)
{
    auto* control = movement(monster);
    if (!control || !control->CharacterExist() || !grounded(monster, *control))
        return;
    const u32 now = Device.dwTimeGlobal;
    const u32 travel_time = strong ? 800 : 550;
    const u32 clip_duration = special_animation(monster, eAnimUpperAttack, 1, 500);
    run.attack_start = run.ability_impact = 0;
    run.attack_end = now + std::max(clip_duration, travel_time + 150);
    run.dash_yaw = run.yaw;
    run.dash_speed = strong ? 10.f : 5.2f;
    run.dash_jump_speed = strong ? 5.2f : 3.7f;
    run.dash_range = 1.45f;
    run.dash_power = strong ? .52f : .34f;
    run.dash_end = now + travel_time;
    run.dash_jump = run.dash_striking = true;
    monster.Center(run.dash_previous);
    attack_voice(monster);
    if (strong)
        run.ability_ready = now + run.profile.cooldown;
}

void start_ability(CCustomMonster& monster)
{
    const auto ability = run.profile.ability;
    if (ability == Ability::None || before(run.ability_ready) || before(run.attack_end) || before(run.feed_end))
        return;
    if (smart_cast<CChimera*>(&monster))
    {
        chimera_pounce(monster, true);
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
    run.ability_ready = now + run.profile.cooldown;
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
        run.shield_end = now + 2800;
        if (auto* burer = smart_cast<CBurer*>(&monster))
            burer->ActivateShield();
        configured_sound(monster, "sound_gravi_wave");
    }
    else if (ability == Ability::Psi)
    {
        duration = special_animation(monster, eAnimAttackPsi, 1, 850);
        impact = duration * 45 / 100;
        configured_sound(monster, "sound_control_start");
    }
    else if (ability == Ability::Telekinesis)
        configured_sound(monster, "sound_tele_hold");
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

void telekinesis(CCustomMonster& monster)
{
    Fvector origin, aim;
    monster.Center(origin);
    aim.setHP(-run.yaw, run.pitch);
    xr_vector<IGameObject*> nearby;
    run.level->ObjectSpace.GetNearest(nearby, origin, run.profile.range, &monster);
    CPhysicsShellHolder* selected = nullptr;
    float best = .65f;
    for (auto* object : nearby)
    {
        auto* holder = smart_cast<CPhysicsShellHolder*>(object);
        if (!holder || holder->H_Parent() || smart_cast<CEntityAlive*>(object))
            continue;
        auto* shell = holder->PPhysicsShell();
        if (!shell || !shell->isActive())
            continue;
        Fvector offset, center;
        holder->Center(center);
        offset.sub(center, origin);
        const float distance = offset.magnitude();
        if (distance < .2f || distance > run.profile.range)
            continue;
        offset.div(distance);
        const float alignment = aim.dotproduct(offset);
        if (alignment <= best)
            continue;
        collide::rq_result block;
        if (run.level->ObjectSpace.RayPick(origin, offset, distance, collide::rqtBoth, block, &monster) &&
            block.O != holder)
            continue;
        best = alignment;
        selected = holder;
    }
    if (!selected)
        return;
    if (auto* poltergeist = smart_cast<CPoltergeist*>(&monster))
    {
        if (poltergeist->player_tele()->player_raise(*selected))
            run.held_object = selected->ID();
    }
    else if (auto* burer = smart_cast<CBurer*>(&monster))
    {
        auto* held = burer->CTelekinesis::activate(selected, burer->m_tele_raise_speed, burer->m_tele_object_height,
            burer->m_tele_max_time, false);
        if (held)
        {
            held->set_sound(burer->sound_tele_hold, burer->sound_tele_throw);
            run.held_object = selected->ID();
        }
    }
    if (run.held_object != u16(-1))
        run.ability_impact = Device.dwTimeGlobal + 900;
}

void apply_ability(CCustomMonster& monster)
{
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
            target.mad(aim, run.profile.range);
            if (holder)
            {
                if (auto* poltergeist = smart_cast<CPoltergeist*>(&monster))
                    poltergeist->CTelekinesis::fire_t(holder, target, .75f);
                else if (auto* burer = smart_cast<CBurer*>(&monster))
                    burer->CTelekinesis::fire_t(holder, target, .65f);
            }
            return;
        }
        Fvector aim;
        aim.setHP(-run.yaw, run.pitch);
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
    if (ability == Ability::Psi)
    {
        if (auto* base = smart_cast<CBaseMonster*>(&monster))
        {
            Fvector origin;
            base->Center(origin);
            base->PlayParticles(pSettings->r_string(base->cNameSect(), "Control_Hit"), origin, aim);
        }
        configured_sound(monster, "sound_control_hit");
    }
    auto* target = strike(monster, aim, run.profile.range, run.profile.power, type,
        wave ? -1.f : ability == Ability::Sweep ? .05f : ability == Ability::Psi ? .55f : .65f,
        wave || ability == Ability::Sweep || ability == Ability::Psi);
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

bool supported() { return true; }
bool prepared() { return run.preparing; }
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
    leave_host();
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
        run.attack_start = run.attack_end = 0;
        run.ability_impact = run.dash_end = 0;
        run.dash_jump = run.dash_striking = false;
        if (auto* monster = resolve())
        {
            stop_cloak(*monster);
            if (auto* burer = smart_cast<CBurer*>(monster))
            {
                burer->DeactivateShield();
                burer->CTelekinesis::deactivate();
            }
            if (auto* poltergeist = smart_cast<CPoltergeist*>(monster))
                poltergeist->CTelekinesis::deactivate();
        }
        run.shield_end = 0;
        run.held_object = u16(-1);
    }
}

void feed(float seconds)
{
    if (resolve())
    {
        run.attack_start = run.attack_end = run.ability_impact = run.dash_end = 0;
        run.dash_jump = false;
        run.feed_end = Device.dwTimeGlobal + static_cast<u32>(std::clamp(seconds, 0.f, 30.f) * 1000.f);
    }
}

int ability_cooldown()
{
    if (!resolve() || run.profile.ability == Ability::None)
        return -1;
    return before(run.ability_ready) ? static_cast<int>(run.ability_ready - Device.dwTimeGlobal) : 0;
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
bool possessed(const CCustomMonster& monster) { return run.identity == &monster && run.id == monster.ID(); }
bool controlled_stalker(const CCustomMonster& stalker) { return run.host == &stalker && run.host_id == stalker.ID(); }
bool host_hud(const CActor& actor)
{
    auto* source = resolve();
    return run.host_first_person && run.actor == &actor && resolve_host() && resolve_host()->g_Alive() && source && source->g_Alive();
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
    return camera_first_person() && (run.host ? controlled_stalker(monster) : possessed(monster));
}
CEntityAlive* weapon_body(const CActor& actor)
{
    auto* source = resolve();
    auto* host = resolve_host();
    return run.actor == &actor && source && source->g_Alive() && host && host->g_Alive() ? host : nullptr;
}
int host_remaining()
{
    return resolve_host() && before(run.host_until) ? int(run.host_until - Device.dwTimeGlobal) : 0;
}
CScriptGameObject* selected_host()
{
    auto* source = resolve();
    if (!source || !source->g_Alive() || run.blocked || dialog_shown() || run.host ||
        !run.selecting_host || Device.dwTimeGlobal - run.selection_started < 300)
        return nullptr;
    auto* host = pick_host(*source);
    return host && host->ID() == run.selected_host ? host->lua_game_object() : nullptr;
}
bool driving_stalker_weapon(const CCustomMonster& stalker)
{
    return controlled_stalker(stalker) && run.host_weapon_driven;
}
bool possessed_rat(const CEntityAlive& entity) { return run.rat && run.identity == &entity && run.id == entity.ID(); }
bool shielded(const CCustomMonster& monster) { return possessed(monster) && before(run.shield_end); }
Motion motion() { return run.current_motion; }
float locomotion_speed(const CCustomMonster& monster)
{
    return possessed(monster) ? run.movement_speed : -1.f;
}

bool key_press(EGameActions key)
{
    if (!run.actor)
        return run.preparing;
    auto* monster = resolve();
    if (!monster || !monster->g_Alive() || dialog_shown())
        return true;
    if (key == kEVOLUTION_CAMERA)
    {
        if (!run.blocked && ready() && !run.camera_key_down)
        {
            bool& first_person = run.host ? run.host_first_person : run.first_person;
            first_person = !first_person;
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
        else if (key == kEVOLUTION_ATTACK)
            run.host_fire = run.host_fire_request = run.host_weapon_changed = true;
        else
            movement_key(key, true);
        return true;
    }
    if (key == kEVOLUTION_ABILITY && run.profile.ability == Ability::Psi && !run.blocked)
    {
        if (!run.selecting_host && !before(run.ability_ready) && !before(run.attack_end) && !before(run.feed_end))
        {
            run.selecting_host = true;
            run.selection_started = Device.dwTimeGlobal;
            run.selected_host = u16(-1);
        }
        return true;
    }
    if (key == kEVOLUTION_MENU)
        run.queued_action = "catalog";
    else if (key == kEVOLUTION_MAP)
        run.queued_action = "map";
    else if (!run.blocked && !movement_key(key, true))
    {
        if (key == kEVOLUTION_DEVOUR)
            run.queued_action = "feed";
        else if (key == kEVOLUTION_ABILITY)
        {
            if (run.rat)
            {
                if (!before(run.attack_end) && !before(run.feed_end))
                    run.queued_action = "species_skill";
            }
            else
                start_ability(*monster);
        }
        else if (key == kEVOLUTION_JUMP)
            run.jump_request = Device.dwTimeGlobal + 170;
        else if (key == kEVOLUTION_ATTACK && !before(run.attack_end) && !before(run.feed_end))
        {
            if (smart_cast<CChimera*>(monster))
            {
                chimera_pounce(*monster, false);
                return true;
            }
            stop_cloak(*monster);
            run.attack_start = Device.dwTimeGlobal + 240;
            run.attack_end = Device.dwTimeGlobal + 740;
            run.attack_sound = run.rat;
            if (!run.rat)
                attack_voice(*monster);
            if (monster->cNameSect() == "fracture_normal")
            {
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
    if (!run.blocked && !dialog_shown())
        movement_key(key, true);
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
    if (key == kEVOLUTION_ABILITY && run.selecting_host)
    {
        const bool held = Device.dwTimeGlobal - run.selection_started >= 300;
        run.selecting_host = false;
        if (auto* monster = resolve(); allow_action && monster && monster->g_Alive() && !run.blocked && !dialog_shown())
        {
            if (held)
            {
                if (take_host(*monster))
                    run.ability_ready = Device.dwTimeGlobal + run.profile.cooldown;
            }
            else
                start_ability(*monster);
        }
        run.selected_host = u16(-1);
        run.selection_started = 0;
    }
    else if (key == kEVOLUTION_ABILITY && run.host)
    {
        run.host_zoom = false;
        if (auto* weapon = smart_cast<CWeapon*>(run.actor->inventory().ActiveItem()))
            weapon->Action(kWPN_ZOOM, CMD_STOP);
    }
    movement_key(key, false);
    if (run.host && key == kEVOLUTION_ATTACK)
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
    if (!run.blocked && !dialog_shown())
        run.controller_movement.set(x, y);
    return true;
}

bool look(float yaw_delta, float pitch_delta)
{
    if (!run.actor)
        return run.preparing;
    if (!dialog_shown())
    {
        run.yaw = angle_normalize_signed(run.yaw + yaw_delta);
        run.pitch = std::clamp(run.pitch + pitch_delta,
            camera_first_person() ? -1.35f : -1.05f, camera_first_person() ? 1.35f : .65f);
        run.aiming = true;
    }
    return true;
}

bool mouse(int dx, int dy)
{
    const float sensitivity = psMouseSens * psMouseSensScale * .0075f;
    const float pitch_sign = psMouseInvert.test(1) ? -1.f : 1.f;
    return look(dx * sensitivity, -dy * sensitivity * pitch_sign);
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
    collide::rq_result obstacle;
    if (run.level->ObjectSpace.RayPick(focus, back, distance, collide::rqtStatic, obstacle, nullptr))
        distance = std::max(.15f, obstacle.range - .18f);
    camera_position.mad(focus, back, distance);
    if (camera_first_person())
    {
        if (host)
            camera_position = focus;
        else
        {
            Fvector forward, head;
            forward.setHP(-yaw, 0.f);
            head.mad(monster->Position(), forward, run.eye_offset.z);
            head.y += run.eye_offset.y;
            // Keep a long snout/head offset on the near side of walls.
            Fvector offset;
            offset.sub(head, focus);
            const float length = offset.magnitude();
            if (length > EPS_L && run.level->ObjectSpace.RayPick(focus, offset.div(length), length,
                collide::rqtStatic, obstacle, nullptr))
                head.mad(focus, offset, std::max(0.f, obstacle.range - .12f));
            camera_position = head;
        }
    }
    auto& level_camera = run.level->Cameras();
    const float far_plane = g_pGamePersistent->Environment().CurrentEnv.far_plane;
    // Keep the neutral aspect multiplier across frames. Update() derives
    // the screen aspect directly from the viewport.
    constexpr auto flags = CCameraBase::flPositionRigid | CCameraBase::flDirectionRigid;
    actor.Cameras().Update(camera_position, direction, up, fov, 1.f, far_plane, flags);
    level_camera.Update(camera_position, direction, up, fov, 1.f, far_plane, flags);
    if (!level_camera.GetCamEffector(cefDemo) && !level_camera.GetCamEffector(cefAnsel))
        actor.Cameras().ApplyDevice();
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
        forward.setHP(-run.yaw, 0.f);
        right.set(forward.z, 0.f, -forward.x);
        direction.set(0.f, 0.f, 0.f);
        if (!dialog_shown())
        {
            direction.mad(forward, float(run.movement[0]) - float(run.movement[1]) - run.controller_movement.y);
            direction.mad(right, float(run.movement[3]) - float(run.movement[2]) + run.controller_movement.x);
        }
        const bool moving = direction.square_magnitude() > EPS_S;
        const bool running = run.movement[4] || run.controller_movement.y < -.95f;
        const float speed = moving ? (running ? 4.3f : 2.f) * std::min(direction.magnitude(), 1.f) : 0.f;
        direction.normalize_safe();
        control->GetCharacterVelocity(velocity);
        control->SetVelocity(direction.x * speed, velocity.y, direction.z * speed);
        control->EnableCharacter();
        control->GetCharacterPosition(position);
        host->XFORM().setHPB(-run.yaw, 0.f, 0.f);
        host->XFORM().translate_over(position);
        auto& head = host->movement().m_head;
        head.current.yaw = head.target.yaw = run.yaw;
        head.current.pitch = head.target.pitch = -run.pitch;
        host->eye_matrix.setHPB(-run.yaw, run.pitch, 0.f);
        host->eye_matrix.c.set(position.x, position.y + 1.6f, position.z);
        auto* bones = smart_cast<IKinematics*>(host->Visual());
        if (bones && host->eye_bone >= 0 && host->eye_bone < bones->LL_BoneCount())
        {
            Fvector eye;
            host->XFORM().transform_tiny(eye, bones->LL_GetTransform(u16(host->eye_bone)).c);
            if (eye.distance_to_sqr(position) < 4.5f)
                host->eye_matrix.c = eye;
        }
        host->m_fCurSpeed = speed;
        host->SelectAnimation(forward, direction, speed);
        return;
    }

    const bool can_move = !run.host && !run.blocked && !dialog_shown() && !before(run.feed_end);
    const bool attacking = before(run.attack_end);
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
    const bool moving = direction.square_magnitude() > EPS_S;
    const bool running = moving && (run.movement[4] || run.controller_movement.y < -.95f);
    const float movement_scale = std::min(direction.magnitude(), 1.f);
    float heading = 0.f, pitch = 0.f, bank = 0.f;
    monster.XFORM().getHPB(heading, pitch, bank);
    float target_heading = heading;
    if (dashing)
        target_heading = -run.dash_yaw;
    else if (attacking || (run.aiming && !moving))
        target_heading = -run.yaw;
    else if (moving)
        target_heading = direction.getH();
    const float turn_step = 11.f * std::clamp(Device.fTimeDelta, 0.f, .05f);
    const float turn = angle_normalize_signed(target_heading - heading);
    heading = angle_normalize_signed(heading + std::clamp(turn, -turn_step, turn_step));
    direction.normalize_safe();
    const float base_speed = std::clamp(monster.Radius() * 1.6f + 1.f, 1.4f, 3.6f);
    float speed = base_speed * (dashing ? 2.9f : running ? 1.85f : 1.f);
    if (dashing && run.dash_speed > 0.f)
        speed = run.dash_speed;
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
    if (run.profile.ability == Ability::Stomp)
        speed = std::min(speed, running ? 2.6f : 1.4f);
    speed *= movement_scale;
    run.movement_speed = std::clamp(velocity.dotproduct(direction), 0.f, speed);
    direction.mul(speed);
    direction.y = velocity.y;
    if (can_move)
    {
        Fvector ground;
        const bool jump_requested = before(run.jump_request) || (dashing && run.dash_jump);
        const bool step_possible = moving && !dashing && !before(run.step_time);
        if ((jump_requested || step_possible) && ground_under_feet(monster, *control, ground))
        {
            if (jump_requested && !before(run.jump_time))
            {
                direction.y = dashing ? run.dash_jump_speed : 6.25f;
                control->JumpV(direction);
                run.jump_time = Device.dwTimeGlobal + 450;
                run.jump_request = 0;
                run.dash_jump = false;
            }
            else if (step_possible && !jump_requested)
            {
                const float rise = step_rise(monster, *control, ground, direction);
                if (rise > 0.f)
                {
                    direction.y = _sqrt(2.f * physics_world()->Gravity() * (rise + .12f));
                    control->JumpV(direction);
                    run.step_time = Device.dwTimeGlobal + 230;
                }
            }
        }
    }
    if (!dashing)
        run.dash_jump = false;
    control->EnableCharacter();
    control->SetVelocity(direction);
    control->GetCharacterPosition(position);
    if (_valid(position))
    {
        monster.XFORM().setHPB(heading, 0.f, 0.f);
        monster.XFORM().translate_over(position);
    }
    run.current_motion = attacking ? Motion::Attack : before(run.feed_end) ? Motion::Feed :
        running ? Motion::Run : moving ? Motion::Walk : Motion::Idle;
}

void frame(CLevel& level)
{
    if (run.level != &level)
        return;
    if (dialog_shown())
        clear_input();
    auto* monster = resolve();
    if (!monster)
        return;
    if (run.host)
    {
        auto* host = resolve_host();
        if (auto* weapon = smart_cast<CWeapon*>(run.level->Objects.net_Find(run.host_weapon));
            weapon && weapon->H_Parent() == run.actor && run.actor->inventory().ActiveItem() != weapon)
            run.actor->inventory().Activate(weapon->CurrSlot(), true);
        if (!host || !host->g_Alive() || !monster->g_Alive())
            leave_host();
        else if (!before(run.host_until))
        {
            host->KillEntity(monster->ID());
            leave_host();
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
    if (run.selecting_host && !run.host && Device.dwTimeGlobal - run.selection_started >= 300)
    {
        auto* selected = pick_host(*monster);
        run.selected_host = selected ? selected->ID() : u16(-1);
    }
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
    if (run.cloak_end && (!monster->g_Alive() || !before(run.cloak_end)))
        stop_cloak(*monster);
    if (run.special_animation && (!monster->g_Alive() || !before(run.attack_end)))
    {
        if (auto* base = smart_cast<CBaseMonster*>(monster))
            base->anim().clear_override_animation();
        run.special_animation = false;
    }
    if (run.shield_end && (!monster->g_Alive() || !before(run.shield_end)))
    {
        if (auto* burer = smart_cast<CBurer*>(monster))
            burer->DeactivateShield();
        run.shield_end = 0;
    }
    const bool attacking = monster->g_Alive() && !run.blocked && !dialog_shown();
    if (run.dash_striking)
    {
        Fvector center, aim;
        monster->Center(center);
        aim.setHP(-run.dash_yaw, 0.f);
        const bool hit = attacking && strike(*monster, aim, run.dash_range, run.dash_power, ALife::eHitTypeWound,
            .18f, false, &run.dash_previous);
        run.dash_previous = center;
        run.dash_striking = attacking && !hit && before(run.dash_end);
    }
    if (run.attack_start && !before(run.attack_start))
    {
        run.attack_start = 0;
        if (attacking)
        {
            const float radius = monster->Radius();
            Fvector aim;
            aim.setHP(-run.yaw, 0.f);
            strike(*monster, aim, std::clamp(radius * 1.4f + .5f, 1.f, 3.4f),
                std::clamp(radius * .32f, .13f, .6f), ALife::eHitTypeWound, .45f, false);
        }
    }
    if (run.ability_impact && !before(run.ability_impact))
    {
        run.ability_impact = 0;
        if (attacking)
            apply_ability(*monster);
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
