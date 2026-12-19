////////////////////////////////////////////////////////////////////////////
//	Module 		: object_handler_planner.cpp
//	Created 	: 11.03.2004
//  Modified 	: 01.12.2004
//	Author		: Dmitriy Iassenev
//	Description : Object handler action planner
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include <tracy/Tracy.hpp>
#include "object_handler_planner.h"
#include "object_property_evaluators.h"
#include "object_actions.h"
#include "ai_monster_space.h"
#include "object_handler_space.h"
#include "ai/stalker/ai_stalker.h"
#include "Inventory.h"
#include "object_handler_planner_impl.h"
#include "WeaponMagazined.h"
#include "Missile.h"
#include "ai_monster_space.h"
#include <atomic>
#include "xrCore/Threading/TaskManager.hpp"
#include <chrono>

using namespace ObjectHandlerSpace;

IC ObjectHandlerSpace::EWorldProperties CObjectHandlerPlanner::object_property(
    MonsterSpace::EObjectAction object_action) const
{
    switch (object_action)
    {
    case MonsterSpace::eObjectActionSwitch1: return (ObjectHandlerSpace::eWorldPropertySwitch1);
    case MonsterSpace::eObjectActionSwitch2: return (ObjectHandlerSpace::eWorldPropertySwitch2);
    case MonsterSpace::eObjectActionAim1: return (ObjectHandlerSpace::eWorldPropertyAimingReady1);
    case MonsterSpace::eObjectActionAim2: return (ObjectHandlerSpace::eWorldPropertyAiming2);
    case MonsterSpace::eObjectActionFire1: return (ObjectHandlerSpace::eWorldPropertyFiring1);
    case MonsterSpace::eObjectActionFireNoReload: return (ObjectHandlerSpace::eWorldPropertyFiringNoReload1);
    case MonsterSpace::eObjectActionFire2: return (ObjectHandlerSpace::eWorldPropertyFiring2);
    case MonsterSpace::eObjectActionIdle: return (ObjectHandlerSpace::eWorldPropertyIdle);
    case MonsterSpace::eObjectActionStrapped: return (ObjectHandlerSpace::eWorldPropertyIdleStrap);
    case MonsterSpace::eObjectActionDrop: return (ObjectHandlerSpace::eWorldPropertyDropped);
    case MonsterSpace::eObjectActionActivate: return (ObjectHandlerSpace::eWorldPropertyIdle);
    case MonsterSpace::eObjectActionDeactivate: return (ObjectHandlerSpace::eWorldPropertyNoItemsIdle);
    case MonsterSpace::eObjectActionAimReady1: return (ObjectHandlerSpace::eWorldPropertyAimingReady1);
    case MonsterSpace::eObjectActionAimReady2: return (ObjectHandlerSpace::eWorldPropertyAimingReady2);
    case MonsterSpace::eObjectActionAimForceFull1: return (ObjectHandlerSpace::eWorldPropertyAimForceFull1);
    case MonsterSpace::eObjectActionAimForceFull2: return (ObjectHandlerSpace::eWorldPropertyAimForceFull2);
    case MonsterSpace::eObjectActionUse: return (ObjectHandlerSpace::eWorldPropertyUsed);
    default: NODEFAULT;
    }
#ifdef DEBUG
    return (ObjectHandlerSpace::eWorldPropertyDummy);
#endif
}

void CObjectHandlerPlanner::set_goal(MonsterSpace::EObjectAction object_action, CGameObject* game_object,
    u32 min_queue_size, u32 max_queue_size, u32 min_queue_interval, u32 max_queue_interval)
{
    EWorldProperties goal = object_property(object_action);
    u32 condition_id = goal;

    if (game_object && (eWorldPropertyNoItemsIdle != goal))
    {
        CWeapon* weapon = smart_cast<CWeapon*>(game_object);
        if (weapon && (goal == eWorldPropertyIdleStrap) && !weapon->can_be_strapped())
            goal = eWorldPropertyIdle;
        condition_id = uid(game_object->ID(), goal);

        // The goal is a property of the item, and only the properties add_item gave it have an evaluator: a missile
        // has none for aim / strap / fire2 / no-reload fire, a weapon none for "used", and an item this planner does
        // not hold (not a weapon or a missile, someone else's, already dropped) none at all. Lua set_item passes any
        // object (xrs_facer aims with the active item - a grenade in the middle of a throw), and such a target failed
        // the next solve with THROW(evaluators().end() != I) in CProblemSolver::evaluator (is_goal_reached).
        // An item of this NPC without that property goes to its idle, like a weapon that cannot be strapped above;
        // for an item the planner does not know the goal stays as it is (always a valid one: remove_item resets it).
        if (evaluators().find(condition_id) == evaluators().end())
        {
            const u32 idle_id = uid(game_object->ID(), eWorldPropertyIdle);
            const bool known_item = evaluators().find(idle_id) != evaluators().end();
            static std::atomic<bool> reported{ false };
            if (!reported.exchange(true, std::memory_order_relaxed))
            {
                Msg("! [CObjectHandlerPlanner::set_goal] npc [%s]: object action [%u] with item [%s][%u] has no "
                    "evaluator for property [%u], %s (reported once)",
                    object().cName().c_str(), u32(object_action), game_object->cName().c_str(), u32(game_object->ID()),
                    u32(goal), known_item ? "the item goes to idle" : "the item is not in the planner, goal kept");
            }
            if (!known_item)
                return;
            goal = eWorldPropertyIdle;
            condition_id = idle_id;
        }
    }
    else
        condition_id = u32(eWorldPropertyNoItemsIdle);

#ifdef DEBUG
    if (m_use_log)
    {
        Msg("%6d : Active item %s", Device.dwTimeGlobal, object().inventory().ActiveItem() ?
                object().inventory().ActiveItem()->object().cName().c_str() :
                "no active items");
        Msg("%6d : Goal %s", Device.dwTimeGlobal, property2string(condition_id));
    }
#endif
    CState condition;
    condition.add_condition(CWorldProperty(condition_id, true));
    set_target_state(condition);

    if (!game_object)
        return;

    CWeaponMagazined* weapon = smart_cast<CWeaponMagazined*>(game_object);
    if (!weapon)
        return;

    if ((m_min_queue_size != min_queue_size) || (m_max_queue_size != max_queue_size) ||
        (m_min_queue_interval != min_queue_interval) || (m_max_queue_interval != max_queue_interval) ||
        (m_next_time_change <= Device.dwTimeGlobal))
    {
        m_min_queue_size = min_queue_size;
        m_max_queue_size = max_queue_size;
        m_min_queue_interval = min_queue_interval;
        m_max_queue_interval = max_queue_interval;

        if (m_max_queue_size == m_min_queue_size)
            m_queue_size = _max(1, m_min_queue_size);
        else
            m_queue_size = _max(1, ::Random.randI(m_min_queue_size, m_max_queue_size));

        if (m_max_queue_interval == m_min_queue_interval)
            m_queue_interval = m_min_queue_interval;
        else
            m_queue_interval = ::Random.randI(m_min_queue_interval, m_max_queue_interval);

        m_next_time_change = Device.dwTimeGlobal + m_queue_interval;

        weapon->SetQueueSize(m_queue_size);
        this->action(uid(weapon->ID(), eWorldOperatorQueueWait1))
            .set_inertia_time(m_queue_interval ? m_queue_interval : 300);
        this->action(uid(weapon->ID(), eWorldOperatorQueueWait2))
            .set_inertia_time(m_queue_interval ? m_queue_interval : 300);
    }
}

#ifdef LOG_ACTION
LPCSTR CObjectHandlerPlanner::action2string(const _action_id_type& id)
{
    pstr S = m_temp_string;
    if (action_object_id(id) != 0xffff)
        if (Level().Objects.net_Find(action_object_id(id)))
            xr_strcpy(m_temp_string, Level().Objects.net_Find(action_object_id(id))->cName().c_str());
        else
            xr_strcpy(m_temp_string, "no_items");
    else
        xr_strcpy(m_temp_string, "no_items");
    xr_strcat(m_temp_string, ":");
    switch (action_state_id(id))
    {
    case ObjectHandlerSpace::eWorldOperatorShow:
    {
        xr_strcat(m_temp_string, "Show");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorDoShow:
    {
        xr_strcat(m_temp_string, "DoShow");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorHide:
    {
        xr_strcat(m_temp_string, "Hide");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorDrop:
    {
        xr_strcat(m_temp_string, "Drop");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorStrapping:
    {
        xr_strcat(m_temp_string, "Strapping");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorStrapping2Idle:
    {
        xr_strcat(m_temp_string, "Strapping to idle");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorUnstrapping:
    {
        xr_strcat(m_temp_string, "Unstrapping");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorUnstrapping2Idle:
    {
        xr_strcat(m_temp_string, "Unstrapping to idle");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorStrapped:
    {
        xr_strcat(m_temp_string, "StrappedIdle");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorIdle:
    {
        xr_strcat(m_temp_string, "Idle");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorAim1:
    {
        xr_strcat(m_temp_string, "Aim1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorAim2:
    {
        xr_strcat(m_temp_string, "Aim2");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorReload1:
    {
        xr_strcat(m_temp_string, "Reload1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorReload2:
    {
        xr_strcat(m_temp_string, "Reload2");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorForceReload1:
    {
        xr_strcat(m_temp_string, "Force Reload1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorForceReload2:
    {
        xr_strcat(m_temp_string, "Force Reload2");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorFire1:
    {
        xr_strcat(m_temp_string, "Fire1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorFire2:
    {
        xr_strcat(m_temp_string, "Fire2");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorFireNoReload:
    {
        xr_strcat(m_temp_string, "Fire (no reload)");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorAimingReady1:
    {
        xr_strcat(m_temp_string, "AimingReady1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorAimingReady2:
    {
        xr_strcat(m_temp_string, "AimingReady2");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorSwitch1:
    {
        xr_strcat(m_temp_string, "Switch1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorSwitch2:
    {
        xr_strcat(m_temp_string, "Switch2");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorQueueWait1:
    {
        xr_strcat(m_temp_string, "QueueWait1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorQueueWait2:
    {
        xr_strcat(m_temp_string, "QueueWait1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorThrowStart:
    {
        xr_strcat(m_temp_string, "ThrowStart");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorThrowIdle:
    {
        xr_strcat(m_temp_string, "ThrowIdle");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorThrow:
    {
        xr_strcat(m_temp_string, "Throwing");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorThreaten:
    {
        xr_strcat(m_temp_string, "Threaten");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorPrepare:
    {
        xr_strcat(m_temp_string, "Preparing");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorUse:
    {
        xr_strcat(m_temp_string, "Using");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorGetAmmo1:
    {
        xr_strcat(m_temp_string, "GetAmmo1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorGetAmmo2:
    {
        xr_strcat(m_temp_string, "GetAmmo2");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorAimForceFull1:
    {
        xr_strcat(m_temp_string, "AimForceFull1");
        break;
    }
    case ObjectHandlerSpace::eWorldOperatorAimForceFull2:
    {
        xr_strcat(m_temp_string, "AimForceFull2");
        break;
    }
    default: NODEFAULT;
    }
    return (S);
}

LPCSTR CObjectHandlerPlanner::property2string(const _condition_type& id)
{
    if (action_object_id(id) != 0xffff)
        if (Level().Objects.net_Find(action_object_id(id)))
            xr_strcpy(m_temp_string, Level().Objects.net_Find(action_object_id(id))->cName().c_str());
        else
            xr_strcpy(m_temp_string, "no_items");
    else
        xr_strcpy(m_temp_string, "no_items");
    xr_strcat(m_temp_string, ":");
    switch (action_state_id(id))
    {
    case ObjectHandlerSpace::eWorldPropertyHidden:
    {
        xr_strcat(m_temp_string, "Hidden");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyShown:
    {
        xr_strcat(m_temp_string, "Shown");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyStrapped:
    {
        xr_strcat(m_temp_string, "Strapped");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyStrapped2Idle:
    {
        xr_strcat(m_temp_string, "Strapped to idle");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertySwitch1:
    {
        xr_strcat(m_temp_string, "Switch1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertySwitch2:
    {
        xr_strcat(m_temp_string, "Switch2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAimed1:
    {
        xr_strcat(m_temp_string, "Aimed1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAimed2:
    {
        xr_strcat(m_temp_string, "Aimed2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAimForceFull1:
    {
        xr_strcat(m_temp_string, "AimedForceFull1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAimForceFull2:
    {
        xr_strcat(m_temp_string, "AimedForceFull2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAiming1:
    {
        xr_strcat(m_temp_string, "Aiming1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAiming2:
    {
        xr_strcat(m_temp_string, "Aiming2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyEmpty1:
    {
        xr_strcat(m_temp_string, "Empty1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyEmpty2:
    {
        xr_strcat(m_temp_string, "Empty2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyFull1:
    {
        xr_strcat(m_temp_string, "Full1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyFull2:
    {
        xr_strcat(m_temp_string, "Full2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyReady1:
    {
        xr_strcat(m_temp_string, "Ready1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyReady2:
    {
        xr_strcat(m_temp_string, "Ready2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyFiring1:
    {
        xr_strcat(m_temp_string, "Firing1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyFiringNoReload1:
    {
        xr_strcat(m_temp_string, "FiringNoReload1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyFiring2:
    {
        xr_strcat(m_temp_string, "Firing2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAimingReady1:
    {
        xr_strcat(m_temp_string, "AimingReady1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAimingReady2:
    {
        xr_strcat(m_temp_string, "AimingReady2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAmmo1:
    {
        xr_strcat(m_temp_string, "Ammo1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyAmmo2:
    {
        xr_strcat(m_temp_string, "Ammo2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyIdle:
    {
        xr_strcat(m_temp_string, "Idle");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyIdleStrap:
    {
        xr_strcat(m_temp_string, "IdleStrap");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyDropped:
    {
        xr_strcat(m_temp_string, "Dropped");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyQueueWait1:
    {
        xr_strcat(m_temp_string, "QueueWait1");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyQueueWait2:
    {
        xr_strcat(m_temp_string, "QueueWait2");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyThrowStarted:
    {
        xr_strcat(m_temp_string, "ThrowStarted");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyThrowIdle:
    {
        xr_strcat(m_temp_string, "ThrowIdle");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyThrow:
    {
        xr_strcat(m_temp_string, "Throwing");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyThreaten:
    {
        xr_strcat(m_temp_string, "Threaten");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyPrepared:
    {
        xr_strcat(m_temp_string, "Prepared");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyUsed:
    {
        xr_strcat(m_temp_string, "Used");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyUseEnough:
    {
        xr_strcat(m_temp_string, "UseEnough");
        break;
    }
    case ObjectHandlerSpace::eWorldPropertyItemID:
    {
        m_temp_string[xr_strlen(m_temp_string) - 1] = 0;
        break;
    }
    default: NODEFAULT;
    }
    return (m_temp_string);
}
#endif

void CObjectHandlerPlanner::remove_evaluators(IGameObject* object)
{
#pragma todo("Dima to Dima : safe, but not optimal!")
    for (;;)
    {
        EVALUATORS::iterator I = m_evaluators.lower_bound(uid(object->ID(), 0));
        if (!object_action((*I).first, object))
            break;
        remove_evaluator((*I).first);
    }
}

void CObjectHandlerPlanner::remove_operators(IGameObject* object)
{
#pragma todo("Dima to Dima : safe, but not optimal!")
    for (;;)
    {
        OPERATOR_VECTOR::iterator I = std::lower_bound(m_operators.begin(), m_operators.end(), uid(object->ID(), 0));
        if (!object_action((*I).m_operator_id, object))
            break;
        remove_operator((*I).m_operator_id);
    }
}

void CObjectHandlerPlanner::init_storage()
{
    m_storage.set_property(eWorldPropertyAimed1, false);
    m_storage.set_property(eWorldPropertyAimed2, false);
    m_storage.set_property(eWorldPropertyUseEnough, false);
    m_storage.set_property(eWorldPropertyStrapped, false);
    m_storage.set_property(eWorldPropertyStrapped2Idle, false);
}

void CObjectHandlerPlanner::setup(CAI_Stalker* object)
{
    inherited::setup(object);
    CActionBase<CAI_Stalker>* action;

    m_min_queue_size = 0;
    m_max_queue_size = 0;
    m_min_queue_interval = 0;
    m_max_queue_interval = 0;
    m_next_time_change = 0;

    clear();

    init_storage();

    add_evaluator(u32(eWorldPropertyNoItems), xr_new<CObjectPropertyEvaluatorNoItems>(m_object));
    add_evaluator(u32(eWorldPropertyNoItemsIdle), xr_new<CObjectPropertyEvaluatorConst>(false));
    action = xr_new<CSObjectActionBase>(m_object, m_object, &m_storage, "no items idle");
    add_condition(action, 0xffff, eWorldPropertyItemID, true);
    add_effect(action, 0xffff, eWorldPropertyIdle, true);
    add_operator(u32(eWorldOperatorNoItemsIdle), action);

    set_goal(MonsterSpace::eObjectActionIdle, 0, 0, 0, 0, 0);

#ifdef LOG_ACTION
    set_use_log(!!psAI_Flags.test(aiGOAPObject));
#endif
}

void CObjectHandlerPlanner::add_item(CInventoryItem* inventory_item)
{
    CWeapon* weapon = smart_cast<CWeapon*>(inventory_item);
    if (weapon)
    {
        add_evaluators(weapon);
        add_operators(weapon);
        return;
    }

    CMissile* missile = smart_cast<CMissile*>(inventory_item);
    if (missile)
    {
        add_evaluators(missile);
        add_operators(missile);
        return;
    }
}

void CObjectHandlerPlanner::remove_item(CInventoryItem* inventory_item)
{
    VERIFY(target_state().conditions().size() == 1);
    if (action_object_id(target_state().conditions().back().condition()) == inventory_item->object().ID())
    {
        init_storage();
        set_goal(MonsterSpace::eObjectActionIdle, 0, 0, 0, 0, 0);
    }

    remove_evaluators(&inventory_item->object());
    remove_operators(&inventory_item->object());
}

#ifdef XR_PERF_METRICS
namespace
{
using PlannerClock = std::chrono::steady_clock;
struct PlannerTotals
{
    u32 calls{}, searches{}, nodes{}, batches{}, remote{}, operators{}, errors{};
    double solveUs{}, actualUs{}, expandUs{}, waitUs{};
    u32 current{};
};
thread_local PlannerTotals plannerTotals;

// During expansion both lanes only read the current node and operator definitions.
// Join before any evaluator, weight calculation or change to the search frontier.
struct WeaponExpansion
{
    using State = GraphEngineSpace::CWorldState;
    struct Result
    {
        State state;
        bool applied{};
    };
    bool shadow;
    bool parallel;
    xr_vector<Result> results;
    size_t cursor{};
    bool available() const { return cursor < results.size(); }
    const Result& next() { return results[cursor++]; }
    void compare(const Result& result, bool applied, const State& original)
    {
        if (result.applied != applied || (applied && !(result.state == original)))
        {
            ++plannerTotals.errors;
            Msg("! [weapon_plan] mismatch frame=%u slot=%u", Device.dwFrame, u32(cursor - 1));
        }
    }

    template <class Check>
    bool check_actual(Check check)
    {
        ZoneScopedN("ObjectHandler/actual");
        const auto start = PlannerClock::now();
        const bool current = check();
        plannerTotals.actualUs += std::chrono::duration<double, std::micro>(PlannerClock::now() - start).count();
        plannerTotals.current += current;
        return current;
    }

    template <class Iterator>
    void prepare(const State& node, Iterator first, Iterator last)
    {
        ZoneScopedN("ProcessParallelSequence/weapon_expand");
        ++plannerTotals.nodes;
        const size_t count = last - first;
        cursor = results.size();
        if (!parallel || !TaskScheduler || count < 16)
            return;
        const auto start = PlannerClock::now();
        results.resize(count);
        cursor = 0;
        auto expand = [&](size_t begin, size_t end)
        {
            for (size_t j = begin; j < end; ++j)
            {
                auto& out = results[j];
                const GraphEngineSpace::CWorldOperator& op = *first[j].m_operator;
                out.applied = op.applicable_reverse(op.effects(), op.conditions(), node) &&
                    op.apply_reverse(node, op.effects(), out.state, op.conditions());
            }
        };
        size_t executor = 0;
        Task& task = TaskScheduler->AddTask([&]
        {
            ZoneScopedN("ProcessParallelSequence/weapon_worker");
            executor = TaskManager::GetCurrentWorkerID();
            expand(count / 2, count);
        });
        expand(0, count / 2);
        const auto wait = PlannerClock::now();
        TaskScheduler->Wait(task);
        const auto done = PlannerClock::now();
        ++plannerTotals.batches;
        plannerTotals.operators += u32(count);
        plannerTotals.remote += executor != TaskManager::GetCurrentWorkerID();
        plannerTotals.expandUs += std::chrono::duration<double, std::micro>(done - start).count();
        plannerTotals.waitUs += std::chrono::duration<double, std::micro>(done - wait).count();
    }
};
}
#endif

void CObjectHandlerPlanner::update()
{
    ZoneScopedN("CObjectHandlerPlanner::update");
#ifdef LOG_ACTION
    if ((psAI_Flags.test(aiGOAPObject) && !m_use_log) || (!psAI_Flags.test(aiGOAPObject) && m_use_log))
        set_use_log(!!psAI_Flags.test(aiGOAPObject));
#endif
#ifdef XR_PERF_METRICS
    static const bool shadow = strstr(Core.Params, "-weapon_shadow") != nullptr;
    static const bool parallel = shadow || strstr(Core.Params, "-weapon_batch") != nullptr;
    static const bool measure = parallel || strstr(Core.Params, "-weapon_profile") != nullptr;
    if (measure && xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler)
    {
        update_using([this]
        {
            const auto start = PlannerClock::now();
            WeaponExpansion expansion{ shadow, parallel, {} };
            solve_with(&expansion);
            auto& t = plannerTotals;
            t.solveUs += std::chrono::duration<double, std::micro>(PlannerClock::now() - start).count();
            t.searches += m_solution_changed;
            if (++t.calls == 32768)
            {
                Msg("* [weapon_plan] calls=%u searches=%u nodes=%u batches=%u remote=%u operators=%u errors=%u solve_us=%.1f expand_us=%.1f wait_us=%.1f actual_us=%.1f current=%u",
                    t.calls, t.searches, t.nodes, t.batches, t.remote, t.operators, t.errors, t.solveUs, t.expandUs, t.waitUs, t.actualUs, t.current);
                t = {};
            }
        });
        return;
    }
#endif
    inherited::update();
}
