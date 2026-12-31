////////////////////////////////////////////////////////////////////////////
//	Module 		: stalker_combat_planner.cpp
//	Created 	: 25.03.2004
//  Modified 	: 27.09.2004
//	Author		: Dmitriy Iassenev
//	Description : Stalker combat planner
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "stalker_combat_planner.h"
#include "stalker_combat_actions.h"
#include "stalker_danger_property_evaluators.h"
#include "stalker_decision_space.h"
#include "stalker_property_evaluators.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/stalker/ai_stalker_impl.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"
#include "cover_evaluators.h"
#include "cover_manager.h"
#include "cover_point.h"
#include "stalker_movement_restriction.h"
#include "memory_manager.h"
#include "visual_memory_manager.h"
#include "hit_memory_manager.h"
#include "enemy_manager.h"
#include "danger_manager.h"
#include "sound_player.h"
#include "Missile.h"
#include "Explosive.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "member_order.h"
#include "ai/stalker/ai_stalker_space.h"
#include "stalker_planner.h"
#include "stalker_kill_wounded_planner.h"
#include "stalker_movement_manager_smart_cover.h"
#include "stalker_get_distance_planner.h"
#include "stalker_low_cover_planner.h"
#include "stalker_search_planner.h"
#include "smart_cover_evaluators.h"
#include "Inventory.h"
#include "WeaponMagazined.h"
#include "WeaponKnife.h"
#include "Actor.h"
#include "sight_manager.h"
#include "stalker_animation_manager.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "detail_path_manager_space.h"
#include <tracy/Tracy.hpp>
#include "xrCore/Profiling/PerfMetrics.hpp"

using namespace StalkerSpace;
using namespace StalkerDecisionSpace;


namespace npc_fists
{
enum Phase { Holster, Approach, Raise, Ready, Left, Right, Cover, Guard, Open, Lower, Rest, Backstep };
static constexpr pcstr clips[] = { nullptr, nullptr, "gw_npc_fists_in", "gw_npc_fists_idle",
    "gw_npc_fists_left", "gw_npc_fists_right", "gw_npc_fists_guard_in", "gw_npc_fists_guard",
    "gw_npc_fists_guard_out", "gw_npc_fists_out", nullptr, nullptr };
static constexpr pcstr config = "gw_npc_fists";
struct Duel
{
    u16 target;
    Phase phase = Holster;
    u32 until = 0, started = 0, nextStep = 0;
    u32 nextGuard = 0;
    bool missed = false, contacted = false, armed = false, flanking = false;
    int side = 1;
    Fvector dest{};
};
static xr_map<CAI_Stalker*, Duel> duels;
static float reach() { return pSettings->r_float("gw_fists", "reach") * pSettings->r_float(config, "reach_scale"); }
static float rate() { return pSettings->r_float("gw_fists", "attack_speed") * pSettings->r_float(config, "speed_scale"); }

static void enter(CAI_Stalker& n, Duel& d, Phase phase, u32 ms)
{
    d.phase = phase;
    d.started = Device.dwTimeGlobal;
    d.until = d.started + ms;
    d.contacted = false;
    if (pSettings->r_bool(config, "trace"))
        Msg("[npc_fists] %s -> %d %u %u", n.cName().c_str(), phase, d.started, d.target);
}

static void effect(CAI_Stalker& n, pcstr key)
{
    pcstr list = pSettings->r_string("gw_fists", key);
    string_path name;
    _GetItem(list, Random.randI(_GetItemCount(list)), name);
    ref_sound sound;
    sound.create(name, st_Effect, sg_SourceType);
    Fvector pos = n.Position();
    pos.y += 1.3f;
    sound.play_no_feedback(&n, 0, 0.f, &pos);
}

static bool facing(CAI_Stalker& n, const CEntityAlive& e)
{
    Fvector v;
    v.sub(e.Position(), n.Position());
    v.y = 0.f;
    return v.dotproduct(n.XFORM().k) > .76f * v.magnitude();
}

static bool available(CAI_Stalker& n)
{
    return n.g_Alive() && !n.wounded() && !n.critically_wounded() && !n.movement().in_smart_cover() &&
        !n.movement().entering_smart_cover_with_animation() && !n.animation().global_selector() &&
        n.animation().script_animations().empty() && !n.animation_movement();
}

// Hit handlers receive a copy of SHit. Keep the verdict scoped to this synchronous dispatch.
struct Contact
{
    const SHit& hit;
    bool blocked = false;
    bool cancelled = false;
};
static thread_local Contact* current = nullptr;

void cancel_contact(const SHit* hit)
{
    // Match the original dispatch, not a nested hit from a subscriber.
    if (current && &current->hit == hit)
        current->cancelled = true;
}

void mark_block(const SHit& hit)
{
    if (current && current->hit.who == hit.who && current->hit.weaponID == hit.weaponID &&
        current->hit.hit_type == hit.hit_type)
        current->blocked = true;
}

static xr_map<CAI_Stalker*, u32> staggerUntil;

bool deliver(CEntityAlive& target, SHit& hit, bool elbow)
{
    Contact contact{hit};
    auto* previous = current;
    current = &contact;
    target.Hit(&hit);
    current = previous;
    if (contact.cancelled)
        return true; // Suppress impact sound, stagger and animation.
    auto* n = smart_cast<CAI_Stalker*>(&target);
    if (!n || !target.g_Alive() || target.getDestroy())
        return contact.blocked;
    const bool playerHit = smart_cast<CActor*>(hit.who) && available(*n) &&
        xr_strcmp(n->CharacterInfo().Community().id().c_str(), "zombied");
    if (elbow && playerHit && !contact.blocked)
    {
        const u32 duration = pSettings->r_u32("gw_fists", "elbow_stagger_ms");
        staggerUntil[n] = Device.dwTimeGlobal + duration;
        auto it = duels.find(n);
        if (it != duels.end() && clips[it->second.phase])
            enter(*n, it->second, Ready, duration);
        if (auto* gun = smart_cast<CWeapon*>(n->inventory().ActiveItem()))
            n->set_goal(eObjectActionAimReady1, n->inventory().ActiveItem());
    }
    if (playerHit || duels.count(n))
    {
        if (auto* model = smart_cast<IKinematicsAnimated*>(target.Visual()))
        {
            const MotionID fx = model->ID_FX_Safe(contact.blocked ? "norm_damage_10" : "norm_damage_4");
            if (fx)
                model->PlayFX(fx, contact.blocked ? .32f : elbow ? .92f : playerHit ? .67f : .45f);
        }
    }
    return contact.blocked;
}

void block(CAI_Stalker& n, SHit& h)
{
    auto it = duels.find(&n);
    if (it == duels.end() || it->second.phase != Guard || !h.who || h.power <= 0.f ||
        Device.dwTimeGlobal >= it->second.until || !available(n))
        return;
    auto* a = smart_cast<CEntityAlive*>(h.who);
    if (!a || a == &n || !a->g_Alive() || a->Position().distance_to(n.Position()) > pSettings->r_float("gw_fists","block_range"))
        return;
    bool cut = h.hit_type == ALife::eHitTypeWound || h.hit_type == ALife::eHitTypeWound_2;
    if (!(h.weaponID == a->ID() && (cut || (h.hit_type == ALife::eHitTypeStrike && _abs(h.dir.y) < .999f))) &&
        !(cut && smart_cast<CWeaponKnife*>(Level().Objects.net_Find(h.weaponID))))
        return;
    if (pSettings->r_bool(config, "trace"))
        Msg("[npc_fists] blocked %u",n.ID());
    h.power *= 1.f - std::clamp(pSettings->r_float("gw_fists","block_reduction"), 0.f, 1.f);
    mark_block(h);
    effect(n,"guard");
}

static bool perceived(CAI_Stalker& n, const CEntityAlive& enemy)
{
    // At arm's length the head can look past the enemy between visual memory updates.
    // Only the already selected target can qualify, with a direct, unobstructed chest ray.
    const bool visible = n.memory().visual().visible_now(&enemy);
    if (!visible && (n.Position().distance_to_sqr(enemy.Position()) > 1.28f * 1.28f || !facing(n,enemy)))
        return false;
    Fvector from = n.Position(), line;
    from.y += 1.32f;
    enemy.Center(line);
    line.y += .18f;
    line.sub(from);
    const float length = line.magnitude();
    collide::rq_result obstruction;
    if (length < EPS)
        return false;
    if (Level().ObjectSpace.RayPick(from, line.div(length), length, collide::rqtBoth, obstruction, &n))
        return obstruction.O == &enemy;
    return visible;
}

static bool strike(CAI_Stalker& n, const CEntityAlive& e)
{
    if (!e.g_Alive() || e.getDestroy() || e.Position().distance_to_sqr(n.Position()) < .25f || !facing(n,e) ||
        e.Position().distance_to(n.Position()) > reach() ||
        (e.Position().distance_to_sqr(n.Position()) > 1.28f * 1.28f && !n.memory().visual().visible_now(&e)))
        return false;
    Fvector start = n.Position(), dir;
    start.y += 1.32f;
    e.Center(dir);
    dir.y += .18f;
    dir.sub(start);
    float len = dir.magnitude();
    if (len < EPS || len > reach() + .12f)
        return false;
    dir.div(len);
    collide::rq_result ray;
    if (!Level().ObjectSpace.RayPick(start, dir, len, collide::rqtBoth, ray, &n) || ray.O != &e)
        return false;
    float power = pSettings->r_float("gw_fists", "damage");
    SHit hit(power, power, dir, &n, BI_NONE, Fvector().set(0.f,0.f,0.f), 0.f, ALife::eHitTypeStrike, 0.f, false);
    hit.weaponID = n.ID();
    const bool blocked = deliver(const_cast<CEntityAlive&>(e), hit);
    if (!blocked)
        effect(n,"impact");
    if (pSettings->r_bool(config, "trace"))
        Msg("[npc_fists] contact %u %u %.2f blocked=%d at %u", n.ID(), e.ID(), len, blocked, Device.dwTimeGlobal);
    return true;
}

pcstr motion(CAI_Stalker& n, float& speed)
{
    auto it = duels.find(&n);
    if (it == duels.end() || !clips[it->second.phase] || !available(n))
        return nullptr;
    Duel& d = it->second;
    const auto* e = n.memory().enemy().selected();
    const u32 now = Device.dwTimeGlobal;
    if (d.phase == Left || d.phase == Right)
    {
        speed = rate();
        const auto* blend = n.animation().global().blend();
        const float contact = pSettings->r_u32("gw_fists", d.phase == Left ? "left_frame" : "right_frame") / 30.f;
        if (!d.contacted && blend && blend->timeCurrent >= contact &&
            n.animation().global().animation() == smart_cast<IKinematicsAnimated*>(n.Visual())->ID_Cycle_Safe(clips[d.phase]))
        {
            d.contacted = true;
            if (pSettings->r_bool(config, "trace"))
                Msg("[npc_fists] swing %u at %u", n.ID(), now);
            if (e && e->ID() == d.target)
                d.missed = !strike(n,*e);
        }
    }
    if (now >= d.until)
    {
        switch (d.phase)
        {
        case Cover: enter(n,d,Guard,Random.randI(260,480)); break;
        case Guard: enter(n,d,Open,333); break;
        case Left: case Right: case Raise: case Open:
            speed = 1.f;
            enter(n,d,Ready,pSettings->r_u32(config,"recovery_ms")); break;
        case Lower: enter(n,d,Rest,2400); break;
        default: break;
        }
    }
    return clips[d.phase];
}

static bool step(CAI_Stalker& n, Duel& d, const CEntityAlive& e, bool flank, bool retreat = false)
{
    auto& m = n.movement();
    auto& graph = ai().level_graph();
    Fvector v;
    v.sub(n.Position(), e.Position());
    v.y = 0.f;
    v.normalize_safe();
    for (int i = 0; i < 3; ++i)
    {
        float side = retreat ? (i == 0 ? 0.f : (i == 1 ? d.side : -d.side) * .52f) : i == 2 ? 0.f : (i ? -d.side : d.side) * (flank ? .82f : .42f);
        Fvector goal;
        goal.mad(retreat ? n.Position() : e.Position(),v,retreat ? 1.08f : flank ? (i == 2 ? 1.45f : .89f) : .98f);
        goal.x += v.z * side;
        goal.z -= v.x * side;
        goal.y = n.Position().y;
        if (goal.distance_to(n.Position()) < .42f)
            continue;
        const u32 id = graph.check_position_in_direction(n.ai_location().level_vertex_id(), n.Position(), goal);
        if (id == n.ai_location().level_vertex_id() || !graph.valid_vertex_id(id) || !m.accessible(id) || !m.accessible(goal))
            continue;
        Fvector path, origin = n.Position();
        origin.y += 1.f;
        path.sub(goal, n.Position());
        const float length = path.magnitude();
        path.div(length);
        collide::rq_result obstacle;
        if (Level().ObjectSpace.RayPick(origin, path, length + .25f, collide::rqtBoth, obstacle, &n))
            continue;
        bool occupied = false;
        for (auto& pair : duels)
            if (pair.first != &n && pair.second.phase != Rest &&
                (pair.first->Position().distance_to(goal) < .85f ||
                 (pair.second.phase == Approach && pair.second.dest.distance_to(goal) < .85f)))
                occupied = true;
        if (occupied)
            continue;
        d.side = side > 0 ? -1 : 1;
        d.dest = goal;
        d.flanking = flank;
        m.set_level_dest_vertex(id);
        m.set_desired_position(&d.dest);
        m.set_movement_type(eMovementTypeWalk);
        enter(n,d,retreat ? Backstep : Approach,retreat ? 850 : flank ? 850 : 1500);
        return true;
    }
    return false;
}

bool urgent(CAI_Stalker& n)
{
    const auto* e = n.memory().enemy().selected();
    if (!e || !e->g_Alive() || e->getDestroy() || n.Position().distance_to_sqr(e->Position()) > 1.28f * 1.28f ||
        !pSettings->section_exist(config) || !pSettings->r_bool(config,"enabled"))
        return false;
    if (pSettings->r_bool(config,"trace"))
        Msg("[npc_fists] near %u t=%u action=%u can=%d visible=%d front=%d path=%d",n.ID(),Device.dwTimeGlobal,
            n.brain().current_action_id(),available(n),n.memory().visual().visible_now(e),facing(n,*e),perceived(n,*e));
    return
        xr_strcmp(n.CharacterInfo().Community().id().c_str(),"zombied") && available(n) &&
        (!n.memory().danger().selected() || n.memory().danger().selected()->type() != CDangerObject::eDangerTypeGrenade) &&
        perceived(n,*e);
}

// While the normal planner finishes turning or changing actions, face the threat now.
void orient(CAI_Stalker& n)
{
    if (duels.find(&n) != duels.end() || !urgent(n))
        return;
    const auto* e = n.memory().enemy().selected();
    n.sight().setup(CSightAction(e,true,true));
    if (pSettings->r_bool(config,"trace"))
        Msg("[npc_fists] turn %u at %u",n.ID(),Device.dwTimeGlobal);
}

static bool update(CAI_Stalker& n)
{
    auto* e = n.memory().enemy().selected();
    const u32 now = Device.dwTimeGlobal;
    auto it = duels.find(&n);
    if (it == duels.end() && (!e || n.Position().distance_to_sqr(e->Position()) > 3.2f * 3.2f))
        return false;
    if (!e || !e->g_Alive() || e->getDestroy() || !available(n) ||
        (n.memory().danger().selected() && n.memory().danger().selected()->type() == CDangerObject::eDangerTypeGrenade) ||
        (it != duels.end() && it->second.target != e->ID()))
    {
        duels.erase(&n);
        return false;
    }
    const float distance = n.Position().distance_to(e->Position());
    auto& m = n.movement();
    if (it != duels.end() && it->second.phase == Rest)
    {
        if (now < it->second.until)
            return false;
        duels.erase(it);
        it = duels.end();
    }
    if (it == duels.end())
    {
        if (distance > 3.2f || !pSettings->section_exist(config) || !pSettings->r_bool(config,"enabled") ||
            !xr_strcmp(n.CharacterInfo().Community().id().c_str(),"zombied"))
            return false;
        auto* skeleton = smart_cast<IKinematicsAnimated*>(n.Visual());
        if (!skeleton || !skeleton->ID_Cycle_Safe(clips[Raise]))
            return false;
        auto* weapon = smart_cast<CWeapon*>(n.best_weapon());
        bool armed = weapon && !smart_cast<CWeaponKnife*>(weapon);
        auto* gun = smart_cast<CWeapon*>(n.inventory().ActiveItem());
        armed |= gun && !smart_cast<CWeaponKnife*>(gun);
        const bool ready = gun && !smart_cast<CWeaponKnife*>(gun) && gun->ready_to_kill();
        if (armed && (distance > 1.28f || (ready && !facing(n,*e))))
            return false;
        if (smart_cast<CMissile*>(n.inventory().ActiveItem()))
            return false;
        if (!perceived(n,*e))
            return false;
        Duel& d = duels[&n];
        d.armed = armed;
        d.target = e->ID();
        d.side = Random.randI(2) ? 1 : -1;
        if (pSettings->r_bool(config,"trace"))
            Msg("[npc_fists] close %u now=%u dist=%.2f ready=%d reload=%d", n.ID(),now,distance,ready,gun && gun->GetState()==CWeapon::eReload);
        it = duels.find(&n);
        m.set_desired_direction(nullptr);
        m.set_path_type(MovementManager::ePathTypeLevelPath);
        m.set_detail_path_type(DetailPathManager::eDetailPathTypeSmooth);
        m.set_nearest_accessible_position();
        m.set_body_state(eBodyStateStand);
        m.set_mental_state(eMentalStateDanger);
        m.set_movement_type(eMovementTypeStand);
        if (!ready || !step(n,d,*e,false,true))
        {
            enter(n,d,Holster,1450);
            if (n.inventory().ActiveItem())
                n.inventory().Activate(NO_ACTIVE_SLOT);
        }
    }
    Duel& d = it->second;
    if (d.phase == Backstep)
    {
        auto* item = n.inventory().ActiveItem();
        if (!item || distance > 1.72f || now >= d.until || !perceived(n,*e) ||
            d.dest.distance_to(n.Position()) < .25f)
        {
            m.set_movement_type(eMovementTypeStand);
            m.set_nearest_accessible_position();
            if (distance <= 1.28f && now >= d.until && perceived(n,*e))
                enter(n,d,Holster,1450);
            else
            {
                enter(n,d,Rest,600);
                return false;
            }
        }
        else
        {
            n.sight().setup(CSightAction(e,true,true));
            n.set_goal(eObjectActionAimReady1,item);
            return true;
        }
    }
    n.set_goal(eObjectActionIdle);
    n.sight().setup(CSightAction(e,true,true));
    if (d.phase == Lower)
    {
        if (now > d.until + 250)
            enter(n,d,Rest,2400);
        return true;
    }
    // A skipped animation update must never leave the planner waiting for a missing blend.
    if (clips[d.phase] && d.phase != Ready && now > d.until + 350)
    {
        enter(n,d,Rest,1700);
        return true;
    }
    if (distance > (d.armed ? 2.05f : 3.65f) || !perceived(n,*e))
    {
        m.set_movement_type(eMovementTypeStand);
        if (clips[d.phase])
            enter(n,d,Lower,466);
        else
            enter(n,d,Rest,1700);
        return true;
    }
    if (d.phase == Holster && n.inventory().ActiveItem())
    {
        // The object planner can resume a pending reload while its old action is finalizing.
        // Complete the hide through the weapon state machine before driving the full-body pose.
        if (auto* gun = smart_cast<CWeapon*>(n.inventory().ActiveItem()))
        {
            if (now - d.started >= 320)
            {
                gun->SwitchState(CWeapon::eHidden);
                n.inventory().Activate(NO_ACTIVE_SLOT, true);
            }
            else if (gun->GetState() != CWeapon::eHiding && gun->GetState() != CWeapon::eHidden)
                n.inventory().Activate(NO_ACTIVE_SLOT);
        }
        if (now >= d.until && n.inventory().ActiveItem())
            enter(n,d,Rest,2000);
        return true;
    }
    if (d.phase == Approach)
    {
        // A retreat must be able to start even when the enemy is already inside hugging distance.
        if (now < d.until && n.Position().distance_to(d.dest) > .27f && (d.flanking || distance > .85f))
            return true;
        m.set_movement_type(eMovementTypeStand);
        m.set_nearest_accessible_position();
        if (distance > reach())
        {
            enter(n,d,Rest,1400);
            return true;
        }
    }
    if (d.phase == Raise || d.phase == Left || d.phase == Right || d.phase == Cover ||
        d.phase == Guard || d.phase == Open || (d.phase == Ready && now < d.until))
        return true;
    // Give the first fighter room to move before the other commits to a stationary pose.
    if (distance < .55f && d.phase == Holster)
    {
        const auto* opponent = smart_cast<const CAI_Stalker*>(e);
        auto other = duels.find(const_cast<CAI_Stalker*>(opponent));
        if (other != duels.end() && other->second.phase == Approach && other->second.target == n.ID() &&
            now < other->second.until)
            return true;
        if (step(n,d,*e,true))
            return true;
    }
    if (distance > std::min(reach(), 1.32f) && d.phase != Approach && !d.missed)
    {
        if (!step(n,d,*e,false))
            enter(n,d,clips[d.phase] ? Lower : Rest,clips[d.phase] ? 466 : 1400);
        return true;
    }
    if (d.phase != Ready)
    {
        enter(n,d,Raise,466);
        d.nextStep = now + 1900;
        return true;
    }
    if (d.missed)
    {
        d.missed = false;
        if (step(n,d,*e,distance <= reach()))
            return true;
    }
    if (now >= d.nextStep && (distance < .8f || Random.randI(100) < 30))
    {
        d.nextStep = now + 2800;
        if (step(n,d,*e,true))
            return true;
    }
    if (distance < .55f || !facing(n,*e))
    {
        if (now - d.started > 1200)
            enter(n,d,Lower,466);
        return true;
    }
    if (now >= d.nextGuard && Random.randI(100) < 24)
    {
        d.nextGuard = now + 2050;
        enter(n,d,Cover,300);
    }
    else
    {
        bool right = Random.randI(2) != 0;
        enter(n,d,right ? Right : Left,u32((right ? 800.f : 634.f) / rate()));
        effect(n,"swing");
    }
    return true;
}
} // namespace npc_fists

#if XR_PERF_METRICS
// 24-critical-path.md, M8: the timers of CActionPlanner::update (action_planner_inline.h) for a tagged planner
xray::perf::Metric ai_planner_stage_perf_metric(u8 role, u8 stage)
{
    using xray::perf::Metric;
    if (role == xray::perf::ai_planner::Danger)
        return stage == 0 ? Metric::stk_danger_solve : stage == 1 ? Metric::stk_danger_transition : Metric::stk_danger_exec;
    return stage == 0 ? Metric::stk_combat_solve : stage == 1 ? Metric::stk_combat_transition : Metric::stk_combat_exec;
}

// stalker/combat/act/* by the id of the current action of the combat planner (see add_actions)
xray::perf::Metric stalker_combat_action_perf_metric(u32 action_id)
{
    using xray::perf::Metric;
    switch (action_id)
    {
    case eWorldOperatorKillEnemy:
    case eWorldOperatorKillEnemyIfNotVisible:
    case eWorldOperatorKillEnemyIfCriticallyWounded:
    case eWorldOperatorKillEnemyIfPlayerOnThePath: return Metric::stk_combat_act_kill_enemy;
    case eWorldOperatorTakeCover: return Metric::stk_combat_act_take_cover;
    case eWorldOperatorLookOut: return Metric::stk_combat_act_look_out;
    case eWorldOperatorHoldPosition: return Metric::stk_combat_act_hold;
    case eWorldOperatorGetReadyToKill:
    case eWorldOperatorGetReadyToDetour: return Metric::stk_combat_act_ready_to_kill;
    case eWorldOperatorDetourEnemy: return Metric::stk_combat_act_detour;
    case eWorldOperatorSuddenAttack: return Metric::stk_combat_act_sudden;
    case eWorldOperatorInSmartCover: return Metric::stk_combat_act_smart_cover;
    case eWorldOperatorSearchEnemy: return Metric::stk_combat_act_search;
    case eWorldOperatorGetDistance:
    case eWorldOperatorLowCover:
    case eWorldOperatorKillWoundedEnemy: return Metric::stk_combat_act_subplanner;
    case eWorldOperatorPostCombatWait: return Metric::stk_combat_act_post_combat;
    default: return Metric::stk_combat_act_other;
    }
}
#endif

CStalkerCombatPlanner::CStalkerCombatPlanner(CAI_Stalker* object, LPCSTR action_name) : inherited(object, action_name)
{
    m_move_stall_pos.set(0.f, 0.f, 0.f);
    m_move_stall_since = 0;
    m_move_stall_seen = 0;
    m_move_stall_hold_until = 0;
}

CStalkerCombatPlanner::~CStalkerCombatPlanner()
{
    CAI_Stalker::on_best_cover_changed_delegate temp;
    temp.bind(this, &CStalkerCombatPlanner::on_best_cover_changed);
    npc_fists::duels.erase(&object());
    npc_fists::staggerUntil.erase(&object());
    object().unsubscribe_on_best_cover_changed(temp);
}

void CStalkerCombatPlanner::on_best_cover_changed(const CCoverPoint* new_cover, const CCoverPoint* old_cover)
{
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyInCover, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyLookedOut, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyPositionHolded, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyEnemyDetoured, false);
}

void CStalkerCombatPlanner::setup(CAI_Stalker* object, CPropertyStorage* storage)
{
    inherited::setup(object, storage);
#ifdef LOG_ACTION
    inherited_planner::m_use_log = true;
    inherited_action::m_use_log = true;
#endif
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyInCover, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyLookedOut, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyPositionHolded, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyEnemyDetoured, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyUseSuddenness, true);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyUseCrouchToLookOut, true);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyKilledWounded, false);
    CScriptActionPlanner::m_storage.set_property(eWorldPropertyStartedToThrowGrenade, false);

    this->object().brain().CStalkerPlanner::m_storage.set_property(eWorldPropertyCriticallyWounded, false);

    clear();
    add_evaluators();
    add_actions();

    CAI_Stalker::on_best_cover_changed_delegate temp;
    temp.bind(this, &CStalkerCombatPlanner::on_best_cover_changed);
    this->object().subscribe_on_best_cover_changed(temp);

    object->movement().property_storage(storage);
    m_move_stall_pos.set(0.f, 0.f, 0.f);
    m_move_stall_since = 0;
    m_move_stall_seen = 0;
    m_move_stall_hold_until = 0;
}

void CStalkerCombatPlanner::execute()
{
    ZoneScopedN("combat_planner/execute");
    ZoneTextF("%s", object().cName().c_str());
    inherited::execute();
}

void CStalkerCombatPlanner::update()
{
    // 24-critical-path.md, M8/M9: Lua of this update (nested planners too) -> stalker/combat/lua_*; the stages of
    // this planner's own update -> stalker/combat/{solve,transition,exec,act/*} (action_planner_inline.h)
    auto stun = npc_fists::staggerUntil.find(&object());
    if (stun != npc_fists::staggerUntil.end())
    {
        if (Device.dwTimeGlobal < stun->second && npc_fists::available(object()))
        {
            object().movement().set_movement_type(eMovementTypeStand);
            if (auto* gun = smart_cast<CWeapon*>(object().inventory().ActiveItem()))
                object().set_goal(eObjectActionAimReady1, object().inventory().ActiveItem());
            return;
        }
        npc_fists::staggerUntil.erase(stun);
    }
    if (npc_fists::update(object()))
    {
        if (inherited_planner::initialized())
            inherited_planner::finalize();
        return;
    }
    PERF_AI_CONTEXT(xray::perf::ai_planner::Combat);
    {
        ZoneScopedN("combat_planner/update_inner");
        PERF_AI_PLANNER(xray::perf::ai_planner::Combat);
        inherited::update();
    }

    if (this->solution().empty())
    {
        ZoneScopedN("combat_planner/update_empty_cleanup");
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyInCover, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyLookedOut, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyPositionHolded, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyEnemyDetoured, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyUseSuddenness, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyStartedToThrowGrenade, false);

        CAgentManager* const agent_mgr =
            Level().seniority_holder().team(object().g_Team()).squad(object().g_Squad()).group(object().hierarchy_group()).get_agent_manager();
        if (agent_mgr)
        {
            CMemberOrder* member_order = agent_mgr->member().get_member(object().ID());
            if (member_order)
                member_order->cover(0);
        }

        if (object().movement().in_smart_cover() || object().movement().entering_smart_cover_with_animation())
        {
            object().movement().target_default(true);
            object().movement().target_idle();
            object().movement().cleanup_after_animation_selector();
        }

        object().movement().clear_path();
        return;
    }

    if (object().movement().target_movement_type() == MonsterSpace::eMovementTypeStand ||
        object().movement().in_smart_cover() ||
        object().movement().path_completed())
    {
        m_move_stall_since = 0;
    }
    else
    {
        u32 const now = Device.dwTimeGlobal;
        if (now < m_move_stall_hold_until)
        {
            object().movement().set_movement_type(MonsterSpace::eMovementTypeStand);
            object().movement().set_nearest_accessible_position();
            m_move_stall_since = 0;
        }
        else
        {
            Fvector const& pos = object().Position();
            // Climbing a ladder can make progress almost entirely along Y.
            if (m_move_stall_since == 0 || pos.distance_to_sqr(m_move_stall_pos) >= _sqr(0.35f) ||
                (m_move_stall_seen != 0 && now > m_move_stall_seen && now - m_move_stall_seen > 1500))
            {
                m_move_stall_pos = pos;
                m_move_stall_since = now;
                m_move_stall_seen = now;
            }
            else
            {
                m_move_stall_seen = now;
                if (now > m_move_stall_since && now - m_move_stall_since >= 2500)
                {
                    m_move_stall_hold_until = now + 3500;
                    m_move_stall_since = 0;
                    object().movement().set_movement_type(MonsterSpace::eMovementTypeStand);
                    object().movement().set_nearest_accessible_position();
                    object().best_cover_invalidate();
                    CScriptActionPlanner::m_storage.set_property(eWorldPropertyUseSuddenness, false);
                    CScriptActionPlanner::m_storage.set_property(eWorldPropertyEnemyDetoured, true);
                }
            }
        }
    }

    PERF_SCOPE(stk_combat_react);
    {
        ZoneScopedN("combat_planner/react_on_grenades");
        object().react_on_grenades();
    }
    {
        ZoneScopedN("combat_planner/react_on_member_death");
        object().react_on_member_death();
    }

    //	const CEntityAlive				*enemy = object().memory().enemy().selected();
    //	VERIFY							(enemy);
    //	const CAI_Stalker				*stalker = smart_cast<const CAI_Stalker*>(enemy);
    //	m_last_wounded					= stalker && stalker->wounded();
}

void CStalkerCombatPlanner::initialize()
{
    inherited::initialize();

#ifdef DEBUG
//	inherited_planner::m_use_log = true;
#endif // DEBUG

    if (!m_loaded)
    {
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyInCover, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyLookedOut, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyPositionHolded, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyEnemyDetoured, false);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyUseSuddenness, true);
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyKilledWounded, false);

        object().brain().CStalkerPlanner::m_storage.set_property(eWorldPropertyCriticallyWounded, false);
    }

    CScriptActionPlanner::m_storage.set_property(eWorldPropertyStartedToThrowGrenade, false);

    if (CMemberOrder* member_order = object().agent_manager().member().get_member(object().ID()))
        member_order->cover(0);
    // this is fake, should be revisited
    // we must clear path, since it can be built using eMentalStateFree velocities
    // and our new path may not be ready
    object().movement().clear_path();

    object().m_clutched_hammer_enabled = true;

    m_last_enemy_id = u16(-1);
    m_last_level_time = 0;
    m_last_wounded = false;
    m_move_stall_pos.set(0.f, 0.f, 0.f);
    m_move_stall_since = 0;
    m_move_stall_seen = 0;
    m_move_stall_hold_until = 0;

    if (!m_loaded && object().memory().enemy().selected())
    {
        CVisualMemoryManager* visual_memory_manager = object().memory().enemy().selected()->visual_memory();
        VERIFY(visual_memory_manager);
        CScriptActionPlanner::m_storage.set_property(
            eWorldPropertyUseSuddenness, !visual_memory_manager->visible_now(&object()));
    }

    m_loaded = false;

    const CEntityAlive* const selected_enemy = object().memory().enemy().selected();
    CWeapon* const best_weapon = smart_cast<CWeapon*>(object().best_weapon());
    const bool has_loaded_firearm =
        best_weapon && best_weapon->GetAmmoMagSize() > 0 && best_weapon->GetAmmoElapsed() > 0;
    const u32 last_hit_time = object().memory().hit().last_hit_time();
    const bool recent_hit = last_hit_time != 0 && Device.dwTimeGlobal >= last_hit_time &&
        (Device.dwTimeGlobal - last_hit_time) <= 10000u;
    const bool alerted = recent_hit || (object().memory().danger().selected() != nullptr);

    if (!object().agent_manager().member().combat_members().empty() ||
        alerted ||
        (selected_enemy && has_loaded_firearm && m_object->memory().visual().visible_now(selected_enemy)) ||
        (object().inventory().ItemFromSlot(GRENADE_SLOT) && selected_enemy &&
            !m_object->memory().visual().visible_now(selected_enemy)))
        CScriptActionPlanner::m_storage.set_property(eWorldPropertyUseSuddenness, false);

    //  this is possible when i enter combat when it is wait after combat stage
    //	VERIFY					(object().memory().enemy().selected());

    if (m_object->memory().visual().visible_now(m_object->memory().enemy().selected()))
    {
        if (m_object->memory().enemy().selected()->human_being())
            if (object().agent_manager().member().can_cry_noninfo_phrase())
                if (object().agent_manager().member().members().size() > 1)
                    if (!CScriptActionPlanner::m_storage.property(eWorldPropertyUseSuddenness))
                        object().sound().play(eStalkerSoundAlarm);
    }

    object().agent_manager().member().register_in_combat(m_object);
}

void CStalkerCombatPlanner::finalize()
{
    npc_fists::duels.erase(&object());
    if (inherited_planner::initialized())
        inherited::finalize();
    else
        inherited_action::finalize();

    if (!object().g_Alive())
        return;

    object().memory().danger().time_line(Device.dwTimeGlobal + 3000);
    if (object().agent_manager().member().registered_in_combat(m_object))
        object().agent_manager().member().unregister_in_combat(m_object);

    object().m_clutched_hammer_enabled = false;

    //	object().sound().remove_active_sounds					(eStalkerSoundMaskNoDanger);

    if (object().inventory().ItemFromSlot(INV_SLOT_2))
    {
        CWeaponMagazined* temp = smart_cast<CWeaponMagazined*>(object().inventory().ItemFromSlot(INV_SLOT_2));
        if (object().inventory().ActiveItem() && temp &&
            (object().inventory().ActiveItem()->object().ID() == temp->ID()))
            object().set_goal(eObjectActionIdle, object().inventory().ItemFromSlot(INV_SLOT_2));
    }
}

void CStalkerCombatPlanner::add_evaluators()
{
    add_evaluator(eWorldPropertyPureEnemy, xr_new<CStalkerPropertyEvaluatorEnemies>(m_object, "is_there_enemies", 0));
    add_evaluator(eWorldPropertyEnemy, xr_new<CStalkerPropertyEvaluatorEnemies>(m_object, "is_there_enemies_delayed",
                                           POST_COMBAT_WAIT_INTERVAL, &m_last_wounded));
    add_evaluator(eWorldPropertySeeEnemy, xr_new<CStalkerPropertyEvaluatorSeeEnemy>(m_object, "see enemy"));
    add_evaluator(eWorldPropertyEnemySeeMe, xr_new<CStalkerPropertyEvaluatorEnemySeeMe>(m_object, "enemy see me"));
    add_evaluator(eWorldPropertyItemToKill, xr_new<CStalkerPropertyEvaluatorItemToKill>(m_object, "item to kill"));
    add_evaluator(eWorldPropertyItemCanKill, xr_new<CStalkerPropertyEvaluatorItemCanKill>(m_object, "item can kill"));
    add_evaluator(
        eWorldPropertyFoundItemToKill, xr_new<CStalkerPropertyEvaluatorFoundItemToKill>(m_object, "found item to kill"));
    add_evaluator(eWorldPropertyFoundAmmo, xr_new<CStalkerPropertyEvaluatorFoundAmmo>(m_object, "found ammo"));
    add_evaluator(eWorldPropertyReadyToKill, xr_new<CStalkerPropertyEvaluatorReadyToKill>(m_object, "ready to kill"));
    add_evaluator(eWorldPropertyReadyToDetour, xr_new<CStalkerPropertyEvaluatorReadyToDetour>(m_object, "ready to detour"));
    add_evaluator(eWorldPropertyPanic, xr_new<CStalkerPropertyEvaluatorPanic>(m_object, "panic"));
    add_evaluator(eWorldPropertyDangerGrenade,
        xr_new<CStalkerPropertyEvaluatorGrenadeToExplode>(m_object, "is there grenade to explode"));
    add_evaluator(eWorldPropertyEnemyWounded, xr_new<CStalkerPropertyEvaluatorEnemyWounded>(m_object, "is enemy wounded"));
    add_evaluator(
        eWorldPropertyPlayerOnThePath, xr_new<CStalkerPropertyEvaluatorPlayerOnThePath>(m_object, "player on the path"));
    add_evaluator(eWorldPropertyEnemyCriticallyWounded,
        xr_new<CStalkerPropertyEvaluatorEnemyCriticallyWounded>(m_object, "enemy_critically_wounded"));
    add_evaluator(
        eWorldPropertyTooFarToKillEnemy, xr_new<CStalkerPropertyEvaluatorTooFarToKillEnemy>(m_object, "too far to kill"));

    add_evaluator(eWorldPropertyInCover,
        xr_new<CStalkerPropertyEvaluatorMember>((CPropertyStorage*)0, eWorldPropertyInCover, true, true, "in cover"));
    add_evaluator(eWorldPropertyLookedOut,
        xr_new<CStalkerPropertyEvaluatorMember>((CPropertyStorage*)0, eWorldPropertyLookedOut, true, true, "looked out"));
    add_evaluator(eWorldPropertyPositionHolded, xr_new<CStalkerPropertyEvaluatorMember>((CPropertyStorage*)0,
                                                    eWorldPropertyPositionHolded, true, true, "position holded"));
    add_evaluator(eWorldPropertyEnemyDetoured, xr_new<CStalkerPropertyEvaluatorMember>((CPropertyStorage*)0,
                                                   eWorldPropertyEnemyDetoured, true, true, "enemy detoured"));
    add_evaluator(eWorldPropertyUseSuddenness, xr_new<CStalkerPropertyEvaluatorMember>((CPropertyStorage*)0,
                                                   eWorldPropertyUseSuddenness, true, true, "use suddenness"));
    add_evaluator(eWorldPropertyCriticallyWounded,
        xr_new<CStalkerPropertyEvaluatorMember>(&object().brain().CStalkerPlanner::m_storage,
            eWorldPropertyCriticallyWounded, true, true, "critically wounded"));
    add_evaluator(
        eWorldPropertyKilledWounded, xr_new<CStalkerPropertyEvaluatorMember>(&object().brain().CStalkerPlanner::m_storage,
                                         eWorldPropertyKilledWounded, true, true, "killed critically wounded"));

    add_evaluator(eWorldPropertyShouldThrowGrenade,
        xr_new<CStalkerPropertyEvaluatorShouldThrowGrenade>(m_object, "should throw grenade"));
    add_evaluator(eWorldPropertyLowCover, xr_new<CStalkerPropertyEvaluatorLowCover>(m_object, "using low cover"));

    add_evaluator(
        eWorldPropertyInSmartCover, xr_new<smart_cover::evaluators::in_cover_evaluator>(m_object, "in smart cover"));
}

void CStalkerCombatPlanner::add_actions()
{
    CStalkerActionBase* action;

    action = xr_new<CStalkerActionGetItemToKill>(m_object, "get_item_to_kill");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyFoundItemToKill, true);
    add_condition(action, eWorldPropertyItemToKill, false);
    add_effect(action, eWorldPropertyItemToKill, true);
    add_effect(action, eWorldPropertyItemCanKill, true);
    add_operator(eWorldOperatorGetItemToKill, action);

    action = xr_new<CStalkerActionMakeItemKilling>(m_object, "make_item_killing");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyFoundAmmo, true);
    add_condition(action, eWorldPropertyItemCanKill, false);
    add_effect(action, eWorldPropertyItemCanKill, true);
    add_operator(eWorldOperatorMakeItemKilling, action);

    action = xr_new<CStalkerActionRetreatFromEnemy>(m_object, "retreat_from_enemy");
    add_effect(action, eWorldPropertyPureEnemy, false);
    add_operator(eWorldOperatorRetreatFromEnemy, action);

    action = xr_new<CStalkerActionGetReadyToKill>(true, m_object, "get_ready_to_kill");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyItemToKill, true);
    add_condition(action, eWorldPropertyItemCanKill, true);
    add_condition(action, eWorldPropertyReadyToKill, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyPlayerOnThePath, false);
    add_condition(action, eWorldPropertyShouldThrowGrenade, false);
    add_condition(action, eWorldPropertyLowCover, false);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_effect(action, eWorldPropertyReadyToKill, true);
    add_effect(action, eWorldPropertyInCover, false);
    add_effect(action, eWorldPropertyLookedOut, false);
    add_effect(action, eWorldPropertyPositionHolded, false);
    add_effect(action, eWorldPropertyEnemyDetoured, false);
    add_operator(eWorldOperatorGetReadyToKill, action);

    action = xr_new<CStalkerActionGetReadyToKill>(false, m_object, "get_ready_to_detour");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_condition(action, eWorldPropertyItemToKill, true);
    add_condition(action, eWorldPropertyItemCanKill, true);
    add_condition(action, eWorldPropertyReadyToDetour, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyPlayerOnThePath, false);
    add_condition(action, eWorldPropertyLowCover, false);
    //	add_condition			(action,eWorldPropertyShouldThrowGrenade,false);
    add_effect(action, eWorldPropertyReadyToDetour, true);
    add_operator(eWorldOperatorGetReadyToDetour, action);

    action = xr_new<CStalkerActionKillEnemy>(m_object, "kill_enemy");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyReadyToKill, true);
    add_condition(action, eWorldPropertySeeEnemy, true);
    add_condition(action, eWorldPropertyInCover, true);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_condition(action, eWorldPropertyPanic, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyLowCover, false);
    //	add_condition			(action,eWorldPropertyShouldThrowGrenade,false);
    add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
    add_effect(action, eWorldPropertyPureEnemy, false);
    add_effect(action, eWorldPropertyLookedOut, false);
    add_effect(action, eWorldPropertyPositionHolded, false);
    add_effect(action, eWorldPropertyEnemyDetoured, false);
    add_operator(eWorldOperatorKillEnemy, action);

    action = xr_new<CStalkerActionTakeCover>(m_object, "take_cover");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyItemToKill, true);
    add_condition(action, eWorldPropertyItemCanKill, true);
    add_condition(action, eWorldPropertyReadyToKill, true);
    add_condition(action, eWorldPropertyInCover, false);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyPlayerOnThePath, false);
    //	add_condition			(action,eWorldPropertyTooFarToKillEnemy,false);
    add_effect(action, eWorldPropertyInCover, true);
    add_effect(action, eWorldPropertyLookedOut, false);
    add_effect(action, eWorldPropertyPositionHolded, false);
    add_effect(action, eWorldPropertyEnemyDetoured, false);
    add_operator(eWorldOperatorTakeCover, action);

    action = xr_new<CStalkerActionLookOut>(m_object, "look_out");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyReadyToKill, true);
    add_condition(action, eWorldPropertyInCover, true);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_condition(action, eWorldPropertyLookedOut, false);
    add_condition(action, eWorldPropertySeeEnemy, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyPlayerOnThePath, false);
    add_condition(action, eWorldPropertyShouldThrowGrenade, false);
    add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
    add_condition(action, eWorldPropertyLowCover, false);
    add_effect(action, eWorldPropertyLookedOut, true);
    add_operator(eWorldOperatorLookOut, action);

    action = xr_new<CStalkerActionHoldPosition>(m_object, "hold_position");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyReadyToKill, true);
    add_condition(action, eWorldPropertyInCover, true);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_condition(action, eWorldPropertyLookedOut, true);
    add_condition(action, eWorldPropertySeeEnemy, false);
    add_condition(action, eWorldPropertyPositionHolded, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyPlayerOnThePath, false);
    add_condition(action, eWorldPropertyShouldThrowGrenade, false);
    add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
    add_condition(action, eWorldPropertyLowCover, false);
    add_effect(action, eWorldPropertyInCover, false);
    add_effect(action, eWorldPropertyPositionHolded, true);
    add_operator(eWorldOperatorHoldPosition, action);

    action = xr_new<CStalkerActionDetourEnemy>(m_object, "detour_enemy");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyReadyToKill, true);
    add_condition(action, eWorldPropertyReadyToDetour, true);
    add_condition(action, eWorldPropertyInCover, false);
    //	add_condition			(action,eWorldPropertyInSmartCover,		false);
    add_condition(action, eWorldPropertyEnemyDetoured, false);
    add_condition(action, eWorldPropertySeeEnemy, false);
    add_condition(action, eWorldPropertyLookedOut, true);
    add_condition(action, eWorldPropertyPositionHolded, true);
    add_condition(action, eWorldPropertyPanic, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyPlayerOnThePath, false);
    add_condition(action, eWorldPropertyShouldThrowGrenade, false);
    add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
    add_effect(action, eWorldPropertyEnemyDetoured, true);
    add_operator(eWorldOperatorDetourEnemy, action);

    {
        CStalkerSearchPlanner* action = xr_new<CStalkerSearchPlanner>(m_object, "search enemy planner");
        add_condition(action, eWorldPropertyCriticallyWounded, false);
        add_condition(action, eWorldPropertyDangerGrenade, false);
        add_condition(action, eWorldPropertyUseSuddenness, false);
        add_condition(action, eWorldPropertyReadyToKill, true);
        add_condition(action, eWorldPropertySeeEnemy, false);
        add_condition(action, eWorldPropertyInCover, false);
        add_condition(action, eWorldPropertyLookedOut, true);
        add_condition(action, eWorldPropertyPositionHolded, true);
        add_condition(action, eWorldPropertyEnemyDetoured, true);
        add_condition(action, eWorldPropertyPanic, false);
        add_condition(action, eWorldPropertyEnemyWounded, false);
        add_condition(action, eWorldPropertyPlayerOnThePath, false);
        add_condition(action, eWorldPropertyShouldThrowGrenade, false);
        add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
        add_effect(action, eWorldPropertyPureEnemy, false);
        add_operator(eWorldOperatorSearchEnemy, action);
    }

    action = xr_new<CStalkerActionKillEnemy>(m_object, "kill_if_not_visible");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyReadyToKill, true);
    add_condition(action, eWorldPropertySeeEnemy, true);
    add_condition(action, eWorldPropertyEnemySeeMe, false);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_condition(action, eWorldPropertyPanic, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
    add_effect(action, eWorldPropertyPureEnemy, false);
    add_operator(eWorldOperatorKillEnemyIfNotVisible, action);

    action = xr_new<CStalkerActionKillEnemy>(m_object, "kill_if_critically_wounded");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyReadyToKill, true);
    add_condition(action, eWorldPropertyInSmartCover, false);
    add_condition(action, eWorldPropertySeeEnemy, true);
    add_condition(action, eWorldPropertyEnemyCriticallyWounded, true);
    add_condition(action, eWorldPropertyPanic, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
    add_effect(action, eWorldPropertyPureEnemy, false);
    add_operator(eWorldOperatorKillEnemyIfCriticallyWounded, action);

    action = xr_new<CStalkerActionPostCombatWait>(m_object, "post_combat_wait");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyPureEnemy, false);
    add_condition(action, eWorldPropertyEnemy, true);
    add_effect(action, eWorldPropertyEnemy, false);
    add_operator(eWorldOperatorPostCombatWait, action);

    action = xr_new<CStalkerActionHideFromGrenade>(m_object, "hide from grenade");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, true);
    add_effect(action, eWorldPropertyEnemy, false);
    add_effect(action, eWorldPropertyInCover, false);
    add_effect(action, eWorldPropertyLookedOut, false);
    add_effect(action, eWorldPropertyPositionHolded, false);
    add_effect(action, eWorldPropertyEnemyDetoured, false);
    add_operator(eWorldOperatorHideFromGrenade, action);

    action = xr_new<CStalkerActionSuddenAttack>(m_object, "sudden attack");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, true);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyInSmartCover, false);
	add_condition(action, eWorldPropertyEnemy, true);
    add_effect(action, eWorldPropertyEnemy, false);
    add_operator(eWorldOperatorSuddenAttack, action);

    action = xr_new<CStalkerActionKillEnemyIfPlayerOnThePath>(m_object, "kill enemy, if player is on my path");
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    //	add_condition			(action,eWorldPropertySeeEnemy,			true);
    add_condition(action, eWorldPropertyPanic, false);
    add_condition(action, eWorldPropertyPlayerOnThePath, true);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyTooFarToKillEnemy, false);
    add_effect(action, eWorldPropertyEnemy, false);
    add_effect(action, eWorldPropertyInCover, false);
    add_effect(action, eWorldPropertyLookedOut, false);
    add_effect(action, eWorldPropertyPositionHolded, false);
    add_effect(action, eWorldPropertyEnemyDetoured, false);
    add_operator(eWorldOperatorKillEnemyIfPlayerOnThePath, action);

    {
        CStalkerKillWoundedPlanner* planner = xr_new<CStalkerKillWoundedPlanner>(m_object, "kill wounded enemy");
        add_condition(planner, eWorldPropertyCriticallyWounded, false);
        add_condition(planner, eWorldPropertyDangerGrenade, false);
        add_condition(planner, eWorldPropertyEnemyWounded, true);
        add_condition(planner, eWorldPropertyEnemy, true);
        add_effect(planner, eWorldPropertyEnemy, false);
        add_operator(eWorldOperatorKillWoundedEnemy, planner);
    }

    action = xr_new<CStalkerActionCriticalHit>(m_object, "critical hit");
    add_condition(action, eWorldPropertyCriticallyWounded, true);
    add_condition(action, eWorldPropertyPanic, false);
    add_effect(action, eWorldPropertyCriticallyWounded, false);
    add_operator(eWorldOperatorCriticallyWounded, action);

    action = xr_new<CStalkerCombatActionThrowGrenade>(m_object, "throw_grenade");
    //	add_condition			(action,eWorldPropertyInCover,				true);
    //	add_condition			(action,eWorldPropertySeeEnemy,				false);
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyPanic, false);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyPureEnemy, true);
    add_condition(action, eWorldPropertyShouldThrowGrenade, true);
    add_condition(action, eWorldPropertyLowCover, false);
    add_effect(action, eWorldPropertyShouldThrowGrenade, false);
    add_operator(eWorldOperatorThrowGrenade, action);

    {
        CStalkerGetDistancePlanner* planner = xr_new<CStalkerGetDistancePlanner>(m_object, "get distance");
        add_condition(planner, eWorldPropertyCriticallyWounded, false);
        add_condition(planner, eWorldPropertyDangerGrenade, false);
        add_condition(planner, eWorldPropertyUseSuddenness, false);
        add_condition(planner, eWorldPropertyReadyToKill, true);
        add_condition(planner, eWorldPropertyInCover, true);
        add_condition(planner, eWorldPropertyPanic, false);
        add_condition(planner, eWorldPropertyEnemyWounded, false);
        add_condition(planner, eWorldPropertyShouldThrowGrenade, false);
        add_condition(planner, eWorldPropertyLowCover, false);
        add_condition(planner, eWorldPropertyTooFarToKillEnemy, true);
        add_effect(planner, eWorldPropertyTooFarToKillEnemy, false);
        add_operator(eWorldOperatorGetDistance, planner);
    }

    {
        stalker_low_cover_planner* planner = xr_new<stalker_low_cover_planner>(m_object, "use low cover");
        add_condition(planner, eWorldPropertyCriticallyWounded, false);
        add_condition(planner, eWorldPropertyDangerGrenade, false);
        add_condition(planner, eWorldPropertyUseSuddenness, false);
        add_condition(planner, eWorldPropertyItemToKill, true);
        add_condition(planner, eWorldPropertyItemCanKill, true);
        add_condition(planner, eWorldPropertyEnemyWounded, false);
        add_condition(planner, eWorldPropertyPlayerOnThePath, false);
        add_condition(planner, eWorldPropertyInCover, true);
        add_condition(planner, eWorldPropertyLowCover, true);
        add_effect(planner, eWorldPropertyLowCover, false);
        add_operator(eWorldOperatorLowCover, planner);
    }

    action = xr_new<CStalkerCombatActionSmartCover>(m_object, "smart_cover");
    add_condition(action, eWorldPropertyPureEnemy, true);
    add_condition(action, eWorldPropertyPanic, false);
    add_condition(action, eWorldPropertyCriticallyWounded, false);
    add_condition(action, eWorldPropertyDangerGrenade, false);
    add_condition(action, eWorldPropertyUseSuddenness, false);
    add_condition(action, eWorldPropertyItemToKill, true);
    add_condition(action, eWorldPropertyItemCanKill, true);
    add_condition(action, eWorldPropertyEnemyWounded, false);
    add_condition(action, eWorldPropertyInSmartCover, true);
    add_effect(action, eWorldPropertyInSmartCover, false);
    add_operator(eWorldOperatorInSmartCover, action);
}

void CStalkerCombatPlanner::save(NET_Packet& packet) { inherited::save(packet); }
void CStalkerCombatPlanner::load(IReader& packet) { inherited::load(packet); }
