////////////////////////////////////////////////////////////////////////////
//	Module 		: stalker_movement_manager_obstacles.cpp
//	Created 	: 27.03.2007
//  Modified 	: 27.03.2007
//	Author		: Dmitriy Iassenev
//	Description : Stalker movement manager: dynamic obstacles avoidance
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "xrCore/Profiling/StalkerUpdateProfile.hpp"
#include "stalker_movement_manager_obstacles.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "stalker_movement_manager_space.h"
#include "ai_space.h"
#include "ai/stalker/ai_stalker.h"
#include "restricted_object_obstacle.h"
#include "level_path_manager.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "detail_path_manager.h"
#include "stalker_animation_manager.h"
#include "doors_actor.h"
#include "doors_manager.h"
#include "level_path_builder.h"
#include <algorithm>

#ifndef MASTER_GOLD
#include "ai_debug.h"
#endif // MASTER_GOLD

static const u32 fail_check_time = 2200;

stalker_movement_manager_obstacles::stalker_movement_manager_obstacles(CAI_Stalker* object)
    : inherited(object),
      m_last_dest_vertex_id(u32(-1)),
      m_last_fail_time(0),
      m_last_level_path_fail_log_time(0),
      m_failed_to_build_path(false)
{
    m_doors_actor = xr_new<doors::actor>(*object);
    m_static_obstacles.construct(this, m_failed_to_build_path);
    m_dynamic_obstacles.construct(this, m_failed_to_build_path);
}

stalker_movement_manager_obstacles::~stalker_movement_manager_obstacles() { xr_delete(m_doors_actor); }
void stalker_movement_manager_obstacles::Load(LPCSTR section)
{
    inherited::Load(section);

    level_path_builder().use_delay_after_fail(false);
}

CRestrictedObject* stalker_movement_manager_obstacles::create_restricted_object()
{
    m_restricted_object =
        xr_new<CRestrictedObjectObstacle>(&object(), m_static_obstacles.active_query(), m_dynamic_obstacles.active_query());

    return (m_restricted_object);
}

void stalker_movement_manager_obstacles::rebuild_path()
{
    UCL_PROFILE_SCOPE(Game, Rebuild);
    level_path().make_inactual();

    // building level path
    set_build_path_at_once();
    update_path();

    // building detail path
    set_build_path_at_once();
    update_path();
}

bool stalker_movement_manager_obstacles::apply_border(const obstacles_query& query)
{
    u32 start_vertex_id = object().ai_location().level_vertex_id();
    u32 dest_vertex_id = level_path_builder().dest_vertex_id();
    CLevelGraph& graph = ai().level_graph();

    if (!graph.valid_vertex_id(start_vertex_id) || !graph.valid_vertex_id(dest_vertex_id))
        return (false);

    restricted_object().CRestrictedObject::add_border(start_vertex_id, dest_vertex_id);

    AREA::const_iterator B = query.area().begin(), I = B;
    AREA::const_iterator E = query.area().end();
    for (; I != E; ++I)
    {
        if ((*I == dest_vertex_id))
            continue;

        if (*I == start_vertex_id)
            continue;

        graph.set_mask_no_check(*I);
    }

    return (true);
}

void stalker_movement_manager_obstacles::remove_border(const obstacles_query& query)
{
    restricted_object().CRestrictedObject::remove_border();
    CLevelGraph& graph = ai().level_graph();
    AREA::const_iterator I = query.area().begin();
    AREA::const_iterator E = query.area().end();
    for (; I != E; ++I)
        graph.clear_mask_no_check(*I);
}

bool stalker_movement_manager_obstacles::can_build_restricted_path(const obstacles_query& query)
{
    if (!apply_border(query))
    {
        VERIFY(!restricted_object().applied());
        return (false);
    }

    typedef SBaseParameters<float, u32, u32> evaluator_type;

    m_failed_to_build_path = !ai().graph_engine().search(ai().level_graph(), object().ai_location().level_vertex_id(),
        level_path_builder().dest_vertex_id(), &m_temp_path, evaluator_type(type_max<_dist_type>, _iteration_type(-1), 4096));

    remove_border(query);

    VERIFY(!restricted_object().applied());

    return (!m_failed_to_build_path);
}

void stalker_movement_manager_obstacles::move_along_path_impl(
    CPHMovementControl* movement_control, Fvector& dest_position, float time_delta)
{
#ifndef MASTER_GOLD
    if (psAI_Flags.test(aiObstaclesAvoidingStatic))
#endif // MASTER_GOLD
    {
        {
            // 28-updatecl-main.md: movement/obstacles = the obstacle queries and the path rebuild they ask for
            PERF_SCOPE(mv_obstacles);
            UCL_PROFILE_SCOPE(Game, Dynamic);
            m_dynamic_obstacles.update();
        }
        if (!m_dynamic_obstacles.movement_enabled())
        {
            float desirable_speed = old_desirable_speed();
            set_desirable_speed(0.f);

            inherited::move_along_path(movement_control, dest_position, time_delta);

            set_desirable_speed(desirable_speed);
            return;
        }
    }

    {
        PERF_SCOPE(mv_obstacles);
        UCL_PROFILE_SCOPE(Game, Static);
        m_static_obstacles.update();

        if (
#ifndef MASTER_GOLD
            (!psAI_Flags.test(aiObstaclesAvoidingStatic) && m_dynamic_obstacles.need_path_to_rebuild()) ||
#endif // MASTER_GOLD
            m_static_obstacles.need_path_to_rebuild())
            rebuild_path();
    }

    inherited::move_along_path(movement_control, dest_position, time_delta);
}

void stalker_movement_manager_obstacles::move_along_path(
    CPHMovementControl* movement_control, Fvector& dest_position, float time_delta)
{
    // 28-plan.md S4 (-ucl_workers 1): a task worker must not touch the doors state (ai().doors()), the moving_objects
    // obstacle queries or the path rebuild. The gate of CAI_Stalker::UclWorkerClassify allows only the frames whose
    // plain movement is the worker-safe kinematic/idle body; here it runs without the doors/obstacles wrapper (a far,
    // off-screen, unseen stalker is already the kinematic one: no collisions, see should_force_far_kinematic).
    if (ucl_worker_active())
    {
        CMovementManager::move_along_path(movement_control, dest_position, time_delta);
        return;
    }
    // on_death() deletes the doors actor, but g_Alive() is health > 0: a stalker healed after Die() (scripts, a medkit
    // applied in the same frame as the killing hit) moves again with m_doors_actor == nullptr. Without it the doors
    // are not actualized for it - the movement itself is the plain one.
    if (!m_doors_actor)
    {
        static bool reported = false;
        if (!reported)
        {
            reported = true;
            Msg("! stalker_movement_manager_obstacles::move_along_path: [%s] moves after on_death() (health %f), "
                "doors skipped (reported once)",
                object().cName().c_str(), object().GetfHealth());
        }
        move_along_path_impl(movement_control, dest_position, time_delta);
        return;
    }

    const bool doorsReady = [this]
    {
        UCL_PROFILE_SCOPE(Game, Doors);
        return ai().doors().actualize_doors_state(*m_doors_actor, old_desirable_speed());
    }();
    if (!doorsReady)
    {
        // A locked leaf intersects the next movement segment. Ask the normal obstacle solver
        // for a detour, throttling retries when the doorway is the only route.
        if (!m_door_retry_time || Device.dwTimeGlobal - m_door_retry_time >= fail_check_time)
        {
            m_door_retry_time = Device.dwTimeGlobal ? Device.dwTimeGlobal : 1;
            m_static_obstacles.update();
            if (m_static_obstacles.need_path_to_rebuild())
                rebuild_path();
        }
        float desirable_speed = old_desirable_speed();
        set_desirable_speed(0.f);

        inherited::move_along_path(movement_control, dest_position, time_delta);

        set_desirable_speed(desirable_speed);
        return;
    }

    m_door_retry_time = 0;

#ifndef MASTER_GOLD
    if (!psAI_Flags.test(aiObstaclesAvoiding))
    {
        inherited::move_along_path(movement_control, dest_position, time_delta);
        return;
    }
#endif // MASTER_GOLD

    if (m_last_fail_time && (Device.dwTimeGlobal < (m_last_fail_time + fail_check_time)))
    {
        inherited::move_along_path(movement_control, dest_position, time_delta);
        return;
    }

    if (!move_along_path())
    {
        inherited::move_along_path(movement_control, dest_position, time_delta);
        return;
    }

    move_along_path_impl(movement_control, dest_position, time_delta);
}

bool stalker_movement_manager_obstacles::ucl_worker_frame_safe()
{
    // A worker skips door handling entirely. Keep both approaching and departing users on the owner.
    return CMovementManager::ucl_worker_frame_safe() && (!m_doors_actor ||
        (!m_doors_actor->need_update() && !ai().doors().doors_near(object().Position(), old_desirable_speed())));
}

const float& stalker_movement_manager_obstacles::prediction_speed() const
{
    return (object().animation().target_speed());
}

void stalker_movement_manager_obstacles::remove_links(IGameObject* object)
{
    inherited::remove_links(object);
    m_static_obstacles.remove_links(object);
    m_dynamic_obstacles.remove_links(object);
}

// R1 (32-frame-spikes.md): remove_links for every object of the batch in one pass per query
void stalker_movement_manager_obstacles::remove_links_batch(const RelcaseBatch& batch)
{
    inherited::remove_links_batch(batch);
    m_static_obstacles.remove_links_batch(batch);
    m_dynamic_obstacles.remove_links_batch(batch);
}

static float get_distance(Fvector const& a_first, Fvector const& a_second, Fvector const& b_first,
    Fvector const& b_second, float const safe_distance)
{
    // Work in local XZ coordinates. The generic line test treats disjoint collinear
    // segments as equal, which can stop a stalker after it has passed a locked leaf.
    const Fvector2 step = Fvector2().set(a_second.x - a_first.x, a_second.z - a_first.z);
    const Fvector2 leaf = Fvector2().set(b_second.x - b_first.x, b_second.z - b_first.z);
    const Fvector2 offset = Fvector2().set(b_first.x - a_first.x, b_first.z - a_first.z);
    const float det = step.crossproduct(leaf);
    if (_abs(det) > EPS)
    {
        const float t = offset.crossproduct(leaf) / det;
        const float u = offset.crossproduct(step) / det;
        if (t >= 0.f && t <= 1.f && u >= 0.f && u <= 1.f)
            return t * step.magnitude();
    }

    // Otherwise the closest pair contains an endpoint. Check both ends of each segment
    // for body clearance, including a zero-length step on a ladder.
    const auto near_segment = [safe_distance](const Fvector2& p, const Fvector2& segment, float& t)
    {
        const float length_sq = segment.square_magnitude();
        t = length_sq > EPS_S ? std::clamp(p.dotproduct(segment) / length_sq, 0.f, 1.f) : 0.f;
        return _sqr(p.x - t * segment.x) + _sqr(p.y - t * segment.y) < _sqr(safe_distance);
    };
    float t;
    if (near_segment(Fvector2().set(-offset.x, -offset.y), leaf, t))
    {
        const Fvector2 contact = Fvector2().set(offset.x + t * leaf.x, offset.y + t * leaf.y);
        return contact.dotproduct(step) > 0.f ? 0.f : -1.f; // allow moving away
    }
    float nearest = flt_max;
    if (near_segment(offset, step, t))
        nearest = t;
    if (near_segment(Fvector2().set(offset.x + leaf.x, offset.y + leaf.y), step, t))
        nearest = std::min(nearest, t);
    if (nearest <= 1.f)
        return nearest * step.magnitude();
    return near_segment(Fvector2().sub(step, offset), leaf, t) ? step.magnitude() : -1.f;
}

float stalker_movement_manager_obstacles::is_going_through(
    Fmatrix const& matrix, Fvector const& vector, float const max_distance) const
{
    if (!actual())
        return -1.f;

    if (path().empty() || detail().path().empty())
        return -1.f;

    if (detail().curr_travel_point_index() >= detail().path().size() - 1)
        return -1.f;

    Fvector start_position = matrix.c;
    Fvector stop_position;
    matrix.transform_tiny(stop_position, vector);

    float current_distance = 0.f;
    typedef xr_vector<STravelPathPoint> detail_path_type;
    detail_path_type::const_iterator i = detail().path().begin() + detail().curr_travel_point_index() + 1;
    detail_path_type::const_iterator e = detail().path().end();
    Fvector from = object().Position();
    for (; i != e && current_distance < max_distance; ++i)
    {
        Fvector to = i->position;
        const float length = from.distance_to(to);
        const float remaining = max_distance - current_distance;
        if (length > remaining)
            to.lerp(from, i->position, remaining / length);
        const float dy = .5f * (from.y + to.y) - start_position.y;
        if (dy >= -3.1f && dy <= 1.8f)
        {
            const float distance = get_distance(from, to, start_position, stop_position, .35f);
            if (distance >= 0.f)
                return current_distance + distance;
        }
        current_distance += length;
        from = to;
    }

    return -1.f;
}

void stalker_movement_manager_obstacles::on_death()
{
    VERIFY(m_doors_actor);
    xr_delete(m_doors_actor);
}
