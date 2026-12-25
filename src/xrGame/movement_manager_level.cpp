////////////////////////////////////////////////////////////////////////////
//	Module 		: movement_manager_level.cpp
//	Created 	: 03.12.2003
//  Modified 	: 03.12.2003
//	Author		: Dmitriy Iassenev
//	Description : Movement manager for level paths
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "movement_manager.h"
#include "xrEngine/profiler.h"
#include "level_location_selector.h"
#include "level_path_manager.h"
#include "detail_path_manager.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "CustomMonster.h"
#include "level_path_builder.h"
#include "detail_path_builder.h"
#include "restricted_object.h"
#include "mt_config.h"
#include <algorithm>

bool CMovementManager::rebase_level_path_to_current_vertex()
{
    if (level_path().failed() || !level_path().actual())
        return false;

    auto& path = level_path_path();
    if (path.size() < 2 || path.back() != level_dest_vertex_id())
        return false;

    const u32 cur_vid = object().ai_location().level_vertex_id();
    const CLevelGraph& graph = ai().level_graph();
    if (!graph.valid_vertex_id(cur_vid) || !restrictions().accessible(cur_vid))
        return false;

    if (path.front() == cur_vid)
    {
        level_path().select_intermediate_vertex();
        return true;
    }

    const auto it = std::find(path.begin(), path.end(), cur_vid);
    if (it != path.end())
    {
        if (static_cast<size_t>(path.end() - it) < 2)
            return false;
        path.erase(path.begin(), it);
        level_path().select_intermediate_vertex();
        return true;
    }

    // Smooth curves on wide roads can shift the NPC a few cells laterally off the raw A* polyline.
    // Re-anchor to the closest remaining vertex within 8m if cur_vid has unobstructed line-of-sight to it.
    const Fvector& pos = object().Position();
    size_t best_idx = size_t(-1);
    float best_dist_sqr = 64.f;
    for (size_t i = 0; i < path.size(); ++i)
    {
        const float d2 = graph.vertex_position(path[i]).distance_to_xz_sqr(pos);
        if (d2 < best_dist_sqr)
        {
            best_dist_sqr = d2;
            best_idx = i;
        }
    }
    if (best_idx == size_t(-1))
        return false;

    size_t join_idx = best_idx;
    const Fvector2 start_2d =
        graph.inside(cur_vid, pos) ? graph.v2d(pos) : graph.v2d(graph.vertex_position(cur_vid));
    if ((best_idx + 1 < path.size()) && graph.check_vertex_in_direction(cur_vid, start_2d, path[best_idx + 1]))
        join_idx = best_idx + 1;
    else if (!graph.check_vertex_in_direction(cur_vid, start_2d, path[best_idx]))
        return false;

    if (join_idx == 0)
        path.insert(path.begin(), cur_vid);
    else
    {
        path[join_idx - 1] = cur_vid;
        if (join_idx > 1)
            path.erase(path.begin(), path.begin() + static_cast<ptrdiff_t>(join_idx - 1));
    }

    level_path().select_intermediate_vertex();
    return (path.size() >= 2);
}

void CMovementManager::process_level_path()
{
    START_PROFILE("Build Path/Process Level Path");

    if (!level_path().actual() && (m_path_state > ePathStateBuildLevelPath))
        m_path_state = ePathStateBuildLevelPath;

    switch (m_path_state)
    {
    case ePathStateBuildLevelPath:
    {
        // 50y: a vertex not on this level graph is reported by setup(), the path is not built (the state stays)
        if (!level_path_builder().setup(
                object().ai_location().level_vertex_id(), level_dest_vertex_id(), extrapolate_path(), 0))
            break;

        if (can_use_distributed_computations(mtLevelPath))
        {
            level_path_builder().register_to_process();
            break;
        }

        build_level_path();

        if (!m_build_at_once)
            break;

        [[fallthrough]];
    }
    case ePathStateContinueLevelPath:
    {
        level_path().select_intermediate_vertex();

        m_path_state = ePathStateBuildDetailPath;
        [[fallthrough]];
    }
    case ePathStateBuildDetailPath:
    {
        if (level_path().failed() || level_path().path().empty() ||
            (level_path().intermediate_index() >= level_path().path().size()) ||
            ((level_path().path().front() != object().ai_location().level_vertex_id()) &&
                !rebase_level_path_to_current_vertex()))
        {
            m_path_state = ePathStateBuildLevelPath;
            break;
        }

        detail().set_state_patrol_path(extrapolate_path());
        detail().set_start_position(object().Position());
        detail().set_start_direction(Fvector().setHP(-m_body.current.yaw, 0));

        detail_path_builder().setup(level_path().path(), level_path().intermediate_index());

        if (can_use_distributed_computations(mtDetailPath))
        {
            detail_path_builder().register_to_process();
            break;
        }

        detail_path_builder().process();

        break;
    }
    case ePathStatePathVerification:
    {
        if (!level_path().actual())
            m_path_state = ePathStateBuildLevelPath;
        else if (!detail().actual())
        {
            if (rebase_level_path_to_current_vertex())
                m_path_state = ePathStateBuildDetailPath;
            else
                m_path_state = ePathStateBuildLevelPath;
        }
        else
        {
            if (detail().completed(object().Position(), !detail().state_patrol_path()))
            {
                m_path_state = ePathStateContinueLevelPath;
                if (level_path().completed())
                    m_path_state = ePathStatePathCompleted;
            }
        }
        break;
    }
    case ePathStatePathCompleted:
    {
        if (!level_path().actual())
            m_path_state = ePathStateBuildLevelPath;
        else if (!detail().actual())
            m_path_state = ePathStateBuildLevelPath;
        break;
    }
    default: NODEFAULT;
    }
    STOP_PROFILE;
}
