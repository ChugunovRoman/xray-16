#pragma once

#include "../spawn_smart_terrain_map_data_source.h"
#include "UIMapDataSource.h"
#include "xrScriptEngine/script_callback_ex.h"
#include "xrUICore/Windows/UIWindow.h"

class CUIMapWnd;

class CUIFactionEditorMapWnd final : public CUIWindow
{
    using inherited = CUIWindow;

public:
    CUIFactionEditorMapWnd();
    ~CUIFactionEditorMapWnd() override = default;

    bool Init(pcstr xml_name, pcstr path);
    void SetSpawnName(pcstr spawn_name);
    // plans/addons_api_support/10-location-packs.md, P6: the map is built on the files of the location pack chosen in
    // the editor (its all.spawn and simulation configs), whatever pack is active now; "" - the game data of the run
    void SetGamedataRoot(pcstr gamedata_root);
    void Reload();
    void ReloadPreserveView();
    bool SetPointVisual(u32 logical_id, pcstr owner_faction, pcstr icon_texture);
    void AddSpotClickCallback(const luabind::object& lua_function, const luabind::object& context);

    bool HasPendingClick() const { return m_hasPendingClick; }
    u32 GetLastClickedId() const { return m_lastClickedId; }
    u32 GetLastClickType() const { return static_cast<u32>(m_lastClickType); }
    u32 GetLastClickModifiers() const { return m_lastClickModifiers; }
    void ClearPendingClick() { m_hasPendingClick = false; }

    pcstr GetPointLevelName(u32 logical_id) const;
    pcstr GetPointSmartName(u32 logical_id) const;
    pcstr GetPointSectionName(u32 logical_id) const;
    pcstr GetPointHintText(u32 logical_id) const;
    pcstr GetPointDisplayName(u32 logical_id) const;
    pcstr GetPointSmartType(u32 logical_id) const;
    pcstr GetPointOwnerFaction(u32 logical_id) const;
    pcstr GetPointIconTexture(u32 logical_id) const;
    u32 GetLogicalIdBySmartName(pcstr smart_name) const;
    void EnumeratePoints(const luabind::functor<void>& callback) const;
    bool SetSmartType(u32 logical_id, pcstr type);
    bool SetPointHintText(u32 logical_id, pcstr hint_text);
    void BeginEvolutionRuntimePoints();
    void EndEvolutionRuntimePoints();
    bool SetEvolutionSquad(u32 id, u32 color, pcstr hint);
    bool SetEvolutionPlayer(u32 id, pcstr hint);
    void ClearEvolutionPlayer();
    u32 EvolutionRuntimePointCount() const;
    bool HasEvolutionRuntimePoint(u32 id) const;
    Fvector EvolutionRuntimePointPosition(u32 id) const;
    pcstr EvolutionRuntimePointLevel(u32 id) const;
    pcstr EvolutionRuntimePointIcon(u32 id) const;
    void ClearExternalSmarts() { m_spawnSource.ClearExternalSmarts(); }
    u32 AddExternalSmart(pcstr name, pcstr level, const Fvector& position, pcstr type, pcstr owner, pcstr title)
    {
        return m_spawnSource.AddExternalSmart(name, level, position, type, owner, title);
    }

    void Draw() override;
    void Update() override;
    pcstr GetDebugType() override { return "CUIFactionEditorMapWnd"; }

private:
    void ReloadInternal(bool focus_default_target);
    // The map window of the pack being edited is rebuilt on a change of the pack (its game_maps_single.ltx, its
    // levels and textures differ): as Init builds it, with the root of the gamedata of the pack
    void BuildMapWnd();
    pcstr GetPointString(u32 logical_id, shared_str SMapPointDesc::*field) const;
    void FocusDefaultTarget();

private:
    CUIMapWnd* m_mapWnd;
    CSpawnSmartTerrainMapDataSource m_spawnSource;
    shared_str m_gamedataRoot; // "" - the game data of the run
    string_path m_xmlName{};   // the XML the map window is built from (BuildMapWnd on a change of the pack)
    string_path m_xmlPath{};   // zeroed: SetGamedataRoot comes before Init (InitBasesTab) and reads them
    u32 m_lastClickedId;
    EUiMapClick m_lastClickType;
    u32 m_lastClickModifiers;
    bool m_hasPendingClick;
    CScriptCallbackEx<void> m_onSpotClickLua;
    mutable shared_str m_cachedPointString;

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CUIWindow);
};
