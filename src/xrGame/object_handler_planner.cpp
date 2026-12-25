////////////////////////////////////////////////////////////////////////////
//	Module 		: object_handler_planner.cpp
//	Created 	: 11.03.2004
//  Modified 	: 01.12.2004
//	Author		: Dmitriy Iassenev
//	Description : Object handler action planner
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "WorldCommandBuffer.h"
#include <tracy/Tracy.hpp>
#include "object_handler_planner.h"
#include "object_property_evaluators.h"
#include "object_actions.h"
#include "ai_monster_space.h"
#include "object_handler_space.h"
#include "ai/stalker/ai_stalker.h"
#include "Inventory.h"
#include "xrEngine/xr_level_controller.h"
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

    if (goal != eWorldPropertyFiring1 && goal != eWorldPropertyFiring2 && goal != eWorldPropertyFiringNoReload1)
    {
        CInventoryItem* active_item = object().inventory().ActiveItem();
        CWeapon* active_weapon = active_item ? smart_cast<CWeapon*>(active_item) : nullptr;
        if (active_weapon &&
            (active_weapon->IsWorking() || active_weapon->GetState() == CWeapon::eFire ||
                active_weapon->GetState() == CWeapon::eFire2))
        {
            object().inventory().Action(kWPN_FIRE, CMD_STOP);
        }
    }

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

// All reads of the object graph are inside the joined world-compute phase.
// Only the result and read set survive the barrier. No worker runs an action.
namespace
{
using NativeSolver = CObjectHandlerPlanner::inherited::inherited;
using NativeEval = CPropertyEvaluator<CAI_Stalker>;
using NativeAction = CActionBase<CAI_Stalker>;
using SolveState = NativeSolver::CState;

bool workerEvaluator(const NativeEval& eval)
{
    // Do not call scripts or GetSuitableAmmoTotal (writes the inventory cache).
    const auto& t = typeid(eval);
    return t == typeid(CObjectPropertyEvaluatorConst) || t == typeid(CObjectPropertyEvaluatorNoItems) ||
        t == typeid(CObjectPropertyEvaluatorWeaponHidden) || t == typeid(CObjectPropertyEvaluatorMember) ||
        t == typeid(CObjectPropertyEvaluatorEmpty) || t == typeid(CObjectPropertyEvaluatorFull) ||
        t == typeid(CObjectPropertyEvaluatorReady) || t == typeid(CObjectPropertyEvaluatorQueue) ||
        t == typeid(CObjectPropertyEvaluatorMissile) || t == typeid(CObjectPropertyEvaluatorMissileStarted) ||
        t == typeid(CObjectPropertyEvaluatorMissileHidden);
}

bool nativeAction(const NativeAction& op)
{
    const auto& t = typeid(op);
    return t == typeid(CSObjectActionBase) || t == typeid(CObjectActionAim) ||
        t == typeid(CObjectActionDrop) || t == typeid(CObjectActionFire) ||
        t == typeid(CObjectActionFireNoReload) || t == typeid(CObjectActionHide) ||
        t == typeid(CObjectActionIdleMissile) || t == typeid(CObjectActionQueueWait) ||
        t == typeid(CObjectActionReload) || t == typeid(CObjectActionShow) ||
        t == typeid(CObjectActionStrapping) || t == typeid(CObjectActionStrappingToIdle) ||
        t == typeid(CObjectActionSwitch) || t == typeid(CObjectActionThrowMissile) ||
        t == typeid(CObjectActionUnstrapping) || t == typeid(CObjectActionUnstrappingToIdle);
}

}

// A value version, not a frame number. Equal inputs after an ABA change
// are valid for these pure predicates. Never dereference a saved item.
struct HandlerInputVersion
{
    const std::type_info* type{};
    const void* item{};
    const void* active{};
    u32 a{}, b{}, c{}, d{};

    bool operator==(const HandlerInputVersion& rhs) const
    {
        return type && type == rhs.type && item == rhs.item && active == rhs.active &&
            a == rhs.a && b == rhs.b && c == rhs.c && d == rhs.d;
    }

    static HandlerInputVersion capture(NativeEval& eval)
    {
        const auto& t = typeid(eval);
        if (t == typeid(CObjectPropertyEvaluatorConst))
            return {&t, nullptr, nullptr, u32(static_cast<CObjectPropertyEvaluatorConst&>(eval).m_value)};
        if (t == typeid(CObjectPropertyEvaluatorMember))
        {
            auto& e = static_cast<CObjectPropertyEvaluatorMember&>(eval);
            return {&t, e.m_storage, nullptr, u32(e.m_condition_id), u32(e.m_value),
                u32(e.m_equality), u32(e.m_storage->property(e.m_condition_id))};
        }
        if (t == typeid(CObjectPropertyEvaluatorNoItems))
        {
            auto* active = static_cast<CObjectPropertyEvaluatorNoItems&>(eval).m_object->inventory().ActiveItem();
            auto* hud = active ? active->cast_hud_item() : nullptr;
            return {&t, hud, active, hud ? u32(hud->GetState()) : 0u};
        }
        if (t == typeid(CObjectPropertyEvaluatorWeaponHidden))
        {
            auto* w = static_cast<CObjectPropertyEvaluatorWeaponHidden&>(eval).m_item;
            if (!w->m_pInventory)
                return {};
            return {&t, w, w->m_pInventory->ActiveItem(), u32(w->GetState())};
        }
        if (t == typeid(CObjectPropertyEvaluatorEmpty))
        {
            auto& e = static_cast<CObjectPropertyEvaluatorEmpty&>(eval);
            return {&t, e.m_item, nullptr, e.m_ammo_type, u32(e.m_item->GetAmmoElapsed())};
        }
        if (t == typeid(CObjectPropertyEvaluatorFull))
        {
            auto& e = static_cast<CObjectPropertyEvaluatorFull&>(eval);
            return {&t, e.m_item, nullptr, e.m_ammo_type, u32(e.m_item->GetAmmoElapsed()),
                u32(e.m_item->GetAmmoMagSize())};
        }
        if (t == typeid(CObjectPropertyEvaluatorReady))
        {
            auto& e = static_cast<CObjectPropertyEvaluatorReady&>(eval);
            return {&t, e.m_item, nullptr, e.m_ammo_type, u32(e.m_item->GetAmmoElapsed()),
                u32(e.m_item->GetState()), u32(e.m_item->IsMisfire())};
        }
        if (t == typeid(CObjectPropertyEvaluatorQueue))
        {
            auto* w = static_cast<CObjectPropertyEvaluatorQueue&>(eval).m_magazined;
            return {&t, w, nullptr, u32(w && w->StopedAfterQueueFired())};
        }
        if (t == typeid(CObjectPropertyEvaluatorMissile))
        {
            auto& e = static_cast<CObjectPropertyEvaluatorMissile&>(eval);
            return {&t, e.m_item, nullptr, e.m_state, u32(e.m_equality), u32(e.m_item->GetState())};
        }
        if (t == typeid(CObjectPropertyEvaluatorMissileStarted))
        {
            auto* m = static_cast<CObjectPropertyEvaluatorMissileStarted&>(eval).m_item;
            return {&t, m, nullptr, u32(m->GetState())};
        }
        if (t == typeid(CObjectPropertyEvaluatorMissileHidden))
        {
            auto& e = static_cast<CObjectPropertyEvaluatorMissileHidden&>(eval);
            return {&t, e.m_item, e.object().inventory().ActiveItem(), u32(e.m_item->GetState())};
        }
        return {};
    }
};

namespace
{
bool versionsEnabled()
{
    static const bool enabled = strstr(Core.Params, "-job_versions") != nullptr;
    return enabled;
}

struct SolveRead
{
    u32 id;
    NativeEval* eval;
    bool value;
    HandlerInputVersion version;
};

struct SolveResult
{
    xr_vector<SolveRead> reads;
    SolveState target, inputs, output;
    xr_vector<u32> path;
    bool remote{}, wasActual{}, search{}, failed{}, unsupported{};
    u32 nodes{};
    std::unique_ptr<StalkerSolveGraph> graph;

    bool read(u32 id, NativeEval* eval)
    {
        if (!workerEvaluator(*eval))
        {
            unsupported = true;
            return false;
        }
        const bool value = eval->evaluate();
        reads.push_back({id, eval, value, versionsEnabled() ?
            HandlerInputVersion::capture(*eval) : HandlerInputVersion{}});
        return value;
    }
};

struct SolveEvaluator final : NativeEval
{
    SolveResult& result;
    u32 id;
    NativeEval* source;
    SolveEvaluator(SolveResult& out, u32 key, NativeEval* eval) : result(out), id(key), source(eval) {}
    _value_type evaluate() override { return result.read(id, source); }
};

struct SolveFrame
{
    world_commands::WorldCommandBuffer<u16> buffer;
    std::unique_ptr<SolveResult[]> rows;
    u32 frame{}, frames{};
    std::atomic<u32> skipped{}, stale{};
    size_t owner{};
    bool verify{};
    std::atomic<u32> remote{}, reused{}, searched{}, changed{}, unsupported{}, missing{}, errors{};
};
std::unique_ptr<SolveFrame> solveFrame;

bool solveEnabled()
{
    static const bool enabled = strstr(Core.Params, "-job_solve") != nullptr;
    return enabled;
}
}

// Min-weight calculation writes to the operator. Copy the declarative graph
// only on a cache miss, so worker search has its own weights and scratch data.
struct StalkerSolveGraph final : NativeSolver
{
    bool run(const CObjectHandlerPlanner& planner, SolveResult& result)
    {
        setup();
        for (const auto& pair : planner.evaluators())
            add_evaluator(pair.first, xr_new<SolveEvaluator>(result, pair.first, pair.second));
        for (const auto& entry : planner.operators())
        {
            const auto& source = *entry.m_operator;
            if (!nativeAction(source))
                return false;
            auto* action = xr_new<NativeAction>(nullptr);
            for (const auto& c : source.conditions().conditions())
                action->add_condition(c);
            for (const auto& c : source.effects().conditions())
                action->add_effect(c);
            action->set_weight(source.m_weight);
            add_operator(entry.m_operator_id, action);
        }
        m_target_state = result.target;
        m_actuality = false;
        solve_native<void>(nullptr);
        if (result.unsupported || m_failed)
            return false;
        result.output = m_current_state;
        result.path = m_solution;
        result.failed = m_failed;
        return true;
    }

    bool matches(const CObjectHandlerPlanner& planner) const
    {
        if (m_operators.size() != planner.operators().size())
            return false;
        for (size_t i = 0; i < m_operators.size(); ++i)
        {
            const auto& a = m_operators[i];
            const auto& b = planner.operators()[i];
            if (a.m_operator_id != b.m_operator_id || !nativeAction(*b.m_operator) ||
                !(a.m_operator->conditions() == b.m_operator->conditions()) ||
                !(a.m_operator->effects() == b.m_operator->effects()) ||
                a.m_operator->m_weight != _max(b.m_operator->m_weight, a.m_operator->min_weight()))
                return false;
        }
        return true;
    }
};

void world_commands::StalkerUpdateJob::beginSolve()
{
    if (!solveEnabled())
        return;
    if (!solveFrame)
    {
        solveFrame = std::make_unique<SolveFrame>();
        solveFrame->rows = std::make_unique<SolveResult[]>(65536);
        solveFrame->verify = strstr(Core.Params, "-job_solve_verify") != nullptr;
    }
    auto& f = *solveFrame;
    f.owner = TaskManager::GetCurrentWorkerID();
    f.frame = Device.dwFrame;
    f.buffer.begin();
    if (++f.frames == 33)
    {
        Msg("* [job_solve] reused=%u searched=%u changed=%u unsupported=%u missing=%u errors=%u remote=%u",
            f.reused.exchange(0), f.searched.exchange(0), f.changed.exchange(0),
            f.unsupported.exchange(0), f.missing.exchange(0), f.errors.exchange(0), f.remote.exchange(0));
        if (versionsEnabled())
            Msg("* [job_versions] accepted=%u stale=%u", f.skipped.exchange(0), f.stale.exchange(0));
        f.frames = 1;
    }
}

void world_commands::StalkerUpdateJob::solveHandler(u16 id, const CObjectHandlerPlanner& planner)
{
    if (!solveEnabled() || !solveFrame || !solveFrame->buffer.reserve(id))
        return;
    ZoneScopedN("StalkerUpdateJob/Solve");
    auto& f = *solveFrame;
    auto& r = f.rows[id];
    r.remote = TaskManager::GetCurrentWorkerID() != f.owner;
    r.graph.reset();
    r.reads.clear();
    r.unsupported = false;
    r.wasActual = planner.solution_actual_flag();
    // A dirty goal or operator graph needs the live planner's initialization.
    // Only replan a previously valid goal invalidated by a condition.
    if (!r.wasActual)
    {
        ++f.unsupported;
        return;
    }
    r.search = false;
    r.inputs = planner.current_state();
    r.target = planner.target_state();
    {
        for (const auto& c : r.inputs.conditions())
        {
            const auto it = planner.evaluators().find(c.condition());
            if (it == planner.evaluators().end() || r.read(c.condition(), it->second) != c.value() || r.unsupported)
            {
                r.search = true;
                break;
            }
        }
    }
    if (r.search && !r.unsupported)
    {
        ZoneScopedN("StalkerUpdateJob/Search");
        r.nodes = g_ai_nested_planner_graph_search_max_nodes;
        r.graph = std::make_unique<StalkerSolveGraph>();
        if (!r.graph->run(planner, r))
            r.unsupported = true;
    }
    if (r.unsupported)
    {
        ++f.unsupported;
        return;
    }
    f.buffer.publish(id, &planner, id);
}

namespace
{
SolveResult* takeSolve(CObjectHandlerPlanner& planner)
{
    if (!solveEnabled() || !solveFrame || solveFrame->frame != Device.dwFrame)
        return nullptr;
    auto& f = *solveFrame;
    u16 id;
    if (!f.buffer.take(planner.object().ID(), &planner, id))
    {
        ++f.missing;
        return nullptr;
    }
    auto& r = f.rows[id];
    if (!r.wasActual || r.unsupported || !planner.solution_actual_flag() || !(r.target == planner.target_state()) ||
        !(r.inputs == planner.current_state()) || (r.search &&
            (r.nodes != g_ai_nested_planner_graph_search_max_nodes || !r.graph->matches(planner))))
    {
        ++f.changed;
        return nullptr;
    }
    for (const auto& read : r.reads)
    {
        const auto it = planner.evaluators().find(read.id);
        if (it == planner.evaluators().end() || it->second != read.eval)
        {
            ++f.changed;
            return nullptr;
        }
        if (versionsEnabled())
        {
            if (!(read.version == HandlerInputVersion::capture(*it->second)))
            {
                ++f.stale;
                ++f.changed;
                return nullptr;
            }
            if (f.verify && it->second->evaluate() != read.value)
            {
                ++f.errors;
                Msg("! [job_solve] mismatch condition=%u", read.id);
                return nullptr;
            }
        }
        else if (!workerEvaluator(*it->second) || it->second->evaluate() != read.value)
        {
            ++f.changed;
            return nullptr;
        }
    }
    if (versionsEnabled())
        f.skipped += u32(r.reads.size());
    if (r.remote)
        ++f.remote;
    if (r.search)
        ++f.searched;
    else
        ++f.reused;
    return &r;
}
}

void CObjectHandlerPlanner::update()
{
    const auto applySolve = [this](auto&& fallback)
    {
        auto* result = takeSolve(*this);
        if (!result)
        {
            fallback();
            return;
        }
        if (solveFrame->verify)
        {
            fallback();
            if (m_solution_changed != result->search || (result->search &&
                (m_failed != result->failed || m_solution != result->path || !(m_current_state == result->output))))
            {
                ++solveFrame->errors;
                Msg("! [job_solve] mismatch id=%u search=%u expected=%u failed=%u path=%u state=%u before=%u",
                    u32(object().ID()), u32(result->search), u32(m_solution_changed), u32(m_failed),
                    u32(m_solution == result->path), u32(m_current_state == result->output), u32(result->wasActual));
            }
            return;
        }
        ++g_ai_evaluator_solve_epoch;
        m_solution_changed = result->search;
        if (result->search)
        {
            m_actuality = true;
            m_failed = result->failed;
            m_current_state = result->output;
            m_solution = result->path;
        }
    };
    ZoneScopedN("CObjectHandlerPlanner::update");
    const auto selectTransition = [this]
    {
        return world_commands::StalkerUpdateJob::selectHandler(object().ID(), *this);
    };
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
        update_using([this, &applySolve]
        {
            const auto start = PlannerClock::now();
            WeaponExpansion expansion{ shadow, parallel, {} };
            applySolve([&] { solve_with(&expansion); });
            auto& t = plannerTotals;
            t.solveUs += std::chrono::duration<double, std::micro>(PlannerClock::now() - start).count();
            t.searches += m_solution_changed;
            if (++t.calls == 32768)
            {
                Msg("* [weapon_plan] calls=%u searches=%u nodes=%u batches=%u remote=%u operators=%u errors=%u solve_us=%.1f expand_us=%.1f wait_us=%.1f actual_us=%.1f current=%u",
                    t.calls, t.searches, t.nodes, t.batches, t.remote, t.operators, t.errors, t.solveUs, t.expandUs, t.waitUs, t.actualUs, t.current);
                t = {};
            }
        }, selectTransition);
        return;
    }
#endif
    update_using([&] { applySolve([this] { this->solve(); }); }, selectTransition);
}
