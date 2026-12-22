////////////////////////////////////////////////////////////////////////////
//	Module 		: obstacles_query.cpp
//	Created 	: 10.04.2007
//  Modified 	: 10.04.2007
//	Author		: Dmitriy Iassenev
//	Description : obstacles query
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "xrCore/Threading/ParallelFor.hpp"
#include "obstacles_query.h"
#include "GameObject.h"
#include "ai_obstacle.h"
#include "ai_space.h"
#include "xrAICore/Navigation/level_graph.h"

void obstacles_query::set_intersection(const obstacles_query& query)
{
    if (m_obstacles.empty())
        return;

    // XXX: probably replace xr_alloca
    const u32 n = m_obstacles.size();
    const u32 buffer_size = n * sizeof(OBSTACLES::value_type);
    OBSTACLES::value_type* temp = (OBSTACLES::value_type*)xr_alloca(buffer_size);
    memcpy(temp, &*obstacles().begin(), buffer_size);
    m_obstacles.erase(
        std::set_intersection(temp, temp + n, query.obstacles().begin(), query.obstacles().end(), m_obstacles.begin()),
        m_obstacles.end());

    if (obstacles().size() == n)
        return;

    m_actual = false;
}

void obstacles_query::merge(const AREA& object_area)
{
    AREA temp(std::move(m_area));
    const u32 area_size = temp.size();
    const u32 destination_size = area_size + object_area.size();
    m_area.resize(destination_size);
    m_area.erase(
        std::set_union(temp.begin(), temp.end(), object_area.begin(), object_area.end(), m_area.begin()), m_area.end());
}

void obstacles_query::compute_area()
{
    m_actual = true;

    m_area.clear();

    m_crc = 0;

    for (auto& it : m_obstacles)
    {
        ai_obstacle& obstacle = it.first->obstacle();
        merge(obstacle.area());
        it.second = obstacle.crc();
        m_crc ^= it.second;
    }
}

void obstacles_query::merge(const obstacles_query& query)
{
    for (const auto& it : query.obstacles())
        add(it.first);
}

bool obstacles_query::merge(const Fvector& position, const float& radius, const obstacles_query& query)
{
    merge(query);

    if (actual())
    {
        if (!objects_changed(position, radius))
            return (false);

        update_objects(position, radius);
        return (true);
    }

    const u32 crc_before = crc();
    compute_area();
    return crc() != crc_before;
}

bool obstacles_query::objects_changed(const Fvector& position, const float& radius) const
{
    for (const auto& it : obstacles())
    {
        if (it.first->obstacle().crc() == it.second)
            continue;

        if (it.first->obstacle().distance_to(position) >= radius)
            continue;

        return true;
    }

    return false;
}

struct too_far_predicate
{
    Fvector m_position;
    float m_radius_sqr;

    IC too_far_predicate(const Fvector& position, const float& radius)
    {
        m_position = position;
        m_radius_sqr = _sqr(radius);
    }

    IC bool operator()(const std::pair<const CGameObject*, u32>& object) const
    {
        for (const auto& it : object.first->obstacle().area())
        {
            Fvector vertex_position = ai().level_graph().vertex_position(it);
            const float distance_sqr = vertex_position.distance_to_sqr(m_position);
            if (distance_sqr < m_radius_sqr)
                return false;
        }

        return true;
    }
};

bool obstacles_query::remove_objects(const Fvector& position, const float& radius)
{
    update_objects(position, radius);

    static const bool parallel = strstr(Core.Params, "-wcb_pairs") != nullptr;
    auto iterator = m_obstacles.begin();
    if (parallel && m_obstacles.size() >= 32 && TaskScheduler && TaskScheduler->GetPoolWorkersCount())
    {
        // Materialize graph data on the owner. Workers never touch the graph or obstacle caches.
        xr_vector<Fvector> vertices;
        xr_vector<u32> offsets;
        offsets.push_back(0);
        for (const auto& entry : m_obstacles)
        {
            for (const auto vertex : entry.first->obstacle().area())
                vertices.push_back(ai().level_graph().vertex_position(vertex));
            offsets.push_back(u32(vertices.size()));
        }
        const u32 size = u32(m_obstacles.size());
        xr_vector<u8> keep(size, 0);
        const float limit = _sqr(radius);
        xr_parallel_for(TaskRange<u32>(0, size, 16), true, [&, position, limit](const TaskRange<u32>& range)
        {
            ZoneScopedN("movement/obstacle_distances");
            for (u32 i = range.begin(); i < range.end(); ++i)
                for (u32 v = offsets[i]; v < offsets[i + 1]; ++v)
                    if (vertices[v].distance_to_sqr(position) < limit)
                    {
                        keep[i] = 1;
                        break;
                    }
        });
        static const bool verify = strstr(Core.Params, "-wcb_pairs_verify") != nullptr;
        if (verify)
        {
            static thread_local bool reported = false;
            if (!reported)
                Msg("* [wcb_pairs] obstacle batch=%u", size);
            reported = true;
        }
        for (u32 i = 0; i < size; ++i)
        {
            if (verify && bool(keep[i]) == too_far_predicate(position, radius)(*(m_obstacles.begin() + i)))
                Msg("! [wcb_pairs] mismatch obstacle");
            if (keep[i])
            {
                if (iterator != m_obstacles.begin() + i)
                    *iterator = *(m_obstacles.begin() + i);
                ++iterator;
            }
        }
    }
    else
        iterator = std::remove_if(m_obstacles.begin(), m_obstacles.end(), too_far_predicate(position, radius));

    if (iterator == m_obstacles.end())
        return false;

    m_obstacles.erase(iterator, m_obstacles.end());

    m_actual = false;
    const u32 crc_before = crc();
    compute_area();
    return crc_before != crc();
}

void obstacles_query::remove_links(IGameObject* object)
{
    const auto iterator = m_obstacles.find(smart_cast<CGameObject*>(object));
    if (iterator == m_obstacles.end())
        return;

    m_obstacles.erase(iterator);
}

// R1 (32-frame-spikes.md): remove_links for every object of the batch in one pass. The keys
// are compared as pointers (upcast, nothing is dereferenced; a key is there at most once); remove_if keeps the order,
// so the vector stays sorted. Like remove_links, the area and the crc are not recomputed.
void obstacles_query::remove_links_batch(const RelcaseBatch& batch)
{
    if (m_obstacles.empty())
        return;
    m_obstacles.erase(std::remove_if(m_obstacles.begin(), m_obstacles.end(),
                          [&batch](const OBSTACLES::value_type& obstacle) { return batch.contains(obstacle.first); }),
        m_obstacles.end());
}
