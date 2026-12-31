////////////////////////////////////////////////////////////////////////////
//	Module 		: level_script.cpp
//	Created 	: 28.06.2004
//  Modified 	: 28.06.2004
//	Author		: Dmitriy Iassenev
//	Description : Level script export
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "MutantEvolution.h"
#include "MutantEvolutionGod.h"
#include "CommandMode.h"
#include "Level.h"
#include "Actor.h"
#include "ActorCondition.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"
#include "xrAICore/Navigation/PatrolPath/patrol_path_storage.h"
#include "xrServer.h"
#include "client_spawn_manager.h"
#include "xrEngine/IGame_Persistent.h"
#include "game_cl_base.h"
#include "UIGameCustom.h"
#include "ui/UIDialogWnd.h"
#include "date_time.h"
#include "ai_space.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrAICore/Navigation/game_level_cross_table.h"
#include "xrPhysics/PHCommander.h"
#include "xrPhysics/PHScriptCall.h"
#include "xrScriptEngine/script_engine.hpp"
#include "game_cl_single.h"
#include "game_sv_single.h"
#include "map_manager.h"
#include "xrCore/Threading/ScopeLock.hpp"
#include "map_spot.h"
#include "map_location.h"
#include "alife_simulator.h"
#include "alife_time_manager.h"
#include "alife_time_skip.h"
#include "ui/UIGameTutorial.h"
#include "ui/UIInventoryUtilities.h"
#include "alife_object_registry.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "HUDManager.h"
#include "raypick.h"
#include "level_preview_model.h"
#include "level_world_draw.h"
#include "addon_api_world.h"
#include "addon_host.h"
#include "ui/UIMainIngameWnd.h"
#include "UIZoneMap.h"
#include "xrCDB/xr_collide_defs.h"
#include "xrCDB/xrCDB_ray_filter.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "cover_point.h"
#include "ai/zone_tactics/squad_coordinator.h"
#include "ai/zone_tactics/combat_positions.h"
#include "entity_alive.h"
#include "npc_cpp_profile.h"
#include "ai/zone_tactics/temporary_cover.h"
#include "ai/zone_tactics/position_reservations.h"
#include "ai/zone_tactics/geometry_cache.h"
#include "ai/zone_tactics/obstacle_scan.h"
#include "xrMaterialSystem/GameMtlRayFilter.h"
#include "xrNetServer/NET_Messages.h"
#include "bodycam_motion.h"
#include "WeaponKnife.h"
#include "WeaponAmmo.h"
#include "PDA.h"
#include "xrEngine/StringTable/StringTable.h"

// Read-only view of the actual active weapon. No inferred reload duration or ammunition deltas.
static luabind::object aurelius_hud_state(lua_State* L)
{
    luabind::object result = luabind::newtable(L);
    result["visible"] = false;
    result["weapon_id"] = -1;
    result["capacity"] = 0;
    result["contacts"] = 0;
    result["enemies"] = 0;
    // The UI can still tick while a level change is retiring the old actor/inventory.
    if (!g_pGameLevel || !g_pGameLevel->bReady || load_screen_renderer.IsActive() || !g_loading_events.empty())
        return result;
    auto* actor = smart_cast<CActor*>(Level().CurrentViewEntity());
    if (!actor || actor->getDestroy() || !actor->g_Alive()) return result;
    result["visible"] = aurelius_hud_active() && !gw_bodycam_motion::hud_active()
        && CurrentGameUI() && CurrentGameUI()->GameIndicatorsShown();
    u32 contacts = 0, enemies = 0;
    if (auto* pda = actor->GetPDA()) pda->AureliusContacts(actor, contacts, enemies);
    result["contacts"] = contacts;
    result["enemies"] = enemies;
    auto* weapon = smart_cast<CWeapon*>(actor->inventory().ActiveItem());
    if (!weapon || smart_cast<CWeaponKnife*>(weapon) || weapon->GetAmmoMagSize() <= 0 || weapon->m_ammoType >= weapon->m_ammoTypes.size()) return result;
    shared_str section = weapon->m_ammoTypes[weapon->m_ammoType];
    if (!weapon->m_magazine.empty() && weapon->m_magazine.back().m_ammoSect.size()) section = weapon->m_magazine.back().m_ammoSect;
    if (!section.size() || !pSettings->section_exist(section)) return result;
    u32 reserve = 0;
    for (auto* item : actor->inventory().m_all)
    {
        auto* ammo = smart_cast<CWeaponAmmo*>(item);
        const auto& types = weapon->m_ammoTypes;
        if (ammo && std::find(types.begin(), types.end(), ammo->cNameSect()) != types.end())
            reserve += ammo->m_boxCurr;
    }
    pcstr name = pSettings->read_if_exists<pcstr>(section.c_str(), "inv_name_short", "");
    if (!name[0]) name = pSettings->read_if_exists<pcstr>(section.c_str(), "inv_name", section.c_str());
    result["weapon_id"] = weapon->ID();
    result["clip"] = weapon->GetAmmoElapsed();
    result["capacity"] = weapon->GetAmmoMagSize();
    result["reserve"] = reserve;
    result["ammo_section"] = section.c_str();
    result["caliber"] = CStringTable().translate(name).c_str();
    result["fire_mode"] = weapon->GetCurrentFireMode();
    const bool reload = weapon->GetState() == CWeapon::eReload;
    const u32 start = reload ? weapon->CurrentHudMotionStartTime() : 0;
    const u32 end = reload ? weapon->CurrentHudMotionEndTime() : 0;
    result["reloading"] = reload;
    result["reload_start_ms"] = start;
    result["reload_end_ms"] = end;
    result["reload_progress"] = end > start ? clampr(float(Device.dwTimeGlobal - start) / float(end - start), 0.f, 1.f) : 0.f;
    result["shot_sequence"] = weapon->m_aureliusShotSequence;
    return result;
}

LPCSTR command_line() { return Core.Params; }
// Private gameplay bridges, separate from the public Plugin API.
static luabind::object survival_traits_state(lua_State* L)
{
    luabind::object result = luabind::newtable(L);
    if (g_actor && !g_actor->getDestroy()) result["alcohol"] = g_actor->conditions().GetAlcohol();
    return result;
}
static void survival_traits_set(float sprint_cost, float restore, bool pistol_only, bool panic)
{
    CActorCondition::SetSurvivalDefaults(sprint_cost, restore, pistol_only, panic);
    if (g_actor && !g_actor->getDestroy())
        g_actor->conditions().SetSurvivalTraits(sprint_cost, restore, pistol_only, panic);
}
bool IsDynamicMusic() { return !!psActorFlags.test(AF_DYNAMIC_MUSIC); }
bool IsImportantSave() { return !!psActorFlags.test(AF_IMPORTANT_SAVE); }
#ifdef DEBUG
void check_object(CScriptGameObject* object)
{
    try
    {
        Msg("check_object %s", object->Name());
    }
    catch (...)
    {
        object = object;
    }
}

CScriptGameObject* tpfGetActor()
{
    static bool first_time = true;
    if (first_time)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "Do not use level.actor function!");
    first_time = false;

    CActor* l_tpActor = smart_cast<CActor*>(Level().CurrentEntity());
    if (l_tpActor)
        return (smart_cast<CGameObject*>(l_tpActor)->lua_game_object());
    else
        return (0);
}

CScriptGameObject* get_object_by_name(LPCSTR caObjectName)
{
    static bool first_time = true;
    if (first_time)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "Do not use level.object function!");
    first_time = false;

    CGameObject* l_tpGameObject = smart_cast<CGameObject*>(Level().Objects.FindObjectByName(caObjectName));
    if (l_tpGameObject)
        return (l_tpGameObject->lua_game_object());
    else
        return (0);
}
#endif

CScriptGameObject* get_object_by_id(u16 id)
{
    CGameObject* pGameObject = smart_cast<CGameObject*>(Level().Objects.net_Find(id));
    if (!pGameObject)
        return NULL;

    return pGameObject->lua_game_object();
}

LPCSTR get_weather() { return g_pGamePersistent->Environment().GetWeather().c_str(); }
void set_weather(pcstr const weather_name, const bool forced)
{
    if (!Device.editor_mode())
        g_pGamePersistent->Environment().SetWeather(weather_name, forced);
}

bool set_weather_fx(pcstr const weather_name)
{
    if (!Device.editor_mode())
        return g_pGamePersistent->Environment().SetWeatherFX(weather_name);

    return false;
}

bool start_weather_fx_from_time(pcstr const weather_name, const float time)
{
    if (!Device.editor_mode())
        return g_pGamePersistent->Environment().StartWeatherFXFromTime(weather_name, time);

    return false;
}

bool is_wfx_playing() { return (g_pGamePersistent->Environment().IsWFXPlaying()); }
float get_wfx_time() { return (g_pGamePersistent->Environment().wfx_time); }
void stop_weather_fx() { g_pGamePersistent->Environment().StopWFX(); }
void set_time_factor(const float time_factor)
{
    if (!OnServer() || Device.editor_mode())
        return;

    Level().Server->GetGameState()->SetGameTimeFactor(time_factor);
}

float get_time_factor() { return (Level().GetGameTimeFactor()); }
void set_game_difficulty(ESingleGameDifficulty dif)
{
    g_SingleGameDifficulty = dif;
    game_cl_Single* game = smart_cast<game_cl_Single*>(Level().game);
    VERIFY(game);
    game->OnDifficultyChanged();
}
ESingleGameDifficulty get_game_difficulty() { return g_SingleGameDifficulty; }
u32 get_time_days()
{
    u32 year = 0, month = 0, day = 0, hours = 0, mins = 0, secs = 0, milisecs = 0;
    split_time((g_pGameLevel && Level().game) ? Level().GetGameTime() : ai().alife().time_manager().game_time(), year,
        month, day, hours, mins, secs, milisecs);
    return day;
}

u32 get_time_hours()
{
    u32 year = 0, month = 0, day = 0, hours = 0, mins = 0, secs = 0, milisecs = 0;
    split_time((g_pGameLevel && Level().game) ? Level().GetGameTime() : ai().alife().time_manager().game_time(), year,
        month, day, hours, mins, secs, milisecs);
    return hours;
}

u32 get_time_minutes()
{
    u32 year = 0, month = 0, day = 0, hours = 0, mins = 0, secs = 0, milisecs = 0;
    split_time((g_pGameLevel && Level().game) ? Level().GetGameTime() : ai().alife().time_manager().game_time(), year,
        month, day, hours, mins, secs, milisecs);
    return mins;
}

void change_game_time(u32 days, u32 hours, u32 mins)
{
    game_sv_Single* tpGame = smart_cast<game_sv_Single*>(Level().Server->GetGameState());
    if (tpGame && ai().get_alife())
    {
        u32 value = days * 86400 + hours * 3600 + mins * 60;
        float fValue = static_cast<float>(value);
        value *= 1000; // msec
        g_pGamePersistent->Environment().ChangeGameTime(fValue);
        tpGame->alife().time_manager().change_game_time(value);
        // plans/lua_to_cpp/55-timeskip-squad-movement.md: the offline movement catches up step by step
        alife_time_skip::Begin(tpGame->alife(), value);
    }
}

float high_cover_in_direction(u32 level_vertex_id, const Fvector& direction)
{
    if (!ai().level_graph().valid_vertex_id(level_vertex_id))
        return 0.f;
    float y, p;
    direction.getHP(y, p);
    return (ai().level_graph().high_cover_in_direction(y, level_vertex_id));
}

float low_cover_in_direction(u32 level_vertex_id, const Fvector& direction)
{
    if (!ai().level_graph().valid_vertex_id(level_vertex_id))
        return 0.f;
    float y, p;
    direction.getHP(y, p);
    return (ai().level_graph().low_cover_in_direction(y, level_vertex_id));
}

float rain_factor() { return (g_pGamePersistent->Environment().CurrentEnv.rain_density); }
u32 vertex_in_direction(u32 level_vertex_id, Fvector direction, float max_distance)
{
    if (!ai().level_graph().valid_vertex_id(level_vertex_id))
    {
#ifndef MASTER_GOLD
        Msg("! vertex_in_direction: invalid level_vertex_id=%u", level_vertex_id);
#endif
        return level_vertex_id;
    }
    direction.normalize_safe();
    direction.mul(max_distance);
    Fvector start_position = ai().level_graph().vertex_position(level_vertex_id);
    Fvector finish_position = Fvector(start_position).add(direction);
    u32 result = u32(-1);
    ai().level_graph().farthest_vertex_in_direction(level_vertex_id, start_position, finish_position, result, 0);
    return (ai().level_graph().valid_vertex_id(result) ? result : level_vertex_id);
}

bool is_sheer_island(u32 level_vertex_id)
{
    return ai().get_level_graph() && ai().level_graph().is_sheer_island(level_vertex_id);
}

bool is_sheer_link(u32 from_vertex_id, u32 to_vertex_id)
{
    const auto* graph = ai().get_level_graph();
    // A false result alone cannot establish adjacency. Report missing data separately in diagnostics.
    static const bool verify = strstr(Core.Params, "-nav_verify") != nullptr;
    if (verify)
    {
        static std::atomic<u32> reports{0};
        bool adjacent = false;
        if (graph && graph->valid_vertex_id(from_vertex_id) && graph->valid_vertex_id(to_vertex_id))
        {
            const auto* from = graph->vertex(from_vertex_id);
            for (u32 slot = 0; slot < 4; ++slot)
                adjacent |= from->link(slot) == to_vertex_id;
        }
        if (!adjacent && reports.fetch_add(1, std::memory_order_relaxed) < 12)
            Msg("~ [nav] Lua link %u -> %u: %s", from_vertex_id, to_vertex_id, graph ? "no edge" : "no graph");
    }
    return graph && graph->is_sheer_link_blocked_to(from_vertex_id, to_vertex_id);
}

Fvector vertex_position(u32 level_vertex_id)
{
    if (!ai().level_graph().valid_vertex_id(level_vertex_id))
    {
#ifndef MASTER_GOLD
        Msg("! level.vertex_position: invalid level_vertex_id=%u", level_vertex_id);
#endif
        return Fvector().set(0.f, 0.f, 0.f);
    }
    return ai().level_graph().vertex_position(level_vertex_id);
}

// RS4 (plans/addon_runtime_smarts): the game vertex of a level vertex of the current level by the cross table (the
// nearest vertex of the game graph), as a server object placed there gets it. GameGraph::_GRAPH_ID(-1) (65535,
// MAX_U16_TYPE_SIZE of Lua) without a level graph / cross table or for an invalid level vertex
GameGraph::_GRAPH_ID game_vertex_id(u32 level_vertex_id)
{
    if (!ai().get_level_graph() || !ai().get_cross_table())
    {
#ifndef MASTER_GOLD
        Msg("! level.game_vertex_id: no level graph or cross table (level_vertex_id=%u)", level_vertex_id);
#endif
        return GameGraph::_GRAPH_ID(-1);
    }
    if (!ai().level_graph().valid_vertex_id(level_vertex_id))
    {
#ifndef MASTER_GOLD
        Msg("! level.game_vertex_id: invalid level_vertex_id=%u", level_vertex_id);
#endif
        return GameGraph::_GRAPH_ID(-1);
    }
    return ai().cross_table().vertex(level_vertex_id).game_vertex_id();
}

ENGINE_API extern float psHUD_FOV;

// RS10 (plans/addon_runtime_smarts, the labels of the smart mode): a point of the world on the screen, in the UI space
// 1024 x 768 (the UI is stretched to the whole screen at any aspect, 16:9 too - as the cursor, CUICursor). hud - the
// projection of the HUD (FOV of the weapon model: hud_fov * fov) instead of the one of the camera; allow_offscreen -
// a point in front of the camera but out of the screen gets its coordinates too (out of 0..1024 / 0..768).
// x = y = -9999 - the point is behind the camera (or out of the screen without allow_offscreen). The math is on the CPU
// by the matrices of the last frame (Device.mFullTransform), the same for DX11 and GL. As world2ui of Anomaly and
// IX-Ray (level_script.cpp, World2Ui) - the same call and the same -9999
Fvector2 world_to_ui(const Fvector& pos, bool hud, bool allow_offscreen)
{
    constexpr float NO_POINT = -9999.f;
    Fvector2 res;
    res.set(NO_POINT, NO_POINT);
    Fmatrix xform;
    if (hud)
    {
        Fmatrix project;
        project.build_projection(deg2rad(psHUD_FOV * Device.fFOV), Device.fASPECT, HUD_VIEWPORT_NEAR,
            g_pGamePersistent->Environment().CurrentEnv.far_plane);
        xform.mul(project, Device.mView);
    }
    else
        xform.set(Device.mFullTransform);

    // w - the depth of the point in the view space (the projection of build_projection: _34 = 1, _44 = 0)
    const float w = pos.x * xform._14 + pos.y * xform._24 + pos.z * xform._34 + xform._44;
    if (w <= EPS_S)
        return res;
    const float x = (pos.x * xform._11 + pos.y * xform._21 + pos.z * xform._31 + xform._41) / w;
    const float y = (pos.x * xform._12 + pos.y * xform._22 + pos.z * xform._32 + xform._42) / w;
    if (!allow_offscreen && (_abs(x) > 1.f || _abs(y) > 1.f))
        return res;
    res.set((1.f + x) * 0.5f * UI_BASE_WIDTH, (1.f - y) * 0.5f * UI_BASE_HEIGHT);
    return res;
}

// RS11 (plans/addon_runtime_smarts): level.draw_polyline - the points of a Lua array {vector, ...} (1..n, in order)
bool draw_polyline(pcstr id, const luabind::object& points, bool closed, u32 color)
{
    if (luabind::type(points) != LUA_TTABLE)
    {
        Msg("! [world_draw] draw_polyline '%s': the points are not a table", id ? id : "");
        return false;
    }
    lua_State* L = points.interpreter();
    points.push(L);
    const int table = lua_gettop(L);
    const int count = int(lua_objlen(L, table));
    xr_vector<Fvector> list;
    list.reserve(_min(count, int(gw::world_draw::kMaxPoints) + 1));
    int bad = 0;
    // more than kMaxPoints + 1 are not read: Polyline refuses them anyway
    for (int i = 1; i <= count && i <= int(gw::world_draw::kMaxPoints) + 1 && !bad; ++i)
    {
        lua_rawgeti(L, table, i);
        const luabind::object value(luabind::from_stack(L, -1));
        if (const auto* p = luabind::object_cast_nothrow<const Fvector*>(value, static_cast<const Fvector*>(nullptr)))
            list.push_back(*p);
        else
            bad = i;
        lua_pop(L, 1);
    }
    lua_settop(L, table - 1);
    if (bad)
    {
        Msg("! [world_draw] draw_polyline '%s': the point %d is not a vector", id ? id : "", bad);
        return false;
    }
    return gw::world_draw::Polyline(id, list, closed, color);
}

void map_add_object_spot(u16 id, LPCSTR spot_type, LPCSTR text)
{
    CMapLocation* ml = Level().MapManager().AddMapLocation(spot_type, id);
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    if (ml->Released())
        return;
    if (xr_strlen(text))
        ml->SetHint(text);
}
void map_set_object_spot(u16 id, LPCSTR spot_type, LPCSTR text)
{
    CMapLocation* ml = Level().MapManager().SetMapLocation(spot_type, id);
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    if (ml->Released())
        return;
    if (xr_strlen(text))
        ml->SetHint(text);
}
void map_change_spot_size(u16 id, LPCSTR spot_type, float width, float height)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetSize(width, height);
}
void map_change_spot_texture(u16 id, LPCSTR spot_type, LPCSTR path)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetTexture(path);
}
void map_change_spot_texture_rect(u16 id, LPCSTR spot_type, Frect rect)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetTextureRect(rect);
}
void map_change_spot_texture_offset(u16 id, LPCSTR spot_type, float x, float y)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetTextureOffset(x, y);
}
void map_change_spot_texture_offset_x(u16 id, LPCSTR spot_type, float x)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetTextureOffsetX(x);
}
void map_change_spot_texture_offset_y(u16 id, LPCSTR spot_type, float y)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetTextureOffsetY(y);
}
void map_change_spot_color(u16 id, LPCSTR spot_type, u32 color)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetColor(color);
    CMiniMapSpot* mini_spot = ml->MiniMapSpot();
    if (mini_spot)
        mini_spot->SetTextureColor(color);
}

void map_add_object_spot_ser(u16 id, LPCSTR spot_type, LPCSTR text)
{
    CMapLocation* ml = Level().MapManager().AddMapLocation(spot_type, id);
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    if (ml->Released())
        return;
    if (xr_strlen(text))
        ml->SetHint(text);

    ml->SetSerializable(true);
}

void map_change_spot_hint(u16 id, LPCSTR spot_type, LPCSTR text)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return;
    ml->SetHint(text);
}

// H2 (plans/lua_to_cpp/36-gw-eoc-e8-spots.md): the hint of the spot is built by the script function `function`
// ("module.function", called with the object id, answers a string) when the hint is shown, not when the spot changes.
// An empty name removes the provider. false - the object has no such spot. Not saved with the spot.
bool map_set_spot_hint_provider(u16 id, LPCSTR spot_type, LPCSTR function)
{
    ScopeLock lock(&Level().MapManager().LocationsLock()); // K4: Update on main must not touch it meanwhile
    CMapLocation* ml = Level().MapManager().GetMapLocation(spot_type, id);
    if (!ml)
        return false;
    ml->SetHintProvider(function);
    return true;
}

void map_remove_object_spot(u16 id, LPCSTR spot_type) { Level().MapManager().RemoveMapLocation(spot_type, id); }
u16 map_has_object_spot(u16 id, LPCSTR spot_type) { return Level().MapManager().HasMapLocation(spot_type, id); }

// gwd_compass (plans/addons_gwd_wave/spec.md A7): level.map_spots([spot_type]) - the map locations as an array of
// {id = object id, type = spot type, user = placed by the player with the map tool, serializable = saved with the
// game}; only the actual ones, one entry per location (an object may have several). No argument or "" - all, the
// automatic relation spots of NPCs included (friend_location, deadbody_location, ...): filter by type. Copied under
// the lock of the list, built after it; the hint is not read here (it may call a Lua hint provider)
static luabind::object map_spots_impl(lua_State* L, pcstr spot_type)
{
    luabind::object result = luabind::newtable(L);
    if (!g_pGameLevel)
        return result;
    struct SpotFlags
    {
        bool user;
        bool serializable;
    };
    xr_vector<SLocationKey> keys;
    xr_vector<SpotFlags> flags;
    {
        // the flags of a location are read under the lock of the list too (K4): after it Update on main may release
        // the location. The lock is recursive, CollectLocations takes it again
        ScopeLock lock(&Level().MapManager().LocationsLock());
        Level().MapManager().CollectLocations(spot_type ? spot_type : "", keys);
        flags.reserve(keys.size());
        for (const SLocationKey& key : keys)
            flags.push_back(SpotFlags{key.location->IsUserDefined(), key.location->Serializable()});
    }
    for (size_t i = 0; i < keys.size(); ++i)
    {
        luabind::object item = luabind::newtable(L);
        item["id"] = int(keys[i].object_id);
        item["type"] = keys[i].spot_type.c_str();
        item["user"] = flags[i].user;
        item["serializable"] = flags[i].serializable;
        result[int(i) + 1] = item;
    }
    return result;
}
static luabind::object map_spots_all(lua_State* L) { return map_spots_impl(L, nullptr); }
static luabind::object map_spots_of_type(lua_State* L, pcstr spot_type) { return map_spots_impl(L, spot_type); }
bool patrol_path_exists(LPCSTR patrol_path) { return (!!ai().patrol_paths().path(patrol_path, true)); }

namespace
{
// [GW] what the ini parser ends with a fatal error on (CInifile::Load), checked in an ltx text before the parse: a
// section header without "]", a section declared twice, a parent of "[sec]:parent" not declared above it. Not a
// parser - only these cases. "#include" is not supported in a text: such a line is blanked in `out` (in the log).
// false - the text must not be parsed (the reason is in the log)
bool patrol_text_precheck(pcstr text, size_t len, xr_string& out)
{
    constexpr pcstr src = "level.patrol_paths_load";
    constexpr size_t npos = xr_string::npos;
    const auto lower = [](xr_string s)
    {
        for (char& c : s)
            c = char(tolower(u8(c)));
        return s;
    };
    const auto trim = [](const xr_string& s) -> xr_string
    {
        const size_t first = s.find_first_not_of(" \t\r");
        if (first == xr_string::npos)
            return xr_string();
        return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
    };
    out.assign(text, len);
    xr_set<xr_string> sections;
    bool in_string = false; // inside a "..." value that goes on over the next lines
    u32 line_no = 0;
    for (size_t pos = 0; pos < out.size();)
    {
        size_t end = out.find('\n', pos);
        if (end == npos)
            end = out.size();
        const size_t line_begin = pos;
        pos = end + 1;
        ++line_no;
        xr_string line = out.substr(line_begin, end - line_begin);
        if (line_no == 1 && line.size() >= 3 && u8(line[0]) == 0xEF && u8(line[1]) == 0xBB && u8(line[2]) == 0xBF)
            line.erase(0, 3);
        line = trim(line);
        if (in_string)
        {
            if (std::count(line.begin(), line.end(), '"') % 2)
                in_string = false;
            continue;
        }
        // the comments are cut the way CInifile::Load does: ';' or "//" (the first '/'), not inside quotes
        size_t comm = line.find(';');
        const size_t slash = line.find('/');
        if (slash != npos && slash + 1 < line.size() && line[slash + 1] == '/' && (comm == npos || slash < comm))
            comm = slash;
        if (comm != npos)
        {
            const size_t q1 = line.find('"');
            const size_t q2 = q1 != npos && q1 < comm ? line.find('"', q1 + 1) : npos;
            if (q2 == npos || q2 < comm)
                line.erase(comm);
        }
        if (line.empty())
            continue;
        if (line[0] == '#' && line.find("#include") != npos)
        {
            Msg("! [GW] %s: line %u: #include is not supported in a text - the line is skipped", src, line_no);
            std::fill(out.begin() + line_begin, out.begin() + end, ' ');
            continue;
        }
        if (line[0] == '[')
        {
            const size_t close = line.find(']');
            if (close == npos)
            {
                Msg("! [GW] %s: line %u: the section header \"%s\" has no ']' - nothing is loaded", src, line_no,
                    line.c_str());
                return false;
            }
            const xr_string name = lower(line.substr(1, close - 1));
            // the parents are looked up among the sections above (CInifile::r_section), the section itself is not there
            if (line.compare(close, 2, "]:") == 0)
            {
                const xr_string parents = line.substr(close + 2);
                for (size_t from = 0; from <= parents.size();)
                {
                    size_t comma = parents.find(',', from);
                    if (comma == npos)
                        comma = parents.size();
                    const xr_string parent = lower(trim(parents.substr(from, comma - from)));
                    from = comma + 1;
                    if (!parent.empty() && sections.find(parent) == sections.end())
                    {
                        Msg("! [GW] %s: line %u: the parent [%s] of the section [%s] is not declared above it - "
                            "nothing is loaded", src, line_no, parent.c_str(), name.c_str());
                        return false;
                    }
                }
            }
            if (!sections.insert(name).second)
            {
                Msg("! [GW] %s: line %u: the section [%s] is declared twice - nothing is loaded", src, line_no,
                    name.c_str());
                return false;
            }
            continue;
        }
        // name = value: an odd count of quotes in the value goes on over the next lines
        const size_t eq = line.find('=');
        if (eq != npos && std::count(line.begin() + eq + 1, line.end(), '"') % 2)
            in_string = true;
    }
    return true;
}

// [GW] runtime patrol paths (plans/mode_level_editor/01-plan.md, R3-B): the [patrol@<level>@<name>] sections of an ltx
// text (the format of way_*.ltx). A runtime path of the same name is replaced only with replace; a path of the spawn
// or of [gw_patrol_files] is never touched. The paths live until the storage is built again (a load, a new game).
// Returns how many paths were added; names - their names as the engine has them (a name of a section is lower case)
u32 patrol_paths_load_text(pcstr ltx_text, size_t len, bool replace, xr_vector<shared_str>& names)
{
    if (!ltx_text || !len)
        return 0;
    xr_string text;
    if (!patrol_text_precheck(ltx_text, len, text))
        return 0;
    IReader reader((void*)text.data(), text.size());
    CInifile ini(&reader, FS.get_path("$game_config$")->m_Path);
    return ai().patrol_paths_load_ini(ini, "level.patrol_paths_load", replace, &names);
}

// level.patrol_paths_load(text[, replace = true]) -> count, {name, ...}: a raw Lua function, luabind gives one result
int patrol_paths_load_lua(lua_State* L)
{
    size_t len = 0;
    const pcstr text = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &len) : nullptr;
    const bool replace = lua_isnoneornil(L, 2) ? true : !!lua_toboolean(L, 2);
    if (!text && !lua_isnoneornil(L, 1))
        Msg("! [GW] level.patrol_paths_load: the text is a %s, not a string - nothing is loaded",
            lua_typename(L, lua_type(L, 1)));
    xr_vector<shared_str> names;
    const u32 added = patrol_paths_load_text(text, len, replace, names);
    lua_pushinteger(L, lua_Integer(added));
    lua_createtable(L, int(names.size()), 0);
    for (size_t i = 0; i < names.size(); ++i)
    {
        lua_pushstring(L, names[i].c_str());
        lua_rawseti(L, -2, int(i + 1));
    }
    return 2;
}
} // namespace

void prefetch_sound(LPCSTR name) { Level().PrefetchSound(name); }
CClientSpawnManager& get_client_spawn_manager() { return (Level().client_spawn_manager()); }

void start_stop_menu(CUIDialogWnd* pDialog, bool bDoHideIndicators)
{
    if (pDialog->IsShown())
        pDialog->HideDialog();
    else
        pDialog->ShowDialog(bDoHideIndicators);
}

void add_dialog_to_render(CUIDialogWnd* pDialog) { CurrentGameUI()->AddDialogToRender(pDialog); }
void remove_dialog_to_render(CUIDialogWnd* pDialog) { CurrentGameUI()->RemoveDialogToRender(pDialog); }

CUIDialogWnd* main_input_receiver()
{
    return HUD().GetGameUI()->TopInputReceiver();
}

void hide_indicators()
{
    if (CurrentGameUI())
    {
        CurrentGameUI()->HideShownDialogs();
        CurrentGameUI()->ShowGameIndicators(false);
        CurrentGameUI()->ShowCrosshair(false);
    }
    psActorFlags.set(AF_GODMODE_RT, TRUE);
}

void hide_indicators_safe()
{
    if (CurrentGameUI())
    {
        CurrentGameUI()->ShowGameIndicators(false);
        CurrentGameUI()->ShowCrosshair(false);

        CurrentGameUI()->OnExternalHideIndicators();
    }
    psActorFlags.set(AF_GODMODE_RT, TRUE);
}

void show_indicators()
{
    if (CurrentGameUI())
    {
        CurrentGameUI()->ShowGameIndicators(true);
        CurrentGameUI()->ShowCrosshair(true);
    }
    psActorFlags.set(AF_GODMODE_RT, FALSE);
}

void show_weapon(bool b)
{
    if (psActorFlags.test(AF_GODMODE) && Actor())
        return;

    psHUD_Flags.set(HUD_WEAPON_RT2, b);
}
bool is_level_present() { return (!!g_pGameLevel); }
void add_call(const luabind::functor<bool>& condition, const luabind::functor<void>& action)
{
    luabind::functor<bool> _condition = condition;
    luabind::functor<void> _action = action;
    CPHScriptCondition* c = xr_new<CPHScriptCondition>(_condition);
    CPHScriptAction* a = xr_new<CPHScriptAction>(_action);
    Level().ph_commander_scripts().add_call(c, a);
}

void remove_call(const luabind::functor<bool>& condition, const luabind::functor<void>& action)
{
    CPHScriptCondition c(condition);
    CPHScriptAction a(action);
    Level().ph_commander_scripts().remove_call(&c, &a);
}

void add_call(const luabind::object& lua_object, LPCSTR condition, LPCSTR action)
{
    luabind::functor<bool> _condition = luabind::object_cast<luabind::functor<bool>>(lua_object[condition]);
    luabind::functor<void> _action = luabind::object_cast<luabind::functor<void>>(lua_object[action]);
    CPHScriptObjectConditionN* c = xr_new<CPHScriptObjectConditionN>(lua_object, _condition);
    CPHScriptObjectActionN* a = xr_new<CPHScriptObjectActionN>(lua_object, _action);
    Level().ph_commander_scripts().add_call_unique(c, c, a, a);
}

void remove_call(const luabind::object& lua_object, LPCSTR condition, LPCSTR action)
{
    CPHScriptObjectCondition c(lua_object, condition);
    CPHScriptObjectAction a(lua_object, action);
    Level().ph_commander_scripts().remove_call(&c, &a);
}

void add_call(
    const luabind::object& lua_object, const luabind::functor<bool>& condition, const luabind::functor<void>& action)
{
    CPHScriptObjectConditionN* c = xr_new<CPHScriptObjectConditionN>(lua_object, condition);
    CPHScriptObjectActionN* a = xr_new<CPHScriptObjectActionN>(lua_object, action);
    Level().ph_commander_scripts().add_call(c, a);
}

void remove_call(
    const luabind::object& lua_object, const luabind::functor<bool>& condition, const luabind::functor<void>& action)
{
    CPHScriptObjectConditionN c(lua_object, condition);
    CPHScriptObjectActionN a(lua_object, action);
    Level().ph_commander_scripts().remove_call(&c, &a);
}

void remove_calls_for_object(const luabind::object& lua_object)
{
    CPHSriptReqObjComparer c(lua_object);
    Level().ph_commander_scripts().remove_calls(&c);
}

CEnvironment* environment() { return (g_pGamePersistent->pEnvironment); }
CEnvDescriptor* current_environment(CEnvironment* self) { return &self->CurrentEnv; }
extern bool g_bDisableAllInput;
void disable_input()
{
    if (psActorFlags.test(AF_GODMODE) && Actor())
        return;

    g_bDisableAllInput = true;
#ifdef DEBUG
    Msg("input disabled");
#endif // #ifdef DEBUG
}
void enable_input()
{
    g_bDisableAllInput = false;
#ifdef DEBUG
    Msg("input enabled");
#endif // #ifdef DEBUG
}

void spawn_phantom(const Fvector& position) { Level().spawn_item("m_phantom", position, u32(-1), u16(-1), false); }
Fbox get_bounding_volume() { return Level().ObjectSpace.GetBoundingVolume(); }
void iterate_sounds(LPCSTR prefix, u32 max_count, const CScriptCallbackEx<void>& callback)
{
    for (int j = 0, N = _GetItemCount(prefix); j < N; ++j)
    {
        string_path fn, s;
        pstr S = (pstr)&s;
        _GetItem(prefix, j, s);
        if (FS.exist(fn, "$game_sounds$", S, ".ogg"))
            callback(prefix);

        for (u32 i = 0; i < max_count; ++i)
        {
            string_path name;
            xr_sprintf(name, "%s%d", S, i);
            if (FS.exist(fn, "$game_sounds$", name, ".ogg"))
                callback(name);
        }
    }
}

void iterate_sounds1(LPCSTR prefix, u32 max_count, luabind::functor<void> functor)
{
    CScriptCallbackEx<void> temp;
    temp.set(functor);
    iterate_sounds(prefix, max_count, temp);
}

void iterate_sounds2(LPCSTR prefix, u32 max_count, luabind::object object, luabind::functor<void> functor)
{
    CScriptCallbackEx<void> temp;
    temp.set(functor, object);
    iterate_sounds(prefix, max_count, temp);
}

#include "ActorEffector.h"
float add_cam_effector(LPCSTR fn, int id, bool cyclic, LPCSTR cb_func)
{
    CAnimatorCamEffectorScriptCB* e = xr_new<CAnimatorCamEffectorScriptCB>(cb_func);
    e->SetType((ECamEffectorType)id);
    e->SetCyclic(cyclic);
    e->Start(fn);
    Actor()->Cameras().AddCamEffector(e);
    return e->GetAnimatorLength();
}

float add_cam_effector2(LPCSTR fn, int id, bool cyclic, LPCSTR cb_func, float cam_fov)
{
    CAnimatorCamEffectorScriptCB* e = xr_new<CAnimatorCamEffectorScriptCB>(cb_func);
    e->m_bAbsolutePositioning = true;
    e->m_fov = cam_fov;
    e->SetType((ECamEffectorType)id);
    e->SetCyclic(cyclic);
    e->Start(fn);
    Actor()->Cameras().AddCamEffector(e);
    return e->GetAnimatorLength();
}

void remove_cam_effector(int id) { Actor()->Cameras().RemoveCamEffector((ECamEffectorType)id); }
float get_snd_volume() { return psSoundVFactor; }
void set_snd_volume(float v)
{
    psSoundVFactor = v;
    clamp(psSoundVFactor, 0.0f, 1.0f);
}

#include "level_sounds.h"
// Attenuation factor (0..1) of the level ambient music (game.ltx music_tracks). It is applied on top of the
// snd_volume_music option, so scripts never have to rewrite the player's setting.
float get_music_volume()
{
    if (!g_pGameLevel)
        return 1.0f;
    const CLevelSoundManager* mgr = Level().level_sound_manager();
    return mgr ? mgr->GetMusicFactor() : 1.0f;
}

void set_music_volume(float v)
{
    if (!g_pGameLevel)
        return;
    if (CLevelSoundManager* mgr = Level().level_sound_manager())
        mgr->SetMusicFactor(v);
}
#include "actor_statistic_mgr.h"
void add_actor_points(LPCSTR sect, LPCSTR detail_key, int cnt, int pts)
{
    return Actor()->StatisticMgr().AddPoints(sect, detail_key, cnt, pts);
}

void add_actor_points_str(LPCSTR sect, LPCSTR detail_key, LPCSTR str_value)
{
    return Actor()->StatisticMgr().AddPoints(sect, detail_key, str_value);
}

int get_actor_points(LPCSTR sect) { return Actor()->StatisticMgr().GetSectionPoints(sect); }
#include "ActorEffector.h"
void add_complex_effector(LPCSTR section, int id) { AddEffector(Actor(), id, section); }
void remove_complex_effector(int id) { RemoveEffector(Actor(), id); }
#include "PostprocessAnimator.h"
void add_pp_effector(LPCSTR fn, int id, bool cyclic)
{
    CPostprocessAnimator* pp = xr_new<CPostprocessAnimator>(id, cyclic);
    pp->Load(fn);
    Actor()->Cameras().AddPPEffector(pp);
}

void remove_pp_effector(int id)
{
    CPostprocessAnimator* pp = smart_cast<CPostprocessAnimator*>(Actor()->Cameras().GetPPEffector((EEffectorPPType)id));

    if (pp)
        pp->Stop(1.0f);
}

void set_pp_effector_factor(int id, float f, float f_sp)
{
    CPostprocessAnimator* pp = smart_cast<CPostprocessAnimator*>(Actor()->Cameras().GetPPEffector((EEffectorPPType)id));

    if (pp)
        pp->SetDesiredFactor(f, f_sp);
}

void set_pp_effector_factor2(int id, float f)
{
    CPostprocessAnimator* pp = smart_cast<CPostprocessAnimator*>(Actor()->Cameras().GetPPEffector((EEffectorPPType)id));

    if (pp)
        pp->SetCurrentFactor(f);
}

#include "relation_registry.h"

int g_community_goodwill(LPCSTR _community, int _entity_id)
{
    CHARACTER_COMMUNITY c;
    c.set(_community);

    return RELATION_REGISTRY().GetCommunityGoodwill(c.index(), u16(_entity_id));
}

void g_set_community_goodwill(LPCSTR _community, int _entity_id, int val)
{
    CHARACTER_COMMUNITY c;
    c.set(_community);
    RELATION_REGISTRY().SetCommunityGoodwill(c.index(), u16(_entity_id), val);
}

void g_change_community_goodwill(LPCSTR _community, int _entity_id, int val)
{
    CHARACTER_COMMUNITY c;
    c.set(_community);
    RELATION_REGISTRY().ChangeCommunityGoodwill(c.index(), u16(_entity_id), val);
}

int g_get_community_relation(LPCSTR comm_from, LPCSTR comm_to)
{
    CHARACTER_COMMUNITY community_from;
    community_from.set(comm_from);
    CHARACTER_COMMUNITY community_to;
    community_to.set(comm_to);

    return RELATION_REGISTRY().GetCommunityRelation(community_from.index(), community_to.index());
}

int g_get_default_community_relation(LPCSTR comm_from, LPCSTR comm_to)
{
    CHARACTER_COMMUNITY community_from;
    community_from.set(comm_from);
    CHARACTER_COMMUNITY community_to;
    community_to.set(comm_to);

    return RELATION_REGISTRY().GetDefaultCommunityRelation(community_from.index(), community_to.index());
}
void g_reset_relations_to_default()
{
    return RELATION_REGISTRY().ResetRelationsToDefault();
}

void g_set_community_relation(LPCSTR comm_from, LPCSTR comm_to, int value)
{
    CHARACTER_COMMUNITY community_from;
    community_from.set(comm_from);
    CHARACTER_COMMUNITY community_to;
    community_to.set(comm_to);

    RELATION_REGISTRY().SetCommunityRelation(community_from.index(), community_to.index(), value);
}

int g_get_general_goodwill_between(u16 from, u16 to)
{
    CHARACTER_GOODWILL presonal_goodwill = RELATION_REGISTRY().GetGoodwill(from, to);
    VERIFY(presonal_goodwill != NO_GOODWILL);

    CSE_ALifeTraderAbstract* from_obj = smart_cast<CSE_ALifeTraderAbstract*>(ai().alife().objects().object(from, true));
    CSE_ALifeTraderAbstract* to_obj = smart_cast<CSE_ALifeTraderAbstract*>(ai().alife().objects().object(to, true));

    if (!from_obj || !to_obj)
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error,
            "RELATION_REGISTRY::get_general_goodwill_between  : cannot convert obj to CSE_ALifeTraderAbstract!");
        return (0);
    }
    CHARACTER_GOODWILL community_to_obj_goodwill = RELATION_REGISTRY().GetCommunityGoodwill(from_obj->Community(), to);
    CHARACTER_GOODWILL community_to_community_goodwill =
        RELATION_REGISTRY().GetCommunityRelation(from_obj->Community(), to_obj->Community());

    return presonal_goodwill + community_to_obj_goodwill + community_to_community_goodwill;
}

luabind::object get_sections(lua_State* L, ESectionTypeName type) {
    R_ASSERT2(type < ESectionTypeName::latest, make_string("Invalid type of getting section, passed type=[%d], latest type in enum=[%d]", type, ESectionTypeName::latest));

    luabind::object result = luabind::newtable(L);
    std::size_t index = 1;

    for (const auto& name : Dbg.GetSections(type))
        result[index++] = name;

    return result;
}

u32 render_get_dx_level() { return GEnv.Render->get_dx_level(); }

// engine gaps P47 (plans/addon_api_ideas/spec.md): level.objects_in_radius(pos, radius[, clsid[, with_inventory]]) -
// a table {1..n} of the online game objects within radius of pos, nearest first (by the position of the object).
// clsid: a value of the clsid table (obj:clsid()), nil or -1 - any; with_inventory: true - also the items inside an
// owner (their position is the owner's). The search: gw::addons::LevelObjectsInRadius (addon_api_level.cpp)
static luabind::object objects_in_radius(lua_State* L, const Fvector& position, float radius, int script_clsid,
    bool with_inventory)
{
    luabind::object result = luabind::newtable(L);
    if (!g_pGameLevel)
        return result;
    xr_vector<u16> ids;
    gw::addons::LevelObjectsInRadius(position, radius, 0, script_clsid, with_inventory, ids);
    int index = 1;
    for (const u16 id : ids)
    {
        CGameObject* object = smart_cast<CGameObject*>(Level().Objects.net_Find(id));
        if (object)
            result[index++] = object->lua_game_object();
    }
    return result;
}

// The framing of the next UI previews of models (level.ui_preview_thumb / level.ui_preview_live_set): the pan of the
// camera along its axes and its distance to the model, added to the framing of the engine (the camera at the center of
// the model box, distance by its radius). Part of the cache key of the preview
static Fvector g_ui_preview_pan{};
static float g_ui_preview_distance_offset = 0.f;
// The aspect (width / height) of the frame of the next previews; 0 or less - a square frame
static float g_ui_preview_frame_aspect = 0.f;
// The fit framing of the next previews (level.ui_preview_fit): 0 - the engine framing by the box radius, > 0 - the top
// part of the model box of this fraction of its height is fitted in the frame (SPreviewSceneSettings::frame_fit)
static float g_ui_preview_fit = 0.f;
// Validated, live Evolution slot only. The rotation path reuses its settings
// and model identity, never trusts a new path or alters other preview slots.
static shared_str g_ui_preview_detail_visual;
static SPreviewSceneSettings g_ui_preview_detail_settings;

// The settings of a UI preview of a model (level.ui_preview_*): the camera turned by yaw / pitch around the model
// (framed by its box), a square texture of size texels
static SPreviewSceneSettings ui_preview_settings(float yaw, float pitch, u32 size, u32 max_size = 512)
{
    SPreviewSceneSettings settings;
    settings.yaw_deg = yaw;
    settings.pitch_deg = pitch;
    clamp<u32>(size, 32, max_size);
    settings.frame_width = size;
    settings.frame_height = size;
    // a non-square frame: width / height = frame_aspect of ui_preview_framing (0 or less - a square one)
    if (g_ui_preview_frame_aspect > 0.f)
    {
        // clamp() of xrCommon/math_funcs_inline.h takes its first argument by non-const reference and returns void:
        // the value is clamped in place, a temporary cannot be passed to it
        float frame_height = float(size) / g_ui_preview_frame_aspect;
        clamp(frame_height, 32.f, float(max_size));
        settings.frame_height = u32(frame_height + 0.5f); // rounded: the addons compute the same height
    }
    settings.offset = g_ui_preview_pan;
    settings.camera_distance_offset = g_ui_preview_distance_offset;
    settings.frame_fit = g_ui_preview_fit;
    return settings;
}
CUISequencer* g_tutorial = NULL;
CUISequencer* g_tutorial2 = NULL;

void start_tutorial(LPCSTR name)
{
    // Skip any game tutorial on load screen
    if (load_screen_renderer.IsActive())
        return;

    if (g_tutorial)
    {
        VERIFY(!g_tutorial2);
        g_tutorial2 = g_tutorial;
    };

    g_tutorial = xr_new<CUISequencer>();
    g_tutorial->Start(name);
    if (g_tutorial2)
        g_tutorial->m_pStoredInputReceiver = g_tutorial2->m_pStoredInputReceiver;
}

void stop_tutorial()
{
    if (g_tutorial)
        g_tutorial->Stop();
}

LPCSTR translate_string(LPCSTR str) { return StringTable().translate(str).c_str(); }
void replace_translate_string(LPCSTR str_id, LPCSTR new_str) { StringTable().replace(str_id, new_str); }
void register_string_token(LPCSTR key, LPCSTR value) { StringTable().register_token(key, value); }
void unregister_string_token(LPCSTR key) { StringTable().unregister_token(key); }
LPCSTR apply_string_tokens(LPCSTR str) { return StringTable().apply_tokens(str).c_str(); }
bool has_active_tutotial() { return (g_tutorial != NULL); }

// Alundaio: namespace level exports extension
// ability to update level netpacket
void g_send(NET_Packet& P, bool bReliable = false, bool bSequential = true, bool bHighPriority = false, bool bSendImmediately = false)
{
    Level().Send(P, net_flags(bReliable, bSequential, bHighPriority, bSendImmediately));
}

//can spawn entities like bolts, phantoms, ammo, etc. which normally crash when using alife():create()
void spawn_section(pcstr sSection, Fvector3 vPosition, u32 LevelVertexID, u16 ParentID, bool bReturnItem = false)
{
    Level().spawn_item(sSection, vPosition, LevelVertexID, ParentID, bReturnItem);
}

//ability to get the target game_object at crosshair
CScriptGameObject* g_get_target_obj()
{
    collide::rq_result& RQ = HUD().GetCurrentRayQuery();
    if (RQ.O)
    {
        CGameObject* game_object = smart_cast<CGameObject*>(RQ.O);
        if (game_object)
            return game_object->lua_game_object();
    }
    return nullptr;
}

float g_get_target_dist()
{
    collide::rq_result& RQ = HUD().GetCurrentRayQuery();
    return RQ.range;
}

u32 g_get_target_element()
{
	collide::rq_result& RQ = HUD().GetCurrentRayQuery();
	if (RQ.element)
		return RQ.element;

	return 0;
}

namespace zone_tactics
{
static std::atomic<unsigned> geometryGeneration{0};
static thread_local GeometryCache geometry;
// Script execution can migrate between workers. Aggregate diagnostics only;
// cached geometry remains thread-local and never requires a lock.
static std::atomic<unsigned> queries{0}, hits{0}, emptyHits{0}, trees{0}, verified{0}, mismatches{0};

static void report_geometry()
{
    if (queries.load())
        Msg("* [zt_geometry] queries=%u hits=%u empty_hits=%u tree_hits=%u verified=%u mismatches=%u",
            queries.load(), hits.load(), emptyHits.load(), trees.load(), verified.load(), mismatches.load());
}

void begin_geometry_cache()
{
    queries = hits = emptyHits = trees = verified = mismatches = 0;
    ++geometryGeneration;
}

void end_geometry_cache()
{
    report_geometry();
    ++geometryGeneration;
}
} // namespace zone_tactics

// Find the first surface that can serve as a wall for an animated cover pose.
// The ordinary ray still sees passable and fully penetrable surfaces.
static float ray_pick_solid(const Fvector& start, const Fvector& direction, float range, bool tree_only)
{
    if (!g_pGameLevel || !_valid(start) || !_valid(direction) || !_valid(range) || range <= 0.f ||
        !fsimilar(direction.square_magnitude(), 1.f, EPS_L))
        return -1.f;

    auto& space = Level().ObjectSpace;
    const auto* model = space.GetStaticModel();
    const auto* triangles = space.GetStaticTris();
    const auto count = model ? model->get_tris_count() : 0u;
    if (!triangles || !count)
        return -1.f;

    struct SolidFilterCtx
    {
        const CDB::TRI* triangles;
        u32 count;
    };
    SolidFilterCtx ctx{triangles, count};
    const auto is_solid = [](u32 prim_id, float /*hit_range*/, void* raw_ctx) -> bool
    {
        const auto& c = *static_cast<const SolidFilterCtx*>(raw_ctx);
        if (prim_id >= c.count || c.triangles[prim_id].material >= GMLib.CountMaterial())
            return false;
        const auto* material = GMLib.GetMaterialByIdx(c.triangles[prim_id].material);
        return !game_mtl_ray::is_bullet_passable(material->Flags.get(), material->fShootFactor);
    };

    using namespace zone_tactics;
    static const bool verify = strstr(Core.Params, "-zt_verify_geometry") != nullptr;
    auto& cache = zone_tactics::geometry;
    const unsigned generation = geometryGeneration.load(std::memory_order_relaxed);
    if (cache.generation != generation)
    {
        cache = GeometryCache{};
        cache.generation = generation;
    }

    auto& entry = cache.slot(start, direction);
    CoverSurface hit;
    const bool reused = GeometryCache::lookup(entry, start, direction, range, hit);
    static const bool metrics = verify || strstr(Core.Params, "-npc_combat_stats");
    if (metrics && reused)
    {
        hits.fetch_add(1, std::memory_order_relaxed);
        if (hit.distance < 0.f)
            emptyHits.fetch_add(1, std::memory_order_relaxed);
        if (tree_only)
            trees.fetch_add(1, std::memory_order_relaxed);
    }
    if (!reused || verify)
    {
        // Keep the original material filter and nearest-hit semantics on misses.
        static thread_local CDB::COLLIDER collider;
        CDB::ray_query_filtered(
            collider, CDB::OPT_ONLYNEAREST | CDB::OPT_CULL, model, start, direction, range, is_solid, &ctx);
        CoverSurface actual;
        if (collider.r_count())
        {
            const auto& result = *collider.r_begin();
            if (result.id < 0 || static_cast<u32>(result.id) >= count)
                return -1.f;
            const auto* material = GMLib.GetMaterialByIdx(triangles[result.id].material);
            actual = {result.range, xr_strcmp(material->m_Name.c_str(), "materials\\tree_trunk") == 0};
        }
        if (reused)
        {
            ++verified;
            if (actual.distance != hit.distance || actual.tree != hit.tree)
            {
                ++mismatches;
                entry.range = 0.f;
            }
        }
        else
            entry = {start, direction, range, actual};
        hit = actual;
    }
    if (metrics && (queries.fetch_add(1, std::memory_order_relaxed) & 511u) == 511u)
        report_geometry();
    return !tree_only || hit.tree ? hit.distance : -1.f;
}

static float ray_pick_cover(const Fvector& start, const Fvector& direction, float range)
{
    return ray_pick_solid(start, direction, range, false);
}

namespace zone_tactics
{
static PositionReservations positions;

bool pin_position(u32 seat, u32 owner, u32 token)
{
    return positions.pin(seat, owner, token);
}

bool unpin_position(u32 seat, u32 token)
{
    return positions.release(seat, token, true);
}

void reset_position_reservations()
{
    positions.reset();
}

static bool valid_position(u32 v)
{
    const auto* graph = ai().get_level_graph();
    return g_pGameLevel && graph && graph->valid_vertex_id(v);
}

static bool combat_order_free(u32 vid, u32 owner)
{
    return valid_position(vid) && positions.free(vid, owner, Device.dwTimeGlobal);
}

static bool combat_cover_reserved(u32 vid, u32 except)
{
    return positions.occupied(vid, except);
}

static u32 reserve_combat_position(u32 vid, u32 owner, u32 ttl)
{
    return valid_position(vid) ? positions.claim(vid, owner, ttl, Device.dwTimeGlobal) : 0;
}

static bool renew_combat_position(u32 vid, u32 token, u32 ttl)
{
    return valid_position(vid) && positions.renew(vid, token, ttl, Device.dwTimeGlobal);
}

static u32 reserve_combat_cover(u32 seat, u32 step, u32 owner, u32 order)
{
    if (!valid_position(seat) || !valid_position(step))
        return 0;
    return positions.cover(seat, step, owner, order, Device.dwTimeGlobal);
}

static bool release_combat_position(u32 vid, u32 token)
{
    return positions.release(vid, token);
}
} // namespace zone_tactics

static int expire_squads(zone_tactics::SquadQueue* queue, u32 now, u32 ttl, luabind::object rows)
{
    if (luabind::type(rows) != LUA_TTABLE)
        return 0;
    int index = 0;
    queue->expire(now, ttl, [&](u32 id) { rows[++index] = id; });
    return index;
}

static luabind::object choose_combat_pair(const luabind::object& list, double radius, double close,
    u32 oldLead, u32 oldWing, u32 focus)
{
    auto result = luabind::newtable(list.interpreter());
    if (luabind::type(list) != LUA_TTABLE || !(radius > 0 && radius <= 100 && close >= 0 && close <= 25))
        return result;
    zone_tactics::Fighter members[20]{};
    int count = 0;
    for (; count <= 20; ++count)
    {
        const luabind::object row = list[count + 1];
        if (luabind::type(row) == LUA_TNIL)
            break;
        if (count == 20 || luabind::type(row) != LUA_TTABLE)
            return result;
        auto& f = members[count];
        const luabind::object slot = row["slot"], sight = row["sight"], pos = row["pos"];
        const auto* p = luabind::object_cast_nothrow<const Fvector*>(pos, static_cast<const Fvector*>(nullptr));
        if (!p || !_valid(*p) || luabind::type(slot) != LUA_TTABLE)
            return result;
        f.position = *p;
        f.id = luabind::object_cast_nothrow<u32>(slot["id"], u32(-1));
        f.target = luabind::object_cast_nothrow<u32>(row["target"], u32(-1));
        f.range = luabind::object_cast_nothrow<double>(row["limit"], -1.);
        if (f.id >= 65535 || f.target >= 65535 || !(f.range >= close && f.range <= 150))
            return result;
        f.travelling = luabind::object_cast_nothrow<bool>(row["travelling"], false);
        f.resting = luabind::object_cast_nothrow<bool>(row["resting"], false);
        f.sees = luabind::type(sight) == LUA_TTABLE;
        if (f.sees)
        {
            const luabind::object contact = sight["pos"];
            const auto* seen = luabind::object_cast_nothrow<const Fvector*>(contact, static_cast<const Fvector*>(nullptr));
            if (!seen || !_valid(*seen))
                return result;
            f.contact = *seen;
            f.score = luabind::object_cast_nothrow<double>(row["score"], 1.e9);
            if (!(f.score >= -5. && f.score < 1.e9))
                return result;
        }
    }
    const auto pair = zone_tactics::choose_pair(members, count, radius, close, oldLead, oldWing, focus);
    result["valid"] = true;
    if (pair.lead >= 0)
    {
        result["lead"] = pair.lead + 1;
        result["wing"] = pair.wing + 1;
    }
    return result;
}

// Rank the first few metres only. A straight line is not a prediction of
// the entire level path, especially around static obstacles.
static unsigned lane_pressure(const Fvector& delta, const Fvector& lane)
{
    const float d2 = lane.x * lane.x + lane.z * lane.z;
    const float along = delta.x * lane.x + delta.z * lane.z;
    if (d2 < 1.f || along <= 0.f || along > d2 || delta.y * delta.y > .5625f)
        return 0;
    const float cross = delta.x * lane.z - delta.z * lane.x;
    return cross * cross < .36f * d2 ? (along * along < 2.25f * d2 ? 2 : 1) : 0;
}

static luabind::object combat_positions(CScriptGameObject* npc, const Fvector& pos, const Fvector& anchor,
    const Fvector& target, const Fvector& aim, const luabind::object& options, bool guided)
{
    auto* L = options.interpreter();
    auto result = luabind::newtable(L);
    auto* graph = ai().get_level_graph();
    if (!g_pGameLevel || !graph || !npc || !npc->IsStalker() || !_valid(pos) || !_valid(anchor) ||
        !_valid(target) || !_valid(aim) || luabind::type(options) != LUA_TTABLE)
        return result;
    const auto number = [&](pcstr key) {
        const luabind::object value = options[key];
        return luabind::object_cast_nothrow<float>(value, -1.f);
    };
    const zone_tactics::PositionLimits limits{number("radius"), number("step"), number("spacing2"),
        number("floor_delta"), number("close"), number("range"), number("weapon")};
    const u32 from = npc->level_vertex_id();
    if (!limits.valid() || !graph->valid_vertex_id(from) || graph->is_sheer_island(from))
        return result;
    const zone_tactics::PositionSearch search{from, graph->vertex_position(from), pos, anchor, target, limits};
    u32 seen[8];
    int count = 0;
    const auto emit = [&](u32 id, pcstr kind) {
        if (id == from || !graph->valid_vertex_id(id) || count >= 8)
            return;
        for (int i = 0; i < count; ++i)
            if (seen[i] == id)
                return;
        seen[count++] = id;
        const auto q = graph->vertex_position(id);
        auto entry = luabind::newtable(L);
        entry["vid"] = id;
        entry["kind"] = kind;
        entry["p"] = q;
        if (const auto reason = search.reject(q, true))
            entry["reject"] = reason;
        if (!guided)
            entry["ordinary"] = !search.reject(q, false);
        result[count] = entry;
    };
    result["valid"] = true;
    if (guided)
    {
        result["rays"] = 0;
        Fvector direction;
        direction.set(aim.x - search.origin.x, 0.f, aim.z - search.origin.z);
        const float length = direction.magnitude();
        if (!_valid(length) || length < limits.close)
            return result;
        direction.mul(1.f / length);
        const auto scan = zone_tactics::scan_obstacles(search.origin, direction, limits.radius, ray_pick_cover);
        result["rays"] = int(scan.rays);
        if (scan.count)
            result["nearest"] = scan.hits[0].distance;
        for (unsigned i = 0; i < scan.count; ++i)
            search.around(scan.hits[i].point, aim, vertex_in_direction, emit);
    }
    else
    {
        const auto* cover = npc->best_cover(pos, target, limits.radius, limits.close, limits.range);
        if (cover && !cover->m_is_smart_cover)
            emit(cover->level_vertex_id(), "cover");
        u32 flank[2];
        unsigned n = 0;
        search.flanks(vertex_in_direction, [&](u32 id, pcstr) {
            if (n < 2 && id != from && graph->valid_vertex_id(id))
                flank[n++] = id;
        });
        static const bool off = strstr(Core.Params, "-npc_crowd_off") != nullptr;
        if (!off && n == 2 && flank[0] != flank[1])
        {
            Fvector lanes[2];
            for (unsigned i = 0; i < 2; ++i)
                lanes[i].sub(graph->vertex_position(flank[i]), pos);
            unsigned pressure[2] = {};
            xr_vector<IGameObject*> neighbours;
            Level().ObjectSpace.GetNearest(neighbours, pos, 3.f, &npc->object());
            for (auto* other : neighbours)
            {
                if (!other->cast_stalker() || !other->cast_entity_alive()->g_Alive())
                    continue;
                Fvector delta;
                delta.sub(other->Position(), pos);
                if (delta.square_magnitude() > 9.f)
                    continue;
                for (unsigned i = 0; i < 2; ++i)
                    pressure[i] += lane_pressure(delta, lanes[i]);
            }
            // Preserve squad spacing on ties and minor differences.
            if (pressure[0] >= pressure[1] + 2)
            {
                if (npc_combat_stats::enabled())
                    Msg("[crowd_lane] prefer_second=%u/%u", pressure[0], pressure[1]);
                std::swap(flank[0], flank[1]);
            }
        }
        for (unsigned i = 0; i < n; ++i)
            emit(flank[i], "flank");
    }
    return result;
}

static luabind::object scan_cover_obstacles(lua_State* L, const Fvector& origin, const Fvector& aim, float radius)
{
    luabind::object result = luabind::newtable(L);
    result["rays"] = 0;
    if (!g_pGameLevel || !_valid(origin) || !_valid(aim) || !_valid(radius) || radius <= 0.f || radius > 12.f)
        return result;
    Fvector forward;
    forward.set(aim.x - origin.x, 0.f, aim.z - origin.z);
    const float length = forward.magnitude();
    if (!_valid(length) || length < EPS_L)
        return result;
    forward.mul(1.f / length);
    const auto scan = zone_tactics::scan_obstacles(origin, forward, radius, ray_pick_cover);
    result["rays"] = int(scan.rays);
    for (unsigned i = 0; i < scan.count; ++i)
    {
        luabind::object hit = luabind::newtable(L);
        hit["p"] = scan.hits[i].point;
        hit["d"] = scan.hits[i].distance;
        result[int(i) + 1] = hit;
    }
    return result;
}

static float ray_pick_tree(const Fvector& start, const Fvector& direction, float range)
{
    return ray_pick_solid(start, direction, range, true);
}

// What an NPC eye ray keeps after the static surfaces on the segment, accumulated as Feel::Vision does:
// the product of their vision transparency factors (1 - clear, 0 - opaque). A bush or a branch can be
// passable for bullets and the cover rays above, yet the engine vision does not see through it.
static float ray_vision_transparency(const Fvector& start, const Fvector& direction, float range)
{
    if (!g_pGameLevel || !_valid(start) || !_valid(direction) || !_valid(range) || range <= 0.f ||
        !fsimilar(direction.square_magnitude(), 1.f, EPS_L))
        return -1.f;

    auto& space = Level().ObjectSpace;
    const auto* model = space.GetStaticModel();
    const auto* triangles = space.GetStaticTris();
    const auto* verts = space.GetStaticVerts();
    const auto count = model ? model->get_tris_count() : 0u;
    if (!triangles || !verts || !count)
        return -1.f;

    // Single-pass filtered BVH query with OPT_ONLYFIRST (no OPT_CULL): non-foliage back-faces are skipped inside
    // apply_static_vision_hit to preserve exact OPT_CULL behavior on solid geometry, while single-sided foliage
    // (materials\bush, materials\bush_sux) attenuates visibility symmetrically from both sides. Triggers immediate
    // BVH early-exit the instant visibility reaches 0.
    struct VisionTransparencyFilterCtx
    {
        const CDB::TRI* triangles;
        const Fvector* verts;
        u32 count;
        u32 vertices;
        Fvector dir;
        float visibility;
    };
    VisionTransparencyFilterCtx ctx{triangles, verts, count, u32(model->get_verts_count()), direction, 1.f};
    const auto check_opaque = [](u32 prim_id, float /*hit_range*/, void* raw_ctx) -> bool
    {
        auto& c = *static_cast<VisionTransparencyFilterCtx*>(raw_ctx);
        if (prim_id >= c.count)
            return false;
        const CDB::TRI& T = c.triangles[prim_id];
        if (T.material >= GMLib.CountMaterial() || T.verts[0] >= c.vertices ||
            T.verts[1] >= c.vertices || T.verts[2] >= c.vertices)
            return true; // Unknown surface blocks vision.
        const auto* material = GMLib.GetMaterialByIdx(T.material);
        return game_mtl_ray::apply_static_vision_hit(
            c.verts[T.verts[0]], c.verts[T.verts[1]], c.verts[T.verts[2]],
            c.dir, material->Flags.get(), material->fShootFactor, material->fVisTransparencyFactor,
            c.visibility).stop_ray;
    };

    static thread_local CDB::COLLIDER collider;
    CDB::ray_query_filtered(
        collider, CDB::OPT_ONLYFIRST, model, start, direction, range, check_opaque, &ctx);
    return collider.r_count() ? 0.f : ctx.visibility;
}

u8 get_active_cam()
{
    CActor* actor = smart_cast<CActor*>(Level().CurrentViewEntity());
    if (actor)
        return (u8)actor->active_cam();

    return 255;
}

void set_active_cam(u8 mode)
{
    CActor* actor = smart_cast<CActor*>(Level().CurrentViewEntity());
    if (actor && mode <= eacMaxCam)
        actor->cam_Set((EActorCameras)mode);
}
//-Alundaio

void iterate_online_objects(luabind::functor<bool> functor)
{
    for (u16 i = 0; i < 0xffff; ++i)
    {
        CGameObject* pGameObject = smart_cast<CGameObject*>(Level().Objects.net_Find(i));
        if (pGameObject && functor(pGameObject->lua_game_object()))
            return;
    }
}

// KD: raypick
bool ray_pick(const Fvector& start, const Fvector& dir, float range,
              collide::rq_target tgt, script_rq_result& script_R,
              CScriptGameObject* ignore_object)
{
    collide::rq_result R;
    IGameObject* ignore = nullptr;
    if (ignore_object)
        ignore = smart_cast<IGameObject*>(&(ignore_object->object()));
    if (Level().ObjectSpace.RayPick(start, dir, range, tgt, R, ignore))
    {
        script_R.set(R, start, dir); // D2 (plans/addon_base_building): with the normal and the material
        return true;
    }
    return false;
}

static bool combat_lane(CScriptGameObject* npc, const Fvector& origin, const Fvector& aim, u32 target, float range)
{
    if (!npc || !_valid(origin) || !_valid(aim) || target > 65535 || !(range > 0 && range <= 150))
        return false;
    Fvector dir;
    dir.sub(aim, origin);
    const float distance = dir.magnitude();
    if (!(distance > 0.2f && distance <= range + 2.f))
        return false;
    dir.normalize_safe();
    if (ray_pick_cover(origin, dir, distance) >= 0 || ray_vision_transparency(origin, dir, distance) <= 0)
        return false;
    // Dynamic friends and doors must never be cached.
    collide::rq_result hit;
    return !Level().ObjectSpace.RayPick(origin, dir, distance, collide::rqtObject, hit, &npc->object()) ||
        (target != 65535 && hit.O && hit.O->ID() == target);
}

// Test low cover first, then both corners. A narrow obstacle may still be a corner.
static int combat_pose(CScriptGameObject* npc, const Fvector& p, const Fvector& f,
    const Fvector& aim, u32 target, float range, luabind::object out, bool scan)
{
    if (!npc || !_valid(p) || !_valid(f) || !_valid(aim) || luabind::type(out) != LUA_TTABLE ||
        fabsf(f.square_magnitude() - 1.f) > 0.001f || fabsf(f.y) > 0.001f)
        return 0;
    int probes = 0, lanes = 0;
    const auto point = [&](const Fvector& dir, float side, float h, float ahead = 0.f)
    {
        return Fvector{p.x - dir.z * side + dir.x * ahead, p.y + h, p.z + dir.x * side + dir.z * ahead};
    };
    const auto solid = [&](const Fvector& pos, const Fvector& dir, float distance)
    {
        ++probes;
        return ray_pick_cover(pos, dir, distance);
    };
    const auto clear = [&](const Fvector& a, const Fvector& b)
    {
        ++lanes;
        return combat_lane(npc, a, b, target, range);
    };
    const auto finish = [&](int kind, pcstr reason)
    {
        out["probes"] = probes;
        out["lanes"] = lanes;
        if (reason)
            out["reason"] = reason;
        return kind;
    };
    const auto success = [&](int kind, float yaw, const Fvector& muzzle)
    {
        out["yaw"] = yaw;
        out["muzzle"] = Fvector(muzzle);
        return finish(kind, nullptr);
    };
    const auto eye = point(f, 0, 1.5f);
    const float wall = solid(eye, f, scan ? 4.5f : 1.8f);
    if (scan && wall >= 0)
        out["front"] = wall;
    if (wall >= 0 && wall <= 1.8f)
    {
        if (wall < 0.35f || ray_pick_tree(eye, f, 1.8f) < 0)
            return finish(0, "reject_wall");
        return finish(5, nullptr);
    }
    const float d = solid(point(f, 0, 0.82f), f, scan ? 4.1f : 2.1f);
    if (scan && d >= 0 && (wall < 0 || d < wall))
        out["front"] = d;
    pcstr failure = wall >= 0 || d >= 0 ? "reject_offset" : "reject_open";
    if (d >= 0.45f && d <= 2.1f)
    {
        const auto wide = [&](float side)
        {
            const float edge = solid(point(f, side, 0.82f), f, 2.1f);
            return edge >= 0.4f && fabsf(edge - d) <= 0.4f;
        };
        failure = "reject_width";
        if (wide(-0.32f) && wide(0.32f))
        {
            const bool low = solid(point(f, 0, 1.06f), f, d + 0.4f) < 0;
            const auto muzzle = point(f, -0.16f, low ? 0.99f : 1.38f, low ? 0.74f : 0.22f);
            failure = "reject_low_lane";
            if (clear(point(f, 0, 1.4f), aim) && clear(muzzle, aim))
            {
                if (!low)
                    return success(1, atan2f(-f.z, -f.x), muzzle);
                if (solid(point(f, -0.16f, 0.99f), f, 0.74f) < 0 && clear(eye, point(f, 0, 1.5f, -1.2f)))
                    return success(2, atan2f(f.x, -f.z), muzzle);
                failure = "reject_back";
            }
        }
    }
    float nearest = 4.f;
    for (int sign : {1, -1})
    {
        const Fvector face{(f.x + sign * f.z) * 0.707107f, 0, (f.z - sign * f.x) * 0.707107f};
        const auto idle = point(face, -0.2f * sign, 1.5f);
        const float edge = solid(idle, face, scan ? 3.f : 1.55f);
        if (edge < 0)
            continue;
        if (scan && edge < nearest)
        {
            nearest = edge;
            out["edge"] = edge;
            out["side"] = -sign;
        }
        if (!xr_strcmp(failure, "reject_open"))
            failure = "reject_offset";
        if (edge < 0.4f || edge > 1.55f)
            continue;
        if (xr_strcmp(failure, "reject_corner_lane"))
            failure = "reject_lip";
        Fvector line;
        line.sub(aim, idle);
        if (line.magnitude() < 0.1f || solid(idle, line.normalize_safe(), 1.8f) < 0.3f)
            continue;
        failure = "reject_corner_lane";
        const auto muzzle = point(f, 0.35f * sign, 1.45f);
        if (clear(eye, aim) && clear(eye, muzzle) && clear(muzzle, aim))
            return success(sign == 1 ? 3 : 4, atan2f(-face.z, -face.x), muzzle);
    }
    return finish(0, failure);
}

// The GW bridge checks script-owned restrictions and animation occupancy.
static bool combat_tree_step(CScriptGameObject* npc, const Fvector& p, const Fvector& dir,
    const Fvector& aim, u32 target, float range, luabind::object out, const luabind::functor<bool>& available)
{
    if (!npc || !available || !ai().get_level_graph() || !_valid(p) || !_valid(dir) || !_valid(aim) ||
        fabsf(dir.square_magnitude() - 1.f) > 0.001f || fabsf(dir.y) > 0.001f || luabind::type(out) != LUA_TTABLE)
        return false;
    const auto point = [&](double side, float h, double ahead)
    {
        return Fvector{float(p.x - dir.z * side + dir.x * ahead), p.y + h, float(p.z + dir.x * side + dir.z * ahead)};
    };
    int lanes = 0;
    const auto clear = [&](const Fvector& a, const Fvector& b)
    {
        ++lanes;
        return combat_lane(npc, a, b, target, range);
    };
    // Two distinct firing frames in each tree clip.
    static constexpr double offsets[][6] = {{0.908,-0.159,0.89,0.73,0.75,0.89},
        {-0.666,-0.196,-0.80,-0.93,-0.93,0.79}};
    for (int i = 0; i < 2; ++i)
    {
        const auto& a = offsets[i];
        const auto dest = point(a[0], 0, a[1]);
        const auto& graph = ai().level_graph();
        const u32 step = graph.vertex_id(dest);
        if (!graph.valid_vertex_id(step) || !available(step))
            continue;
        const auto foot = graph.vertex_position(step);
        if (foot.distance_to_sqr(dest) > 0.30f || fabsf(foot.y - p.y) >= 0.3f)
            continue;
        const auto muzzle = point(a[4], 1.4f, a[5]);
        if (clear(point(0,1.5f,0), point(a[0],1.5f,a[1])) &&
            clear(point(a[2],1.54f,0), aim) && clear(point(a[3],1.4f,0.16), muzzle) && clear(muzzle, aim))
        {
            out["step"] = step;
            out["left"] = i == 0;
            out["yaw"] = atan2f(dir.x, -dir.z);
            out["muzzle"] = Fvector(muzzle);
            out["checks"] = lanes;
            return true;
        }
    }
    out["checks"] = lanes;
    return false;
}

static bool combat_neighbors(u32 from, const Fvector& dir, luabind::object scan,
    const luabind::functor<bool>& accept)
{
    if (!accept || !ai().get_level_graph() || !ai().level_graph().valid_vertex_id(from) ||
        !_valid(dir) || fabsf(dir.square_magnitude()-1.f)>0.001f || fabsf(dir.y)>0.001f ||
        luabind::type(scan)!=LUA_TTABLE)
        return false;
    const float front = luabind::object_cast_nothrow<float>(scan["front"], -1.f);
    int sign = luabind::object_cast_nothrow<int>(scan["side"], 0);
    if (sign != 1 && sign != -1)
        sign = 0;
    if (front < 0 && !sign)
    {
        const auto p = ai().level_graph().vertex_position(from);
        float nearest = 4.f;
        for (int s : {1,-1})
        {
            const Fvector eye{p.x-dir.z*s*0.7f,p.y+1.5f,p.z+dir.x*s*0.7f};
            const float hit = ray_pick_cover(eye,dir,3.8f);
            if (hit >= 0 && hit < nearest)
            {
                sign = s;
                nearest = hit;
            }
        }
        scan["extra"] = 2;
        if (!sign)
            return false;
        scan["side"] = sign;
    }
    u32 seen[9];
    int count = 0;
    const auto check = [&](Fvector direction, float distance) -> bool
    {
        const auto id = vertex_in_direction(from,direction,distance);
        if (id == from || std::find(seen,seen+count,id) != seen+count)
            return false;
        seen[count++] = id;
        return accept(id);
    };
    if (front > 1.8f && (check(dir,std::min(2.8f,front-1.1f)) ||
        check(dir,front<2.5f ? 0.7f : std::min(2.8f,front-1.3f)) ||
        (front<3.9f && check(dir,std::min(2.8f,front-0.8f)))))
        return true;
    const float s = sign ? float(sign) : 1.f;
    Fvector side{-dir.z*s,0,dir.x*s};
    for (float distance : {0.7f,1.4f})
    {
        if (check(side,distance) || (front>=0 && check(Fvector{-side.x,0,-side.z},distance)))
            return true;
    }
    if (sign)
        for (float ahead : {1.f,-1.f})
        {
            Fvector diagonal{side.x+dir.x*ahead,0,side.z+dir.z*ahead};
            if (check(diagonal.normalize_safe(),1.f))
                return true;
        }
    return false;
}

// The callback supplies GW eligibility, line of fire, destination and planner binding.
static bool combat_orders(luabind::object group, luabind::object lead, luabind::object wing, u32 now,
    u32 memory, u32 ttl, bool move, const luabind::functor<bool>& bridge)
{
    using O = luabind::object;
    const auto table = [](const O& t){ return luabind::type(t)==LUA_TTABLE; };
    const auto number = [](const O& t, pcstr key){ return luabind::object_cast_nothrow<u32>(t[key],u32(-1)); };
    const auto yes = [](const O& t, pcstr key){ return luabind::object_cast_nothrow<bool>(t[key],false); };
    const auto same = [](const O& a, const O& b){ return a == b; };
    if (!bridge || !ttl || ttl > 10000 || memory > ttl || !table(group) || !table(lead) || !table(wing) || !table(lead["sight"]) ||
        !table(lead["slot"]) || !table(wing["slot"]))
        return false;
    O a = lead["slot"], b = wing["slot"];
    const O route = a["role"], holder = b["role"], sight = lead["sight"];
    const auto target = number(lead,"target");
    const u32 squad = number(group, "id");
    if (squad >= 0xffff || number(a, "id") >= 0xffff || number(b, "id") >= 0xffff ||
        number(a, "id") == number(b, "id") || target >= 0xffff || number(sight, "id") != target ||
        number(wing, "target") >= 0xffff ||
        (table(wing["sight"]) && number(O(wing["sight"]), "id") != number(wing, "target")))
        return false;
    // Never carry arrival, obstruction or reservation state into a new assignment.
    const auto active = [&](const O& role, const O& slot)
    {
        return table(role) && number(role, "squad") == squad && number(role, "id") == number(slot, "id") &&
            luabind::object_cast_nothrow<double>(role["expires"], 0.) > now;
    };
    const bool liveRoute = active(route, a), liveHolder = active(holder, b);
    const auto kind = [](const O& role, pcstr name)
    {
        const auto value = luabind::object_cast_nothrow<pcstr>(role["kind"], static_cast<pcstr>(nullptr));
        return value && !xr_strcmp(value,name);
    };
    // Extra members share the primary observer. Never replace its live order
    // or change its own firing sector when adding another moving member.
    const bool extra = yes(group, "additional");
    if (extra && (!liveRoute || !kind(route, "hold") || number(route, "target") != target ||
        !same(route["name"], sight["name"]) || !table(wing["sight"])))
        return false;
    if (!extra && move && same(group["wing"],a) && same(group["lead"],b) && liveRoute && liveHolder &&
        (kind(route,"smart") || kind(route,"assault")) && number(route,"vid")!=u32(-1) && !yes(route,"arrived") &&
        number(route,"squad")==number(group,"id") && number(route,"target")==target && same(route["name"],sight["name"]) &&
        kind(holder,"hold") && number(holder,"squad")==number(group,"id") &&
        number(holder,"target")==number(wing,"target") && now-number(holder,"seen")<memory && bridge("preserve",lead,wing,group))
        return true;
    if (!extra && move && table(wing["sight"]) && target==number(wing,"target") && !table(a["cover"]) && !table(b["cover"]) &&
        (!liveHolder || number(holder,"vid")==u32(-1) || yes(holder,"arrived")))
    {
        const bool holding = liveRoute && kind(route,"hold");
        const bool edge = holding && number(route,"target")==target && number(route,"edge_vid")!=u32(-1) &&
            bridge("edge",lead,wing,group);
        if ((edge || ((!holding || number(route,"blocked")!=u32(-1)) && !bridge("lane",lead,wing,group))) &&
            bridge("lane",wing,lead,group))
        {
            std::swap(lead,wing);
            std::swap(a,b);
        }
    }
    const O threat = lead["sight"], own = wing["sight"], sector = table(own) ? own : threat;
    group["focus"] = threat;
    O order = luabind::newtable(group.interpreter());
    order["sector"] = sector;
    const O previous = b["role"], pose = b["cover"];
    const bool matching = active(previous, b) && number(previous,"target")==number(sector,"id") &&
        same(previous["name"],sector["name"]);
    const bool keep = matching && table(pose) && !yes(pose,"closing") && same(pose["role"],previous);
    if (keep || (move && matching && number(previous,"vid")!=u32(-1) && bridge("reuse",lead,wing,order)))
    {
        if (number(previous,"vid")!=u32(-1))
        {
            order["vid"] = number(previous,"vid");
            order["point"] = O(previous["point"]);
            order["kind"] = O(previous["kind"]);
        }
    }
    else if (move)
    {
        const bool stationary = table(own) && bridge("stationary",lead,wing,order);
        if (!stationary || !matching)
        {
            order["stationary"] = stationary;
            bridge("search",lead,wing,order);
        }
    }
    if (!keep && number(order,"vid")==u32(-1) && !table(own) && (!move || !bridge("probe",lead,wing,order)))
        return false;
    if (luabind::type(order["kind"])==LUA_TNIL)
        order["kind"] = number(sector,"id")==number(threat,"id") ? "support" : "sector";
    order["group"] = group;
    if (!bridge("prepare", lead, wing, order))
        return false;
    const auto assign = [&](O slot, const O& contact, bool moving)
    {
        const O label = moving ? O(order["kind"]) : O(group.interpreter(), "hold");
        const u32 vertex = moving ? number(order, "vid") : u32(-1);
        O role = slot["role"];
        // Swapping stationary roles must not cancel an active cover animation.
        const bool replace = !active(role, slot) ||
            number(role, "target") != number(contact, "id") || !same(role["name"], contact["name"]) ||
            number(role, "vid") != vertex || (vertex != u32(-1) && !same(role["kind"], label));
        slot["squad"] = number(group, "id");
        if (replace)
        {
            if (!bridge("replace", slot, contact, order))
                return false;
            slot["sent"] = luabind::nil;
            role = luabind::newtable(group.interpreter());
            role["id"] = number(slot, "id");
            role["squad"] = number(group, "id");
            role["target"] = number(contact, "id");
            role["name"] = O(contact["name"]);
            if (vertex != u32(-1))
            {
                role["vid"] = vertex;
                role["point"] = O(order["point"]);
                role["issued"] = now;
                role["ordered_vid"] = vertex;
            }
        }
        // Renewal checks the old deadline before writing the new one.
        if (!bridge("claim", slot, role, order))
            return false;
        role["kind"] = label;
        role["anchor"] = luabind::nil;
        role["last"] = O(contact["pos"]);
        role["seen"] = number(contact, "seen");
        role["expires"] = double(now) + ttl;
        if (replace)
        {
            slot["role"] = role;
            bridge("issued", slot, role, order);
        }
        return true;
    };
    if ((!extra && !assign(a, threat, false)) || !assign(b, sector, true))
        return false;
    O hold = a["role"], support = b["role"];
    if (!table(hold) || !table(support))
        return false;
    support["anchor"] = O(lead["pos"]);
    support["relay"] = luabind::nil;
    if (extra)
        return true;
    hold["relay"] = luabind::nil;
    if (move && table(own) && number(wing,"target")==number(lead,"target") && !table(b["cover"]) &&
        bridge("checked",lead,wing,order))
        hold["relay"] = O(wing["pos"]);
    return true;
}

static int combat_fire_state(luabind::object role, bool moving, bool visible, bool clear,
    u32 now, u32 memory, u32 interval)
{
    if (luabind::type(role) != LUA_TTABLE || !memory || !interval)
        return -1;
    const auto elapsed = [&](pcstr key, bool active)
    {
        if (!active)
        {
            role[key] = luabind::nil;
            return 0u;
        }
        const u32 since = luabind::object_cast_nothrow<u32>(role[key], now);
        role[key] = since;
        return now - since;
    };
    const u32 blind = elapsed("blind", !moving && !visible);
    const u32 blocked = elapsed("blocked", !moving && visible && !clear);
    if (blind >= memory)
        return -1;
    if (blocked >= interval)
        return -2;
    return moving ? 2 : !visible ? 0 : clear ? 1 : 3;
}

// Graff46
void jump_to_level(const Fvector& m_position, u32 m_level_vertex_id, GameGraph::_GRAPH_ID m_game_vertex_id, const Fvector& m_angles)
{
    NET_Packet p;
    p.w_begin(M_CHANGE_LEVEL);
    p.w(&m_game_vertex_id, sizeof(m_game_vertex_id));
    p.w(&m_level_vertex_id, sizeof(m_level_vertex_id));
    p.w_vec3(m_position);
    p.w_vec3(m_angles);
    Level().Send(p, net_flags(TRUE));
}

// XXX nitrocaster: one can export enum like class, without defining dummy type
template<typename T>
struct EnumCallbackType {};

void CLevel::script_register(lua_State* luaState)
{
    using namespace luabind;
    using namespace luabind::policy;

    class_<CEnvDescriptor>("CEnvDescriptor")
        .def_readonly("fog_density", &CEnvDescriptor::fog_density)
        .def_readonly("far_plane", &CEnvDescriptor::far_plane),

    class_<CEnvironment>("CEnvironment")
        .def("current", current_environment);

    module(luaState)
    [
        class_<CRayPick>("ray_pick")
            .def(constructor<>())
            .def(constructor<Fvector&, Fvector&, float, collide::rq_target, CScriptGameObject*>())
            .def("set_position", &CRayPick::set_position)
            .def("set_direction", &CRayPick::set_direction)
            .def("set_range", &CRayPick::set_range)
            .def("set_flags", &CRayPick::set_flags)
            .def("set_ignore_object", &CRayPick::set_ignore_object)
            .def("query", &CRayPick::query)
            .def("get_result", &CRayPick::get_result)
            .def("get_object", &CRayPick::get_object)
            .def("get_distance", &CRayPick::get_distance)
            .def("get_element", &CRayPick::get_element),
        class_<script_rq_result>("rq_result")
            .def_readonly("object", &script_rq_result::O)
            .def_readonly("range", &script_rq_result::range)
            .def_readonly("element", &script_rq_result::element)
            // D2 (plans/addon_base_building/plan.md 10.2): the surface of the hit - the normal (static geometry: of
            // the triangle, facing the ray; a bone: the face of its shape; else -dir), the game material (index, name)
            .def_readonly("normal", &script_rq_result::normal)
            .def_readonly("material_id", &script_rq_result::material_id)
            .property("material", &script_rq_result::get_material)
            .def(constructor<>()),
        class_<EnumCallbackType<collide::rq_target>>("rq_target")
            .enum_("targets")
            [
                value("rqtNone", int(collide::rqtNone)),
                value("rqtObject", int(collide::rqtObject)),
                value("rqtStatic", int(collide::rqtStatic)),
                value("rqtShape", int(collide::rqtShape)),
                value("rqtObstacle", int(collide::rqtObstacle)),
                value("rqtBoth", int(collide::rqtBoth)),
                value("rqtDyn", int(collide::rqtDyn))
            ],
        class_<ESingleGameDifficulty>("game_difficulty")
            .enum_("game_difficulty")
            [
                value("novice",  int(egdNovice)),
                value("stalker", int(egdStalker)),
                value("veteran", int(egdVeteran)),
                value("master",  int(egdMaster))
            ]
    ];

    module(luaState, "level")
    [
        def("aurelius_hud_state", &aurelius_hud_state),
        def("survival_traits_state", &survival_traits_state),
        def("survival_traits_set", &survival_traits_set),
        def("command_prepare", &command_mode::prepare),
        def("command_begin", &command_mode::begin),
        def("command_end", &command_mode::end),
        def("command_active", &command_mode::active),
        def("command_expanded", &command_mode::expanded),
        def("command_set_expanded", &command_mode::set_expanded),
        def("command_camera_position", &command_mode::camera_position),
        def("command_camera_direction", &command_mode::camera_direction),
        def("command_set_camera", &command_mode::set_camera),
        def("command_poll", &command_mode::poll),
        def("command_cursor", &command_mode::cursor),
        def("command_pick", &command_mode::pick),
        def("command_minimap_pick", &command_mode::minimap_pick),
        def("command_project", &command_mode::project),
        def("command_input_blocked", &command_mode::input_blocked),
        def("command_select_visuals", &command_mode::select_visuals),
        def("command_pulse", &command_mode::pulse),
        def("command_wake", &command_mode::wake),
        def("command_npc_marker", &command_mode::npc_marker),
        def("command_npc_selection", &command_mode::npc_selection),
        def("command_npc_portrait", &command_mode::npc_portrait),
        def("command_anchor_npc", &command_mode::anchor_npc),
        def("command_anchor_remove", &command_mode::anchor_remove),
        def("evolution_supported", &mutant_evolution::supported),
        def("evolution_create_gps", &CreateEvolutionGPS),
        def("evolution_gps_contact_count", &EvolutionGPSContactCount),
        def("evolution_prepare", &mutant_evolution::prepare),
        def("evolution_prepared", &mutant_evolution::prepared),
            def("evolution_set_saves_unlocked", &mutant_evolution::set_saves_unlocked),
            def("evolution_can_player_save", &mutant_evolution::can_player_save),
        def("evolution_host_remaining", &mutant_evolution::host_remaining),
        def("evolution_selected_host", &mutant_evolution::selected_host),
        def("evolution_ready", &mutant_evolution::ready),
        def("evolution_level_changing", &mutant_evolution::level_changing),
        def("evolution_begin", &mutant_evolution::begin),
        def("evolution_transfer", &mutant_evolution::transfer),
        def("evolution_end", &mutant_evolution::end),
        def("evolution_body", &mutant_evolution::body),
        def("evolution_can_place", &mutant_evolution::can_place),
        def("evolution_busy", &mutant_evolution::busy),
        def("evolution_feed", &mutant_evolution::feed),
        def("evolution_god_mode", &mutant_evolution::god_mode),
        def("evolution_ability_cooldown", &mutant_evolution::ability_cooldown),
            def("evolution_restore_ability_cooldown", &mutant_evolution::restore_ability_cooldown),
        def("evolution_configure_stats", &mutant_evolution::configure_stats),
        def("evolution_configure_typed_damage", &mutant_evolution::configure_typed_damage),
        def("evolution_configure_boar_perks", &mutant_evolution::configure_boar_perks),
        def("evolution_start_boar_charge", &mutant_evolution::start_boar_charge),
        def("evolution_start_dog_howl", &mutant_evolution::start_dog_howl),
        def("evolution_stop_dog_howl", &mutant_evolution::stop_dog_howl),
        def("evolution_dog_howl_ally", &mutant_evolution::dog_howl_ally),
        def("evolution_dog_howl_value", &mutant_evolution::dog_howl_value),
        def("evolution_dog_actual_speed", &mutant_evolution::dog_actual_speed),
        def("evolution_configure_zombie_perks", &mutant_evolution::configure_zombie_perks),
        def("evolution_configure_fracture_perks", &mutant_evolution::configure_fracture_perks),
        def("evolution_start_fracture_sweep", &mutant_evolution::start_fracture_sweep),
        def("evolution_fracture_sweep_active", &mutant_evolution::fracture_sweep_active),
        def("evolution_start_zombie_grip", &mutant_evolution::start_zombie_grip),
        def("evolution_zombie_grip_remaining", &mutant_evolution::zombie_grip_remaining),
        def("evolution_zombie_slow_value", &mutant_evolution::zombie_slow_value),
        def("evolution_configure_controller_core", &mutant_evolution::configure_controller_core),
        def("evolution_configure_controller_mode", &mutant_evolution::configure_controller_mode),
        def("evolution_controller_zombie_candidate", &mutant_evolution::controller_zombie_candidate),
        def("evolution_controller_mark_zombie", &mutant_evolution::controller_mark_zombie),
        def("evolution_controller_unmark_zombie", &mutant_evolution::controller_unmark_zombie),
        def("evolution_controller_target_status", &mutant_evolution::controller_target_status),
        def("evolution_controller_stupor_active", &mutant_evolution::controller_stupor_active),
        def("evolution_controller_transition", &mutant_evolution::controller_transition),
        def("evolution_controller_feedback_value", &mutant_evolution::controller_feedback_value),
        def("evolution_controller_target_factor", &mutant_evolution::controller_target_factor),
        def("evolution_configure_pseudodog_perks", &mutant_evolution::configure_pseudodog_perks),
        def("evolution_configure_polter_perks", &mutant_evolution::configure_polter_perks),
        def("evolution_configure_polter_remaining", &mutant_evolution::configure_polter_remaining),
        def("evolution_start_polter_enhanced_throw", &mutant_evolution::start_polter_enhanced_throw),
        def("evolution_polter_enhanced_active", &mutant_evolution::polter_enhanced_active),
        def("evolution_take_polter_enhanced_throw", &mutant_evolution::take_polter_enhanced_throw),
        def("evolution_polter_shots", +[](lua_State* L) -> luabind::object
        {
            auto result=luabind::newtable(L);int index=1;
            for (const auto& shot:mutant_evolution::polter_shots())
            {
                auto row=luabind::newtable(L);
                row["position"]=shot.position;row["alpha"]=shot.alpha;result[index++]=row;
            }
            return result;
        }),
        def("evolution_configure_snork_perks", &mutant_evolution::configure_snork_perks),
        def("evolution_start_snork_leap", &mutant_evolution::start_snork_leap),
        def("evolution_configure_snork_survival", &mutant_evolution::configure_snork_survival),
        def("evolution_configure_cat_perks", &mutant_evolution::configure_cat_perks),
        def("evolution_configure_bloodsucker_perks", &mutant_evolution::configure_bloodsucker_perks),
        def("evolution_start_bloodsucker_cloak", &mutant_evolution::start_bloodsucker_cloak),
        def("evolution_bloodsucker_cloak_remaining", &mutant_evolution::bloodsucker_cloak_remaining),
        def("evolution_bloodsucker_cooldown", &mutant_evolution::bloodsucker_cooldown),
        def("evolution_restore_bloodsucker_cooldown", &mutant_evolution::restore_bloodsucker_cooldown),
        def("evolution_bloodsucker_since_damage", &mutant_evolution::bloodsucker_since_damage),
        def("evolution_bloodsucker_melee_corpse", &mutant_evolution::bloodsucker_melee_corpse),
        def("evolution_configure_chimera_perks", &mutant_evolution::configure_chimera_perks),
        def("evolution_start_chimera_long_pounce", &mutant_evolution::start_chimera_long_pounce),
        def("evolution_chimera_since_damage", &mutant_evolution::chimera_since_damage),
            def("evolution_configure_giant_perks", &mutant_evolution::configure_giant_perks),
            def("evolution_start_giant_stomp", &mutant_evolution::start_giant_stomp),
            def("evolution_configure_giant_motion", &mutant_evolution::configure_giant_motion),
        def("evolution_configure_psy_dog_perks", &mutant_evolution::configure_psy_dog_perks),
        def("evolution_start_psy_dog_pack", &mutant_evolution::start_psy_dog_pack),
        def("evolution_configure_psy_dog_resist", &mutant_evolution::configure_psy_dog_resist),
        def("evolution_psy_dog_pack_remaining", &mutant_evolution::psy_dog_pack_remaining),
        def("evolution_restore_psy_dog_pack_cooldown", &mutant_evolution::restore_psy_dog_pack_cooldown),
            def("evolution_configure_burer_perks", &mutant_evolution::configure_burer_perks),
            def("evolution_start_burer_barrier", &mutant_evolution::start_burer_barrier),
            def("evolution_configure_burer_secondary", &mutant_evolution::configure_burer_secondary),
            def("evolution_burer_runtime_value", &mutant_evolution::burer_runtime_value),
            def("evolution_burer_barrier_remaining", &mutant_evolution::burer_barrier_remaining),
        def("evolution_pursuit_running", &mutant_evolution::pursuit_running),
        def("evolution_start_predator_pounce", &mutant_evolution::start_predator_pounce),
        def("evolution_predator_pounce_active", &mutant_evolution::predator_pounce_active),
        def("evolution_predator_grip_value", &mutant_evolution::predator_grip_value),
        def("evolution_set_health", &mutant_evolution::set_health),
        def("evolution_stat_value", &mutant_evolution::stat_value),
        def("evolution_break_stealth", &mutant_evolution::break_stealth),
        def("evolution_awaken", &mutant_evolution::awaken),
        def("evolution_owns_attack", &mutant_evolution::owns_attack),
        def("evolution_action", &mutant_evolution::action),
        def("evolution_take_hitmark", +[](lua_State* L) -> luabind::object
        {
            const auto hit = mutant_evolution::take_hitmark();
            if (hit.kind == mutant_evolution::HitmarkKind::None)
                return {};
            auto result = luabind::newtable(L);
            result["kind"] = hit.kind == mutant_evolution::HitmarkKind::Kill ? "kill" : "normal";
            if (hit.point)
                result["point"] = *hit.point;
            return result;
        }),
        def("evolution_take_attack_sound", &mutant_evolution::take_attack_sound),
        // X-Ray Extensions:
        def("get_target_obj", &g_get_target_obj),
        def("get_target_dist", &g_get_target_dist),
        def("get_target_element", &g_get_target_element), // Can get bone cursor is targeting
        def("combat_order_free", &zone_tactics::combat_order_free),
        def("combat_cover_reserved", &zone_tactics::combat_cover_reserved),
        def("reserve_combat_position", &zone_tactics::reserve_combat_position),
        def("renew_combat_position", &zone_tactics::renew_combat_position),
        def("reserve_combat_cover", &zone_tactics::reserve_combat_cover),
        def("release_combat_position", &zone_tactics::release_combat_position),
        class_<zone_tactics::SquadQueue>("combat_squads")
            .def(constructor<>())
            .def("report", &zone_tactics::SquadQueue::report)
            .def("remove", &zone_tactics::SquadQueue::remove)
            .def("begin_frame", &zone_tactics::SquadQueue::begin)
            .def("take", &zone_tactics::SquadQueue::take)
            .def("expire", &expire_squads),
        def("combat_neighbors", &combat_neighbors),
        def("combat_orders", &combat_orders),
        def("combat_tree_step", &combat_tree_step),
        def("combat_pose", &combat_pose),
        def("combat_lane", &combat_lane),
        def("combat_fire_state", &combat_fire_state),
        def("choose_combat_pair", &choose_combat_pair),
        def("combat_positions", &combat_positions),
        def("scan_cover_obstacles", &scan_cover_obstacles),
        def("ray_pick_cover", &ray_pick_cover),
        def("ray_pick_tree", &ray_pick_tree),
        def("ray_vision_transparency", &ray_vision_transparency),
        def("get_actor_body_state", +[]() -> u32
        {
            if (!g_actor)
                return 0;
            return g_actor->GetBodyState();
        }),
        def("get_actor_body_state_wishful", +[]() -> u32
        {
            if (!g_actor)
                return 0;
            return g_actor->GetWishfulBodyState();
        }),
        def("get_fov", +[]
        {
            return g_fov;
        }),
        def("set_fov", +[](float fov)
        {
            g_fov = fov;
        }),
        def("show_minimap", +[]
        {
            CurrentGameUI()->UIMainIngameWnd->ShowZoneMap(true);
        }),
        def("hide_minimap", +[]
        {
            CurrentGameUI()->UIMainIngameWnd->ShowZoneMap(false);
        }),
        def("minimap_shown", +[]
        {
            return CurrentGameUI()->UIMainIngameWnd->IsZoneMapShown();
        }),

        //Alundaio: Extend level namespace exports
        def("send", &g_send) , //allow the ability to send netpacket to level
        def("spawn_item", &spawn_section),
        def("get_active_cam", &get_active_cam),
        def("set_active_cam", &set_active_cam),
        def("get_start_time", +[]() -> xrTime { return xrTime(Level().GetStartGameTime()); }),
        def("valid_vertex", +[](u32 level_vertex_id)
        {
            return ai().level_graph().valid_vertex_id(level_vertex_id);
        }),
        //Alundaio: END

        def("iterate_online_objects", &iterate_online_objects),
        // obsolete\deprecated
        def("object_by_id", get_object_by_id),
#ifdef DEBUG
        def("debug_object", get_object_by_name),
        def("debug_actor", tpfGetActor),
        def("check_object", check_object),
#endif

        def("get_weather", get_weather),
        def("set_weather", set_weather),
        def("set_weather_fx", set_weather_fx),
        def("start_weather_fx_from_time", start_weather_fx_from_time),
        def("is_wfx_playing", is_wfx_playing),
        def("get_wfx_time", get_wfx_time),
        def("stop_weather_fx", stop_weather_fx),
        // engine gaps P11 (plans/addon_api_ideas/spec.md): the weather lock - level_weathers.script applies the locked
        // cycle instead of its own pick (addon_api_world.cpp). weather_lock(name, forced[, owner]) -> bool: another
        // owner's lock refuses (false, logged); owner "lua" by default. weather_unlock([owner]) -> bool.
        // weather_locked() -> the locked cycle or nil; weather_lock_owner() -> its owner or nil
        def("weather_lock", +[](pcstr name, bool forced) { return gw::addons::LuaWeatherLock(name, forced, nullptr); }),
        def("weather_lock", +[](pcstr name, bool forced, pcstr owner)
            { return gw::addons::LuaWeatherLock(name, forced, owner); }),
        def("weather_unlock", +[]() { return gw::addons::LuaWeatherUnlock(nullptr); }),
        def("weather_unlock", +[](pcstr owner) { return gw::addons::LuaWeatherUnlock(owner); }),
        def("weather_locked", +[]() { return gw::addons::WeatherLockedCycle(); }),
        def("weather_lock_owner", +[]() { return gw::addons::WeatherLockOwner(); }),
        // engine gaps P47: online objects in a radius, nearest first (objects_in_radius above)
        def("objects_in_radius", +[](lua_State* L, const Fvector& position, float radius)
            { return objects_in_radius(L, position, radius, -1, false); }),
        def("objects_in_radius", +[](lua_State* L, const Fvector& position, float radius, int script_clsid)
            { return objects_in_radius(L, position, radius, script_clsid, false); }),
        def("objects_in_radius",
            +[](lua_State* L, const Fvector& position, float radius, int script_clsid, bool with_inventory)
            { return objects_in_radius(L, position, radius, script_clsid, with_inventory); }),

        def("environment", environment),

        def("set_time_factor", set_time_factor),
        def("get_time_factor", get_time_factor),

        def("set_game_difficulty", set_game_difficulty),
        def("get_game_difficulty", get_game_difficulty),

        def("get_time_days", get_time_days),
        def("get_time_hours", get_time_hours),
        def("get_time_minutes", get_time_minutes),
        def("change_game_time", change_game_time),

        def("high_cover_in_direction", high_cover_in_direction),
        def("low_cover_in_direction", low_cover_in_direction),
        def("vertex_in_direction", vertex_in_direction),
        def("is_sheer_island", is_sheer_island),
        def("is_sheer_link", is_sheer_link),
        def("rain_factor", rain_factor),
        def("patrol_path_exists", patrol_path_exists),
        def("patrol_path_remove", +[](pcstr name) -> bool { return ai().patrol_path_remove(name); }),
        def("patrol_path_is_runtime", +[](pcstr name) -> bool { return ai().patrol_path_is_runtime(name); }),
        def("vertex_position", vertex_position),
        def("game_vertex_id", game_vertex_id), // RS4 (plans/addon_runtime_smarts): cross table, 65535 on an error
        def("name", +[]() { return Level().name().c_str(); }),
        def("prefetch_sound", prefetch_sound),

        def("client_spawn_manager", get_client_spawn_manager),

        def("map_add_object_spot_ser", map_add_object_spot_ser),
        def("map_add_object_spot", map_add_object_spot),
        def("map_set_object_spot", map_set_object_spot),
        def("map_change_spot_size", map_change_spot_size),
        def("map_change_spot_texture", map_change_spot_texture),
        def("map_change_spot_texture_rect", map_change_spot_texture_rect),
        def("map_change_spot_texture_offset", map_change_spot_texture_offset),
        def("map_change_spot_texture_offset_x", map_change_spot_texture_offset_x),
        def("map_change_spot_texture_offset_y", map_change_spot_texture_offset_y),
        def("map_change_spot_color", map_change_spot_color),
        // def("map_add_object_spot_complex", map_add_object_spot_complex),
        def("map_remove_object_spot", map_remove_object_spot),
        def("map_has_object_spot", map_has_object_spot),
        def("map_spots", &map_spots_all),
        def("map_spots", &map_spots_of_type),
        def("map_change_spot_hint", map_change_spot_hint),
        def("map_set_spot_hint_provider", map_set_spot_hint_provider),

        def("start_stop_menu", start_stop_menu),
        def("add_dialog_to_render", add_dialog_to_render),
        def("remove_dialog_to_render", remove_dialog_to_render),
        def("main_input_receiver", main_input_receiver),
        def("hide_indicators", hide_indicators),
        def("hide_indicators_safe", hide_indicators_safe),

        def("show_indicators", show_indicators),
        def("show_weapon", show_weapon),
        def("add_call", ((void (*)(const luabind::functor<bool>&, const luabind::functor<void>&)) & add_call)),
        def("add_call",
            ((void (*)(const luabind::object&, const luabind::functor<bool>&, const luabind::functor<void>&)) &
                add_call)),
        def("add_call", ((void (*)(const luabind::object&, LPCSTR, LPCSTR)) & add_call)),
        def("remove_call", ((void (*)(const luabind::functor<bool>&, const luabind::functor<void>&)) & remove_call)),
        def("remove_call",
            ((void (*)(const luabind::object&, const luabind::functor<bool>&, const luabind::functor<void>&)) &
                remove_call)),
        def("remove_call", ((void (*)(const luabind::object&, LPCSTR, LPCSTR)) & remove_call)),
        def("remove_calls_for_object", remove_calls_for_object),
        def("present", is_level_present),
        def("disable_input", disable_input),
        def("enable_input", enable_input),
        def("spawn_phantom", spawn_phantom),

        def("get_bounding_volume", get_bounding_volume),

        def("iterate_sounds", &iterate_sounds1),
        def("iterate_sounds", &iterate_sounds2),
        def("get_snd_volume", &get_snd_volume),
        def("set_snd_volume", &set_snd_volume),
        def("get_music_volume", &get_music_volume),
        def("set_music_volume", &set_music_volume),

        def("add_cam_effector", &add_cam_effector),
        def("add_cam_effector2", &add_cam_effector2),
        def("add_cam_effector2", +[](pcstr fn, int id, bool cyclic, pcstr cb_func)
        {
            add_cam_effector2(fn, id, cyclic, cb_func, 0.0f);
        }),

        def("remove_cam_effector", &remove_cam_effector),
        def("add_pp_effector", &add_pp_effector),
        def("set_pp_effector_factor", &set_pp_effector_factor),
        def("set_pp_effector_factor", &set_pp_effector_factor2),
        def("remove_pp_effector", &remove_pp_effector),

        def("add_complex_effector", &add_complex_effector),
        def("remove_complex_effector", &remove_complex_effector),

        def("vertex_id", +[](Fvector position) -> u64
        {
            // Original luabind converts 4294967295 (which is u32(-1)) to 4294967296
            const u32 id = ai().level_graph().vertex_id(position);
            // reproduce original behaviour: 2^32 for a position off the level graph. The sum in u64 (plan 57, B1):
            // `id + 1` in u32 wrapped to 0 - the valid vertex 0 for Lua. u64 goes to Lua as a number (luabind
            // native_converter: lua_pushnumber), 4294967296 exactly
            return id == u32(-1) ? u64(id) + 1 : u64(id);
        }),
        def("game_id", &GameID),
        def("ray_pick", &ray_pick),

        // D3 (plans/addon_base_building/plan.md 10.3): "ghost" models without a game object (level_preview_model.h).
        // hpb - radians (heading, pitch, bank): as an object spawned with se_obj.angle = (p, h, b); id - a slot
        // 0..7, 0 when omitted. The change shows from the end of the frame; show answers false (and logs) for a
        // missing model file
        def("preview_model_show", +[](pcstr visual, const Fvector& position, const Fvector& hpb) -> bool
            { return gw::preview_model::Show(0, visual, position, hpb); }),
        def("preview_model_show", +[](pcstr visual, const Fvector& position, const Fvector& hpb, u32 id) -> bool
            { return gw::preview_model::Show(id, visual, position, hpb); }),
        def("preview_model_set_transform", +[](const Fvector& position, const Fvector& hpb) -> bool
            { return gw::preview_model::SetTransform(0, position, hpb); }),
        def("preview_model_set_transform", +[](const Fvector& position, const Fvector& hpb, u32 id) -> bool
            { return gw::preview_model::SetTransform(id, position, hpb); }),
        def("preview_model_hide", +[]() -> bool { return gw::preview_model::Hide(0); }),
        def("preview_model_hide", +[](u32 id) -> bool { return gw::preview_model::Hide(id); }),
        def("preview_model_hide_all", +[]() { gw::preview_model::HideAll(); }),
        // The tint of the translucent ghost: r, g, b, a in 0..1 (a - opacity); kept by the slot until the next call
        def("preview_model_set_color", +[](float r, float g, float b, float a) -> bool
            { return gw::preview_model::SetColor(0, Fvector4().set(r, g, b, a)); }),
        def("preview_model_set_color", +[](float r, float g, float b, float a, u32 id) -> bool
            { return gw::preview_model::SetColor(id, Fvector4().set(r, g, b, a)); }),
        def("preview_model_shown", +[]() -> bool { return gw::preview_model::IsShown(0); }),
        def("preview_model_shown", +[](u32 id) -> bool { return gw::preview_model::IsShown(id); }),
        // The bounding box of a model file in object space (the OGF header), into `box` (Fbox() of Lua): the overlap
        // check of a placement (base building). false - no such model / no box; the box is left as it was
        def("model_bounds", +[](pcstr visual, Fbox& box) -> bool { return gw::preview_model::ModelBounds(visual, box); }),

        // A picture of a model for the UI (plans/addon_base_building/plan.md 17.16) - the preview renderer of the
        // faction editor (PreviewSceneRenderer: R2 / R4 / GL, not R1). yaw / pitch - the camera around the model,
        // degrees; size - the texture, texels (32..512; one size for all the calls - the renderer keeps one set of its
        // buffers of that size). ui_preview_supported - the renderer has it. ui_preview_thumb - a cached picture: ""
        // while it waits for its render (one model a frame, console npc_preview_scene_budget_per_frame), then the
        // texture name for CUIStatic:InitTexture; kept for the session (DX11 - on disk too). ui_preview_live_* - a
        // live slot 0..3: the model stays created, the texture of the slot is rendered again only when yaw / pitch /
        // the model change (a turning model); live_texture - its name, live_ready - it holds the model
        // The framing of the next calls: the pan of the camera along its axes (positive y - the view up, the model lower
        // in the picture), its distance to the model (positive - farther, more of the model in the picture) and the
        // aspect of the frame (width / height, 0 or less - a square)
        def("ui_preview_framing", +[](float pan_x, float pan_y, float pan_z, float distance_offset, float frame_aspect)
        {
            g_ui_preview_pan.set(pan_x, pan_y, pan_z);
            g_ui_preview_distance_offset = distance_offset;
            g_ui_preview_frame_aspect = frame_aspect;
        }),
        // The fit framing of the next calls: fit > 0 - the top part of the model box of this fraction of its height (the
        // head down; 1 - the whole model) and the box width are fitted in the frame, with the real frame proportions
        // (no stretch for any frame_aspect); the framing pan / distance are adjustments on top. 0 - the engine framing
        // (camera at 1.85 x the box radius). Its presence (level.ui_preview_fit ~= nil) marks the engine with it
        def("ui_preview_fit", +[](float fit)
        {
            clamp(fit, 0.f, 1.f);
            g_ui_preview_fit = fit;
        }),
        def("ui_preview_supported", +[]() -> bool { return GEnv.Render->PreviewScene_LiveTextureName(0).size() != 0; }),
        def("ui_preview_thumb", +[](pcstr visual, float yaw, float pitch, u32 size) -> pcstr
        {
            static xr_string name;
            name.clear();
            if (!visual || !visual[0])
                return name.c_str();
            GEnv.Render->PreviewScene_SetSettings(ui_preview_settings(yaw, pitch, size));
            if (GEnv.Render->PreviewScene_IsCached(visual))
                name = GEnv.Render->PreviewScene_TextureName(visual).c_str();
            // the model pool stops the game on a missing model file (the render of the queue, a frame later)
            else if (gw::preview_model::ModelFileExists(visual, "ui_preview_thumb"))
                GEnv.Render->PreviewScene_ScheduleModel(visual, 10);
            return name.c_str();
        }),
        def("ui_preview_live_set", +[](u32 slot, pcstr visual, float yaw, float pitch, u32 size)
        {
            if (slot == 3)
                g_ui_preview_detail_visual = shared_str();
            // a missing model file would stop the game in the model pool: the slot is emptied instead (live_ready false)
            if (visual && visual[0] && !gw::preview_model::ModelFileExists(visual, "ui_preview_live_set"))
            {
                GEnv.Render->PreviewScene_LiveClear(slot);
                return;
            }
            GEnv.Render->PreviewScene_LiveSet(slot, visual, ui_preview_settings(yaw, pitch, size));
        }),
        // Dedicated opt-in for the Evolution live portrait (slot 3). Existing callers and thumbnail limits stay unchanged.
        def("ui_preview_live_set_detail", +[](pcstr visual, float yaw, float pitch, u32 size)
        {
            constexpr u32 slot = 3;
            if (!visual || !visual[0] ||
                !gw::preview_model::ModelFileExists(visual, "ui_preview_live_set_detail"))
            {
                g_ui_preview_detail_visual = shared_str();
                GEnv.Render->PreviewScene_LiveClear(slot);
                return;
            }
            g_ui_preview_detail_visual = visual;
            g_ui_preview_detail_settings = ui_preview_settings(yaw, pitch, size, 1536);
            GEnv.Render->PreviewScene_LiveSet(slot, visual, g_ui_preview_detail_settings);
        }),
        // Fast camera update: same validated slot/model/size only. The live
        // renderer still owns RT allocation, dirty coalescing and device reset.
        // On failed validation Lua repeats the normal selection path above.
        def("ui_preview_live_rotate_detail", +[](pcstr visual, float yaw, float pitch, u32 size) -> bool
        {
            constexpr u32 slot = 3;
            if (!visual || !visual[0] || !_valid(yaw) || !_valid(pitch) ||
                !g_ui_preview_detail_visual.size() || xr_strcmp(g_ui_preview_detail_visual, visual) != 0 ||
                size != g_ui_preview_detail_settings.frame_width ||
                !GEnv.Render->PreviewScene_LiveReady(slot))
                return false;
            g_ui_preview_detail_settings.yaw_deg = yaw;
            g_ui_preview_detail_settings.pitch_deg = pitch;
            GEnv.Render->PreviewScene_LiveSet(slot, visual, g_ui_preview_detail_settings);
            return true;
        }),
        def("ui_preview_live_ready", +[](u32 slot) -> bool { return GEnv.Render->PreviewScene_LiveReady(slot); }),
        def("ui_preview_live_texture", +[](u32 slot) -> pcstr
        {
            static xr_string name;
            name = GEnv.Render->PreviewScene_LiveTextureName(slot).c_str();
            return name.c_str();
        }),
        def("ui_preview_live_clear", +[](u32 slot)
        {
            if (slot == 3)
                g_ui_preview_detail_visual = shared_str();
            GEnv.Render->PreviewScene_LiveClear(slot);
        }),

        // RS11 (plans/addon_runtime_smarts, level_world_draw.h): shapes drawn in the world, kept by a string id until
        // set again / removed / the level unload. color - 0xAARRGGBB (GetARGB; the alpha is ignored); depth tested,
        // 1 pixel lines. false (and a log line): no level, a bad id or value, the limit of shapes
        def("draw_line", +[](pcstr id, const Fvector& a, const Fvector& b, u32 color) -> bool
            { return gw::world_draw::Line(id, a, b, color); }),
        def("draw_circle", +[](pcstr id, const Fvector& center, float radius, u32 color) -> bool
            { return gw::world_draw::Circle(id, center, radius, color, 0); }),
        def("draw_circle", +[](pcstr id, const Fvector& center, float radius, u32 color, u32 segments) -> bool
            { return gw::world_draw::Circle(id, center, radius, color, segments); }),
        def("draw_polyline", +[](pcstr id, const luabind::object& points, u32 color) -> bool
            { return draw_polyline(id, points, false, color); }),
        def("draw_polyline", &draw_polyline),
        def("draw_box", +[](pcstr id, const Fvector& center, const Fvector& half, const Fvector& hpb, u32 color) -> bool
            { return gw::world_draw::Box(id, center, half, hpb, color); }),
        def("draw_sphere", +[](pcstr id, const Fvector& center, float radius, u32 color) -> bool
            { return gw::world_draw::Sphere(id, center, radius, color); }),
        def("draw_arrow", +[](pcstr id, const Fvector& from, const Fvector& to, u32 color) -> bool
            { return gw::world_draw::Arrow(id, from, to, color, 0.f); }),
        def("draw_arrow", +[](pcstr id, const Fvector& from, const Fvector& to, u32 color, float head) -> bool
            { return gw::world_draw::Arrow(id, from, to, color, head); }),
        def("draw_remove", +[](pcstr id) -> bool { return gw::world_draw::Remove(id); }),
        def("draw_remove_prefix", +[](pcstr prefix) -> u32 { return gw::world_draw::RemovePrefix(prefix); }),
        def("draw_clear", +[]() { gw::world_draw::RemoveAll(); }),
        def("draw_count", +[]() -> u32 { return gw::world_draw::Count(); }),

        // RS12 (plans/addon_runtime_smarts, level_world_draw.h): a UI window (a child of a dialog of the HUD) put every
        // frame before the UI at the point of the world on the screen + (dx, dy) of the UI; hidden behind the camera
        def("ui_anchor", +[](CUIWindow* wnd, const Fvector& pos) -> bool
            { return gw::world_draw::Anchor(wnd, pos, 0.f, 0.f); }),
        def("ui_anchor", +[](CUIWindow* wnd, const Fvector& pos, float dx, float dy) -> bool
            { return gw::world_draw::Anchor(wnd, pos, dx, dy); }),
        def("ui_anchor_remove", +[](CUIWindow* wnd) -> bool { return gw::world_draw::AnchorRemove(wnd); }),
        def("ui_anchor_clear", +[]() { gw::world_draw::AnchorClear(); })
    ];

    // [GW] level.patrol_paths_load returns two values (the count, the names): a raw function in the table of the
    // namespace (luabind makes it a plain global table)
    lua_getglobal(luaState, "level");
    if (lua_istable(luaState, -1))
    {
        lua_pushcfunction(luaState, &patrol_paths_load_lua);
        lua_setfield(luaState, -2, "patrol_paths_load");
    }
    lua_pop(luaState, 1);

    module(luaState, "actor_stats")
    [
        def("add_points", &add_actor_points),
        def("add_points_str", &add_actor_points_str),
        def("get_points", &get_actor_points)
    ];

    module(luaState)
    [
        def("command_line", &command_line),
        // GW: unix time of the engine error that ended the previous run (the crash mark, xrDebug::MarkCrash), 0 if
        // the previous run did not end with an engine error. The same value for the whole process
        def("engine_prev_crash_time", +[]() -> double
            { return static_cast<double>(xrDebug::PreviousSessionCrashTime()); }),
        def("IsGameTypeSingle", (bool (*)())&IsGameTypeSingle),
        def("IsDynamicMusic", &IsDynamicMusic),
        def("render_get_dx_level", &render_get_dx_level),
        def("IsImportantSave", &IsImportantSave)
    ];

    module(luaState, "relation_registry")
    [
        def("community_goodwill", &g_community_goodwill),
        def("set_community_goodwill", &g_set_community_goodwill),
        def("change_community_goodwill", &g_change_community_goodwill),

        def("community_default_relation", &g_get_default_community_relation),
        def("reset_relations_to_default", &g_reset_relations_to_default),

        def("community_relation", &g_get_community_relation),
        def("set_community_relation", &g_set_community_relation),
        def("get_general_goodwill_between", &g_get_general_goodwill_between)
    ];

    module(luaState, "sections_registry")
    [
        class_<EnumCallbackType<ESectionTypeName>>("section_type")
        .enum_("section_types")
        [
            value("sctypAmmo", int(ESectionTypeName::ammo)),
            value("sctypScopes", int(ESectionTypeName::scopes)),
            value("sctypSilencers", int(ESectionTypeName::silencers)),
            value("sctypLaunchers", int(ESectionTypeName::launchers)),
            value("sctypKnife", int(ESectionTypeName::knife)),
            value("sctypPistol", int(ESectionTypeName::pistol)),
            value("sctypAutoPistol", int(ESectionTypeName::auto_pistol)),
            value("sctypShotgun", int(ESectionTypeName::shotgun)),
            value("sctypRifle", int(ESectionTypeName::rifle)),
            value("sctypSniperRifle", int(ESectionTypeName::sniper_rifle)),
            value("sctypHeavyRifle", int(ESectionTypeName::heavy_rifle)),
            value("sctypExplosive", int(ESectionTypeName::explosive)),
            value("sctypOutfit", int(ESectionTypeName::outfit)),
            value("sctypArtefact", int(ESectionTypeName::artefact)),
            value("sctypItemQuest", int(ESectionTypeName::item_quest)),
            value("sctypItemMisc", int(ESectionTypeName::item_misc)),
            value("sctypItemConsumable", int(ESectionTypeName::item_consumable)),
            value("sctypItemMedical", int(ESectionTypeName::item_medical)),
            value("sctypItemFood", int(ESectionTypeName::item_food)),
            value("sctypItemMisc", int(ESectionTypeName::item_misc)),
            value("sctypItemQuest", int(ESectionTypeName::item_quest)),
            value("sctypNpc", int(ESectionTypeName::npc)),
            value("sctypMutant", int(ESectionTypeName::mutant)),
            value("sctypSquadNpc", int(ESectionTypeName::squad_npc)),
            value("sctypSquadMutant", int(ESectionTypeName::squad_mutant)),
            value("sctypVehicle", int(ESectionTypeName::vehicle)),
            value("sctypPhysic", int(ESectionTypeName::physic)),
            value("sctypModels", int(ESectionTypeName::models)),
            value("sctypAnomaly", int(ESectionTypeName::anomaly)),
            value("sctypPhantom", int(ESectionTypeName::phantom)),
            value("sctypBackpack", int(ESectionTypeName::backpack))
        ],
        def("get_sections", &get_sections)
    ];

    module(luaState, "game")
    [
        class_<xrTime>("CTime")
            .enum_("date_format")
            [
                value("DateToDay", int(InventoryUtilities::edpDateToDay)),
                value("DateToMonth", int(InventoryUtilities::edpDateToMonth)),
                value("DateToYear", int(InventoryUtilities::edpDateToYear))
            ]
            .enum_("time_format")
            [
                value("TimeToHours", int(InventoryUtilities::etpTimeToHours)),
                value("TimeToMinutes", int(InventoryUtilities::etpTimeToMinutes)),
                value("TimeToSeconds", int(InventoryUtilities::etpTimeToSeconds)),
                value("TimeToMilisecs", int(InventoryUtilities::etpTimeToMilisecs))
            ]
            .def(constructor<>())
            .def(constructor<const xrTime&>())
            .def(const_self < xrTime())
            .def(const_self <= xrTime())
            .def(const_self > xrTime())
            .def(const_self >= xrTime())
            .def(const_self == xrTime())
            .def(self + xrTime())
            .def(self - xrTime())

            .def("diffSec", &xrTime::diffSec_script)
            .def("add", &xrTime::add_script)
            .def("sub", &xrTime::sub_script)

            .def("setHMS", &xrTime::setHMS)
            .def("setHMSms", &xrTime::setHMSms)
            .def("set", &xrTime::set)
            .def("get", &xrTime::get, policy_list<out_value<2>, out_value<3>, out_value<4>,
                                          out_value<5>, out_value<6>, out_value<7>, out_value<8>>())
            .def("dateToString", &xrTime::dateToString)
            .def("timeToString", &xrTime::timeToString),

        // declarations
        def("time", get_time),
        def("get_game_time", get_time_struct),
        // def("get_surge_time",	Game::get_surge_time),
        // def("get_object_by_name",Game::get_object_by_name),

        def("start_tutorial", &start_tutorial),
        def("stop_tutorial", &stop_tutorial),
        def("has_active_tutorial", &has_active_tutotial),
        def("active_tutorial_name", +[](){ return g_tutorial->GetTutorName(); }),
        // RS10 (plans/addon_runtime_smarts): game.world2ui(pos[, hud[, allow_offscreen]]) -> vector2 of the UI
        // (1024 x 768); x = -9999 - behind the camera / out of the screen. See world_to_ui
        def("world2ui", +[](const Fvector& pos) { return world_to_ui(pos, false, false); }),
        def("world2ui", +[](const Fvector& pos, bool hud) { return world_to_ui(pos, hud, false); }),
        def("world2ui", &world_to_ui),
        def("translate_string", &translate_string),
        def("replace_translate_string", &replace_translate_string),
        def("register_string_token", &register_string_token),
        def("unregister_string_token", &unregister_string_token),
        def("apply_string_tokens", &apply_string_tokens),
        def("reload_language", +[]() { StringTable().ReloadLanguage(); }),
        def("log_stack_trace", &xrDebug::LogStackTrace),
        def("jump_to_level", +[](pcstr level_name)
        {
            if (!ai().game_graph().header().level_exist(level_name))
            {
                GEnv.ScriptEngine->script_log(LuaMessageType::Error,
                    "game.jump_to_level: cannot jump to level '%s' – it doesn't exist", level_name);
                return;
            }
            ai().alife().jump_to_level(level_name);
        }),
        def("jump_to_level", &jump_to_level),
        def("jump_to_level", +[](const Fvector& m_position, u32 m_level_vertex_id, GameGraph::_GRAPH_ID m_game_vertex_id)
        {
            jump_to_level(m_position, m_level_vertex_id, m_game_vertex_id, {});
        })
    ];
}
