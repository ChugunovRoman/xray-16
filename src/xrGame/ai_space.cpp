////////////////////////////////////////////////////////////////////////////
//  Module      : ai_space.h
//  Created     : 12.11.2003
//  Modified    : 12.11.2003
//  Author      : Dmitriy Iassenev
//  Description : AI space class
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "ui/UIThemeBridge.h"
#include "xrUICore/UITheme.h"

#include "xrAICore/Navigation/game_graph.h"
#include "xrAICore/Navigation/game_level_cross_table.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrAICore/Navigation/graph_engine.h"
#include "ef_storage.h"
#include "ai_space.h"
#include "cover_manager.h"
#include "cover_point.h"
#include "xrScriptEngine/script_engine.hpp"
#include "object_factory.h"
#include "alife_simulator.h"
#include "alife_spawn_registry.h"
#include "xrServer_Objects_ALife.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "xrServer_Objects_Alife_Smartcovers.h"
#include "xrAICore/Navigation/PatrolPath/patrol_path_storage.h"
#include "xrAICore/Navigation/PatrolPath/patrol_path.h"
#include "xrAICore/Navigation/PatrolPath/patrol_point.h"
#include "moving_objects.h"
#include <string_view>
#include <unordered_set>
#include "doors_manager.h"
#include "addon_host.h"
#include "addon_event_bus.h"
#include "addon_goap.h"
#include "addon_lua_entry.h"
#include "addon_merge.h"
#include "level_pack.h"

CAI_Space* g_ai_space;

CAI_Space& CAI_Space::GetInstance()
{
    if (!g_ai_space)
    {
        ZoneScopedN("Create AI Space");
        g_ai_space = xr_new<CAI_Space>();
        g_ai_space->init();
    }
    return *g_ai_space;
}

void CAI_Space::init()
{
    ZoneScoped;

    R_ASSERT(!m_inited);

    if (!GEnv.isDedicatedServer)
    {
        AISpaceBase::Initialize();

        m_ef_storage = xr_make_unique<CEF_Storage>();
        m_cover_manager = xr_make_unique<CCoverManager>();
        m_moving_objects = xr_make_unique<::moving_objects>();

        // Addons: discover addons and load their plugins before any Lua code runs (wiki/doc/plugins).
        gw::addons::Initialize();
        gw::InitLevelPacks(); // the location packs among the addons (10-location-packs.md), before any is mounted

        VERIFY(!GEnv.ScriptEngine);
        GEnv.ScriptEngine = xr_new<CScriptEngine>(false, true);
        // A Lua error in a merged script of the addons: the addon that gave the line (15-merge-implementation.md 5.3)
        CScriptEngine::SetErrorMessageHook(&gw::addons::DescribeMergedLuaError);
        RestartScriptEngine();
    }

    m_inited = true;
}

CAI_Space::~CAI_Space()
{
    ZoneScoped;

    if (GEnv.ScriptEngine != nullptr)
    {
        // The Lua parts of the addons end with the Lua state (the exit of the game): on_unload, Lua is still whole
        gw::addons::RunLuaUnloadEntries();
        UITheme::Clear();
        m_events_notifier.FireEvent(EVENT_SCRIPT_ENGINE_RESET);
    }

    unload();
    xr_delete(GEnv.ScriptEngine); // XXX: wrapped into try..catch(...) in vanilla source
    CScriptEngine::SetErrorMessageHook(nullptr);

    // Plugins outlive Lua: unloaded after the script engine is gone.
    gw::addons::Shutdown();
}

void CAI_Space::RegisterScriptClasses()
{
    ZoneScoped;

#ifdef DBG_DISABLE_SCRIPTS
    return;
#else
    string_path S;
    FS.update_path(S, "$game_config$", "script.ltx");
    CInifile* l_tpIniFile = xr_new<CInifile>(S);
    R_ASSERT(l_tpIniFile);
    if (!l_tpIniFile->section_exist("common"))
    {
        xr_delete(l_tpIniFile);
        return;
    }
    shared_str registrators = READ_IF_EXISTS(l_tpIniFile, r_string, "common", "class_registrators", "");
    xr_delete(l_tpIniFile);
    u32 registratorCount = _GetItemCount(registrators.c_str());
    string256 I;
    for (u32 i = 0; i < registratorCount; i++)
    {
        _GetItem(registrators.c_str(), i, I);
        luabind::functor<void> result;
        if (!GEnv.ScriptEngine->functor(I, result))
        {
            GEnv.ScriptEngine->script_log(LuaMessageType::Error, "Cannot load class registrator %s!", I);
            continue;
        }
        result(const_cast<CObjectFactory*>(&object_factory()));
    }
    // The classes of the addons ([lua] entry: <entry>.on_register_classes), after the base ones and before
    // register_script makes the table clsid. One protected call per addon: a Lua error in one does not end the game
    // (the CMake Release build defines LUABIND_NO_EXCEPTIONS - a registrator above has no such protection)
    gw::addons::RunLuaClassEntries();
#endif
}

void CAI_Space::RegisterCommandRegistrators()
{
    ZoneScoped;

#ifdef DBG_DISABLE_SCRIPTS
    return;
#else
    string_path S;
    FS.update_path(S, "$game_config$", "script.ltx");
    CInifile* l_tpIniFile = xr_new<CInifile>(S);
    R_ASSERT(l_tpIniFile);
    if (!l_tpIniFile->section_exist("common"))
    {
        xr_delete(l_tpIniFile);
        return;
    }
    shared_str registrators = READ_IF_EXISTS(l_tpIniFile, r_string, "common", "command_registrators", "");
    xr_delete(l_tpIniFile);
    u32 registratorCount = _GetItemCount(registrators.c_str());
    string256 I;
    for (u32 i = 0; i < registratorCount; i++)
    {
        _GetItem(registrators.c_str(), i, I);
        luabind::functor<void> result;
        if (!GEnv.ScriptEngine->functor(I, result))
        {
            GEnv.ScriptEngine->script_log(LuaMessageType::Error, "Cannot load command registrator %s!", I);
            continue;
        }
        result();
    }
#endif
}

void CAI_Space::LoadCommonScripts()
{
    ZoneScoped;

#ifdef DBG_DISABLE_SCRIPTS
    return;
#else
    string_path S;
    FS.update_path(S, "$game_config$", "script.ltx");
    CInifile* l_tpIniFile = xr_new<CInifile>(S);
    R_ASSERT(l_tpIniFile);
    if (!l_tpIniFile->section_exist("common"))
    {
        xr_delete(l_tpIniFile);
        return;
    }
    if (l_tpIniFile->line_exist("common", "script"))
    {
        shared_str scriptString = l_tpIniFile->r_string("common", "script");
        u32 scriptCount = _GetItemCount(scriptString.c_str());
        string256 scriptName;
        for (u32 i = 0; i < scriptCount; i++)
        {
            _GetItem(scriptString.c_str(), i, scriptName);
            GEnv.ScriptEngine->load_file(scriptName, CScriptEngine::GlobalNamespace);
        }
    }
    xr_delete(l_tpIniFile);
#endif
}

void CAI_Space::SetupScriptEngine()
{
    ZoneScoped;

    GEnv.ScriptEngine->init(xray::script_export::node::export_all, true);
    RegisterScriptClasses();
    object_factory().register_script();
    LoadCommonScripts();
    RegisterCommandRegistrators();

#ifndef MASTER_GOLD
    g_object_factory->init_spawn_data();
#endif
}

void CAI_Space::RestartScriptEngine()
{
    ZoneScoped;

    if (GEnv.ScriptEngine != nullptr)
    {
        // The Lua parts of the addons end with the old Lua state: on_unload before anything of it goes (no call
        // when no entry ran in it - the first restart has no Lua state yet)
        gw::addons::RunLuaUnloadEntries();
        UITheme::Clear();
        m_events_notifier.FireEvent(EVENT_SCRIPT_ENGINE_RESET);
    }

    SetupScriptEngine();
#ifdef DEBUG
    get_moving_objects().clear();
#endif // DEBUG

    if (GEnv.ScriptEngine != nullptr)
    {
        gw::native_ui::Publish();
        m_events_notifier.FireEvent(EVENT_SCRIPT_ENGINE_STARTED);
        gw::addons::goap::OnScriptRestart();
        gw::addons::events::Emit(gw::addons::events::EBuiltin::EngineOnScriptStart);
        // The Lua parts of the addons ([lua] entry): after their plugins saw the new Lua state, before the scripts
        // make any window (the main menu is built after this - CMainMenu::RestartScripts, ReloadUI)
        gw::addons::RunLuaEntries();
    }
}

void CAI_Space::load(LPCSTR level_name)
{
    ZoneScoped;

    VERIFY(m_game_graph);

    unload(true);

#ifdef DEBUG
    Memory.mem_compact();
    u32 mem_usage = Memory.mem_usage();
    CTimer timer;
    timer.Start();
#endif
    AISpaceBase::Load(level_name);
    if (get_alife() && m_level_graph && m_game_graph)
    {
        CTimer inputs;
        inputs.Start();
        const GameGraph::_LEVEL_ID cur_level_id = m_level_graph->level_id();
        xr_vector<CLevelGraph::SSheerClimable> climables;
        xr_vector<u32> protected_vertices;
        std::unordered_set<std::string_view> smart_prefixes;
        xr_vector<CLevelGraph::SheerGGEdge> gg_edges;

        auto add_obj_vertex = [&](CSE_ALifeDynamicObject* obj)
        {
            u32 vid = obj->m_tNodeID;
            if (!m_level_graph->valid_vertex_id(vid) && m_level_graph->valid_vertex_position(obj->o_Position))
                vid = m_level_graph->vertex_id(obj->o_Position);
            if (m_level_graph->valid_vertex_id(vid))
                protected_vertices.push_back(vid);
        };

        // The actor can trigger load before later spawn ids have entered the live registry.
        // Static navigation must not depend on registration order or the actor's current save position.
        for (const auto& pair : alife().spawns().spawns().vertices())
        {
            auto* obj = smart_cast<CSE_ALifeDynamicObject*>(&pair.second->data()->object());
            if (!obj || !m_game_graph->valid_vertex_id(obj->m_tGraphID) ||
                m_game_graph->vertex(obj->m_tGraphID)->level_id() != cur_level_id)
                continue;

            if (auto* clb = smart_cast<CSE_ALifeObjectClimable*>(obj))
            {
                Fmatrix xform;
                xform.setXYZ(clb->o_Angle);
                xform.c.set(clb->o_Position);
                for (const auto& shape : clb->shapes)
                {
                    if (shape.type != CShapeData::cfBox)
                        continue;
                    Fmatrix box;
                    box.mul_43(xform, shape.data.box);
                    const float half_height = _abs(box.i.y) + _abs(box.j.y) + _abs(box.k.y);
                    if (half_height > EPS_L)
                        climables.push_back({box.c, half_height, 0.5f});
                }
            }
            else if (auto* smart = smart_cast<CSE_ALifeSmartZone*>(obj))
            {
                if (const char* nm = smart->name_replace(); nm && nm[0])
                    smart_prefixes.emplace(nm);
                add_obj_vertex(obj);
            }
            else if (smart_cast<CSE_ALifeLevelChanger*>(obj) || smart_cast<CSE_ALifeCreatureActor*>(obj) ||
                smart_cast<CSE_SmartCover*>(obj))
            {
                add_obj_vertex(obj);
            }
        }

        const bool verify_routes = strstr(Core.Params, "-nav_verify") != nullptr;
        const GameGraph::_GRAPH_ID gg_count = m_game_graph->header().vertex_count();
        for (GameGraph::_GRAPH_ID gid = 0; gid < gg_count; ++gid)
        {
            const CGameGraph::CGameVertex* gv = m_game_graph->vertex(gid);
            if (gv->level_id() != cur_level_id)
                continue;
            const u32 lv_u = gv->level_vertex_id();
            if (!m_level_graph->valid_vertex_id(lv_u))
                continue;
            protected_vertices.push_back(lv_u);
            if (!verify_routes)
                continue;

            CGameGraph::const_iterator e, E;
            m_game_graph->begin(gid, e, E);
            for (; e != E; ++e)
            {
                const GameGraph::_GRAPH_ID next_gid = e->vertex_id();
                if (!m_game_graph->valid_vertex_id(next_gid))
                    continue;
                const CGameGraph::CGameVertex* ngv = m_game_graph->vertex(next_gid);
                if (ngv->level_id() != cur_level_id)
                    continue;
                const u32 lv_v = ngv->level_vertex_id();
                if (lv_u != lv_v && m_level_graph->valid_vertex_id(lv_v))
                    gg_edges.push_back(CLevelGraph::SheerGGEdge{lv_u, lv_v, e->distance()});
            }
        }

        // A prefix selects movement targets, but cannot by itself prove which map owns a point.
        u32 skipped = 0, recovered = 0;
        const auto is_movement_path = [&](std::string_view name)
        {
            bool matched = false;
            for (size_t split = name.find('_'); split != name.npos; split = name.find('_', split + 1))
            {
                if (name.substr(split + 1, 4) == "look" && (split + 5 == name.size() || name[split + 5] == '_'))
                    return false;
                if (!matched && split + 1 < name.size())
                    matched = smart_prefixes.count(name.substr(0, split)) != 0;
            }
            return matched;
        };

        if (m_patrol_path_storage)
        {
            for (const auto& entry : patrol_paths().patrol_paths())
            {
                const CPatrolPath* path = entry.second;
                if (!path || !entry.first.size())
                    continue;

                bool local = false, foreign = false;
                for (const auto& point : path->vertices())
                {
                    if (!point.second)
                        continue;
                    const auto gid = point.second->data().stored_game_vertex_id();
                    if (!m_game_graph->valid_vertex_id(gid))
                        continue;
                    if (m_game_graph->vertex(gid)->level_id() == cur_level_id)
                        local = true;
                    else
                        foreign = true;
                }

                const bool protect = is_movement_path(entry.first.c_str());
                if (!local)
                {
                    if (protect && !foreign)
                        skipped += u32(path->vertices().size());
                    continue;
                }

                for (const auto& point : path->vertices())
                {
                    if (!point.second)
                        continue;
                    CPatrolPoint& pt = point.second->data();
                    const auto gid = pt.stored_game_vertex_id();
                    const bool known = m_game_graph->valid_vertex_id(gid);
                    if (known && m_game_graph->vertex(gid)->level_id() != cur_level_id)
                        continue;
                    if (!known && foreign)
                    {
                        ++skipped;
                        continue;
                    }
                    const u32 vid = pt.resolve_on_level(*m_level_graph, *m_game_graph);
                    if (!m_level_graph->valid_vertex_id(vid))
                    {
                        ++skipped;
                        continue;
                    }
                    if (!known)
                        ++recovered;
                    if (protect)
                        protected_vertices.push_back(vid);
                }
            }
        }

        Msg("~ [nav] static inputs: %.2f ms, smarts=%u, patrols_recovered=%u, points_skipped=%u",
            inputs.GetElapsed_sec() * 1000.f, u32(smart_prefixes.size()), recovered, skipped);
        m_level_graph->build_sheer_wall_filter(climables, protected_vertices, gg_edges, 2.0f, 5.5f, 2.5f);
    }
    m_cover_manager->compute_static_cover();
    m_moving_objects->on_level_load();

    m_doors_manager.reset(xr_new<::doors::manager>(level_graph().header().box()));

#ifdef DEBUG
    Msg("* Loading ai space is successfully completed (%.3fs, %7.3f Mb)", timer.GetElapsed_sec(),
        float(Memory.mem_usage() - mem_usage) / 1048576.0);
#endif
}

void CAI_Space::unload(bool reload)
{
    if (GEnv.isDedicatedServer)
        return;

    ZoneScoped;

    GEnv.ScriptEngine->unload();
    m_doors_manager.reset(nullptr);
    AISpaceBase::Unload(reload);
}

void CAI_Space::set_alife(CALifeSimulator* alife_simulator)
{
    VERIFY((!m_alife_simulator && alife_simulator) || (m_alife_simulator && !alife_simulator));
    m_alife_simulator = alife_simulator;

    VERIFY(!alife_simulator || !m_game_graph);
    if (alife_simulator)
        return;
    SetGameGraph(nullptr);
}

bool CAI_Space::Unsubscribe(CEventNotifierCallback::CID cid, EEventID event_id)
{
    return m_events_notifier.UnregisterCallback(cid, event_id);
}
