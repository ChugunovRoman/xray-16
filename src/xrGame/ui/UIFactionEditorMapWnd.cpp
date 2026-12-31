#include "StdAfx.h"

#include "UIFactionEditorMapWnd.h"
#include "Level.h"
#include "xrEngine/xr_object.h"
#include "ai_space.h"
#include "xrAICore/Navigation/game_graph.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"

#include "UIMapWnd.h"
#include "UIXmlInit.h"

CUIFactionEditorMapWnd::CUIFactionEditorMapWnd()
    : CUIWindow("CUIFactionEditorMapWnd"), m_mapWnd(nullptr), m_spawnSource("all"),
      m_lastClickedId(u32(-1)), m_lastClickType(EUiMapClick::Left), m_lastClickModifiers(eUiMapModNone),
      m_hasPendingClick(false)
{
}

bool CUIFactionEditorMapWnd::Init(pcstr xml_name, pcstr path)
{
    CUIXml uiXml;
    if (!uiXml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, xml_name, true))
        return false;

    CUIXmlInit::InitWindow(uiXml, path, 0, this);
    xr_strcpy(m_xmlName, xml_name);
    xr_strcpy(m_xmlPath, path);

    BuildMapWnd();
    if (!m_mapWnd)
        return false;

    Reload();
    return true;
}

// The map window of the pack being edited: its game_maps_single.ltx, its levels\*\level.ltx and its textures
// (10-location-packs.md, P6) - built here and rebuilt at a change of the pack
void CUIFactionEditorMapWnd::BuildMapWnd()
{
    if (!m_xmlName[0])
        return; // before Init: the window is built there

    if (m_mapWnd)
    {
        m_mapWnd->ClearExternalDataSource();
        DetachChild(m_mapWnd); // SetAutoDelete(true): the detach deletes the window - no xr_delete here (double free)
        m_mapWnd = nullptr;
    }
    m_hasPendingClick = false;

    Msg("[fe_map] build map window: root [%s]", m_gamedataRoot.c_str() ? m_gamedataRoot.c_str() : "");
    m_mapWnd = xr_new<CUIMapWnd>(nullptr);
    m_mapWnd->SetAutoDelete(true);
    m_mapWnd->SetThemeContext("faction_editor");
    m_mapWnd->SetMapsGamedataRoot(m_gamedataRoot.c_str());
    string_path mapPath;
    strconcat(sizeof(mapPath), mapPath, m_xmlPath, ":map_wnd");
    if (!m_mapWnd->Init(m_xmlName, mapPath, true))
    {
        Msg("! [fe_map] map window init failed");
        xr_delete(m_mapWnd);
        return;
    }

    AttachChild(m_mapWnd);
    // The external source first: without it Show takes the path of the in-game PDA map and touches Level()/the actor,
    // which do not exist in the menu (SEH). The window was built like that before: Reload() then Show
    m_mapWnd->SetExternalDataSource(&m_spawnSource);
    m_mapWnd->Show(true);

    // The buttons of this window (the pack choice, the caption) were attached around the old map: the children draw
    // in the order of the list, so the rebuilt map would cover them. Keep the map the first child - the back one
    {
        WINDOW_LIST& children = GetChildWndList();
        if (!children.empty() && children.back() == m_mapWnd)
        {
            children.pop_back();
            children.insert(children.begin(), m_mapWnd);
        }
    }
    Msg("[fe_map] map window built");
}

void CUIFactionEditorMapWnd::SetSpawnName(pcstr spawn_name)
{
    m_spawnSource.SetSpawnName(spawn_name);
}

void CUIFactionEditorMapWnd::SetGamedataRoot(pcstr gamedata_root)
{
    shared_str next = gamedata_root ? gamedata_root : "";
    if (next == m_gamedataRoot)
        return; // the same pack: the map and the points are built already

    m_gamedataRoot = next;
    m_spawnSource.SetGamedataRoot(next.c_str());
    // The map layout of the pack differs from the one shown now (its game_maps_single.ltx and its levels).
    // Before Init there is no map window yet: Init builds it on the root set here
    if (m_mapWnd)
        BuildMapWnd();
}

bool CUIFactionEditorMapWnd::SetPointVisual(u32 logical_id, pcstr owner_faction, pcstr icon_texture)
{
    if (!m_mapWnd)
        return false;

    // SetExternalPointVisual updates the source even before the first spot has been drawn.
    return m_mapWnd->SetExternalPointVisual(logical_id, owner_faction, icon_texture) ||
        m_spawnSource.ExternalSmart(logical_id) != nullptr;
}

namespace { constexpr u32 evolution_player_marker = 0xFFFFFFFEu; }

void CUIFactionEditorMapWnd::BeginEvolutionRuntimePoints() { if (m_mapWnd) m_mapWnd->BeginRuntimePoints(); }
void CUIFactionEditorMapWnd::EndEvolutionRuntimePoints() { if (m_mapWnd) m_mapWnd->EndRuntimePoints(); }

bool CUIFactionEditorMapWnd::SetEvolutionSquad(u32 id, u32 color, pcstr hint)
{
    if (!m_mapWnd || m_gamedataRoot.size() || !g_pGameLevel || !ai().get_alife() ||
        !ai().get_game_graph() || id >= 0xFFFFu)
        return false;
    auto* squad = smart_cast<CSE_ALifeOnlineOfflineGroup*>(ai().alife().objects().object(static_cast<u16>(id), true));
    if (!squad || squad->squad_members().empty() || !ai().game_graph().valid_vertex_id(squad->m_tGraphID))
        return false;
    const auto& levelName = ai().game_graph().header().level(ai().game_graph().vertex(squad->m_tGraphID)->level_id()).name();
    Fvector pos = squad->draw_level_position();
    // Exactly as the usual war map: live commander position online, real ALife interpolated position offline.
    if (squad->m_bOnline)
        if (auto* commander = Level().Objects.net_Find(squad->squad_members().begin()->first))
            pos = commander->Position();
    return m_mapWnd->SetRuntimePoint(id, levelName.c_str(), pos, "ui_pda2_squad_leader", color, hint, false);
}

bool CUIFactionEditorMapWnd::SetEvolutionPlayer(u32 id, pcstr hint)
{
    if (!m_mapWnd || m_gamedataRoot.size() || !g_pGameLevel || id >= 0xFFFFu)
        return false;
    auto* obj = Level().Objects.net_Find(static_cast<u16>(id));
    if (!obj)
        return false;
    return m_mapWnd->SetRuntimePoint(evolution_player_marker, Level().name().c_str(), obj->Position(),
        "ui\\gw_evolution\\pda\\map_player", 0xFFFFFFFFu, hint, true);
}

void CUIFactionEditorMapWnd::ClearEvolutionPlayer() { if (m_mapWnd) m_mapWnd->RemoveRuntimePoint(evolution_player_marker); }
u32 CUIFactionEditorMapWnd::EvolutionRuntimePointCount() const { return m_mapWnd ? m_mapWnd->RuntimePointCount() : 0; }
bool CUIFactionEditorMapWnd::HasEvolutionRuntimePoint(u32 id) const { return m_mapWnd && m_mapWnd->HasRuntimePoint(id); }
Fvector CUIFactionEditorMapWnd::EvolutionRuntimePointPosition(u32 id) const { return m_mapWnd ? m_mapWnd->RuntimePointPosition(id) : Fvector().set(0.f, 0.f, 0.f); }
pcstr CUIFactionEditorMapWnd::EvolutionRuntimePointLevel(u32 id) const { return m_mapWnd ? m_mapWnd->RuntimePointLevel(id) : ""; }
pcstr CUIFactionEditorMapWnd::EvolutionRuntimePointIcon(u32 id) const { return m_mapWnd ? m_mapWnd->RuntimePointIcon(id) : ""; }

void CUIFactionEditorMapWnd::Reload()
{
    ReloadInternal(true);
}

void CUIFactionEditorMapWnd::ReloadPreserveView()
{
    ReloadInternal(false);
}

void CUIFactionEditorMapWnd::ReloadInternal(bool focus_default_target)
{
    if (!m_mapWnd)
        return;

    m_spawnSource.Reload();

    m_mapWnd->ClearExternalDataSource();
    m_mapWnd->SetPendingFocusActor(focus_default_target);
    m_mapWnd->SetExternalDataSource(&m_spawnSource);
    if (focus_default_target)
        FocusDefaultTarget();
}

void CUIFactionEditorMapWnd::AddSpotClickCallback(const luabind::object& lua_function, const luabind::object& context)
{
    m_onSpotClickLua.set(lua_function, context);
}

void CUIFactionEditorMapWnd::FocusDefaultTarget()
{
    if (!m_mapWnd)
        return;

    m_mapWnd->ActivateLayer(EPdaMapLayer::Surface, false);
    m_mapWnd->ViewGlobalMap();
}

void CUIFactionEditorMapWnd::Update()
{
    inherited::Update();

    if (!m_mapWnd)
        return;

    u32 logicalId = u32(-1);
    EUiMapClick clickType = EUiMapClick::Left;
    u32 clickModifiers = eUiMapModNone;
    if (m_mapWnd->ConsumeExternalMapClick(logicalId, clickType, clickModifiers))
    {
        m_lastClickedId = logicalId;
        m_lastClickType = clickType;
        m_lastClickModifiers = clickModifiers;
        m_hasPendingClick = true;

        if (m_onSpotClickLua)
            m_onSpotClickLua(logicalId, static_cast<u32>(clickType), clickModifiers);
    }
}

u32 CUIFactionEditorMapWnd::GetLogicalIdBySmartName(pcstr smart_name) const
{
    if (!smart_name || !smart_name[0])
        return u32(-1);

    xr_vector<SMapPointDesc> points;
    m_spawnSource.EnumeratePoints(points);
    for (const auto& point : points)
    {
        if (point.smart_name == smart_name)
            return point.logical_id;
    }

    return u32(-1);
}

void CUIFactionEditorMapWnd::Draw()
{
    inherited::Draw();

    if (m_mapWnd)
        m_mapWnd->DrawHint();
}

pcstr CUIFactionEditorMapWnd::GetPointString(u32 logical_id, shared_str SMapPointDesc::*field) const
{
    if (const auto* external = m_spawnSource.ExternalSmart(logical_id))
    {
        m_cachedPointString = external->*field;
        return m_cachedPointString.c_str() ? m_cachedPointString.c_str() : "";
    }
    if (!m_mapWnd)
        return "";

    SMapPointDesc pointDesc;
    if (!m_mapWnd->GetExternalPointDesc(logical_id, pointDesc))
        return "";

    m_cachedPointString = pointDesc.*field;
    pcstr result = m_cachedPointString.c_str();
    return result ? result : ""; // an empty shared_str gives nullptr: Lua wants a string, not nil
}

pcstr CUIFactionEditorMapWnd::GetPointLevelName(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::level_name);
}

pcstr CUIFactionEditorMapWnd::GetPointSmartName(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::smart_name);
}

pcstr CUIFactionEditorMapWnd::GetPointSectionName(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::section_name);
}

pcstr CUIFactionEditorMapWnd::GetPointHintText(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::hint_text);
}

pcstr CUIFactionEditorMapWnd::GetPointDisplayName(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::display_name);
}

pcstr CUIFactionEditorMapWnd::GetPointSmartType(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::smart_type);
}

pcstr CUIFactionEditorMapWnd::GetPointOwnerFaction(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::owner_faction);
}

pcstr CUIFactionEditorMapWnd::GetPointIconTexture(u32 logical_id) const
{
    return GetPointString(logical_id, &SMapPointDesc::icon_texture);
}

bool CUIFactionEditorMapWnd::SetSmartType(u32 logical_id, pcstr type)
{
    return m_spawnSource.SetSmartType(logical_id, type);
}

bool CUIFactionEditorMapWnd::SetPointHintText(u32 logical_id, pcstr hint_text)
{
    m_spawnSource.SetPointHintText(logical_id, hint_text);
    if (m_mapWnd)
        m_mapWnd->UpdateExternalSpotHint(logical_id, hint_text);
    return true;
}

void CUIFactionEditorMapWnd::EnumeratePoints(const luabind::functor<void>& callback) const
{
    xr_vector<SMapPointDesc> points;
    m_spawnSource.EnumeratePoints(points);
    for (const auto& point : points)
        callback(point.logical_id, point.smart_name.c_str());
}
