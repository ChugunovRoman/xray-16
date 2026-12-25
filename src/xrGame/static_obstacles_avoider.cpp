////////////////////////////////////////////////////////////////////////////
//	Module 		: obstacles_avoider.cpp
//	Created 	: 16.05.2007
//  Modified 	: 16.05.2007
//	Author		: Dmitriy Iassenev
//	Description : obstacles avoider
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "xrCore/Profiling/StalkerUpdateProfile.hpp"
#include "static_obstacles_avoider.h"
#include "ai_space.h"
#include "moving_objects.h"
#include "stalker_movement_manager_obstacles.h"
#include "detail_path_manager.h"
#include "ai/stalker/ai_stalker.h"
#include "moving_object.h"
#include <algorithm>

const CAI_Stalker& static_obstacles_avoider::object() const { return (movement_manager().object()); }
void static_obstacles_avoider::query(const Fvector& start_position, const Fvector& dest_position)
{
    ai().get_moving_objects().query_action_static(object().get_moving_object(), start_position, dest_position);

    m_current_iteration.swap(object().get_moving_object()->static_query());
}

void static_obstacles_avoider::query()
{
    // Match simulate_path_navigation_impl()'s 1.0 m/s step so running (3.0-3.6 m/s) or panic (7.0 m/s) does not
    // inflate the static-obstacle query sphere to 1.5-3.5m (+ 2.0m additional_radius) and trigger synchronous
    // rebuild_path() loops on roadside props the simulated path already cleared.
    static constexpr float max_static_query_speed = 1.f;
    const auto& detail_mgr = movement_manager().detail();
    u32 travel_point = detail_mgr.path().empty() ? 0u : detail_mgr.curr_travel_point_index();
    const float speed = std::clamp(movement_manager().prediction_speed(), 0.f, max_static_query_speed);
    const Fvector dest_position =
        movement_manager().predict_position(1.f, object().Position(), travel_point, speed);
    ai().get_moving_objects().query_action_static(
        object().get_moving_object(), object().get_moving_object()->position(), dest_position);

    m_current_iteration.swap(object().get_moving_object()->static_query());
}

bool static_obstacles_avoider::new_obstacles_found() const
{
    if (m_current_iteration.obstacles().empty())
        return (false);

    if (m_current_iteration.area().empty())
        return (false);

    if (m_current_iteration != m_last_iteration)
        return (true);

    if (!*m_failed_to_build_path)
        return (false);

    return (true);
}

bool static_obstacles_avoider::refresh_objects()
{
    float update_radius = m_active_query.refresh_radius();
    if (!m_active_query.objects_changed(object().Position(), update_radius))
        return (true);

    m_temp_query.copy(m_active_query);

    if (!m_active_query.refresh_objects())
        return (true);

    if (!m_movement_manager->can_build_restricted_path(m_active_query))
    {
        m_active_query.swap(m_temp_query);

        if (m_inactive_query == m_active_query)
            m_inactive_query.refresh_objects();

        return (false);
    }

    m_inactive_query.update_objects(object().Position(), update_radius);

    m_need_path_to_rebuild = true;
    return (true);
}

bool static_obstacles_avoider::process_query(const bool& change_path_state)
{
    if (!new_obstacles_found())
        return (change_path_state ? refresh_objects() : true);

    bool active_query_actual = change_path_state ? (m_active_query == m_inactive_query) : true;
    if (!m_inactive_query.merge(
            object().Position(), change_path_state ? m_inactive_query.refresh_radius() : 0.f, m_current_iteration))
    {
        if (active_query_actual)
            m_active_query.copy(m_inactive_query);

        return (change_path_state ? refresh_objects() : true);
    }

    if (!m_movement_manager->can_build_restricted_path(m_inactive_query))
        return (change_path_state ? refresh_objects() : false);

    m_active_query.copy(m_inactive_query);
    m_need_path_to_rebuild = true;
    return (true);
}

void static_obstacles_avoider::on_before_query()
{
    m_current_iteration.swap(m_last_iteration);
    m_current_iteration.clear();
    m_need_path_to_rebuild = false;
}

void static_obstacles_avoider::update()
{
    on_before_query();
    {
        UCL_PROFILE_SCOPE(Game, Query);
        query();
    }
    {
        UCL_PROFILE_SCOPE(Game, Process);
        process_query(true);
    }
}

void static_obstacles_avoider::remove_links(IGameObject* object)
{
    m_current_iteration.remove_links(object);
    m_inactive_query.remove_links(object);
    m_active_query.remove_links(object);
    m_last_iteration.remove_links(object);
}

// R1 (32-frame-spikes.md): remove_links for every object of the batch
void static_obstacles_avoider::remove_links_batch(const RelcaseBatch& batch)
{
    m_current_iteration.remove_links_batch(batch);
    m_inactive_query.remove_links_batch(batch);
    m_active_query.remove_links_batch(batch);
    m_last_iteration.remove_links_batch(batch);
}
