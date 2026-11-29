////////////////////////////////////////////////////////////////////////////
//	Module 		: patrol_path_storage.cpp
//	Created 	: 15.06.2004
//  Modified 	: 15.06.2004
//	Author		: Dmitriy Iassenev
//	Description : Patrol path storage
////////////////////////////////////////////////////////////////////////////

#include "pch.hpp"
#include "patrol_path_storage.h"
#include "patrol_path.h"
#include "patrol_point.h"
#include "Common/LevelGameDef.h"

namespace
{
// [GW] retired runtime paths are kept until the storage dies: past this count a single warning goes to the log
constexpr size_t kRetiredPathsWarn = 256;
} // namespace

CPatrolPathStorage::~CPatrolPathStorage()
{
    // [GW] every path once: an alias (add_alias_if_exist) shares the pointer of its path, and retired runtime paths
    // are no longer in the registry
    xr_set<CPatrolPath*> paths;
    for (auto& it : m_registry)
        paths.insert(it.second);
    for (CPatrolPath* path : m_retired)
        paths.insert(path);
    for (CPatrolPath* path : paths)
        xr_delete(path);
    m_registry.clear();
    m_retired.clear();
}

bool CPatrolPathStorage::add_path(shared_str patrol_name, CPatrolPath* path, bool replace, bool from_file)
{
    if (!path || !patrol_name.size())
        return false;
    std::unique_lock<std::shared_mutex> lock(m_lock);
    const bool runtime = std::find(m_runtime.begin(), m_runtime.end(), patrol_name) != m_runtime.end();
    iterator it = m_registry.find(patrol_name);
    if (it != m_registry.end())
    {
        // a path of a file replaces nothing; only a runtime path (of Lua) is ever replaced
        if (from_file || !runtime || !replace)
            return false;
        retire(it->second);
        m_registry.erase(it);
    }
    path->m_name = patrol_name;
    m_registry.emplace(patrol_name, path);
    if (from_file)
        m_file.push_back(patrol_name);
    else if (!runtime)
        m_runtime.push_back(patrol_name);
    return true;
}

void CPatrolPathStorage::retire(CPatrolPath* path)
{
    // the caller holds m_lock exclusively. Not deleted: an NPC (patrol manager, monster home, a smart terrain task)
    // may still point to it
    m_retired.push_back(path);
    if (!m_retired_warned && m_retired.size() > kRetiredPathsWarn)
    {
        m_retired_warned = true;
        Msg("~ [GW] patrol paths: %u removed / replaced runtime paths are kept in memory until the next load of the "
            "game (NPCs may still point to them) - do not replace or remove paths in a loop",
            u32(m_retired.size()));
    }
}

bool CPatrolPathStorage::remove_path(shared_str patrol_name)
{
    std::unique_lock<std::shared_mutex> lock(m_lock);
    auto rt = std::find(m_runtime.begin(), m_runtime.end(), patrol_name);
    if (rt == m_runtime.end())
        return false;
    m_runtime.erase(rt);
    iterator it = m_registry.find(patrol_name);
    if (it == m_registry.end())
        return false;
    retire(it->second);
    m_registry.erase(it);
    return true;
}

bool CPatrolPathStorage::is_runtime(shared_str patrol_name) const
{
    std::shared_lock<std::shared_mutex> lock(m_lock);
    return std::find(m_runtime.begin(), m_runtime.end(), patrol_name) != m_runtime.end();
}

bool CPatrolPathStorage::is_from_file(shared_str patrol_name) const
{
    std::shared_lock<std::shared_mutex> lock(m_lock);
    return std::find(m_file.begin(), m_file.end(), patrol_name) != m_file.end();
}

void CPatrolPathStorage::load_raw(
    const CLevelGraph* level_graph, const CGameLevelCrossTable* cross, const CGameGraph* game_graph, IReader& stream)
{
    ZoneScoped;

    IReader* chunk = stream.open_chunk(WAY_PATROLPATH_CHUNK);

    if (!chunk)
        return;

    u32 chunk_iterator;
    for (IReader* sub_chunk = chunk->open_chunk_iterator(chunk_iterator); sub_chunk;
         sub_chunk = chunk->open_chunk_iterator(chunk_iterator, sub_chunk))
    {
        R_ASSERT(sub_chunk->find_chunk(WAYOBJECT_CHUNK_VERSION));
        R_ASSERT(sub_chunk->r_u16() == WAYOBJECT_VERSION);
        R_ASSERT(sub_chunk->find_chunk(WAYOBJECT_CHUNK_NAME));

        shared_str patrol_name;
        sub_chunk->r_stringZ(patrol_name);
        VERIFY3(m_registry.find(patrol_name) == m_registry.end(), "Duplicated patrol path found", patrol_name.c_str());
        m_registry.emplace(
            patrol_name, &(xr_new<CPatrolPath>(patrol_name))->load_raw(level_graph, cross, game_graph, *sub_chunk)
		);
    }

    chunk->close();
}

void CPatrolPathStorage::load(IReader& stream)
{
    ZoneScoped;

    IReader* chunk = stream.open_chunk(0);
    const u32 size = chunk->r_u32();
    chunk->close();

    m_registry.clear();

    chunk = stream.open_chunk(1);
    for (u32 i = 0; i < size; ++i)
    {
        PATROL_REGISTRY::value_type pair{};

        IReader* chunk1 = chunk->open_chunk(i);
        IReader* chunk2 = chunk1->open_chunk(0);

        load_data(pair.first, *chunk2);
        chunk2->close();

        chunk2 = chunk1->open_chunk(1);
        load_data(pair.second, *chunk2);
        chunk2->close();

        chunk1->close();

        const_iterator I = m_registry.find(pair.first);
        VERIFY3(I == m_registry.end(), "Duplicated patrol path found ", pair.first.c_str());
        if (I != m_registry.end())
            Log("~ Duplicated patrol path found ", pair.first.c_str());

        pair.second->name(pair.first);

        m_registry.insert(pair);
    }

    chunk->close();
}

void CPatrolPathStorage::save(IWriter& stream)
{
    stream.open_chunk(0);
    stream.w_u32(m_registry.size());
    stream.close_chunk();

    stream.open_chunk(1);

    PATROL_REGISTRY::iterator I = m_registry.begin();
    PATROL_REGISTRY::iterator E = m_registry.end();
    for (int i = 0; I != E; ++I, ++i)
    {
        stream.open_chunk(i);

        stream.open_chunk(0);
        save_data((*I).first, stream);
        stream.close_chunk();

        stream.open_chunk(1);
        save_data((*I).second, stream);
        stream.close_chunk();

        stream.close_chunk();
    }

    stream.close_chunk();
}

const CPatrolPath* CPatrolPathStorage::add_alias_if_exist(shared_str patrol_name, shared_str duplicate_name)
{
    std::unique_lock<std::shared_mutex> lock(m_lock);
    const_iterator it = patrol_paths().find(patrol_name);
    if (it == patrol_paths().end())
        return nullptr;

    m_registry.emplace(duplicate_name, it->second );
    return it->second;
}
