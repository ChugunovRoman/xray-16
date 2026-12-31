#include "StdAfx.h"
#include "UIThemeBridge.h"
#include "xrUICore/UITheme.h"
#include "UIMapWnd.h"
#include "UIMap.h"
#include "UIXmlInit.h"
#include "Actor.h"
#include "map_manager.h"
#include "UIInventoryUtilities.h"
#include "map_spot.h"
#include "map_location.h"
#include "xrUICore/ScrollBar/UIFixedScrollBar.h"
#include "xrUICore/Windows/UIFrameWindow.h"
#include "xrUICore/Windows/UIFrameLineWnd.h"
#include "xrUICore/TabControl/UITabControl.h"
#include "xrUICore/Buttons/UI3tButton.h"
#include "UIMapWndActions.h"
#include "UIMapWndActionsSpace.h"
#include "xrUICore/Hint/UIHint.h"
#include "map_hint.h"
#include "xrUICore/Cursor/UICursor.h"
#include "xrUICore/PropertiesBox/UIPropertiesBox.h"
#include "xrUICore/ListBox/UIListBoxItem.h"
#include "xrEngine/xr_input.h" //remove me !!!
#include <algorithm>
#include "UIHelper.h"
#include "addon_slots.h"

CUIMapWnd* g_map_wnd = NULL; // quick temporary solution -(
CUIMapWnd* GetMapWnd() { return g_map_wnd; }

namespace
{
// The live map windows (the PDA and the faction editor): ~CUIWindow of any window asks them to forget it as the
// owner of their hint (OnWindowDestroyed). The owner is a window the map does not own - a spot, a task list item
// (UITaskListWnd::UpdateList deletes them), a level map - and a dangling owner crashed DrawHint (smart_cast on a
// deleted window, crash 2026-11-13)
xr_vector<CUIMapWnd*> g_live_map_wnds;

void on_ui_window_destroyed(CUIWindow* window)
{
    for (CUIMapWnd* wnd : g_live_map_wnds)
        wnd->OnWindowDestroyed(window);
}
} // namespace

void CUIMapWnd::OnWindowDestroyed(CUIWindow* window)
{
    // Pointer comparisons only: the window is half destroyed
    if (m_map_location_hint && window != m_map_location_hint && m_map_location_hint->GetOwner() == window)
        m_map_location_hint->SetOwner(nullptr);
    if (m_hint_spot == window)
        m_hint_spot = nullptr;
}

namespace
{
EPdaMapLayer g_lastPdaMapLayer = EPdaMapLayer::Surface;

constexpr size_t layer_index(EPdaMapLayer layer) { return static_cast<size_t>(layer); }

pcstr get_global_map_section(const CInifile& ltx, EPdaMapLayer layer)
{
    if (layer == EPdaMapLayer::Underground && ltx.section_exist("global_map_underground"))
        return "global_map_underground";

    if (layer == EPdaMapLayer::Surface && ltx.section_exist("global_map_surface"))
        return "global_map_surface";

    return "global_map";
}

EPdaMapLayer get_level_map_layer(const CInifile& ltx, pcstr map_name)
{
    if (!ltx.line_exist(map_name, "pda_map_layer"))
        return EPdaMapLayer::Surface;

    return xr_stricmp(ltx.r_string(map_name, "pda_map_layer"), "underground") == 0 ? EPdaMapLayer::Underground :
                                                                                             EPdaMapLayer::Surface;
}

xr_string normalize_map_name(const shared_str& map_name)
{
    // An empty shared_str gives nullptr from c_str(): std::string(nullptr) is a crash (SEH), not an empty name
    pcstr raw = map_name.c_str();
    xr_string normalized = raw ? raw : "";
    if (!normalized.empty())
        xr_strlwr(&normalized[0]);
    return normalized;
}

u32 CaptureUiMapClickModifiers()
{
    if (!pInput)
        return eUiMapModNone;

    u32 mask = eUiMapModNone;
    if (pInput->iGetAsyncKeyState(SDL_SCANCODE_LSHIFT))
        mask |= eUiMapModLShift;
    if (pInput->iGetAsyncKeyState(SDL_SCANCODE_RSHIFT))
        mask |= eUiMapModRShift;
    if (pInput->iGetAsyncKeyState(SDL_SCANCODE_LALT))
        mask |= eUiMapModLAlt;
    if (pInput->iGetAsyncKeyState(SDL_SCANCODE_RALT))
        mask |= eUiMapModRAlt;
    if (pInput->iGetAsyncKeyState(SDL_SCANCODE_LCTRL))
        mask |= eUiMapModLCtrl;
    if (pInput->iGetAsyncKeyState(SDL_SCANCODE_RCTRL))
        mask |= eUiMapModRCtrl;
    return mask;
}

constexpr pcstr LEADER_OVERLAY_SPOT_ID = "ui_pda2_leader_location_spot";

bool init_map_spots_static(CUIStatic& icon, pcstr node_id)
{
    if (!node_id || !node_id[0])
        return false;

    // map_spots.xml of the content set it was read at: a switch of the location pack / the providers
    // (gw::slots::ContentGeneration) reads it again
    static CUIXml xml;
    static bool loaded = false;
    static u32 generation = u32(-1);
    if (generation != gw::slots::ContentGeneration())
    {
        generation = gw::slots::ContentGeneration();
        xml.ClearInternal();
        xml.SetLocalRoot(nullptr);
        loaded = xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "map_spots.xml", true);
    }
    if (!loaded)
        return false;

    if (!xml.NavigateToNode(node_id, 0))
        return false;

    CUIXmlInit::InitStatic(xml, node_id, 0, &icon);
    if (!icon.Heading())
    {
        icon.SetWidth(icon.GetWidth() * UI().get_current_kx());
        icon.SetStretchTexture(true);
    }

    return true;
}

bool try_init_external_spot_preset(CUIStatic& icon, pcstr preset_id)
{
    if (!preset_id || !preset_id[0] || !strstr(preset_id, "circle_"))
        return false;

    return init_map_spots_static(icon, preset_id);
}

CUIStatic* create_leader_overlay_icon()
{
    auto* leader = xr_new<CUIStatic>("external_map_leader_spot");
    if (!init_map_spots_static(*leader, LEADER_OVERLAY_SPOT_ID))
    {
        leader->InitTextureEx("ui_inGame2_PDA_icon_leader", "hud" DELIMITER "default");
        leader->SetWndSize(Fvector2().set(19.0f, 19.0f));
        leader->SetStretchTexture(true);
    }

    leader->SetWndPos(Fvector2().set(0.0f, 0.0f));
    return leader;
}

} // namespace

CUIMapWnd::CUIMapWnd(UIHint* hint)
    : CUIWindow("CUIMapWnd"), m_ActionPlanner(nullptr)
{
    m_tgtMap = NULL;
    m_GlobalMap = NULL;
    m_activeLayer = g_lastPdaMapLayer;
    m_view_actor = false;
    m_prev_actor_pos.set(FLT_MAX, FLT_MAX);
    m_force_viewport_reset = false;
    m_level_changed_since_last_show = false;
    m_currentZoom = 1.0f;
    m_map_location_hint = NULL;
    m_map_move_step = 10.0f;
    /*
    #ifdef DEBUG
    //	m_dbg_text_hint			= NULL;
    //	m_dbg_info				= NULL;
    #endif // DEBUG
    */

    m_UIMainFrame = nullptr;
    m_UIMainScrollV = nullptr;
    m_UIMainScrollH = nullptr;
    m_UILevelFrame = nullptr;
    m_UIMainMapHeader = nullptr;
    m_scroll_mode = false;
    m_btn_nav_parent = nullptr;
    m_btn_layer_surface = nullptr;
    m_btn_layer_underground = nullptr;
    m_nav_timing = Device.dwTimeGlobal;
    hint_wnd = hint;
    g_map_wnd = this;
    g_live_map_wnds.push_back(this);
    CUIWindow::SetDestroyHook(&on_ui_window_destroyed);
    m_cur_location = nullptr;
    m_externalDataSource = nullptr;
    m_externalDataRevision = 0;
    m_lastExternalClickedId = u32(-1);
    m_lastExternalClick = EUiMapClick::Left;
    m_lastExternalClickModifiers = eUiMapModNone;
    m_hasPendingExternalClick = false;
    m_UIPropertiesBox = nullptr;
    m_map_location_hint = nullptr;
}

CUIMapWnd::~CUIMapWnd()
{
    // Out of the list first: the hint and the children of this window are deleted below and in ~CUIWindow
    g_live_map_wnds.erase(std::remove(g_live_map_wnds.begin(), g_live_map_wnds.end(), this), g_live_map_wnds.end());
    if (g_live_map_wnds.empty())
        CUIWindow::SetDestroyHook(nullptr);
    ClearRuntimeSpots();
    ClearExternalSpots();
    delete_data(m_ActionPlanner);
    for (auto& globalMap : m_GlobalMaps)
    {
        if (globalMap && m_UILevelFrame && m_UILevelFrame->IsChild(globalMap))
            m_UILevelFrame->DetachChild(globalMap);
        xr_delete(globalMap);
    }
    for (auto& maps : m_GameMaps)
        delete_data(maps);
    delete_data(m_map_location_hint);
    /*
    #ifdef DEBUG
        delete_data( m_dbg_text_hint );
        delete_data( m_dbg_info );
    #endif // DEBUG
    */
    // Another map window (the faction editor) must not take the notifications (MapLocationRelcase) from the live one
    if (g_map_wnd == this)
        g_map_wnd = NULL;
    xr_delete(m_pack_maps_ltx);
}

void CUIMapWnd::SetMapsGamedataRoot(pcstr gamedata_root)
{
    m_maps_gamedata_root = gamedata_root ? gamedata_root : "";
}

EPdaMapLayer CUIMapWnd::ResolveLayerForGlobalMap(const CUIGlobalMap* global_map) const
{
    for (size_t idx = 0; idx < PDA_MAP_LAYER_COUNT; ++idx)
    {
        if (m_GlobalMaps[idx] == global_map)
            return static_cast<EPdaMapLayer>(idx);
    }

    return EPdaMapLayer::Surface;
}

// The layer of a level is a property of the level itself (pda_map_layer of game_maps_single.ltx) and is the same in every
// pack. A pack that does not name it - the config of the pack the faction editor works on is read on its own, without the
// layers of the run - answers through the config of the run, as the game does; otherwise every level of the pack (the
// underground ones too) lands on the surface layer and the layer switcher has nothing to switch to
EPdaMapLayer CUIMapWnd::ResolveLevelMapLayer(pcstr map_name) const
{
    if (!map_name || !map_name[0] || !m_maps_ltx)
        return EPdaMapLayer::Surface;

    const EPdaMapLayer layer = get_level_map_layer(*m_maps_ltx, map_name);
    if (layer == EPdaMapLayer::Surface && m_maps_ltx != pGameIni && pGameIni)
        return get_level_map_layer(*pGameIni, map_name);

    return layer;
}

CUICustomMap* CUIMapWnd::FindLevelMap(const shared_str& map_name, EPdaMapLayer* layer) const
{
    if (!map_name.size())
        return nullptr; // a point of no level: nothing to attach it to

    const xr_string normalized = normalize_map_name(map_name);
    const shared_str normalizedName = normalized.c_str();

    for (size_t idx = 0; idx < PDA_MAP_LAYER_COUNT; ++idx)
    {
        const auto& maps = m_GameMaps[idx];
        const auto it = maps.find(normalizedName);
        if (it != maps.end())
        {
            if (layer)
                *layer = static_cast<EPdaMapLayer>(idx);
            return it->second;
        }
    }

    if (layer)
        *layer = EPdaMapLayer::Surface;

    return nullptr;
}

pcstr CUIMapWnd::ResolveExternalSpotTexture(const SMapPointDesc& point) const
{
    const pcstr explicitTexture = point.icon_texture.c_str();
    if (explicitTexture && explicitTexture[0])
        return explicitTexture;

    const pcstr spotType = point.spot_type.c_str();
    if (!spotType || !spotType[0])
        return "ui_pda2_base";

    if (xr_stricmp(spotType, "smart_terrain") == 0)
        return "ui_pda2_base";

    return spotType;
}

void CUIMapWnd::DestroyLeaderIcon(SExternalMapSpot& spot)
{
    if (spot.leader_icon && spot.level_map && spot.level_map->IsChild(spot.leader_icon))
        spot.level_map->DetachChild(spot.leader_icon);
    xr_delete(spot.leader_icon);
}

void CUIMapWnd::AttachLeaderIcon(SExternalMapSpot& spot)
{
    if (!(spot.desc.flags & eMapPointHasLeader) || spot.leader_icon || !spot.level_map)
        return;

    spot.leader_icon = create_leader_overlay_icon();
    spot.leader_icon->Show(spot.icon && spot.icon->IsShown());
    spot.level_map->AttachChild(spot.leader_icon);
}

bool CUIMapWnd::ExternalSpotHitTest(const SExternalMapSpot& spot, const Fvector2& cursorPos) const
{
    if (!spot.visible)
        return false;

    Frect rect;
    if (spot.icon)
    {
        spot.icon->GetAbsoluteRect(rect);
        if (rect.in(cursorPos.x, cursorPos.y))
            return true;
    }

    if (spot.leader_icon)
    {
        spot.leader_icon->GetAbsoluteRect(rect);
        if (rect.in(cursorPos.x, cursorPos.y))
            return true;
    }

    return false;
}

void CUIMapWnd::ClearExternalSpots()
{
    HideCurHint();

    for (auto& spot : m_externalSpots)
    {
        if (spot.level_map && spot.icon && spot.level_map->IsChild(spot.icon))
            spot.level_map->DetachChild(spot.icon);
        xr_delete(spot.icon);
        DestroyLeaderIcon(spot);
        spot.level_map = nullptr;
    }

    m_externalSpots.clear();
    m_lastExternalClickedId = u32(-1);
    m_hasPendingExternalClick = false;
}

void CUIMapWnd::BeginRuntimePoints()
{
    if (++m_runtimeSpotEpoch == 0)
    {
        m_runtimeSpotEpoch = 1;
        for (auto& entry : m_evolutionRuntimeSpots)
            entry.second.epoch = 0;
    }
}

void CUIMapWnd::RemoveRuntimePoint(u32 id)
{
    auto it = m_evolutionRuntimeSpots.find(id);
    if (it == m_evolutionRuntimeSpots.end())
        return;
    auto& spot = it->second.spot;
    if (m_map_location_hint && m_map_location_hint->GetOwner() == spot.icon)
        HideCurHint();
    if (spot.level_map && spot.icon && spot.level_map->IsChild(spot.icon))
        spot.level_map->DetachChild(spot.icon);
    xr_delete(spot.icon);
    m_evolutionRuntimeSpots.erase(it);
}

void CUIMapWnd::ClearRuntimeSpots()
{
    while (!m_evolutionRuntimeSpots.empty())
        RemoveRuntimePoint(m_evolutionRuntimeSpots.begin()->first);
}

void CUIMapWnd::EndRuntimePoints()
{
    for (auto it = m_evolutionRuntimeSpots.begin(); it != m_evolutionRuntimeSpots.end();)
    {
        if (!it->second.player && it->second.epoch != m_runtimeSpotEpoch)
        {
            const u32 id = it->first;
            ++it;
            RemoveRuntimePoint(id);
        }
        else
            ++it;
    }
    // Keep the uniquely identifiable player above squad dots even after a new group is registered.
    for (auto& entry : m_evolutionRuntimeSpots)
    {
        if (!entry.second.player)
            continue;
        auto& spot = entry.second.spot;
        if (spot.level_map && spot.icon)
        {
            auto& children = spot.level_map->GetChildWndList();
            const auto found = std::find(children.begin(), children.end(), spot.icon);
            if (found != children.end() && children.back() != spot.icon)
            {
                auto* icon = *found;
                children.erase(found);
                children.push_back(icon);
            }
        }
        break;
    }
}

bool CUIMapWnd::SetRuntimePoint(u32 id, pcstr level_name, const Fvector& position, pcstr texture, u32 color, pcstr hint, bool player)
{
    if (!UsingExternalDataSource() || !level_name || !level_name[0] || !texture || !texture[0] || !_valid(position))
        return false;
    auto it = m_evolutionRuntimeSpots.find(id);
    // Resolve the map only on creation or an actual level change, never for a moving same-level squad.
    if (it != m_evolutionRuntimeSpots.end() && it->second.spot.desc.level_name != level_name)
    {
        RemoveRuntimePoint(id);
        it = m_evolutionRuntimeSpots.end();
    }
    if (it == m_evolutionRuntimeSpots.end())
    {
        EPdaMapLayer layer = EPdaMapLayer::Surface;
        auto* levelMap = smart_cast<CUILevelMap*>(FindLevelMap(level_name, &layer));
        if (!levelMap)
            return false;
        auto* icon = xr_new<CUIStatic>("evolution_runtime_map_spot");
        icon->InitTextureEx(texture, "hud" DELIMITER "default");
        const float size = player ? 28.0f : 13.0f;
        icon->SetWndSize(Fvector2().set(size * UI().get_current_kx(), size));
        icon->SetStretchTexture(true);
        icon->SetTextureColor(color);
        icon->Show(false);
        icon->Enable(false);
        levelMap->AttachChild(icon);
        SRuntimeMapSpot entry;
        entry.epoch = m_runtimeSpotEpoch;
        entry.player = player;
        entry.spot.desc.logical_id = id;
        entry.spot.desc.level_name = level_name;
        entry.spot.desc.icon_texture = texture;
        entry.spot.desc.icon_color = color;
        entry.spot.layer = layer;
        entry.spot.level_map = levelMap;
        entry.spot.icon = icon;
        it = m_evolutionRuntimeSpots.emplace(id, std::move(entry)).first;
    }
    auto& entry = it->second;
    auto& spot = entry.spot;
    entry.epoch = m_runtimeSpotEpoch;
    spot.desc.position = position;
    spot.desc.hint_text = hint ? hint : "";
    if (spot.desc.icon_texture != texture)
    {
        spot.desc.icon_texture = texture;
        spot.icon->InitTextureEx(texture, "hud" DELIMITER "default");
    }
    if (spot.desc.icon_color != color)
    {
        spot.desc.icon_color = color;
        spot.icon->SetTextureColor(color);
    }
    return true;
}

Fvector CUIMapWnd::RuntimePointPosition(u32 id) const
{
    const auto it = m_evolutionRuntimeSpots.find(id);
    return it == m_evolutionRuntimeSpots.end() ? Fvector().set(0.f, 0.f, 0.f) : it->second.spot.desc.position;
}

pcstr CUIMapWnd::RuntimePointLevel(u32 id) const
{
    const auto it = m_evolutionRuntimeSpots.find(id);
    return it == m_evolutionRuntimeSpots.end() ? "" : it->second.spot.desc.level_name.c_str();
}

pcstr CUIMapWnd::RuntimePointIcon(u32 id) const
{
    const auto it = m_evolutionRuntimeSpots.find(id);
    return it == m_evolutionRuntimeSpots.end() ? "" : it->second.spot.desc.icon_texture.c_str();
}

void CUIMapWnd::UpdateRuntimeSpots()
{
    if (!UsingExternalDataSource() || m_evolutionRuntimeSpots.empty())
        return;
    const auto activeRect = ActiveMapRect();
    xr_map<CUILevelMap*, bool> mapVisible;
    for (auto& entry : m_evolutionRuntimeSpots)
    {
        auto& spot = entry.second.spot;
        if (!spot.icon || !spot.level_map)
            continue;
        auto visible = mapVisible.find(spot.level_map);
        if (visible == mapVisible.end())
        {
            Frect mapRect;
            spot.level_map->GetAbsoluteRect(mapRect);
            const bool shown = IsShown() && spot.layer == m_activeLayer && spot.level_map->IsShown() &&
                activeRect.intersected(mapRect);
            visible = mapVisible.emplace(spot.level_map, shown).first;
        }
        const bool shown = visible->second;
        if (spot.visible != shown)
        {
            spot.visible = shown;
            spot.icon->Show(shown);
        }
        if (!shown)
            continue;
        Fvector2 localPos = spot.level_map->ConvertRealToLocal(Fvector2().set(spot.desc.position.x, spot.desc.position.z), false);
        const Fvector2 size = spot.icon->GetWndSize();
        localPos.x -= size.x * .5f;
        localPos.y -= size.y * .5f;
        const Fvector2 previous = spot.icon->GetWndPos();
        if (std::abs(localPos.x - previous.x) > .05f || std::abs(localPos.y - previous.y) > .05f)
            spot.icon->SetWndPos(localPos);
    }
}

void CUIMapWnd::SyncLeaderOverlay(SExternalMapSpot& spot)
{
    const bool wantLeader = (spot.desc.flags & eMapPointHasLeader) != 0;
    if (wantLeader)
    {
        if (!spot.leader_icon)
            AttachLeaderIcon(spot);
    }
    else
    {
        DestroyLeaderIcon(spot);
    }
}

void CUIMapWnd::RefreshExternalSpotFlagsFromDataSource(u32 logical_id, SExternalMapSpot& spot)
{
    if (!m_externalDataSource)
        return;

    xr_vector<SMapPointDesc> points;
    m_externalDataSource->EnumeratePoints(points);
    for (const auto& point : points)
    {
        if (point.logical_id != logical_id)
            continue;

        spot.desc.flags = point.flags;
        break;
    }
}

void CUIMapWnd::RebuildExternalSpots()
{
    ClearExternalSpots();

    if (!m_externalDataSource)
        return;

    xr_vector<SMapPointDesc> points;
    m_externalDataSource->EnumeratePoints(points);

    for (const auto& point : points)
    {
        EPdaMapLayer layer = EPdaMapLayer::Surface;
        CUICustomMap* customMap = FindLevelMap(point.level_name, &layer);
        CUILevelMap* levelMap = smart_cast<CUILevelMap*>(customMap);
        if (!levelMap)
            continue;

        auto* icon = xr_new<CUIStatic>("external_map_spot");
        const pcstr textureId = ResolveExternalSpotTexture(point);
        const bool presetInit = try_init_external_spot_preset(*icon, textureId);
        if (!presetInit)
        {
            icon->InitTextureEx(textureId, "hud" DELIMITER "default");
            icon->SetWndSize(Fvector2().set(24.0f, 24.0f));
            icon->SetStretchTexture(true);
        }
        icon->SetTextureColor(point.icon_color);
        icon->SetWndPos(Fvector2().set(0.0f, 0.0f));
        icon->Show(layer == m_activeLayer && IsShown());
        levelMap->AttachChild(icon);

        SExternalMapSpot spot;
        spot.desc = point;
        spot.layer = layer;
        spot.level_map = levelMap;
        spot.icon = icon;
        spot.leader_icon = nullptr;
        spot.visible = false;
        m_externalSpots.push_back(spot);

        if (point.flags & eMapPointHasLeader)
            AttachLeaderIcon(m_externalSpots.back());
    }

    UpdateExternalSpots();
}

void CUIMapWnd::RefreshExternalDataSource()
{
    if (!m_externalDataSource)
        return;

    m_externalDataRevision = m_externalDataSource->GetDataRevision();
    RebuildExternalSpots();
}

void CUIMapWnd::UpdateExternalSpots()
{
    if (!UsingExternalDataSource())
        return;

    for (auto& spot : m_externalSpots)
    {
        if (!spot.icon || !spot.level_map)
            continue;

        const bool shouldShow = IsShown() && spot.layer == m_activeLayer && spot.level_map->IsShown();
        spot.visible = shouldShow;
        spot.icon->Show(shouldShow);
        if (spot.leader_icon)
            spot.leader_icon->Show(shouldShow);

        if (!shouldShow)
            continue;

        Fvector2 realPos;
        realPos.set(spot.desc.position.x, spot.desc.position.z);
        Fvector2 localPos = spot.level_map->ConvertRealToLocal(realPos, false);
        const Fvector2 iconSize = spot.icon->GetWndSize();
        localPos.x -= iconSize.x * 0.5f;
        localPos.y -= iconSize.y * 0.5f;
        spot.icon->SetWndPos(localPos);

        if (spot.leader_icon)
        {
            const Fvector2 leaderSize = spot.leader_icon->GetWndSize();
            Fvector2 leaderPos = localPos;
            leaderPos.x += (iconSize.x - leaderSize.x) * 0.5f;
            leaderPos.y += (iconSize.y - leaderSize.y) * 0.5f;
            spot.leader_icon->SetWndPos(leaderPos);
        }
    }
    UpdateRuntimeSpots();
}

bool CUIMapWnd::HandleExternalSpotMouse(float x, float y, EUIMessages mouse_action)
{
    if (!UsingExternalDataSource())
        return false;

    const Fvector2 cursorPos = GetUICursor().GetCursorPosition();
    SExternalMapSpot* hoveredSpot = nullptr;

    for (auto& spot : m_externalSpots)
    {
        if (!ExternalSpotHitTest(spot, cursorPos))
            continue;

        hoveredSpot = &spot;
        break;
    }

    if (!hoveredSpot && mouse_action == WINDOW_MOUSE_MOVE)
    {
        // Player marker is the largest/highest-priority runtime hover.
        for (auto it = m_evolutionRuntimeSpots.rbegin(); it != m_evolutionRuntimeSpots.rend(); ++it)
        {
            if (ExternalSpotHitTest(it->second.spot, cursorPos))
            {
                hoveredSpot = &it->second.spot;
                break;
            }
        }
    }

    if (mouse_action == WINDOW_MOUSE_MOVE)
    {
        if (hoveredSpot)
        {
            if (m_map_location_hint->GetOwner() != hoveredSpot->icon)
            {
                HideCurHint();
                const pcstr hintText = hoveredSpot->desc.hint_text.c_str();
                const pcstr smartName = hoveredSpot->desc.smart_name.c_str();
                ShowHintStr(hoveredSpot->icon, hintText && hintText[0] ? hintText : smartName);
            }
            return true;
        }

        if (m_map_location_hint->GetOwner())
            HideCurHint();
        return false;
    }

    if (!hoveredSpot)
        return false;

    if (mouse_action == WINDOW_LBUTTON_UP || mouse_action == WINDOW_RBUTTON_UP)
    {
        m_lastExternalClickedId = hoveredSpot->desc.logical_id;
        m_lastExternalClick = mouse_action == WINDOW_LBUTTON_UP ? EUiMapClick::Left : EUiMapClick::Right;
        m_lastExternalClickModifiers = CaptureUiMapClickModifiers();
        m_hasPendingExternalClick = true;
        return true;
    }

    return false;
}

void CUIMapWnd::SetExternalDataSource(IMapDataSource* source)
{
    if (m_externalDataSource == source)
        return;

    ClearRuntimeSpots();
    ClearExternalSpots();
    for (auto& maps : m_GameMaps)
    {
        for (auto& mapEntry : maps)
            mapEntry.second->DetachAll();
    }
    m_externalDataSource = source;
    if (m_externalDataSource)
    {
        RefreshExternalDataSource();
        if (m_pendingFocusActor)
        {
            m_view_actor = true;
            m_pendingFocusActor = false;
        }
    }
    else
    {
        m_externalDataRevision = 0;
    }
}

void CUIMapWnd::ClearExternalDataSource()
{
    if (!m_externalDataSource && m_externalSpots.empty() && m_evolutionRuntimeSpots.empty())
        return;

    ClearRuntimeSpots();
    ClearExternalSpots();
    m_externalDataSource = nullptr;
    m_externalDataRevision = 0;
}

bool CUIMapWnd::ConsumeExternalMapClick(u32& logical_id, EUiMapClick& click_type, u32& modifiers)
{
    if (!m_hasPendingExternalClick)
        return false;

    logical_id = m_lastExternalClickedId;
    click_type = m_lastExternalClick;
    modifiers = m_lastExternalClickModifiers;
    m_hasPendingExternalClick = false;
    return true;
}

bool CUIMapWnd::GetExternalPointDescInternal(u32 logical_id, SMapPointDesc& out) const
{
    for (const auto& spot : m_externalSpots)
    {
        if (spot.desc.logical_id != logical_id)
            continue;

        out = spot.desc;
        return true;
    }

    return false;
}

bool CUIMapWnd::SetExternalPointVisual(u32 logical_id, pcstr owner_faction, pcstr icon_texture)
{
    if (m_externalDataSource)
        m_externalDataSource->UpdatePointVisual(logical_id, owner_faction, icon_texture);

    for (auto& spot : m_externalSpots)
    {
        if (spot.desc.logical_id != logical_id)
            continue;

        spot.desc.owner_faction = owner_faction ? owner_faction : "";
        spot.desc.icon_texture = icon_texture ? icon_texture : "";
        spot.desc.icon_color = color_rgba(255, 255, 255, 255);
        RefreshExternalSpotFlagsFromDataSource(logical_id, spot);

        if (spot.icon)
        {
            const pcstr textureId = ResolveExternalSpotTexture(spot.desc);
            const bool presetInit = try_init_external_spot_preset(*spot.icon, textureId);
            if (!presetInit)
            {
                spot.icon->InitTextureEx(textureId, "hud" DELIMITER "default");
                spot.icon->SetWndSize(Fvector2().set(24.0f, 24.0f));
                spot.icon->SetStretchTexture(true);
            }
            spot.icon->SetTextureColor(spot.desc.icon_color);
        }

        SyncLeaderOverlay(spot);

        if (spot.visible && spot.icon)
        {
            Fvector2 realPos;
            realPos.set(spot.desc.position.x, spot.desc.position.z);
            Fvector2 localPos = spot.level_map->ConvertRealToLocal(realPos, false);
            const Fvector2 iconSize = spot.icon->GetWndSize();
            localPos.x -= iconSize.x * 0.5f;
            localPos.y -= iconSize.y * 0.5f;
            spot.icon->SetWndPos(localPos);

            if (spot.leader_icon)
            {
                const Fvector2 leaderSize = spot.leader_icon->GetWndSize();
                Fvector2 leaderPos = localPos;
                leaderPos.x += (iconSize.x - leaderSize.x) * 0.5f;
                leaderPos.y += (iconSize.y - leaderSize.y) * 0.5f;
                spot.leader_icon->SetWndPos(leaderPos);
            }
        }

        return true;
    }

    return false;
}

bool CUIMapWnd::UpdateExternalSpotHint(u32 logical_id, pcstr hint_text)
{
    for (auto& spot : m_externalSpots)
    {
        if (spot.desc.logical_id != logical_id)
            continue;

        spot.desc.hint_text = hint_text ? hint_text : "";
        return true;
    }

    return false;
}

void CUIMapWnd::UpdateActiveMapLayout()
{
    if (!GlobalMap())
        return;

    const Frect activeRect = ActiveMapRect();
    GlobalMap()->WorkingArea().set(activeRect);

    for (auto it = GameMaps().begin(), itEnd = GameMaps().end(); it != itEnd; ++it)
    {
        it->second->WorkingArea().set(activeRect);
    }
}

void CUIMapWnd::RefreshLevelMapRects()
{
    UpdateActiveMapLayout();

    if (GlobalMap())
        GlobalMap()->Update();

    for (auto it = GameMaps().begin(), itEnd = GameMaps().end(); it != itEnd; ++it)
        it->second->Update();
}

void CUIMapWnd::ResetMapStateForLevelChange()
{
    m_tgtMap = nullptr;
    m_tgtCenter.set(0.0f, 0.0f);
    m_prev_actor_pos.set(FLT_MAX, FLT_MAX);
    m_view_actor = true;
    m_force_viewport_reset = true;
    m_level_changed_since_last_show = true;
    HideCurHint();
    if (m_ActionPlanner)
        ResetActionPlanner();
}

bool CUIMapWnd::CheckForActorLevelChange()
{
    if (UsingExternalDataSource())
        return false;

    if (!g_pGameLevel)
        return false; // the faction editor shows the map in the menu: there is no level to watch

    const shared_str currentLevel = Level().name();
    cpcstr previousLevel = m_last_actor_level_name.c_str();
    cpcstr currentLevelStr = currentLevel.c_str();
    const bool changed = !previousLevel || !previousLevel[0] || xr_stricmp(previousLevel, currentLevelStr) != 0;

    if (!changed)
        return false;

    m_last_actor_level_name = currentLevel;
    ResetMapStateForLevelChange();
    return true;
}

void CUIMapWnd::SyncActiveLayerVisibility(bool status)
{
    for (size_t idx = 0; idx < PDA_MAP_LAYER_COUNT; ++idx)
    {
        CUIGlobalMap* globalMap = m_GlobalMaps[idx];
        if (!globalMap)
            continue;

        const bool isActive = status && idx == layer_index(m_activeLayer);
        if (isActive)
        {
            if (!m_UILevelFrame->IsChild(globalMap))
                m_UILevelFrame->AttachChild(globalMap);
            globalMap->Show(true);
        }
        else
        {
            if (m_UILevelFrame->IsChild(globalMap))
                m_UILevelFrame->DetachChild(globalMap);
            globalMap->Show(false);
        }

        auto mapIt = m_GameMaps[idx].begin();
        auto mapItEnd = m_GameMaps[idx].end();
        for (; mapIt != mapItEnd; ++mapIt)
        {
            mapIt->second->Show(isActive);
        }
    }
}

bool CUIMapWnd::SetActiveLayer(EPdaMapLayer layer, bool preserveViewport)
{
    CUIGlobalMap* target = GetGlobalMap(layer);
    if (!target)
        return false;

    if (m_activeLayer == layer && m_GlobalMap == target && preserveViewport && !m_force_viewport_reset)
    {
        UpdateLayerSwitcherState();
        return true;
    }

    Frect previousRect;
    const bool hadPrevious = m_GlobalMap != nullptr;
    if (hadPrevious && preserveViewport && !m_force_viewport_reset)
    {
        previousRect = m_GlobalMap->GetWndRect();
    }

    m_activeLayer = layer;
    m_GlobalMap = target;
    g_lastPdaMapLayer = layer;

    if (hadPrevious && preserveViewport && !m_force_viewport_reset)
    {
        m_GlobalMap->SetWndRect(previousRect);
        m_GlobalMap->ClipByVisRect();
    }
    else
    {
        m_GlobalMap->OptimalFit(m_UILevelFrame->GetWndRect());
        m_GlobalMap->SetMinZoom(m_GlobalMap->GetCurrentZoom().x);
        m_GlobalMap->ClipByVisRect();
    }

    m_currentZoom = m_GlobalMap->GetCurrentZoom().x;
    clamp(m_currentZoom, m_GlobalMap->GetMinZoom(), m_GlobalMap->GetMaxZoom());

    UpdateActiveMapLayout();
    SyncActiveLayerVisibility(IsShown());
    UpdateScroll();
    UpdateLayerSwitcherState();
    HideCurHint();
    if (m_ActionPlanner)
        ResetActionPlanner();

    return true;
}

void CUIMapWnd::BindTheme(CUIWindow* node, pcstr element) const
{
    if (node)
        UITheme::Bind(*node, "map", m_themeContext.c_str(), element);
}

bool CUIMapWnd::Init(cpcstr xml_name, cpcstr start_from, bool critical /*= true*/)
{
    CUIXml uiXml;
    if (!uiXml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, xml_name, critical))
        return false;

    string512 pth;
    strconcat(sizeof(pth), pth, start_from, ":main_wnd");
    CUIXmlInit::InitWindow(uiXml, pth, 0, this);

    m_map_move_step = uiXml.ReadAttribFlt(start_from, 0, "map_move_step", 10.0f);

    strconcat(sizeof(pth), pth, start_from, ":main_map_frame");
    m_UIMainFrame = UIHelper::CreateFrameWindow(uiXml, pth, this, false);
    if (!m_UIMainFrame)
    {
        strconcat(sizeof(pth), pth, start_from, ":main_wnd:main_map_frame");
        m_UIMainFrame = UIHelper::CreateFrameWindow(uiXml, pth, this, false);
    }

    strconcat(sizeof(pth), pth, start_from, ":level_frame");
    m_UILevelFrame = UIHelper::CreateNormalWindow(uiXml, pth, this, false);
    if (!m_UILevelFrame)
    {
        strconcat(sizeof(pth), pth, start_from, ":main_wnd:main_map_frame:level_frame");
        m_UILevelFrame = UIHelper::CreateNormalWindow(uiXml, pth, m_UIMainFrame);
    }

    strconcat(sizeof(pth), pth, start_from, ":main_map_header");
    m_UIMainMapHeader = UIHelper::CreateFrameLine(uiXml, pth, this, false);
    if (!m_UIMainMapHeader)
    {
        strconcat(sizeof(pth), pth, start_from, ":main_wnd:map_header_frame_line");
        m_UIMainMapHeader = UIHelper::CreateFrameLine(uiXml, pth, m_UIMainFrame, false);
    }

    BindTheme(m_UIMainFrame, "main_map_frame");
    BindTheme(gw::native_ui::Decoration(this, "auto_frameline_0"), "map_background");
    BindTheme(gw::native_ui::Decoration(m_UIMainFrame, "auto_frameline_0"), "map_frame_line");
    BindTheme(m_UIMainMapHeader, "main_map_header");
    if (m_UIMainMapHeader)
        BindTheme(m_UIMainMapHeader->GetTitleText(), "header_text");

    m_scroll_mode = uiXml.ReadAttribInt(start_from, 0, "scroll_enable", 0) == 1;
    if (m_scroll_mode || ShadowOfChernobylMode)
    {
        float dx, dy, sx, sy, dw, dh, sw, sh;
        bool showHScroll;
        bool showVScroll;
        strconcat(sizeof(pth), pth, start_from, ":main_map_frame");
        dx = uiXml.ReadAttribFlt(pth, 0, "dx", 0.0f);
        dy = uiXml.ReadAttribFlt(pth, 0, "dy", 0.0f);
        sx = uiXml.ReadAttribFlt(pth, 0, "sx", 5.0f);
        sy = uiXml.ReadAttribFlt(pth, 0, "sy", 5.0f);
        dw = uiXml.ReadAttribFlt(pth, 0, "dw", 0.0f);
        dh = uiXml.ReadAttribFlt(pth, 0, "dh", 0.0f);
        sw = uiXml.ReadAttribFlt(pth, 0, "sw", 0.0f);
        sh = uiXml.ReadAttribFlt(pth, 0, "sh", 0.0f);
        showHScroll = !!uiXml.ReadAttribInt(pth, 0, "show_hscroll", 1);
        showVScroll = !!uiXml.ReadAttribInt(pth, 0, "show_vscroll", 1);

        CUIWindow* rect_parent = m_UIMainFrame; // m_UILevelFrame;
        Frect r = rect_parent->GetWndRect();

        if (showHScroll)
        {
            auto tempScroll = xr_new<CUIFixedScrollBar>();
            if (tempScroll->InitScrollBar(Fvector2().set(r.left + dx, r.bottom - sy), true))
                m_UIMainScrollH = tempScroll;
            else
            {
                Msg("! Failed to init m_UIMainScrollH as FixedScrollBar, trying to initialize it as ScrollBar");
                xr_delete(tempScroll);
                m_UIMainScrollH = xr_new<CUIScrollBar>();
                m_UIMainScrollH->InitScrollBar(Fvector2().set(r.left + dx, r.bottom - sy), r.right - r.left - dx * 2 - sx, true, "pda");
            }

            {
                Fvector2 size = m_UIMainScrollH->GetWndSize();
                size.x += dw;
                size.y += dh;
                size.x = _max(size.x, 1.0f);
                size.y = _max(size.y, 1.0f);
                m_UIMainScrollH->SetWndSize(size);
            }

            m_UIMainScrollH->SetStepSize(_max(1, (int)(m_UILevelFrame->GetWidth() * 0.1f)));
            m_UIMainScrollH->SetPageSize((int)m_UILevelFrame->GetWidth()); // iFloor
            m_UIMainScrollH->SetAutoDelete(true);
            AttachChild(m_UIMainScrollH);
            Register(m_UIMainScrollH);
            AddCallback(m_UIMainScrollH, SCROLLBAR_HSCROLL, CUIWndCallback::void_function(this, &CUIMapWnd::OnScrollH));
        }

        if (showVScroll)
        {
            auto tempScroll = xr_new<CUIFixedScrollBar>();
            if (tempScroll->InitScrollBar(Fvector2().set(r.right - sx, r.top + dy), false))
                m_UIMainScrollV = tempScroll;
            else
            {
                Msg("! Failed to init m_UIMainScrollV as FixedScrollBar, trying to initialize it as ScrollBar");
                xr_delete(tempScroll);
                m_UIMainScrollV = xr_new<CUIScrollBar>();
                m_UIMainScrollV->InitScrollBar(Fvector2().set(r.right - sx, r.top + dy), r.bottom - r.top - dy * 2, false, "pda");
            }

            {
                Fvector2 size = m_UIMainScrollV->GetWndSize();
                size.x += sw;
                size.y += sh;
                size.x = _max(size.x, 1.0f);
                size.y = _max(size.y, 1.0f);
                m_UIMainScrollV->SetWndSize(size);
            }

            m_UIMainScrollV->SetStepSize(_max(1, (int)(m_UILevelFrame->GetHeight() * 0.1f)));
            m_UIMainScrollV->SetPageSize((int)m_UILevelFrame->GetHeight());
            m_UIMainScrollV->SetAutoDelete(true);
            AttachChild(m_UIMainScrollV);
            Register(m_UIMainScrollV);
            AddCallback(m_UIMainScrollV, SCROLLBAR_VSCROLL, CUIWndCallback::void_function(this, &CUIMapWnd::OnScrollV));
        }
    }

    init_xml_nav(uiXml, start_from, critical);
    BindTheme(m_UIMainScrollH, "scroll_h");
    BindTheme(m_UIMainScrollV, "scroll_v");
    init_xml_layer_switcher(uiXml, start_from, critical);

    // The map of the pack the faction editor works on (10-location-packs.md, P6): its game_maps_single.ltx -
    // its gamedata is not mounted. The content of the run (pGameIni) otherwise
    m_maps_ltx = pGameIni;
    if (m_maps_gamedata_root.size())
    {
        string_path maps_cfg;
        strconcat(sizeof(maps_cfg), maps_cfg, m_maps_gamedata_root.c_str(), "configs" DELIMITER "game_maps_single.ltx");
        Msg("[fe_map] map config [%s]", maps_cfg);
        if (FS.exist(maps_cfg, FSType::Any))
        {
            xr_delete(m_pack_maps_ltx);
            m_pack_maps_ltx = xr_new<CInifile>(maps_cfg);
            m_maps_ltx = m_pack_maps_ltx;
        }
        else
        {
            Msg("! [map] no game_maps_single.ltx in [%s]: the map of the run is shown", m_maps_gamedata_root.c_str());
        }
    }

    m_map_location_hint = xr_new<CUIMapLocationHint>();
    m_map_location_hint->SetAutoDelete(false);
    m_map_location_hint->SetCustomDraw(true);
    strconcat(sizeof(pth), pth, start_from, ":map_hint_item");
    m_map_location_hint->Init(uiXml, pth, m_themeContext.c_str());

    // Load maps

    for (size_t idx = 0; idx < PDA_MAP_LAYER_COUNT; ++idx)
    {
        const auto layer = static_cast<EPdaMapLayer>(idx);
        CUIGlobalMap*& globalMap = m_GlobalMaps[idx];
        globalMap = xr_new<CUIGlobalMap>(this);
        const pcstr globalSection = get_global_map_section(*m_maps_ltx, layer);
        globalMap->Initialize(globalSection, m_maps_ltx, m_maps_gamedata_root.c_str());
        globalMap->OptimalFit(m_UILevelFrame->GetWndRect());
        globalMap->SetMinZoom(globalMap->GetCurrentZoom().x);
        Register(globalMap);

    }

    m_GlobalMap = GetGlobalMap(m_activeLayer);
    if (!m_GlobalMap)
    {
        m_activeLayer = EPdaMapLayer::Surface;
        m_GlobalMap = GetGlobalMap(m_activeLayer);
    }

    m_currentZoom = m_GlobalMap ? m_GlobalMap->GetCurrentZoom().x : 1.0f;

    // initialize local maps
    xr_string sect_name;
    if (!g_pGameLevel && m_maps_ltx->section_exist("level_maps_single"))
        sect_name = "level_maps_single";
    else if (IsGameTypeSingle())
        sect_name = "level_maps_single";
    else
        sect_name = "level_maps_mp";

    if (m_maps_ltx->section_exist(sect_name.c_str()))
    {
        CInifile::Sect& S = m_maps_ltx->r_section(sect_name.c_str());
        auto it = S.Data.cbegin(), end = S.Data.cend();
        for (; it != end; ++it)
        {
            shared_str map_name = it->first;
            xr_strlwr(map_name);
            const EPdaMapLayer layer = ResolveLevelMapLayer(map_name.c_str());
            GAME_MAPS& maps = GetGameMaps(layer);
            R_ASSERT2(maps.end() == maps.find(map_name), "Duplicate level name not allowed");

            CUICustomMap*& l = maps[map_name];

            l = xr_new<CUILevelMap>(this);
            R_ASSERT2(m_maps_ltx->section_exist(map_name), map_name.c_str());
            l->Initialize(map_name, "hud" DELIMITER "default", m_maps_ltx, m_maps_gamedata_root.c_str());

            l->OptimalFit(m_UILevelFrame->GetWndRect());
            l->Show(layer == m_activeLayer);
            GetGlobalMap(layer)->AttachChild(l);

        }
    }

#ifdef DEBUG
    for (size_t idx = 0; idx < PDA_MAP_LAYER_COUNT; ++idx)
    {
        CUIGlobalMap* globalMap = m_GlobalMaps[idx];
        auto& maps = m_GameMaps[idx];
        auto it = maps.begin();
        auto itEnd = maps.end();
        for (; it != itEnd; ++it)
        {
            CUILevelMap* l = smart_cast<CUILevelMap*>(it->second);
            VERIFY(l);
            auto it2 = it;
            for (; it2 != maps.end(); ++it2)
            {
                if (it == it2)
                    continue;

                CUILevelMap* l2 = smart_cast<CUILevelMap*>(it2->second);
                VERIFY(l2);
                if (l->GlobalRect().intersected(l2->GlobalRect()))
                {
                    Msg(" --error-incorrect map definition global rect of map [%s] intersects with [%s]", l->MapName().c_str(),
                        l2->MapName().c_str());
                }
            }

            if (globalMap && FALSE == l->GlobalRect().intersected(globalMap->BoundRect()))
            {
                Msg(" --error-incorrect map definition map [%s] places outside global map layer [%d]", l->MapName().c_str(),
                    idx);
            }
        }
    }
#endif
    m_ActionPlanner = xr_new<CMapActionPlanner>();
    m_ActionPlanner->setup(this);
    m_view_actor = true;

    m_UIPropertiesBox = xr_new<CUIPropertiesBox>();
    m_UIPropertiesBox->SetAutoDelete(true);
    m_UIPropertiesBox->InitPropertiesBox(Fvector2().set(0, 0), Fvector2().set(300, 300));
    BindTheme(m_UIPropertiesBox, "properties");
    AttachChild(m_UIPropertiesBox);
    m_UIPropertiesBox->Hide();
    m_UIPropertiesBox->SetWindowName("property_box");

    return true;
}

void CUIMapWnd::Show(bool status)
{
    const bool canCheckActorLevel = status && !UsingExternalDataSource() && g_pGameLevel != nullptr;
    const bool actorLevelChanged = canCheckActorLevel ? CheckForActorLevelChange() : false;

    inherited::Show(status);
    SyncActiveLayerVisibility(status);
    UpdateActiveMapLayout();
    UpdateLayerSwitcherState();

    if (status)
    {
        if (!UsingExternalDataSource() && !actorLevelChanged && !m_level_changed_since_last_show)
            Activated();
        UpdateScroll();

        if (m_view_actor || actorLevelChanged || m_level_changed_since_last_show)
        {
            m_view_actor = true;
        }
        if (!UsingExternalDataSource() && g_pGameLevel)
            InventoryUtilities::SendInfoToActor("ui_pda_map_local");
    }
    HideCurHint();
}

void CUIMapWnd::Activated()
{
    if (!IsShown())
        return;

    if (UsingExternalDataSource())
        return;

    if (!g_pGameLevel)
        return; // the faction editor: no level, no actor to look at

    if (CheckForActorLevelChange() || m_level_changed_since_last_show)
        return;

    Fvector v = Level().CurrentEntity()->Position();
    Fvector2 v2;
    v2.set(v.x, v.z);
    if (v2.distance_to(m_prev_actor_pos) > 3.0f)
    {
        ViewActor();
    }
}

void CUIMapWnd::AddMapToRender(CUICustomMap* m)
{
    Register(m);
    m_UILevelFrame->AttachChild(m);
    m->Show(true);
    m->WorkingArea().set(ActiveMapRect());
}

void CUIMapWnd::RemoveMapToRender(CUICustomMap* m)
{
    if (m != GlobalMap())
        m_UILevelFrame->DetachChild(smart_cast<CUIWindow*>(m));
}

void CUIMapWnd::SetTargetMap(const shared_str& name, const Fvector2& pos, bool bZoomIn)
{
    EPdaMapLayer layer{};
    if (CUICustomMap* levelMap = FindLevelMap(name, &layer))
    {
        SetActiveLayer(layer, !m_force_viewport_reset);
        SetTargetMap(levelMap, pos, bZoomIn);
    }
}

void CUIMapWnd::SetTargetMap(const shared_str& name, bool bZoomIn)
{
    EPdaMapLayer layer{};
    if (CUICustomMap* levelMap = FindLevelMap(name, &layer))
    {
        SetActiveLayer(layer, !m_force_viewport_reset);
        SetTargetMap(levelMap, bZoomIn);
    }
}

void CUIMapWnd::SetTargetMap(CUICustomMap* m, bool bZoomIn)
{
    if (!m)
        return;

    m_tgtMap = m;
    Fvector2 pos;
    Frect r = m->BoundRect();
    r.getcenter(pos);
    SetTargetMap(m, pos, bZoomIn);
}

void CUIMapWnd::SetTargetMap(CUICustomMap* m, const Fvector2& pos, bool bZoomIn)
{
    if (!m)
        return;

    if (auto* levelMap = smart_cast<CUILevelMap*>(m))
    {
        if (CUIGlobalMap* ownerGlobal = levelMap->GlobalMap())
            SetActiveLayer(ResolveLayerForGlobalMap(ownerGlobal), !m_force_viewport_reset);
    }
    else if (auto* globalMap = smart_cast<CUIGlobalMap*>(m))
    {
        SetActiveLayer(ResolveLayerForGlobalMap(globalMap), !m_force_viewport_reset);
    }

    m_tgtMap = m;

    if (m == GlobalMap())
    {
        CUIGlobalMap* gm = GlobalMap();
        SetZoom(gm->GetMinZoom());
        Frect vis_rect = ActiveMapRect();
        vis_rect.getcenter(m_tgtCenter);
        Fvector2 _p;
        gm->GetAbsolutePos(_p);
        m_tgtCenter.sub(_p);
        m_tgtCenter.div(gm->GetCurrentZoom());
    }
    else
    {
        if (bZoomIn)
        {
            const float defaultFocusZoom = _min(GlobalMap()->GetMaxZoom(), 6.0f);
            SetZoom(_max(GetZoom(), defaultFocusZoom));
        }

        Fvector2 targetPos = pos;
        const Frect& levelBoundRect = m->BoundRect();
        Frect expandedBoundRect = levelBoundRect;
        const float padX = levelBoundRect.width() * 0.35f;
        const float padY = levelBoundRect.height() * 0.35f;
        expandedBoundRect.x1 -= padX;
        expandedBoundRect.y1 -= padY;
        expandedBoundRect.x2 += padX;
        expandedBoundRect.y2 += padY;
        if (!expandedBoundRect.in(targetPos))
        {
            clamp(targetPos.x, expandedBoundRect.x1, expandedBoundRect.x2);
            clamp(targetPos.y, expandedBoundRect.y1, expandedBoundRect.y2);

        }

        if (auto* levelMap = smart_cast<CUILevelMap*>(m))
        {
            levelMap->Update();
            const Frect levelRect = levelMap->GetWndRect();
            const Fvector2 rawLogicLocal = levelMap->ConvertRealToLocal(targetPos, false);
            m_tgtCenter = rawLogicLocal;
            m_tgtCenter.add(levelRect.lt).div(GlobalMap()->GetCurrentZoom());
        }
        else
        {
            m_tgtCenter = m->ConvertRealToLocal(targetPos, true);
            m_tgtCenter.add(m->GetWndPos()).div(GlobalMap()->GetCurrentZoom());
        }
    }

    ResetActionPlanner();
}

void CUIMapWnd::MoveMap(Fvector2 const& pos_delta)
{
    if (!GlobalMap())
        return;

    GlobalMap()->MoveWndDelta(pos_delta);
    UpdateScroll();
    HideCurHint();
}

void CUIMapWnd::Draw()
{
    inherited::Draw();
    /*
    #ifdef DEBUG
        m_dbg_text_hint->Draw	();
        m_dbg_info->Draw		();
    #endif // DEBUG */

    if (m_btn_nav_parent && m_btn_nav_parent->IsShown())
        m_btn_nav_parent->Draw();
}

void CUIMapWnd::MapLocationRelcase(CMapLocation* ml)
{
    CUIWindow* owner = m_map_location_hint->GetOwner();
    if (owner)
    {
        CMapSpot* ms = smart_cast<CMapSpot*>(owner);
        if (ms && ms->MapLocation() == ml) // CUITaskItem also can be a HintOwner
            HideCurHint();
    }
}

void CUIMapWnd::DrawHint()
{
    CUIWindow* owner = m_map_location_hint->GetOwner();
    if (owner)
    {
        CMapSpot* ms = smart_cast<CMapSpot*>(owner);
        if (ms)
        {
            if (ms->MapLocation() && ms->MapLocation()->HintEnabled())
            {
                m_map_location_hint->Draw();
            }
        }
        else
        {
            m_map_location_hint->Draw();
        }
    }
}

bool CUIMapWnd::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    switch (keyboard_action)
    {
    case WINDOW_KEY_PRESSED:
    {
        switch (GetBindedAction(dik, EKeyContext::PDA))
        {
        case kPDA_MAP_ZOOM_RESET:
            ViewGlobalMap();
            return true;

        case kPDA_MAP_SHOW_ACTOR:
            ViewActor();
            return true;

        case kPDA_MAP_SHOW_LEGEND:
            OnBtnLegend_Push(this, nullptr);
            return true;
        } // switch (dik)
        break;
    }

    case WINDOW_KEY_HOLD:
    {
        Fvector2 pos_delta{};

        switch (GetBindedAction(dik, EKeyContext::PDA))
        {
        case kPDA_MAP_ZOOM_OUT:
            // SetZoom(GetZoom()/1.5f);
            UpdateZoom(false);
            // ResetActionPlanner();
            return true;

        case kPDA_MAP_ZOOM_IN:
            // SetZoom(GetZoom()*1.5f);
            UpdateZoom(true);
            // ResetActionPlanner();
            return true;

        case kPDA_MAP_MOVE_UP:
            pos_delta.y += m_map_move_step;
            break;
        case kPDA_MAP_MOVE_DOWN:
            pos_delta.y -= m_map_move_step;
            break;
        case kPDA_MAP_MOVE_LEFT:
            pos_delta.x += m_map_move_step;
            break;
        case kPDA_MAP_MOVE_RIGHT:
            pos_delta.x -= m_map_move_step;
            break;
        }

        if (pos_delta.x || pos_delta.y)
        {
            MoveMap(pos_delta);
            return true;
        }
        break;
    }
    } // switch (keyboard_action)

    return inherited::OnKeyboardAction(dik, keyboard_action);
}

bool CUIMapWnd::OnControllerAction(int axis, const ControllerAxisState& state, EUIMessages controller_action)
{
    switch (GetBindedAction(axis, EKeyContext::PDA))
    {
    default:
        return OnKeyboardAction(axis, controller_action);

    case kPDA_MAP_MOVE:
    {
        if (controller_action != WINDOW_KEY_HOLD)
            break;
        const auto pos_delta = Fvector2{ m_map_move_step, m_map_move_step }.mul(Fvector2{ -state.x, -state.y }.normalize());
        MoveMap(pos_delta);
        return true;
    }
    } // switch (GetBindedAction(axis, EKeyContext::PDA))

    return inherited::OnControllerAction(axis, state, controller_action);
}

// P46 stage 2: the button of a down / up of the mouse: 0 left, 1 right, 2 middle, -1 - not a button. A fast second left
// down comes as a double click (CUIWindow::OnMouseAction): it is a left down too
static int MapMouseButton(EUIMessages action)
{
    switch (action)
    {
    case WINDOW_LBUTTON_DOWN: case WINDOW_LBUTTON_DB_CLICK: case WINDOW_LBUTTON_UP: return 0;
    case WINDOW_RBUTTON_DOWN: case WINDOW_RBUTTON_UP: return 1;
    case WINDOW_CBUTTON_DOWN: case WINDOW_CBUTTON_UP: return 2;
    default: return -1;
    }
}

bool CUIMapWnd::OnMouseAction(float x, float y, EUIMessages mouse_action)
{
    Fvector2 cursor_pos1 = GetUICursor().GetCursorPosition();
    const bool cursorInsideActiveRect = GlobalMap() && ActiveMapRect().in(cursor_pos1);

    // Handle wheel zoom with priority while cursor is over map viewport.
    // This prevents parent scroll containers from consuming wheel events.
    if (GlobalMap() && cursorInsideActiveRect && (!GlobalMap()->Locked() || UsingExternalDataSource()))
    {
        switch (mouse_action)
        {
        case WINDOW_MOUSE_WHEEL_DOWN:
            UpdateZoom(true);
            return true;

        case WINDOW_MOUSE_WHEEL_UP:
            UpdateZoom(false);
            return true;
        }
    }

    // P46 stage 2: every click of the map (a spot or an empty place, any button) goes on the up of its button. A down
    // starts a new press: a spot under the cursor records itself in it (SpotPressed, from inherited::OnMouseAction
    // below), otherwise the empty place branch does. An up ends the press of its button wherever it comes (taken by a
    // child, outside the map); the branch below decides whether it was a click
    const int button = MapMouseButton(mouse_action);
    const bool button_down = mouse_action == WINDOW_LBUTTON_DOWN || mouse_action == WINDOW_LBUTTON_DB_CLICK ||
        mouse_action == WINDOW_RBUTTON_DOWN || mouse_action == WINDOW_CBUTTON_DOWN;
    SMapPress press;
    if (button >= 0)
    {
        if (!button_down)
            press = m_press[button];
        m_press[button] = SMapPress{};
    }

    const bool inheritedHandled = inherited::OnMouseAction(x, y, mouse_action);

    if (UsingExternalDataSource() && ActiveMapRect().in(cursor_pos1))
    {
        if (HandleExternalSpotMouse(x, y, mouse_action))
            return true;
    }
    else if (UsingExternalDataSource() && mouse_action == WINDOW_MOUSE_MOVE && m_map_location_hint->GetOwner())
    {
        HideCurHint();
    }

    if (inheritedHandled /*|| m_btn_nav_parent->OnMouseAction(x,y,mouse_action)*/)
        return true;

    if (GlobalMap() && !GlobalMap()->Locked() && ActiveMapRect().in(cursor_pos1))
    {
        if (button >= 0)
        {
            if (button_down)
            {
                // a down on an empty place (a spot under the cursor has recorded the press already: it stays)
                if (!m_press[button].down)
                {
                    m_press[button].down = true;
                    m_press[button].pos = cursor_pos1;
                }
            }
            else
                MapClickUp(button, press, cursor_pos1);
        }
        else if (mouse_action == WINDOW_MOUSE_MOVE && pInput->iGetAsyncKeyState(MOUSE_1))
        {
            GlobalMap()->MoveWndDelta(GetUICursor().GetCursorPositionDelta());
            UpdateScroll();
            HideCurHint();
            return true;
        }
    }

    return false;
}

bool CUIMapWnd::UpdateZoom(bool b_zoom_in)
{
    if (!GlobalMap())
        return true;

    float prev_zoom = GetZoom();
    float z = 0.0f;
    if (b_zoom_in)
    {
        z = GetZoom() * 1.2f;
        SetZoom(z);
    }
    else
    {
        z = GetZoom() / 1.2f;
        SetZoom(z);
    }

    if (!fsimilar(prev_zoom, GetZoom()))
    {
        //		m_tgtCenter.set( 0, 0 );// = cursor_pos;
        Frect vis_rect = ActiveMapRect();
        vis_rect.getcenter(m_tgtCenter);

        Fvector2 pos;
        CUIGlobalMap* gm = GlobalMap();
        gm->GetAbsolutePos(pos);
        m_tgtCenter.sub(pos);
        m_tgtCenter.div(gm->GetCurrentZoom());

        ResetActionPlanner();
        HideCurHint();
        return false;
    }

    return true;
}

static bool SameMapSpot(const CMapLocation* location, u16 expected, const shared_str& type)
{
    u16 id;
    shared_str found;
    return g_pGameLevel && Level().MapManager().FindLocationInfo(location, id, found) &&
        id == expected && found == type;
}

void CUIMapWnd::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    //	inherited::SendMessage( pWnd, msg, pData);
    CUIWndCallback::OnEvent(pWnd, msg, pData);

    if (pWnd == m_UIPropertiesBox && msg == PROPERTY_CLICKED && m_UIPropertiesBox->GetClickedItem())
    {
        luabind::functor<void> funct;
        if (SameMapSpot(m_cur_location, m_menu_spot_id, m_menu_spot_type) &&
            GEnv.ScriptEngine->functor("pda.property_box_clicked", funct))
            funct(m_UIPropertiesBox, m_cur_location);
    }
}

// The real point (x, z of the level) under the cursor of a level map goes to Lua: pda.map_empty_menu(level_name, x, z).
// The level map transform (zoom, kx, orthogonal or free rotation) is affine, so it is inverted from three samples of
// ConvertRealToLocal with the same flag the external spots use (their local position is relative to the level map).
bool CUIMapWnd::CursorToLevelPoint(shared_str& level_name, Fvector2& real)
{
    const Fvector2 cursor = GetUICursor().GetCursorPosition();

    for (const auto& [name, map] : GameMaps())
    {
        auto* levelMap = smart_cast<CUILevelMap*>(map);
        if (!levelMap || !levelMap->IsShown())
            continue;

        Frect absRect;
        levelMap->GetAbsoluteRect(absRect);
        if (!absRect.in(cursor.x, cursor.y))
            continue;

        const Frect& bound = levelMap->BoundRect();
        const float sizeX = bound.width();
        const float sizeY = bound.height();
        if (fis_zero(sizeX, EPS_L) || fis_zero(sizeY, EPS_L))
            continue;

        const Fvector2 origin = levelMap->ConvertRealToLocal(bound.lt, false);
        Fvector2 axisX = levelMap->ConvertRealToLocal(Fvector2().set(bound.lt.x + sizeX, bound.lt.y), false);
        Fvector2 axisY = levelMap->ConvertRealToLocal(Fvector2().set(bound.lt.x, bound.lt.y + sizeY), false);
        axisX.sub(origin);
        axisY.sub(origin);

        const float det = axisX.x * axisY.y - axisY.x * axisX.y;
        if (fis_zero(det, EPS_S))
            continue;

        Fvector2 delta;
        delta.set(cursor.x - absRect.lt.x - origin.x, cursor.y - absRect.lt.y - origin.y);
        const float u = (delta.x * axisY.y - axisY.x * delta.y) / det;
        const float v = (axisX.x * delta.y - delta.x * axisX.y) / det;

        Fvector2 point;
        point.set(bound.lt.x + u * sizeX, bound.lt.y + v * sizeY);
        // Overlapping level frames: the point must be inside the level itself
        if (!bound.in(point.x, point.y))
            continue;

        level_name = name;
        real = point;
        return true;
    }
    return false;
}

bool CUIMapWnd::ActivateEmptyMapMenu()
{
    m_cur_location = nullptr;
    shared_str level_name;
    Fvector2 real;
    if (!CursorToLevelPoint(level_name, real))
        return false;

    luabind::functor<void> funct;
    if (GEnv.ScriptEngine->functor("pda.map_empty_menu", funct))
        funct(level_name.c_str(), real.x, real.y);
    return true;
}

void CUIMapWnd::ActivatePropertiesBox(CUIWindow* w)
{
    m_UIPropertiesBox->RemoveAll();

    m_cur_location = nullptr;
    CMapSpot* sp = smart_cast<CMapSpot*>(w);
    if (!sp)
        return;

    ShowSpotMenu(sp->MapLocation());
}

void CUIMapWnd::SpotPressed(CMapLocation* location, int button)
{
    if (button < 0 || button > 2 || !location || !g_pGameLevel)
        return;
    // the topmost spot under the cursor comes first: the spots under it (a left down of a spot without a task goes on
    // to them) do not replace it
    SMapPress& press = m_press[button];
    if (press.down)
        return;
    const Fvector2 cursor = GetUICursor().GetCursorPosition();
    if (!GlobalMap() || !ActiveMapRect().in(cursor.x, cursor.y))
        return;
    u16 id;
    shared_str spot_type;
    if (!Level().MapManager().FindLocationInfo(location, id, spot_type))
        return;
    // A small marker inside a large ring wins before either Lua callback runs.
    // Equal areas preserve the original z order. Never probe providers for menu items.
    if (button == 1 && !location->IsUserDefined())
    {
        float smallest = flt_max;
        CMapLocation* candidate = location;
        for (const auto& [name, map] : GameMaps())
        {
            auto* lm = smart_cast<CUILevelMap*>(map);
            if (!lm || !lm->IsShown() || !lm->IsEnabled())
                continue;
            const auto& children = lm->GetChildWndList();
            for (auto it = children.rbegin(); it != children.rend(); ++it)
            {
                auto* spot = smart_cast<CMapSpot*>(*it);
                if (!spot || !spot->IsShown() || !spot->IsEnabled() || !spot->MapLocation())
                    continue;
                Frect rect;
                spot->GetAbsoluteRect(rect);
                const float area = rect.width() * rect.height();
                if (rect.in(cursor.x, cursor.y) && (area < smallest ||
                    (area == smallest && spot->MapLocation() == location)))
                {
                    smallest = area;
                    candidate = spot->MapLocation();
                }
            }
        }
        if (candidate != location && Level().MapManager().FindLocationInfo(candidate, id, spot_type))
            location = candidate;
    }
    press.down = true;
    press.pos = cursor;
    press.location = location;
    press.spot_id = id;
    press.spot_type = spot_type;
}

void CUIMapWnd::MapClickUp(int button, const SMapPress& press, const Fvector2& cursor)
{
    static constexpr pcstr button_names[3] = {"left", "right", "middle"};
    constexpr float click_move_limit = 5.f; // px of the UI between the down and the up
    const bool click = press.down && press.pos.distance_to(cursor) <= click_move_limit;

    // The spot of the press, if it is still on the map: it may have been removed since the down (then no click at all)
    CMapLocation* location = nullptr;
    if (press.location)
    {
        u16 id;
        shared_str spot_type;
        if (!g_pGameLevel || !Level().MapManager().FindLocationInfo(press.location, id, spot_type) ||
            id != press.spot_id || spot_type != press.spot_type)
        {
            if (button == 1)
                ActivatePropertiesBox(NULL);
            return;
        }
        location = press.location;
    }

    if (button == 1)
    {
        // The right button keeps its old way when Lua does not take the click: a menu on the up (also after a move),
        // the menu of the spot the press went down on or of the empty place. No press on the map (it went down
        // elsewhere) - no menu
        ActivatePropertiesBox(NULL);
        if (!press.down)
            return;
        if (click && MapClickToScript(button_names[button], location))
            return;
        if (location)
        {
            if (SameMapSpot(location, press.spot_id, press.spot_type))
                ShowSpotMenu(location);
        }
        else
            ActivateEmptyMapMenu();
        return;
    }

    if (!click)
        return;
    if (MapClickToScript(button_names[button], location))
        return;
    // the left click on a task spot: the task becomes active (Lua did not take the click)
    if (button == 0 && location && SameMapSpot(location, press.spot_id, press.spot_type))
        ActivateSpotTask(location);
}

bool CUIMapWnd::FillPropertiesBox(CMapLocation* location)
{
    m_UIPropertiesBox->RemoveAll();

    m_cur_location = nullptr;
    u16 id;
    shared_str type;
    luabind::functor<void> fill;
    if (!g_pGameLevel || !Level().MapManager().FindLocationInfo(location, id, type) ||
        !GEnv.ScriptEngine->functor("pda.property_box_add_properties", fill))
        return false;

    const shared_str hint = location->GetHint();
    if (!SameMapSpot(location, id, type))
        return false;
    const shared_str level = location->GetLevelName();
    fill(m_UIPropertiesBox, id, level.c_str(), hint.c_str(), location->IsUserDefined(), type.c_str() ? type.c_str() : "");
    if (!SameMapSpot(location, id, type))
    {
        m_UIPropertiesBox->RemoveAll();
        return false;
    }

    m_cur_location = location;
    m_menu_spot_id = id;
    m_menu_spot_type = type;
    // The GW menu may already be visible even when the legacy native box is empty.
    return m_UIPropertiesBox->GetItemsCount() > 0;
}

void CUIMapWnd::ShowSpotMenu(CMapLocation* location)
{
    if (!FillPropertiesBox(location))
        return;

    m_UIPropertiesBox->AutoUpdateSize();

    Fvector2 cursor_pos;
    Frect vis_rect;

    GetAbsoluteRect(vis_rect);
    cursor_pos = GetUICursor().GetCursorPosition();
    cursor_pos.sub(vis_rect.lt);
    // The box is a child of this window, so both the point and the limits must be in local coordinates.
    // Using the absolute vis_rect placed the box below the cursor near the bottom edge and cut off its items;
    // clamp the final position inside local_rect as well.
    Frect local_rect;
    local_rect.set(0.f, 0.f, vis_rect.width(), vis_rect.height());
    m_UIPropertiesBox->Show(local_rect, cursor_pos);
    Fvector2 pos = m_UIPropertiesBox->GetWndPos();
    const Fvector2 size = m_UIPropertiesBox->GetWndSize();
    pos.x = std::max(0.f, std::min(pos.x, local_rect.x2 - size.x));
    pos.y = std::max(0.f, std::min(pos.y, local_rect.y2 - size.y));
    m_UIPropertiesBox->SetWndPos(pos);
}

shared_str CUIMapWnd::SpotTypeOf(CMapLocation* location)
{
    u16 id;
    shared_str spot_type;
    if (!location || !g_pGameLevel || !Level().MapManager().FindLocationInfo(location, id, spot_type))
        return shared_str("");
    return spot_type;
}

bool CUIMapWnd::MapClickToScript(pcstr button, CMapLocation* location)
{
    luabind::functor<bool> funct;
    if (!GEnv.ScriptEngine->functor("pda.map_click", funct))
        return false;

    shared_str level_name;
    Fvector2 real{};
    if (!CursorToLevelPoint(level_name, real))
        level_name = "";

    int spot_id = -1;
    shared_str spot_type("");
    u16 id;
    shared_str found_type;
    // one lookup of the list: the location is still actual (not released) and its spot type
    if (location && g_pGameLevel && Level().MapManager().FindLocationInfo(location, id, found_type))
    {
        spot_id = location->ObjectID();
        spot_type = found_type;
    }
    return funct(button, spot_id, spot_type.c_str() ? spot_type.c_str() : "",
        level_name.c_str() ? level_name.c_str() : "", real.x, real.y, int(CaptureUiMapClickModifiers()));
}

void CUIMapWnd::UpdateScroll()
{
    if (m_scroll_mode && GlobalMap())
    {
        Fvector2 w_pos = GlobalMap()->GetWndPos();
        if (m_UIMainScrollV)
        {
            m_UIMainScrollV->SetRange(m_UIMainScrollV->GetMinRange(), iFloor(GlobalMap()->GetHeight()));
            m_UIMainScrollV->SetScrollPos(iFloor(-w_pos.y));
        }
        if (m_UIMainScrollH)
        {
            m_UIMainScrollH->SetRange(m_UIMainScrollH->GetMinRange(), iFloor(GlobalMap()->GetWidth()));
            m_UIMainScrollH->SetScrollPos(iFloor(-w_pos.x));
        }
    }
}

void CUIMapWnd::OnScrollV(CUIWindow*, void*)
{
    if (m_scroll_mode && GlobalMap() && m_UIMainScrollV)
    {
        MoveScrollV(-1.0f * float(m_UIMainScrollV->GetScrollPos()));
    }
}

void CUIMapWnd::OnScrollH(CUIWindow*, void*)
{
    if (m_scroll_mode && GlobalMap() && m_UIMainScrollH)
    {
        MoveScrollH(-1.0f * float(m_UIMainScrollH->GetScrollPos()));
    }
}

void CUIMapWnd::MoveScrollV(float dy)
{
    if (!GlobalMap())
        return;

    Fvector2 w_pos = GlobalMap()->GetWndPos();
    GlobalMap()->SetWndPos(Fvector2().set(w_pos.x, dy));
}

void CUIMapWnd::MoveScrollH(float dx)
{
    if (!GlobalMap())
        return;

    Fvector2 w_pos = GlobalMap()->GetWndPos();
    GlobalMap()->SetWndPos(Fvector2().set(dx, w_pos.y));
}

void CUIMapWnd::Update()
{
    // The hint of a spot that stopped asking for it (not updated any more: disabled, out of the map) - hidden, as
    // HideHintUnlessSpotHovered does; a pointer comparison only
    if (m_hint_spot && m_map_location_hint->GetOwner() == m_hint_spot && Device.dwFrame - m_hint_spot_frame > 1)
        HideCurHint();

    if (IsShown() && !UsingExternalDataSource() && g_pGameLevel != nullptr)
        CheckForActorLevelChange();

    UpdateActiveMapLayout();
    inherited::Update();

    if (UsingExternalDataSource() && m_externalDataSource)
    {
        if (IsShown())
            m_externalDataSource->RequestData(); // 50z3-startup-slow-disk-io.md: a deferred loading starts now
        const u32 revision = m_externalDataSource->GetDataRevision();
        if (revision != m_externalDataRevision)
        {
            RefreshExternalDataSource();
            if (m_pendingFocusActor)
            {
                m_view_actor = true;
                m_pendingFocusActor = false;
            }
        }
    }

    if (IsShown() && m_view_actor)
    {
        RefreshLevelMapRects();
        ViewActor();
        m_view_actor = false;
        m_force_viewport_reset = false;
        m_level_changed_since_last_show = false;
    }

    if (UsingExternalDataSource())
        UpdateExternalSpots();

    m_ActionPlanner->update();
    UpdateNav();
    UpdateLayerSwitcherState();
}

void CUIMapWnd::SetZoom(float value)
{
    if (!GlobalMap())
        return;

    m_currentZoom = value;
    clamp(m_currentZoom, GlobalMap()->GetMinZoom(), GlobalMap()->GetMaxZoom());
}

void CUIMapWnd::ViewGlobalMap()
{
    if (!GlobalMap() || GlobalMap()->Locked())
        return;
    SetTargetMap(GlobalMap());
}

void CUIMapWnd::ResetActionPlanner()
{
    m_ActionPlanner->m_storage.set_property(1, false);
    m_ActionPlanner->m_storage.set_property(2, false);
    m_ActionPlanner->m_storage.set_property(3, false);
}

void CUIMapWnd::ViewZoomIn()
{
    if (!GlobalMap() || GlobalMap()->Locked())
        return;
    UpdateZoom(true);
}

void CUIMapWnd::ViewZoomOut()
{
    if (!GlobalMap() || GlobalMap()->Locked())
        return;
    UpdateZoom(false);
}

void CUIMapWnd::ViewActor()
{
    if (!GlobalMap() || GlobalMap()->Locked())
        return;

    if (UsingExternalDataSource())
    {
        shared_str focusLevel;
        const bool hasFocusLevel = m_externalDataSource && m_externalDataSource->GetFocusLevel(focusLevel);
        if (hasFocusLevel)
            SetTargetMap(focusLevel, true);
        else
            ViewGlobalMap();
        return;
    }

    Fvector v = Level().CurrentEntity()->Position();
    m_prev_actor_pos.set(v.x, v.z);

    CUICustomMap* lm = NULL;
    EPdaMapLayer layer{};
    if (CUICustomMap* levelMap = FindLevelMap(Level().name(), &layer))
    {
        SetActiveLayer(layer, !m_force_viewport_reset);
        lm = levelMap;
    }
    else
    {
        lm = GlobalMap();
    }

    SetTargetMap(lm, m_prev_actor_pos, true);
}

void CUIMapWnd::ShowHintStr(CUIWindow* parent, LPCSTR text) // map name
{
    if (m_map_location_hint->GetOwner())
        return;

    m_map_location_hint->SetInfoStr(text);
    m_map_location_hint->SetOwner(parent);
    ShowHint();
}

// The hint of a map spot that stays hovered is built again at most this often, real time (a live timer in the text)
constexpr u32 kHintSpotRefreshMs = 1000;

void CUIMapWnd::ShowHintSpot(CMapSpot* spot)
{
    CUIWindow* owner = m_map_location_hint->GetOwner();
    if (owner && owner == spot && owner == m_hint_spot)
    {
        // The same spot asks again (CMapSpot::Update, every frame while hovered): the heartbeat of
        // HideHintUnlessSpotHovered, and the text once per kHintSpotRefreshMs - not on every request, a text that
        // changes (a timer) would change the size of the window every frame
        m_hint_spot_frame = Device.dwFrame;
        if (Device.dwTimeContinual - m_hint_spot_time < kHintSpotRefreshMs)
            return;
        m_hint_spot_time = Device.dwTimeContinual;
        m_map_location_hint->SetInfoMSpot(spot);
        if (spot->MapLocation()->Released())
        {
            HideCurHint();
            return;
        }
        ShowHint();
        return;
    }
    CMapSpot* prev_spot = owner ? smart_cast<CMapSpot*>(owner) : nullptr;
    if (owner && !(prev_spot && (prev_spot->get_location_level() < spot->get_location_level())))
        return;

    // SetInfoMSpot -> CMapLocation::GetHint may run the hint provider of the spot, which may remove this very
    // location (MapLocationRelcase has run already, the location is deleted in the next CMapManager::Update): do not
    // make its spot the owner of the hint
    m_map_location_hint->SetInfoMSpot(spot);
    if (spot->MapLocation()->Released())
    {
        HideCurHint();
        return;
    }
    m_map_location_hint->SetOwner(spot);
    m_hint_spot = spot;
    m_hint_spot_frame = Device.dwFrame;
    m_hint_spot_time = Device.dwTimeContinual;
    ShowHint();
}

void CUIMapWnd::ShowHintTask(CGameTask* task, CUIWindow* owner)
{
    if (task)
    {
        m_map_location_hint->SetInfoTask(task);
        m_map_location_hint->SetOwner(owner);
        ShowHint(true);
        return;
    }
    HideCurHint();
}

void CUIMapWnd::ShowHint(bool extra)
{
    Frect vis_rect;
    if (extra)
    {
        vis_rect.set(Frect().set(0.0f, 0.0f, UI_BASE_WIDTH, UI_BASE_HEIGHT));
    }
    else
    {
        vis_rect = ActiveMapRect();
    }

    bool is_visible = fit_in_rect(m_map_location_hint, vis_rect);
    if (!is_visible)
    {
        HideCurHint();
    }
}

void CUIMapWnd::HideHint(CUIWindow* parent)
{
    if (m_map_location_hint->GetOwner() == parent)
    {
        HideCurHint();
    }
}

void CUIMapWnd::HideCurHint()
{
    // The hint is created in Init: a window whose Init failed (no pda_map.xml - CoP layout, the map lives in
    // pda_tasks.xml) is deleted right away and its destructor comes here through ClearExternalSpots
    if (m_map_location_hint)
        m_map_location_hint->SetOwner(NULL);
    m_hint_spot = nullptr;
}

void CUIMapWnd::HideHintUnlessSpotHovered()
{
    // A pointer comparison only: the owner spot asked for its hint this or the previous frame (it is still hovered).
    // CUITaskWnd::Update hid the hint of a hovered spot on every update (several a frame), so the spot showed it again
    // right away and built its text every time (H2: the hint provider of the script, plans/lua_to_cpp/36)
    CUIWindow* owner = m_map_location_hint->GetOwner();
    if (owner && owner == m_hint_spot && Device.dwFrame - m_hint_spot_frame <= 1)
        return;
    HideCurHint();
}
void CUIMapWnd::Hint(const shared_str& text)
{
    /*
#ifdef DEBUG
    m_dbg_text_hint->SetTextST( *text );
#endif // DEBUG */
}

void CUIMapWnd::Reset()
{
    inherited::Reset();
    ResetActionPlanner();
}

#include "GametaskManager.h"
#include "Actor.h"
#include "map_spot.h"
#include "GameTask.h"

// CUILevelMap, MAP_SELECT_SPOT. The spots do not send it any more (P46 stage 2: their clicks go on the up, MapClickUp)
void CUIMapWnd::SpotSelected(CUIWindow* w)
{
    CMapSpot* sp = smart_cast<CMapSpot*>(w);
    if (!sp)
    {
        return;
    }

    ActivateSpotTask(sp->MapLocation());
}

void CUIMapWnd::ActivateSpotTask(CMapLocation* location)
{
    if (!location)
        return;
    CGameTask* t = Level().GameTaskManager().HasGameTask(location, true);
    if (t)
    {
        Level().GameTaskManager().SetActiveTask(t);
    }
}
