////////////////////////////////////////////////////////////////////////////
//	Module 		: action_planner_inline.h
//	Created 	: 28.01.2004
//  Modified 	: 10.03.2004
//	Author		: Dmitriy Iassenev
//	Description : Action planner inline functions
////////////////////////////////////////////////////////////////////////////

#pragma once
#ifdef LOG_ACTION
#include "ai_space.h"
#endif

#include <tracy/Tracy.hpp>

#include "xrAICore/Components/ai_planner_search_limits.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

#if XR_PERF_METRICS
// 24-critical-path.md, M8 (stalker_combat_planner.cpp): the timer of a stage of a tagged planner update
// (ai_planner::* role; stage: 0 solve, 1 transition, 2 execute) and of the current action of the combat planner
xray::perf::Metric ai_planner_stage_perf_metric(u8 role, u8 stage);
xray::perf::Metric stalker_combat_action_perf_metric(u32 action_id);
#endif

#define TEMPLATE_SPECIALIZATION                                                                                     \
    template <typename _object_type, bool _reverse_search, typename _world_operator, typename _condition_evaluator, \
        typename _world_operator_ptr, typename _condition_evaluator_ptr>

#define CPlanner                                                                                              \
    CActionPlanner<_object_type, _reverse_search, _world_operator, _condition_evaluator, _world_operator_ptr, \
        _condition_evaluator_ptr>

TEMPLATE_SPECIALIZATION
IC CPlanner::CActionPlanner() : m_initialized(false), m_loaded(false), m_solving(false)
{
#ifdef LOG_ACTION
    m_use_log = false;
#endif
}

TEMPLATE_SPECIALIZATION
IC CPlanner::~CActionPlanner() { m_object = 0; }
TEMPLATE_SPECIALIZATION
void CPlanner::setup(_object_type* object)
{
    inherited::setup();
    m_object = object;
    m_current_action_id = _action_id_type(-1);
    m_storage.clear();
    m_initialized = false;
    m_loaded = false;
}

TEMPLATE_SPECIALIZATION
IC _object_type& CPlanner::object() const
{
    VERIFY(m_object);
    return (*m_object);
}

TEMPLATE_SPECIALIZATION
void CPlanner::update()
{
    update_using([this] { this->solve(); });
}

TEMPLATE_SPECIALIZATION
template <class Solve, class Select>
void CPlanner::update_using(Solve&& solvePlan, Select selectTransition)
{
#if XR_PERF_METRICS
    // 24-critical-path.md, M8: CStalkerCombatPlanner / CStalkerDangerPlanner::update tag the planner update they call
    // (PERF_AI_PLANNER). The tag is taken here: the planners nested in this one see None and time nothing, so the
    // stages are not counted twice
    const u8 perf_role = xray::perf::TlAiPlanner();
    xray::perf::ScopedTag perf_role_taken(xray::perf::TlAiPlanner(), xray::perf::ai_planner::None);
#endif
    m_solving = true;
    {
        ZoneScopedN("planner_update/solve");
#if XR_PERF_METRICS
        xray::perf::ScopedTime perf_solve(
            perf_role ? ai_planner_stage_perf_metric(perf_role, 0) : xray::perf::Metric::Count, perf_role != 0);
#endif
        solvePlan();
    }
    m_solving = false;

#ifdef LOG_ACTION
    // printing solution
    if (m_use_log)
    {
        if (this->m_solution_changed)
        {
            show_current_world_state();
            show_target_world_state();
            Msg("%6d : Solution for object %s [%d vertices searched]", Device.dwTimeGlobal, object_name(),
                ai().graph_engine().solver_algorithm().data_storage().get_visited_node_count());
            for (int i = 0; i < (int)this->solution().size(); ++i)
                Msg("%s", action2string(this->solution()[i]));
        }
    }
#endif
	//Alundaio: debug action
	static bool bDbgAct = strstr(Core.Params, "-dbgact") != NULL;

#ifdef LOG_ACTION
    if (this->m_failed)
    {
        // printing current world state
        show();
        Msg("! ERROR: there is no action sequence, which can transfer current world state to the target one: action[%s] object[%s], time[%6d]",
            object_name(), current_action().m_action_name, Device.dwTimeGlobal);
        show_current_world_state();
        show_target_world_state();
    }
#else
	if (bDbgAct && this->m_failed && current_action().m_action_name)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, 
            "! ERROR: there is no action sequence, which can transfer current world state to the target one: action[%s] object_name[%s]", current_action().m_action_name, m_object->cName().c_str());
#endif

    // A cached transition is only eligible after solve and before any callbacks.
    const auto transition = [&]() -> PlannerTransition
    {
        if constexpr (!std::is_same_v<Select, std::nullptr_t>)
            return selectTransition();
        if (this->solution().empty())
            return PlannerTransition::Empty;
        if (!initialized())
            return PlannerTransition::Start;
        return current_action_id() == this->solution().front() ?
            PlannerTransition::Continue : PlannerTransition::Replace;
    }();
    if (transition == PlannerTransition::Empty)
    {
        ZoneScopedN("planner_update/empty_solution");
        if (initialized())
        {
            current_action().finalize();
            m_initialized = false;
            m_current_action_id = _action_id_type(-1);
        }
		return;
    }

    {
        ZoneScopedN("planner_update/transition");
#if XR_PERF_METRICS
        xray::perf::ScopedTime perf_transition(
            perf_role ? ai_planner_stage_perf_metric(perf_role, 1) : xray::perf::Metric::Count, perf_role != 0);
#endif
        if (transition != PlannerTransition::Start)
        {
            if (transition == PlannerTransition::Replace)
            {
                current_action().finalize();
                m_current_action_id = this->solution().front();
                //Alundaio: More detailed logging for initializing action
                if (bDbgAct)
                    Msg("DEBUG: Action [%s] initializing", current_action().m_action_name);
                current_action().initialize();
            }
        }
        else
        {
            m_initialized = true;
            m_current_action_id = this->solution().front();
            //Alundaio: More detailed logging for initializing action
            if (bDbgAct)
                Msg("DEBUG: Action [%s] initializing", current_action().m_action_name);
            current_action().initialize();
        }
    }

    {
        ZoneScopedN("planner_update/child_execute");
        // 45-engine-ai-audit.md, F8: the current action looked up once (current_action() is a binary search over the
        // operators, it ran up to five times here); neither the action id nor the operators change before execute()
        COperator& executing_action = current_action();
        if (executing_action.m_action_name)
            ZoneTextF("[child_execute] %s id=%u", executing_action.m_action_name, static_cast<u32>(m_current_action_id));
        else
            ZoneTextF("[child_execute] id=%u", static_cast<u32>(m_current_action_id));
        //Alundaio: More detailed logging for executing action; Knowing the last executing action before a crash can be very useful for debugging
        if (bDbgAct)
            Msg("DEBUG: Action [%s] executing", executing_action.m_action_name);
        //-Alundaio: Debug Action

        {
            ZoneScopedN("planner_update/child_execute/execute");
            if (executing_action.m_action_name)
                ZoneTextF("%s", executing_action.m_action_name);
#if XR_PERF_METRICS
            xray::perf::ScopedTime perf_exec(
                perf_role ? ai_planner_stage_perf_metric(perf_role, 2) : xray::perf::Metric::Count, perf_role != 0);
            const bool perf_combat = perf_role == xray::perf::ai_planner::Combat;
            xray::perf::ScopedTime perf_act(perf_combat ?
                    stalker_combat_action_perf_metric(static_cast<u32>(m_current_action_id)) :
                    xray::perf::Metric::Count,
                perf_combat);
#endif
            executing_action.execute();
        }
    }
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::finalize()
{
    current_action().finalize();
    m_initialized = false;
}

TEMPLATE_SPECIALIZATION
IC typename CPlanner::COperator& CPlanner::action(const _action_id_type& action_id)
{
    return (*(this->get_operator(action_id)));
}

TEMPLATE_SPECIALIZATION
IC typename CPlanner::CConditionEvaluator& CPlanner::evaluator(const _condition_type& evaluator_id)
{
    return (*inherited::evaluator(evaluator_id));
}

TEMPLATE_SPECIALIZATION
IC typename CPlanner::_action_id_type CPlanner::current_action_id() const
{
    VERIFY2(initialized(), make_string("ERROR: action by id [%d] not initialized!", m_current_action_id)); //Alundaio: More detailed information needed
    return (m_current_action_id);
}

TEMPLATE_SPECIALIZATION
IC typename CPlanner::COperator& CPlanner::current_action() { return (action(current_action_id())); }
TEMPLATE_SPECIALIZATION
IC bool CPlanner::initialized() const { return m_initialized; }
TEMPLATE_SPECIALIZATION
IC void CPlanner::add_condition(_world_operator* action, _condition_type condition_id, _value_type condition_value)
{
    VERIFY2(!m_solving, make_string("do not change preconditions during planner update, object %s, id[%d]",
                            object_name(), condition_id));
    action->add_condition(CWorldProperty(condition_id, condition_value));
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::add_effect(_world_operator* action, _condition_type condition_id, _value_type condition_value)
{
    VERIFY2(!m_solving,
        make_string("do not change effects during planner update, object %s, id[%d]", object_name(), condition_id));
    action->add_effect(CWorldProperty(condition_id, condition_value));
}

#ifdef LOG_ACTION
TEMPLATE_SPECIALIZATION
LPCSTR CPlanner::action2string(const _action_id_type& action_id) { return (action(action_id).m_action_name); }
TEMPLATE_SPECIALIZATION
LPCSTR CPlanner::property2string(const _condition_type& property_id)
{
    return (evaluator(property_id).m_evaluator_name); // xr_itoa(property_id,m_temp_string,10));
}

TEMPLATE_SPECIALIZATION
pcstr CPlanner::object_name() const { return m_object->cName().c_str(); }
#endif

TEMPLATE_SPECIALIZATION
IC void CPlanner::add_operator(const _edge_type& operator_id, _operator_ptr _operator)
{
    VERIFY2(!m_solving,
        make_string("do not add operators during planner update, object %s, id[%d]", object_name(), operator_id));
    inherited::add_operator(operator_id, _operator);
    _operator->setup(m_object, &m_storage);
#ifdef LOG_ACTION
    _operator->set_use_log(m_use_log);
#endif
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::remove_operator(const _edge_type& operator_id)
{
    VERIFY2(!m_solving,
        make_string("do not remove operators during planner update, object %s, id[%d]", object_name(), operator_id));
    inherited::remove_operator(operator_id);
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::add_evaluator(const _condition_type& condition_id, _condition_evaluator_ptr evaluator)
{
    VERIFY2(!m_solving,
        make_string("do not add evaluators during planner update, object %s, id[%d]", object_name(), condition_id));
    inherited::add_evaluator(condition_id, evaluator);
    evaluator->setup(m_object, &m_storage);
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::remove_evaluator(const _condition_type& condition_id)
{
    VERIFY2(!m_solving,
        make_string("do not remove evaluators during planner update, object %s, id[%d]", object_name(), condition_id));
    inherited::remove_evaluator(condition_id);
}

#ifdef LOG_ACTION
TEMPLATE_SPECIALIZATION
IC void CPlanner::set_use_log(bool value)
{
    m_use_log = value;
    for (auto& it : this->m_operators)
        it.get_operator()->set_use_log(m_use_log);
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::show_current_world_state()
{
    Log("Current world state :");
    for (const auto& it : this->evaluators())
    {
        auto J = std::lower_bound(this->current_state().conditions().cbegin(),
            this->current_state().conditions().cend(), CWorldProperty(it.first, false));
        char temp = '?';
        if ((J != this->current_state().conditions().end()) && ((*J).condition() == it.first))
        {
            temp = (*J).value() ? '+' : '-';
            Msg("%5c : [%d][%s]", temp, it.first, property2string(it.first));
        }
    }
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::show_target_world_state()
{
    Msg("Target world state :");
    for (const auto& it : this->evaluators())
    {
        auto J = std::lower_bound(
            this->target_state().conditions().cbegin(), this->target_state().conditions().cend(), CWorldProperty(it.first, false));
        char temp = '?';
        if ((J != this->target_state().conditions().end()) && ((*J).condition() == it.first))
        {
            temp = (*J).value() ? '+' : '-';
            Msg("%5c : [%d][%s]", temp, it.first, property2string(it.first));
        }
    }
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::show(LPCSTR offset)
{
    string256 temp;
    strconcat(sizeof(temp), temp, offset, "    ");
    Msg("\n%sEVALUATORS : %d\n", offset, this->evaluators().size());

    for (const auto& it : this->evaluators())
    {
        auto J = std::lower_bound(this->current_state().conditions().cbegin(),
            this->current_state().conditions().cend(), CWorldProperty(it.first, false));
        char current = '?';

         if ((J != this->current_state().conditions().end()) && ((*J).condition() == it.first))
        {
            current = (*J).value() ? '+' : '-';
        }

        Msg("%sevaluator   [%d][%s][%c]", offset, it.first, property2string(it.first), current);
    }

    Msg("\n%sOPERATORS : %d\n", offset, this->operators().size());
    for (const auto& it : this->operators())
    {
        Msg("%soperator    [%d][%s]", offset, it.m_operator_id, it.m_operator->m_action_name);

        for (const auto& it2 : it.m_operator->conditions().conditions())
            Msg("%s	condition [%d][%s] = %s", offset, it2.condition(), property2string(it2.condition()),
                it2.value() ? "TRUE" : "FALSE");
        for (const auto& it2 : it.m_operator->effects().conditions())
            Msg("%s	effect    [%d][%s] = %s", offset, it2.condition(), property2string(it2.condition()),
                it2.value() ? "TRUE" : "FALSE");

        it.m_operator->show(temp);
        Log(" ");
    }
}
#endif

TEMPLATE_SPECIALIZATION
IC void CPlanner::save(NET_Packet& packet)
{
    for (auto& it : this->m_evaluators)
        it.second->save(packet);

    for (auto& it : this->m_operators)
        it.m_operator->save(packet);

    packet.w_u32(m_storage.m_storage.size());
    for (const auto& it : m_storage.m_storage)
    {
        packet.w(&it.m_condition, sizeof(it.m_condition));
        packet.w(&it.m_value, sizeof(it.m_value));
    }
}

TEMPLATE_SPECIALIZATION
IC void CPlanner::load(IReader& packet)
{
    for (auto& it : this->m_evaluators)
        it.second->load(packet);

    for (auto& it : this->m_operators)
        it.m_operator->load(packet);

    {
        u32 count = packet.r_u32();
        GraphEngineSpace::_solver_condition_type condition;
        GraphEngineSpace::_solver_value_type value;
        for (u32 i = 0; i < count; ++i)
        {
            packet.r(&condition, sizeof(condition));
            packet.r(&value, sizeof(value));
            m_storage.set_property(condition, value);
        }
    }
    m_loaded = true;
}

#undef TEMPLATE_SPECIALIZATION
#undef CPlanner
