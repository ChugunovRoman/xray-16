////////////////////////////////////////////////////////////////////////////
//	Module 		: action_planner_script.cpp
//	Created 	: 28.01.2004
//  Modified 	: 10.03.2004
//	Author		: Dmitriy Iassenev
//	Description : Action planner script export
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"

#include "script_action_planner_wrapper.h"
#include "script_game_object.h"
#include "action_base.h"

#include "ai_space.h"
#include "xrAICore/Navigation/level_graph.h"
#include "ai/zone_tactics/pair_goap.h"

void set_goal_world_state(CScriptActionPlanner* action_planner, CScriptActionPlanner::CState* world_state)
{
    action_planner->set_target_state(*world_state);
}

bool get_actual(const CScriptActionPlanner* action_planner)
{
    return (action_planner->actual());
}

// The legacy accessors require an existing ID. Probes must never return a neighboring operator
// or invoke a missing evaluator while two scripts are negotiating a planner slot.
static bool has_action(const CScriptActionPlanner* planner, CScriptActionPlanner::_edge_type id)
{
    const auto& actions = planner->operators();
    const auto it = std::lower_bound(actions.begin(), actions.end(), id);
    return it != actions.end() && it->m_operator_id == id;
}

static bool has_evaluator(const CScriptActionPlanner* planner, CScriptActionPlanner::_condition_type id)
{
    const auto& evaluators = planner->evaluators();
    return evaluators.find(id) != evaluators.end();
}

// The caller must be outside planner callbacks (e.g. at the frame boundary on addon unload).
// Erasing the running operator directly leaves its ID live until the next solve. The transition
// would then finalize a different operator, or skip the solve altogether while the brain is throttled.
static void remove_script_action(CScriptActionPlanner* planner, CScriptActionPlanner::_edge_type id)
{
    if (planner->m_solving || !has_action(planner, id))
        return;

    if (planner->initialized() && planner->current_action_id() == id)
    {
        // A Lua finalizer may itself request removal. Do not recurse into the action being finalized.
        struct Finalizing
        {
            CScriptActionPlanner* planner;
            Finalizing* previous;
            Finalizing*& top;
            Finalizing(CScriptActionPlanner* value, Finalizing*& head) : planner(value), previous(head), top(head)
            {
                top = this;
            }
            ~Finalizing() { top = previous; }
        };
        static thread_local Finalizing* head = nullptr;
        for (auto* entry = head; entry; entry = entry->previous)
            if (entry->planner == planner)
                return;
        Finalizing guard(planner, head);
        planner->CScriptActionPlanner::finalize();
    }
    planner->remove_operator(id);
}

static u32 install_combat_pair(CScriptActionPlanner* planner, u32 id, CScriptActionBase* prototype,
    const luabind::object& slot, const luabind::functor<bool>& callback)
{
    if (!planner || planner->m_solving || !planner->m_object || !planner->m_object->IsStalker() ||
        !prototype || !callback || luabind::type(slot) != LUA_TTABLE ||
        has_action(planner, id) || has_evaluator(planner, id))
        return 0;
    bool gated = false;
    for (const auto& c : prototype->conditions().conditions())
    {
        if (c.condition() == id && c.value())
            gated = true;
        else if (!has_evaluator(planner, c.condition()))
            return 0;
    }
    if (!gated || prototype->effects().conditions().empty())
        return 0;
    for (const auto& c : prototype->effects().conditions())
        if (!has_evaluator(planner, c.condition()))
            return 0;
    static std::atomic<u32> serial{0};
    u32 token = ++serial;
    if (!token)
        token = ++serial;
    auto owner = std::make_shared<zone_tactics::Binding>(slot, callback, token);
    planner->add_evaluator(id, xr_new<zone_tactics::PairEvaluator>(owner));
    planner->add_operator(id, xr_new<zone_tactics::PairAction>(owner, *prototype));
    return token;
}

static zone_tactics::PairAction* pair_action(CScriptActionPlanner* planner, u32 id, u32 token)
{
    if (!planner || !token || !has_action(planner, id))
        return nullptr;
    auto* a = dynamic_cast<zone_tactics::PairAction*>(&planner->action(id));
    return a && a->binding->serial == token ? a : nullptr;
}

static bool pair_evaluator(CScriptActionPlanner* planner, u32 id, u32 token)
{
    if (!planner || !token || !has_evaluator(planner, id))
        return false;
    auto* e = dynamic_cast<zone_tactics::PairEvaluator*>(&planner->evaluator(id));
    return e && e->binding->serial == token;
}

static bool owns_combat_pair(CScriptActionPlanner* planner, u32 id, u32 token)
{
    return pair_action(planner, id, token) && pair_evaluator(planner, id, token);
}

static bool remove_combat_pair(CScriptActionPlanner* planner, u32 id, u32 token)
{
    if (!planner || planner->m_solving)
        return false;
    const bool action = pair_action(planner, id, token) != nullptr;
    if (action)
        remove_script_action(planner, id);
    if (pair_action(planner, id, token))
        return false;
    if (!pair_evaluator(planner, id, token))
        return action;
    planner->remove_evaluator(id);
    return true;
}

static int advance_combat_pair(CScriptActionPlanner* planner, u32 id, u32 token, u32 order, u32 vertex, bool smart, u32 timeout)
{
    auto* a = pair_action(planner, id, token);
    if (!a || !planner->initialized() || planner->current_action_id() != id)
    {
        if (npc_combat_stats::enabled())
            Msg("* [zt_route] vertex=%u reason=%s", vertex, !a ? "binding" : !planner->initialized() ? "planner" : "inactive");
        return -1;
    }
    return a->advance(order, vertex, smart, timeout);
}

CScriptActionPlanner* cast_planner(CScriptActionBase* action)
{
    return (smart_cast<CScriptActionPlanner*>(action));
}

void CScriptActionPlannerExport::script_register(lua_State* luaState)
{
    using namespace luabind;
    using namespace luabind::policy;

    module(luaState)
    [
        class_<CScriptActionPlanner, no_bases, default_holder, CScriptActionPlannerWrapper>("action_planner")
            .def_readonly("object", &CScriptActionPlanner::m_object)
            .def_readonly("storage", &CScriptActionPlanner::m_storage)
            .def(constructor<>())
            .def("actual", &get_actual)
            .def("install_combat_pair", &install_combat_pair)
            .def("owns_combat_pair", &owns_combat_pair)
            .def("remove_combat_pair", &remove_combat_pair)
            .def("advance_combat_pair", &advance_combat_pair)
            .def("has_action", &has_action)
            .def("has_evaluator", &has_evaluator)
            .def("setup", &CScriptActionPlanner::setup, &CScriptActionPlannerWrapper::setup_static)
            .def("update", &CScriptActionPlanner::update, &CScriptActionPlannerWrapper::update_static)
            .def("add_action", &CScriptActionPlanner::add_operator, adopt<3>())
            .def("remove_action", &remove_script_action)
            .def("action", &CScriptActionPlanner::action)
            .def("add_evaluator", &CScriptActionPlanner::add_evaluator, adopt<3>())
            .def("remove_evaluator",
                (void (CScriptActionPlanner::*)(const CScriptActionPlanner::_condition_type&))(
                    &CScriptActionPlanner::remove_evaluator))
            .def("evaluator", &CScriptActionPlanner::evaluator)
            .def("current_action_id", &CScriptActionPlanner::current_action_id)
            .def("current_action", &CScriptActionPlanner::current_action)
            .def("initialized", &CScriptActionPlanner::initialized)
            .def("set_goal_world_state", &set_goal_world_state)
            .def("clear", &CScriptActionPlanner::clear)
#ifdef LOG_ACTION
            .def("show", &CScriptActionPlanner::show)
            .def("show_current_world_state", &CScriptActionPlanner::show_current_world_state)
            .def("show_target_world_state", &CScriptActionPlanner::show_target_world_state)
#endif // LOG_ACTION

            ,

        def("cast_planner", &cast_planner)
    ];
}
