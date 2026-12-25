////////////////////////////////////////////////////////////////////////////
//	Module 		: stalker_movement_manager_obstacles_path.cpp
//	Created 	: 18.04.2007
//  Modified 	: 18.04.2007
//	Author		: Dmitriy Iassenev
//	Description : Stalker movement manager: dynamic obstacles avoidance: build path
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "stalker_movement_manager_obstacles.h"
#include "stalker_movement_manager_space.h"
#include "ai_space.h"
#include "ai/stalker/ai_stalker.h"
#include "restricted_object_obstacle.h"
#include "level_path_manager.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "moving_objects.h"
#include "detail_path_manager.h"
#include "level_path_builder.h"
#include "ai_obstacle.h"

#ifndef MASTER_GOLD
#include "ai_debug.h"
#endif // MASTER_GOLD

static const float check_time_delta = 1.f;
static const float max_simulate_distance = 25.f;

// 33-level-path.md (plans/optimization_mt), temporary console switches (not saved), 0 = as before:
// ai_obstacle_path_visited_cap N > 0 (item a1): the searches with obstacles of build_level_path() below open at most N
// vertices (instead of 65500) until the search without obstacles has found a path in this build; that one keeps 65500.
// A destination locked by the obstacles then costs N, not 65500, before the search without them
int ai_obstacle_path_visited_cap = 12288; // a tunable, not saved (the default since 2026-10-17, 41-cvar-cleanup.md)
// ai_obstacle_path_iters_max N > 0 (item a2): at most N passes of the do..while (!simulate_path_navigation()) loop;
// then the path without obstacles is built and kept (as when the search with obstacles fails now)
int ai_obstacle_path_iters_max = 3; // a tunable, not saved (the default since 2026-10-17, 41-cvar-cleanup.md)

bool stalker_movement_manager_obstacles::simulate_path_navigation()
{
    // 33-level-path.md, M: level_path/simulate_us and the simulate part of a [path-spike] line
    ZoneScopedN("simulate_path_navigation");
    PERF_SCOPE(level_path_simulate_us);
    level_path_trace* const trace = level_path_trace::current();
    const u64 t0 = trace ? xray::perf::Ticks() : 0;
    const bool result = simulate_path_navigation_impl();
    if (trace)
        trace->simulate_ticks += xray::perf::Ticks() - t0;
    return result;
}

bool stalker_movement_manager_obstacles::simulate_path_navigation_impl()
{
    Fvector current_position = object().Position();
    Fvector previous_position = current_position;
    u32 current_travel_point = 0;
    float simulated_distance = 0.f;
    while (!detail().completed(current_position, !detail().state_patrol_path(), current_travel_point))
    {
        m_static_obstacles.on_before_query();
        m_static_obstacles.query(current_position, previous_position);

        if (!m_static_obstacles.process_query(false))
        {
            m_last_fail_time = Device.dwTimeGlobal ? Device.dwTimeGlobal : 1;
            m_failed_to_build_path = true;
            restore_current_state();
            return (false);
        }

        if (m_static_obstacles.need_path_to_rebuild())
            return (false);

        if (simulated_distance >= max_simulate_distance)
            break;

        //		float						dist_to_target;
        //		Fvector						dir_to_target;
        //		float						distance;
        //		current_position			=
        // path_position(1.f,current_position,check_time_delta,current_travel_point,distance,dist_to_target,dir_to_target);
        previous_position = current_position;
        current_position = predict_position(check_time_delta, current_position, current_travel_point, 1.f);
        simulated_distance += check_time_delta;
    }

    return (true);
}

void stalker_movement_manager_obstacles::save_current_state()
{
    m_saved_state = false;

    if (level_path().path().empty())
        return;

    if (level_path().path().back() != level_path_builder().dest_vertex_id())
        return;

    if (detail().path().empty())
        return;

    if (detail().dest_vertex_id() != level_path_builder().dest_vertex_id())
        return;

    m_saved_state = true;
    m_level_path.swap(level_path_path());
    m_detail_current_index = detail().path().empty() ? u32(-1) : detail().curr_travel_point_index();
    m_detail_path.swap(detail().path());
#ifdef DEBUG
    m_detail_key_points.swap(detail().key_points());
#endif // DEBUG
    m_detail_last_patrol_point = detail().last_patrol_point();
    m_saved_current_iteration.copy(m_static_obstacles.current_iteration());
}

void stalker_movement_manager_obstacles::restore_current_state()
{
    if (!m_saved_state)
        return;

    m_level_path.swap(level_path_path());
    m_detail_path.swap(detail().path());
    detail().m_current_travel_point = m_detail_current_index;
#ifdef DEBUG
    m_detail_key_points.swap(detail().key_points());
#endif // DEBUG
    detail().last_patrol_point(m_detail_last_patrol_point);
    m_saved_current_iteration.swap(m_static_obstacles.current_iteration());
}

IC void stalker_movement_manager_obstacles::remove_query_objects(const Fvector& position, const float& radius)
{
    m_static_obstacles.inactive_query().remove_objects(position, radius);
    m_static_obstacles.active_query().remove_objects(position, radius);
}

void stalker_movement_manager_obstacles::build_level_path()
{
#ifndef MASTER_GOLD
    if (!psAI_Flags.test(aiObstaclesAvoiding))
    {
        inherited::build_level_path();
        return;
    }
#endif // MASTER_GOLD

#ifdef DEBUG
    CTimer timer;
    timer.Start();
#endif // DEBUG

    if (m_last_dest_vertex_id != level_path_builder().dest_vertex_id())
        remove_query_objects(object().Position(), 5.f);

    m_last_fail_time = 0;

    m_failed_to_build_path = false;
    //	Msg								("[%6d] m_failed_to_build_path = %s
    //(stalker_movement_manager_obstacles::build_level_path)",Device.dwTimeGlobal,m_failed_to_build_path ? "true" :
    //"false");

    save_current_state();
    m_static_obstacles.inactive_query().copy(m_static_obstacles.active_query());
    m_static_obstacles.inactive_query().update_objects(object().Position(), 10000.f);

#ifndef MASTER_GOLD
    if (!psAI_Flags.test(aiObstaclesAvoidingStatic))
        m_dynamic_obstacles.inactive_query().copy(m_dynamic_obstacles.active_query());
#endif // MASTER_GOLD

    bool pure_search_tried = false;
    bool pure_search_result = false;

    // 33-level-path.md, items a1/a2 (see the switches above). The cap goes into the evaluator of the level path for
    // the length of one search with obstacles and is put back right after it, so the search without obstacles and
    // every other search of the NPC keep their limit. Only while the search without obstacles has not found a path in
    // this build: after that the destination is known to be reachable, and a capped search could fail on a far one
    // only because of the cap, leaving the level path failed
    CBaseParameters* const level_params = base_level_params();
    const u32 saved_visited_limit = level_params->max_visited_node_count;
    const u32 visited_cap = ai_obstacle_path_visited_cap > 0 && level_path().evaluator() == level_params &&
            u32(ai_obstacle_path_visited_cap) < saved_visited_limit ?
        u32(ai_obstacle_path_visited_cap) :
        0;
    const u32 iters_max = ai_obstacle_path_iters_max > 0 ? u32(ai_obstacle_path_iters_max) : 0;
    u32 iters = 0;
    bool iters_capped = false;
    level_path_trace* const trace = level_path_trace::current();
    if (trace)
        trace->visited_cap = 0;

    // 33-level-path.md, sliced A* (CLevelPathBuilder::process sets the slice): only the search without obstacles of
    // the first pass may be put aside. The searches with obstacles run on an obstacle set taken from the NPC's
    // position at this build and are capped (visited_cap); a later pass follows simulate_path_navigation(), whose
    // state a repeated build would not have. That search starts from what a repeated build reaches again: its pair
    // goes back to the cache of the failed one (the search with obstacles before it failed), and the next build goes
    // straight to the same search without obstacles, which goes on from where it stopped
    CLevelGraph::SearchSlice* const slice = CLevelGraph::search_slice();
    const bool slice_allowed = slice && slice->allow;
    if (slice)
        slice->allow = false;
    bool put_aside = false;

    do
    {
        if (m_failed_to_build_path)
            break;

        if (iters_max && iters >= iters_max)
        {
            // a2: the path without obstacles, built and kept as when the search with obstacles fails
            iters_capped = true;
            PERF_INC(level_path_iters_capped);
            m_static_obstacles.clear();
            m_saved_current_iteration.clear();
            level_path().invalidate_failed_info();
            inherited::build_level_path();
            m_last_fail_time = Device.dwTimeGlobal ? Device.dwTimeGlobal : 1;
            m_failed_to_build_path = true;
            break;
        }
        ++iters;

        const bool has_static_obstacles = !m_static_obstacles.active_query().area().empty();
        const bool capped = has_static_obstacles && visited_cap && !pure_search_result;
        const bool direct_slice = !has_static_obstacles && iters == 1 && slice_allowed;
        if (capped)
        {
            level_params->max_visited_node_count = visited_cap;
            if (trace)
                trace->visited_cap = visited_cap;
        }
        if (direct_slice)
            slice->allow = true;
        inherited::build_level_path();
        if (direct_slice)
            slice->allow = false;
        if (capped)
            level_params->max_visited_node_count = saved_visited_limit;

        if (direct_slice && CLevelGraph::search_put_aside())
        {
            put_aside = true;
            break;
        }

        if (level_path().failed())
        {
            if (!has_static_obstacles && !pure_search_tried)
            {
                pure_search_tried = true;
                pure_search_result = false;
            }
            if (!pure_search_tried)
            {
                pure_search_tried = true;
                PERF_INC(level_path_pure_fallback);

                m_static_obstacles.clear();
                m_saved_current_iteration.clear();

                level_path().invalidate_failed_info();

                if (slice)
                    slice->allow = slice_allowed && iters == 1;
                inherited::build_level_path();
                if (slice)
                    slice->allow = false;

                if (CLevelGraph::search_put_aside())
                {
                    put_aside = true; // see above; the paths go back below
                    break;
                }

                pure_search_result = !level_path().failed();
            }

            if (!pure_search_result)
            {
#ifndef MASTER_GOLD
                // Throttle: this path can run every frame while an NPC is stuck; Msg() spam tanks FPS.
                constexpr u32 kNavFailLogIntervalMs = 2000;
                const u32 now = Device.dwTimeGlobal;
                if (!m_last_level_path_fail_log_time || now >= m_last_level_path_fail_log_time + kNavFailLogIntervalMs)
                {
                    m_last_level_path_fail_log_time = now;
                    const Fvector& p = object().Position();
                    const u32 cur_lv = object().ai_location().level_vertex_id();
                    const u32 dest_lv = level_path_builder().dest_vertex_id();
                    Msg("! level_path().failed() during navigation [%s][id:%u] pos=(%.2f,%.2f,%.2f) cur_lv=%u dest_lv=%u "
                        "(obstacle-aware and obstacle-free rebuild both failed; check graph/restrictions/cover point)",
                        object().cName().c_str(), object().ID(), p.x, p.y, p.z, cur_lv, dest_lv);
                }
#endif // #ifndef MASTER_GOLD
                break;
            }
        }
    } while (!simulate_path_navigation());

    if (trace)
    {
        trace->obstacle_iters = iters;
        trace->pure_fallback = pure_search_tried;
        trace->iters_capped = iters_capped;
    }
#if XR_PERF_METRICS
    if (xray::perf::g_perf_metrics_active)
        xray::perf::UpdateMax(xray::perf::Metric::level_path_obstacle_iters_max, static_cast<s64>(iters));
#endif

    m_last_dest_vertex_id = level_path_builder().dest_vertex_id();

    if (put_aside)
    {
        // the build is repeated in the next frame: the NPC keeps the paths it had (save_current_state above)
        if (pure_search_tried)
            level_path().set_failed_info(level_path_builder().start_vertex_id(), level_path_builder().dest_vertex_id());
        restore_current_state();
    }
    if (slice)
        slice->allow = slice_allowed;
    //	Msg								("[%6d][%6d][%s][%f]
    // build_level_path",Device.dwFrame,Device.dwTimeGlobal,*object().cName(),timer.GetElapsed_sec()*1000.f);
}
