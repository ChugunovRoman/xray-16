#include "pch.hpp"
#include "AISpaceBase.hpp"
#include "Common/GUID.hpp"
#include "Navigation/game_graph.h"
#include "Navigation/level_graph.h"
#include "Navigation/PatrolPath/patrol_path_storage.h"
#include "Navigation/PatrolPath/patrol_path.h"
#include "Navigation/PatrolPath/patrol_point.h"
#include "Navigation/graph_engine.h"
#include "Navigation/ai_graph_engine_cvars.h"
#include "Navigation/ai_graph_engine_epoch.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

#include <cstring>

namespace
{
void log_ai_guid(pcstr label, const xrGUID& g)
{
    Msg("    %s: %016llx:%016llx", label, static_cast<unsigned long long>(g.g[0]),
        static_cast<unsigned long long>(g.g[1]));
}

// [GW] patrol paths of ltx (plans/mode_level_editor/01-plan.md, R3)
constexpr pcstr kPatrolSectionPrefix = "patrol@";
constexpr pcstr kPatrolFilesSection = "gw_patrol_files";

pcstr patrol_value(CInifile::Sect& sect, pcstr key)
{
    pcstr value = nullptr;
    return sect.line_exist(key, &value) ? value : nullptr;
}

pcstr patrol_point_value(CInifile::Sect& sect, pcstr point, pcstr field)
{
    string256 key;
    xr_sprintf(key, "%s:%s", point, field);
    return patrol_value(sect, key);
}

bool patrol_read_vector(pcstr value, Fvector& v)
{
    return value && sscanf(value, " %f , %f , %f", &v.x, &v.y, &v.z) == 3;
}

// The game vertex of the level nearest to the position (by the level points of the game graph)
GameGraph::_GRAPH_ID patrol_nearest_game_vertex(const CGameGraph& graph, GameGraph::_LEVEL_ID level, const Fvector& p)
{
    GameGraph::_GRAPH_ID best = GameGraph::_GRAPH_ID(-1);
    float best_d = flt_max;
    for (u32 i = 0, n = graph.header().vertex_count(); i < n; ++i)
    {
        const GameGraph::CGameVertex* v = graph.vertex(i);
        if (v->level_id() != level)
            continue;
        const float d = v->level_point().distance_to_sqr(p);
        if (d < best_d)
        {
            best_d = d;
            best = GameGraph::_GRAPH_ID(i);
        }
    }
    return best;
}

// One [patrol@<level>@<name>] section -> a new path (the caller owns it) or nullptr (the reason is in the log).
// current_level - the level of the loaded level graph (u32(-1) - none)
CPatrolPath* patrol_make_path(
    CInifile::Sect& sect, const CGameGraph& graph, u32 current_level, pcstr source, shared_str& name_out)
{
    // the name and the level: the keys name / level or the parts of the section name. The ini parser has made the
    // section name lower case (CInifile::Load), so a name of the section is lower case; the key name keeps its case.
    // The caller gets the real name back (patrol_paths_load_ini, added) - Lua must not guess it
    xr_string rest = sect.Name.c_str() + xr_strlen(kPatrolSectionPrefix);
    xr_string level_name, path_name;
    const size_t at = rest.rfind('@');
    if (at == xr_string::npos)
        path_name = rest;
    else
    {
        level_name = rest.substr(0, at);
        path_name = rest.substr(at + 1);
    }
    if (pcstr v = patrol_value(sect, "name"))
        path_name = v;
    if (pcstr v = patrol_value(sect, "level"))
        level_name = v;
    if (path_name.empty())
    {
        Msg("! [GW] patrol path [%s] of %s: no name - skipped", sect.Name.c_str(), source);
        return nullptr;
    }
    const GameGraph::SLevel* level = level_name.empty() ? nullptr : graph.header().level(level_name.c_str(), true);
    if (!level)
    {
        Msg("! [GW] patrol path [%s] of %s: the level [%s] is not in the game graph - skipped", path_name.c_str(),
            source, level_name.c_str());
        return nullptr;
    }
    pcstr list = patrol_value(sect, "points");
    const int count = list ? _GetItemCount(list) : 0;
    if (count <= 0)
    {
        Msg("! [GW] patrol path [%s] of %s: no points - skipped", path_name.c_str(), source);
        return nullptr;
    }

    xr_vector<xr_string> ids; // the ids of the points in the section (p0, p1, ...): the links name them
    ids.reserve(count);
    CPatrolPath* path = xr_new<CPatrolPath>(shared_str(path_name.c_str()));
    bool any_links = false;
    for (int i = 0; i < count; ++i)
    {
        string256 id;
        _GetItem(list, i, id);
        Fvector pos;
        if (!patrol_read_vector(patrol_point_value(sect, id, "position"), pos))
        {
            Msg("! [GW] patrol path [%s] of %s: the point [%s] has no \"x, y, z\" position - skipped",
                path_name.c_str(), source, id);
            xr_delete(path);
            return nullptr;
        }
        pcstr point_name = patrol_point_value(sect, id, "name");
        pcstr flags_text = patrol_point_value(sect, id, "flags");
        pcstr lvid_text = patrol_point_value(sect, id, "level_vertex_id");
        pcstr gvid_text = patrol_point_value(sect, id, "game_vertex_id");
        const u32 flags = flags_text ? u32(strtoul(flags_text, nullptr, 0)) : 0;
        // the level vertex of the ltx is only a hint: a stale one is found again by the position on the level
        u32 lvid = lvid_text ? u32(strtoul(lvid_text, nullptr, 0)) : u32(-1);
        GameGraph::_GRAPH_ID gvid = gvid_text ? GameGraph::_GRAPH_ID(strtoul(gvid_text, nullptr, 0)) :
                                                GameGraph::_GRAPH_ID(-1);
        // the game vertex is explicit only when it is given and lies on the level of the path
        const bool gvid_explicit =
            gvid_text && graph.valid_vertex_id(gvid) && graph.vertex(gvid)->level_id() == level->id();
        if (!gvid_explicit)
            gvid = patrol_nearest_game_vertex(graph, level->id(), pos);
        if (!graph.valid_vertex_id(gvid))
        {
            Msg("! [GW] patrol path [%s] of %s: the level [%s] has no game vertices - skipped", path_name.c_str(),
                source, level_name.c_str());
            xr_delete(path);
            return nullptr;
        }
        // no level vertex in the ltx: take the one of the game vertex. The offline ALife of a level that is not
        // loaded feeds the stored id as is (CPatrolPoint::level_vertex_id), so it must be a vertex of that level;
        // on the loaded level the point is remapped by its position anyway. A level vertex of the ltx without an
        // explicit game vertex cannot be checked for a level that is not loaded: the one of the nearest game vertex is
        // taken instead (an explicit pair game_vertex_id + level_vertex_id is kept as it is)
        if (!lvid_text || (!gvid_explicit && u32(level->id()) != current_level))
            lvid = graph.vertex(gvid)->level_vertex_id();
        path->add_vertex(CPatrolPoint(path, pos, flags, shared_str(point_name ? point_name : id), lvid, gvid), u32(i));
        ids.push_back(id);
        if (patrol_point_value(sect, id, "links"))
            any_links = true;
    }

    // links: "p1(1), p2(0.5)" - the id of a point and the probability; no links at all - a chain in the order
    for (int i = 0; i < count; ++i)
    {
        if (!any_links)
        {
            if (i + 1 < count)
                path->add_edge(u32(i), u32(i + 1), 1.f);
            continue;
        }
        pcstr links = patrol_point_value(sect, ids[i].c_str(), "links");
        const int n = links ? _GetItemCount(links) : 0;
        for (int k = 0; k < n; ++k)
        {
            string256 item;
            _GetItem(links, k, item);
            float probability = 1.f;
            if (char* open = strchr(item, '('))
            {
                *open = 0;
                probability = float(atof(open + 1));
            }
            _Trim(item);
            const auto it = std::find(ids.begin(), ids.end(), xr_string(item));
            if (it == ids.end())
            {
                Msg("! [GW] patrol path [%s] of %s: the link [%s] of the point [%s] is not a point of the path",
                    path_name.c_str(), source, item, ids[i].c_str());
                continue;
            }
            const u32 to = u32(it - ids.begin());
            if (path->vertex(u32(i))->edge(to))
                continue; // a repeated link: a second edge to the same point breaks the graph (VERIFY in add_edge)
            path->add_edge(u32(i), to, probability);
        }
    }
    name_out = shared_str(path_name.c_str());
    return path;
}
} // namespace

AISpaceBase::AISpaceBase() { GEnv.AISpace = this; }
AISpaceBase::~AISpaceBase()
{
    xr_delete(m_patrol_path_storage);
    xr_delete(m_graph_engine);
    ++g_ai_graph_engine_epoch;
    VERIFY(!m_game_graph);
    GEnv.AISpace = nullptr;
}

void AISpaceBase::Load(const char* levelName)
{
    ZoneScoped;
    const CGameGraph::SLevel& currentLevel = game_graph().header().level(levelName);
    m_level_graph = xr_new<CLevelGraph>();
    game_graph().set_current_level(currentLevel.id());
    {
        // 35 (plans/optimization_mt/33-level-path.md, journal; always on since 2026-10-18): the cross table out of the
        // mapped all.spawn
        CTimer copy_timer;
        copy_timer.Start();
        const bool copied = game_graph().copy_cross_table_to_memory();
        const u32 cells = cross_table().header().level_vertex_count();
        if (copied)
            Msg("* [GW] AI level[%s]: cross table in memory, %u vertices, %.1f MB, %.1f ms", levelName, cells,
                double(cells) * sizeof(CGameLevelCrossTable::CCell) / (1024.0 * 1024.0),
                copy_timer.GetElapsed_sec() * 1000.f);
        else
            Msg("! [GW] AI level[%s]: cross table copy: the cross table (%u vertices) is shorter in the file, read "
                "from the mapped file", levelName, cells);
    }
    auto& crossHeader = cross_table().header();
    auto& levelHeader = level_graph().header();
    auto& gameHeader = game_graph().header();

    // [GW] diagnostics: vertex counts of the actually loaded AI files,
    // helps to spot a gamedata/patch mismatch from a player log
    Msg("~ [GW] AI level[%s]: level.ai vertices[%u], game.graph vertices[%u], cross table vertices[%u]", levelName,
        levelHeader.vertex_count(), u32(gameHeader.vertex_count()), crossHeader.level_vertex_count());

    const bool ignore_guid_mismatch = Core.Params && strstr(Core.Params, "-ignore_ai_cross_guid");

    if (crossHeader.level_guid() != levelHeader.guid())
    {
        Msg("! AISpaceBase::Load(\"%s\"): cross_table.level_guid != level_graph.guid (rebuild level AI / game.graph).",
            levelName);
        log_ai_guid("cross_table.level_guid", crossHeader.level_guid());
        log_ai_guid("level_graph.guid      ", levelHeader.guid());
        if (!ignore_guid_mismatch)
            R_ASSERT2(false, "cross_table doesn't correspond to the AI-map");
        else
            Msg("! Continuing with -ignore_ai_cross_guid; pathfinding may be wrong.");
    }

    if (crossHeader.game_guid() != gameHeader.guid())
    {
        Msg("! AISpaceBase::Load(\"%s\"): cross_table.game_guid != game_graph.guid.", levelName);
        log_ai_guid("cross_table.game_guid", crossHeader.game_guid());
        log_ai_guid("game_graph.guid       ", gameHeader.guid());
        if (!ignore_guid_mismatch)
            R_ASSERT2(false, "graph doesn't correspond to the cross table");
        else
            Msg("! Continuing with -ignore_ai_cross_guid; pathfinding may be wrong.");
    }

    u32 vertexCount = _max(gameHeader.vertex_count(), levelHeader.vertex_count());
    m_graph_engine = xr_new<CGraphEngine>(vertexCount);
    ++g_ai_graph_engine_epoch;

    if (currentLevel.guid() != levelHeader.guid())
    {
        Msg("! AISpaceBase::Load(\"%s\"): game graph level entry GUID != level_graph.guid.", levelName);
        log_ai_guid("game graph SLevel.guid", currentLevel.guid());
        log_ai_guid("level_graph.guid      ", levelHeader.guid());
        if (!ignore_guid_mismatch)
            R_ASSERT2(false, "graph doesn't correspond to the AI-map");
        else
            Msg("! Continuing with -ignore_ai_cross_guid; pathfinding may be wrong.");
    }
    if (!xr_strcmp(currentLevel.name(), levelName))
        Validate(currentLevel.id());
    level_graph().level_id(currentLevel.id());
}

void AISpaceBase::Unload(bool reload)
{
    if (GEnv.isDedicatedServer)
        return;
    xr_delete(m_graph_engine);
    ++g_ai_graph_engine_epoch;
    xr_delete(m_level_graph);
    if (!reload && m_game_graph)
    {
        m_graph_engine = xr_new<CGraphEngine>(game_graph().header().vertex_count());
        ++g_ai_graph_engine_epoch;
    }
}

void AISpaceBase::Initialize()
{
    if (GEnv.isDedicatedServer)
        return;
    VERIFY(!m_graph_engine);
    m_graph_engine = xr_new<CGraphEngine>(1024);
    ++g_ai_graph_engine_epoch;
    VERIFY(!m_patrol_path_storage);
    m_patrol_path_storage = xr_new<CPatrolPathStorage>();
}

void AISpaceBase::Validate(u32 levelId) const
{
#ifdef DEBUG
    VERIFY(level_graph().header().vertex_count() == cross_table().header().level_vertex_count());
    for (GameGraph::_GRAPH_ID i = 0, n = game_graph().header().vertex_count(); i < n; i++)
    {
        const GameGraph::CGameVertex& vertex = *game_graph().vertex(i);
        if (levelId != vertex.level_id())
            continue;
        u32 vid = vertex.level_vertex_id();
        if (!level_graph().valid_vertex_id(vid) || cross_table().vertex(vid).game_vertex_id() != i ||
            !level_graph().inside(vid, vertex.level_point()))
        {
            Msg("! Graph doesn't correspond to the cross table");
            R_ASSERT2(false, "Graph doesn't correspond to the cross table");
        }
    }
    // Msg("death graph point id : %d", cross_table().vertex(455236).game_vertex_id());
    for (u32 i = 0, n = game_graph().header().vertex_count(); i < n; i++)
    {
        if (levelId != game_graph().vertex(i)->level_id())
            continue;
        CGameGraph::const_spawn_iterator it, end;
        game_graph().begin_spawn(i, it, end);
        // Msg("vertex [%d] has %d death points", i, game_graph().vertex(i)->death_point_count());
        for (; it != end; it++)
            VERIFY(cross_table().vertex(it->level_vertex_id()).game_vertex_id() == i);
    }
// Msg("* Graph corresponds to the cross table");
#endif
}

void AISpaceBase::patrol_path_storage_raw(IReader& stream)
{
    if (GEnv.isDedicatedServer)
        return;
    ZoneScoped;
    xr_delete(m_patrol_path_storage);
    m_patrol_path_storage = xr_new<CPatrolPathStorage>();
    m_patrol_path_storage->load_raw(get_level_graph(), get_cross_table(), get_game_graph(), stream);

    if (Core.Params && strstr(Core.Params, "-log_patrol_paths"))
    {
        Msg("* Dumping patrol paths for level:");

        for (const auto& [pathName, path] : m_patrol_path_storage->patrol_paths())
        {
            Msg("  [path] %s", pathName.c_str());

            for (const auto& [vertexId, vertex] : path->vertices())
            {
                const CPatrolPoint& point = vertex->data();

                Msg("    [point] %s id=%u pos=(%f,%f,%f) flags=%u lvl_vtx=%u game_vtx=%u",
                    point.name().c_str(),
                    vertex->vertex_id(),
                    VPUSH(point.position()),
                    point.flags(),
                    point.level_vertex_id(),
                    point.game_vertex_id());

                for (const auto& edge : vertex->edges())
                {
                    Msg("      [link] -> target_id=%u weight=%f", edge.vertex_id(), edge.weight());
                }
            }
        }
    }
}

void AISpaceBase::patrol_path_storage(IReader& stream)
{
    if (GEnv.isDedicatedServer)
        return;
    ZoneScoped;
    xr_delete(m_patrol_path_storage);
    m_patrol_path_storage = xr_new<CPatrolPathStorage>();
    m_patrol_path_storage->load(stream);

    if (Core.Params && strstr(Core.Params, "-log_patrol_paths"))
    {
        Msg("* Dumping patrol paths for level (ALife/spawn):");

        for (const auto& [pathName, path] : m_patrol_path_storage->patrol_paths())
        {
            Msg("  [path] %s", pathName.c_str());

            for (const auto& [vertexId, vertex] : path->vertices())
            {
                const CPatrolPoint& point = vertex->data();

                Msg("    [point] %s id=%u pos=(%f,%f,%f) flags=%u lvl_vtx=%u game_vtx=%u",
                    point.name().c_str(),
                    vertex->vertex_id(),
                    VPUSH(point.position()),
                    point.flags(),
                    point.level_vertex_id(),
                    point.game_vertex_id());

                for (const auto& edge : vertex->edges())
                {
                    Msg("      [link] -> target_id=%u weight=%f", edge.vertex_id(), edge.weight());
                }
            }
        }
    }
}

void AISpaceBase::patrol_path_storage_clear()
{
    if (GEnv.isDedicatedServer)
        return;
    ZoneScoped;
    xr_delete(m_patrol_path_storage);
    m_patrol_path_storage = xr_new<CPatrolPathStorage>();
}

u32 AISpaceBase::patrol_paths_load_ini(
    const CInifile& ini, pcstr source, bool replace, xr_vector<shared_str>* added_names, bool from_file)
{
    if (!m_patrol_path_storage || !m_game_graph)
    {
        Msg("! [GW] patrol paths of %s: no game graph yet - not loaded", source ? source : "?");
        return 0;
    }
    u32 added = 0;
    const size_t prefix = xr_strlen(kPatrolSectionPrefix);
    const u32 current_level = m_level_graph ? u32(m_level_graph->level_id()) : u32(-1);
    for (CInifile::Sect* sect : ini.sections())
    {
        if (!sect || !sect->Name.size() || strncmp(sect->Name.c_str(), kPatrolSectionPrefix, prefix) != 0)
            continue;
        shared_str name;
        CPatrolPath* path = patrol_make_path(*sect, game_graph(), current_level, source ? source : "?", name);
        if (!path)
            continue;
        if (!m_patrol_path_storage->add_path(name, path, replace, from_file))
        {
            pcstr owner = m_patrol_path_storage->is_from_file(name) ? "a path of [gw_patrol_files]" :
                m_patrol_path_storage->is_runtime(name)             ? "another runtime path" :
                                                                      "a path of the spawn";
            Msg("! [GW] patrol path [%s] of %s: the name is taken by %s - skipped", name.c_str(), source ? source : "?",
                owner);
            xr_delete(path);
            continue;
        }
        if (added_names)
            added_names->push_back(name);
        ++added;
    }
    return added;
}

void AISpaceBase::patrol_paths_load_ltx_files()
{
    if (GEnv.isDedicatedServer || !pSettings || !pSettings->section_exist(kPatrolFilesSection))
        return;
    ZoneScoped;
    // every key of the section is a list of files (from $game_config$): an addon adds its own key by DLTX
    xr_set<xr_string> done;
    const CInifile::Sect& files = pSettings->r_section(kPatrolFilesSection);
    for (const CInifile::Item& item : files.Data)
    {
        pcstr list = item.second.c_str();
        const int count = list ? _GetItemCount(list) : 0;
        for (int i = 0; i < count; ++i)
        {
            string_path file;
            _GetItem(list, i, file);
            if (!file[0] || !done.insert(xr_string(file)).second)
                continue;
            string_path full;
            if (!FS.exist(full, "$game_config$", file))
            {
                Msg("! [GW] patrol paths: no file [%s] (key [%s] of [%s])", file, item.first.c_str(),
                    kPatrolFilesSection);
                continue;
            }
            CInifile ini(full, true, true, false);
            // from_file: Lua can neither replace nor remove these paths
            const u32 added = patrol_paths_load_ini(ini, file, false, nullptr, true);
            Msg("* [GW] patrol paths: %u path(s) of [%s]", added, file);
        }
    }
}

bool AISpaceBase::patrol_path_remove(pcstr name)
{
    if (!m_patrol_path_storage || !name || !*name)
        return false;
    const shared_str key(name);
    if (m_patrol_path_storage->remove_path(key))
        return true;
    // only a runtime path of Lua is removed: a path of a file or of the spawn stays
    if (m_patrol_path_storage->is_from_file(key))
        Msg("! [GW] level.patrol_path_remove: [%s] is a path of [gw_patrol_files] - not removed", name);
    else if (m_patrol_path_storage->path(key, true))
        Msg("! [GW] level.patrol_path_remove: [%s] is a path of the spawn - not removed", name);
    return false;
}

bool AISpaceBase::patrol_path_is_runtime(pcstr name) const
{
    return m_patrol_path_storage && name && m_patrol_path_storage->is_runtime(shared_str(name));
}

void AISpaceBase::SetGameGraph(CGameGraph* gameGraph)
{
    if (gameGraph)
    {
        VERIFY(!m_game_graph);
        {
            // 36 (plans/optimization_mt/33-level-path.md, journal; always on since 2026-10-18): the game graph out of the mapped all.spawn. Here,
            // before it is published: its creator (CALifeSpawnRegistry::load) has read only the header so far, nobody
            // holds a vertex pointer into the mapped stream yet.
            CTimer copy_timer;
            copy_timer.Start();
            size_t bytes = 0;
            bool copied;
            {
                PERF_SCOPE(ai_game_graph_copy);
                copied = gameGraph->copy_to_memory(bytes);
            }
            if (copied)
            {
                Msg("* [GW] AI: game graph in memory, %u vertices, %u edges, %u death points, %.1f MB, %.1f ms",
                    u32(gameGraph->header().vertex_count()), gameGraph->header().edge_count(),
                    gameGraph->header().death_point_count(), double(bytes) / (1024.0 * 1024.0),
                    copy_timer.GetElapsed_sec() * 1000.f);
#if XR_PERF_METRICS
                xray::perf::SetGauge(xray::perf::Metric::ai_game_graph_copy_kb, s64(bytes / 1024));
#endif
            }
            else
                Msg("! [GW] AI: game graph copy: the game graph (%.1f MB) is shorter in the file, read from the "
                    "mapped file", double(bytes) / (1024.0 * 1024.0));
        }
        m_game_graph = gameGraph;
        xr_delete(m_graph_engine);
        ++g_ai_graph_engine_epoch;
        m_graph_engine = xr_new<CGraphEngine>(game_graph().header().vertex_count());
        ++g_ai_graph_engine_epoch;
    }
    else
    {
        VERIFY(m_game_graph);
        m_game_graph = nullptr;
#if XR_PERF_METRICS
        xray::perf::SetGauge(xray::perf::Metric::ai_game_graph_copy_kb, 0); // 36: the copy goes with its graph
#endif
        xr_delete(m_graph_engine);
        ++g_ai_graph_engine_epoch;
    }
}

const CGameLevelCrossTable& AISpaceBase::cross_table() const { return game_graph().cross_table(); }
const CGameLevelCrossTable* AISpaceBase::get_cross_table() const { return &game_graph().cross_table(); }
