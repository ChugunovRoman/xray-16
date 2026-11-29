#pragma once

#include "xrCore/xrCore.h"

#ifdef XRAY_STATIC_BUILD
#   define XRAICORE_API
#else
#   ifdef XRAICORE_EXPORTS
#      define XRAICORE_API XR_EXPORT
#   else
#      define XRAICORE_API XR_IMPORT
#   endif
#endif

class CGameGraph;
class CGameLevelCrossTable;
class CLevelGraph;
class CGraphEngine;
class CPatrolPathStorage;

class XRAICORE_API AISpaceBase
{
protected:
    CGameGraph* m_game_graph = nullptr; // not owned by AISpaceBase
    CLevelGraph* m_level_graph = nullptr;
    CGraphEngine* m_graph_engine = nullptr;
    CPatrolPathStorage* m_patrol_path_storage = nullptr;

protected:
    AISpaceBase();
    void Load(const char* levelName);
    void Unload(bool reload);
    void Initialize();
    void Validate(u32 levelId) const;
    void patrol_path_storage_raw(IReader& stream);
    void patrol_path_storage(IReader& stream);
    void patrol_path_storage_clear();
    // [GW] the patrol paths of the ltx files of [gw_patrol_files] (system.ltx, DLTX of the addons): called by the ALife
    // spawn registry once the game graph is there (plans/mode_level_editor/01-plan.md, R3-A)
    void patrol_paths_load_ltx_files();
    void SetGameGraph(CGameGraph* gameGraph);

public:
    // [GW] runtime patrol paths (plans/mode_level_editor/01-plan.md, R3): the sections [patrol@<level>@<name>] of an
    // ini (the format of way_*.ltx: points, <p>:name, <p>:position, <p>:flags, <p>:links, <p>:level_vertex_id,
    // <p>:game_vertex_id). replace - a runtime path of the same name is replaced. added - the names of the paths taken
    // (as the registry has them). from_file - the paths of [gw_patrol_files] (Lua cannot replace / remove them).
    // Returns how many paths were added
    u32 patrol_paths_load_ini(const CInifile& ini, pcstr source, bool replace, xr_vector<shared_str>* added = nullptr,
        bool from_file = false);
    bool patrol_path_remove(pcstr name);
    bool patrol_path_is_runtime(pcstr name) const;

public:
    virtual ~AISpaceBase();
    inline CGameGraph& game_graph() const;
    inline CGameGraph* get_game_graph() const;
    inline CLevelGraph& level_graph() const;
    inline const CLevelGraph* get_level_graph() const;
    const CGameLevelCrossTable& cross_table() const;
    const CGameLevelCrossTable* get_cross_table() const;
    inline const CPatrolPathStorage& patrol_paths() const;
    inline CGraphEngine& graph_engine() const;
    inline CGraphEngine* get_graph_engine() const;
};

inline CGameGraph& AISpaceBase::game_graph() const
{
    VERIFY(m_game_graph);
    return *m_game_graph;
}

inline CGameGraph* AISpaceBase::get_game_graph() const { return m_game_graph; }
inline CLevelGraph& AISpaceBase::level_graph() const
{
    VERIFY(m_level_graph);
    return *m_level_graph;
}

inline const CLevelGraph* AISpaceBase::get_level_graph() const { return m_level_graph; }
inline CGraphEngine& AISpaceBase::graph_engine() const
{
    VERIFY(m_graph_engine);
    return *m_graph_engine;
}

inline CGraphEngine* AISpaceBase::get_graph_engine() const { return m_graph_engine; }

inline const CPatrolPathStorage& AISpaceBase::patrol_paths() const
{
    VERIFY(m_patrol_path_storage);
    return *m_patrol_path_storage;
}
