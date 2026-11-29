////////////////////////////////////////////////////////////////////////////
//	Module 		: patrol_path_storage.h
//	Created 	: 15.06.2004
//  Modified 	: 15.06.2004
//	Author		: Dmitriy Iassenev
//	Description : Patrol path storage
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "Common/object_interfaces.h"
#include "xrCore/Containers/AssociativeVector.hpp"
#include "xrCore/xrstring.h"

#include <shared_mutex>

class CPatrolPath;
class CLevelGraph;
class CGameLevelCrossTable;
class CGameGraph;

class XRAICORE_API CPatrolPathStorage : public ISerializable
{
private:
    typedef ISerializable inherited;

public:
    typedef AssociativeVector<shared_str, CPatrolPath*> PATROL_REGISTRY;
    typedef PATROL_REGISTRY::iterator iterator;
    typedef PATROL_REGISTRY::const_iterator const_iterator;

protected:
    PATROL_REGISTRY m_registry;
    // [GW] paths added by Lua after the load (level.patrol_paths_load): Lua may replace and remove them.
    // plans/mode_level_editor/01-plan.md
    xr_vector<shared_str> m_runtime;
    // [GW] paths of the ltx files of [gw_patrol_files]: added after the spawn too, but owned by the configs - Lua can
    // neither replace nor remove them (they are not in m_runtime)
    xr_vector<shared_str> m_file;
    // [GW] removed / replaced runtime paths: a patrol manager may still hold a pointer, they live until the storage dies
    // (the storage is built again on every load of the spawn / a save, the destructor frees them)
    xr_vector<CPatrolPath*> m_retired;
    bool m_retired_warned = false;
    // [GW] the registry may change while the game runs (runtime paths, aliases of smart terrain tasks): lookups are
    // shared, changes exclusive
    mutable std::shared_mutex m_lock;

    // [GW] keeps a removed / replaced path until the storage dies (the caller holds m_lock exclusively)
    void retire(CPatrolPath* path);

public:
    IC CPatrolPathStorage();
    virtual ~CPatrolPathStorage();
    virtual void load(IReader& stream);
    virtual void save(IWriter& stream);

public:
    void load_raw(const CLevelGraph* level_graph, const CGameLevelCrossTable* cross, const CGameGraph* game_graph,
        IReader& stream);
    IC const CPatrolPath* path(shared_str patrol_name, bool no_assert = false) const;
    IC const PATROL_REGISTRY& patrol_paths() const;

    const CPatrolPath* add_alias_if_exist(shared_str patrol_name, shared_str duplicate_name);

    // [GW] a path made at runtime. The storage owns it when the call succeeds. A name of a path of the spawn or of
    // [gw_patrol_files] is refused; a runtime path of the same name is replaced only with replace = true (the old one
    // is retired, not deleted). from_file - a path of [gw_patrol_files]: never replaced, it never replaces, not
    // runtime. false - the path is not taken (the caller deletes it)
    bool add_path(shared_str patrol_name, CPatrolPath* path, bool replace, bool from_file = false);
    // [GW] removes a runtime path (a path of the spawn or of [gw_patrol_files] is never removed); the path is
    // retired, not deleted
    bool remove_path(shared_str patrol_name);
    bool is_runtime(shared_str patrol_name) const;
    bool is_from_file(shared_str patrol_name) const;
};

#include "xrAICore/Navigation/PatrolPath/patrol_path_storage_inline.h"
