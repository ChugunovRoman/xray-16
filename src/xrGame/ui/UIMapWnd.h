#pragma once

#include <array>

#include "UIMapDataSource.h"
#include "xrUICore/Windows/UIWindow.h"
#include "xrUICore/Callbacks/UIWndCallback.h"

class CUIMapFilters;
class CUICustomMap;
class CUIGlobalMap;
class CInifile;
class CUIFrameWindow;
class CUIScrollBar;
class CUIFrameLineWnd;
class CMapActionPlanner;
class CUITabControl;
class CUIStatic;
class CUI3tButton;
class CUILevelMap;
class CUIMapLocationHint;
class CMapLocation;
class CMapSpot;
class CGameTask;
class CUIXml;
class UIHint;
class CUIPropertiesBox;

enum class EPdaMapLayer : u8
{
    Surface = 0,
    Underground,
    Count
};

constexpr size_t PDA_MAP_LAYER_COUNT = static_cast<size_t>(EPdaMapLayer::Count);

using GAME_MAPS = xr_map<shared_str, CUICustomMap*>;

class CUIMapWnd final : public CUIWindow, public CUIWndCallback
{
    typedef CUIWindow inherited;

private:
    struct SExternalMapSpot
    {
        SMapPointDesc desc;
        EPdaMapLayer layer = EPdaMapLayer::Surface;
        CUILevelMap* level_map = nullptr;
        CUIStatic* icon = nullptr;
        CUIStatic* leader_icon = nullptr;
        bool visible = false;
    };

    bool m_view_actor;
    Fvector2 m_prev_actor_pos;
    shared_str m_last_actor_level_name;
    bool m_force_viewport_reset;
    bool m_level_changed_since_last_show;

private:
    xr_string m_themeContext{"pda"};
    void BindTheme(CUIWindow* node, pcstr element) const;
    float m_map_move_step;

    float m_currentZoom;
    std::array<CUIGlobalMap*, PDA_MAP_LAYER_COUNT> m_GlobalMaps{};
    CUIGlobalMap* m_GlobalMap;
    std::array<GAME_MAPS, PDA_MAP_LAYER_COUNT> m_GameMaps;
    EPdaMapLayer m_activeLayer;

    // The map of a location pack the faction editor works on (10-location-packs.md, P6): its game_maps_single.ltx -
    // its gamedata is not mounted. Empty root / pGameIni - the map of the content of the run
    shared_str m_maps_gamedata_root;
    const CInifile* m_maps_ltx{};
    CInifile* m_pack_maps_ltx{}; // the game_maps_single.ltx of that pack, loaded at Init

    // What the layer switcher shows now (UpdateLayerSwitcherState): the counts are logged once, when they change
    bool m_layer_switcher_known{};
    u32 m_layer_switcher_surface{};
    u32 m_layer_switcher_underground{};

    CUIFrameWindow* m_UIMainFrame;
    bool m_scroll_mode;
    CUIScrollBar* m_UIMainScrollV;
    CUIScrollBar* m_UIMainScrollH;
    CUIWindow* m_UILevelFrame;
    CMapActionPlanner* m_ActionPlanner;
    CUIFrameLineWnd* m_UIMainMapHeader;
    CUIMapLocationHint* m_map_location_hint;
    // The map spot that owns the hint (ShowHintSpot) and the frame it last asked for it (CMapSpot::Update sends
    // MAP_SHOW_HINT every frame while hovered): HideHintUnlessSpotHovered keeps the hint of a hovered spot. Compared
    // as a pointer only, never dereferenced; dropped by HideCurHint
    CUIWindow* m_hint_spot{};
    u32 m_hint_spot_frame{};
    // Device.dwTimeContinual of the last build of the hint text of m_hint_spot (SetInfoMSpot)
    u32 m_hint_spot_time{};
    CMapLocation* m_cur_location;
    u16 m_menu_spot_id{};
    shared_str m_menu_spot_type;
    const CUIMapFilters* m_spotFilters{};
    IMapDataSource* m_externalDataSource;
    u32 m_externalDataRevision;
    xr_vector<SExternalMapSpot> m_externalSpots;
    struct SRuntimeMapSpot { SExternalMapSpot spot; u32 epoch{}; bool player{}; };
    xr_map<u32, SRuntimeMapSpot> m_evolutionRuntimeSpots;
    u32 m_runtimeSpotEpoch{1};
    void ClearRuntimeSpots();
    void UpdateRuntimeSpots();
    u32 m_lastExternalClickedId;
    EUiMapClick m_lastExternalClick;
    u32 m_lastExternalClickModifiers;
    bool m_hasPendingExternalClick;
    bool m_pendingFocusActor{false};

#ifdef DEBUG
//	CUIStatic*					m_dbg_text_hint;
//	CUIStatic*					m_dbg_info;
#endif // DEBUG

    enum EBtnPos
    {
        btn_legend = 0,
        btn_up = 1,
        btn_zoom_more = 2,
        btn_left = 3,
        btn_actor = 4,
        btn_right = 5,
        btn_zoom_less = 6,
        btn_down = 7,
        btn_zoom_reset = 8,
        max_btn_nav = 9
    };
    CUI3tButton* m_btn_nav[max_btn_nav]{};
    CUIStatic* m_btn_nav_parent;
    CUI3tButton* m_btn_layer_surface;
    CUI3tButton* m_btn_layer_underground;
    u32 m_nav_timing;

    void UpdateNav();
    void UpdateLayerSwitcherState();

    void OnBtnLegend_Push(CUIWindow*, void*);
    void OnBtnUp_Push(CUIWindow*, void*);
    void OnBtnZoomMore_Push(CUIWindow*, void*);

    void OnBtnLeft_Push(CUIWindow*, void*);
    void OnBtnActor_Push(CUIWindow*, void*);
    void OnBtnRight_Push(CUIWindow*, void*);

    void OnBtnZoomLess_Push(CUIWindow*, void*);
    void OnBtnDown_Push(CUIWindow*, void*);
    void OnBtnZoomReset_Push(CUIWindow*, void*);
    void OnBtnLayerSurface_Push(CUIWindow*, void*);
    void OnBtnLayerUnderground_Push(CUIWindow*, void*);

private:
    void OnScrollV(CUIWindow*, void*);
    void OnScrollH(CUIWindow*, void*);

    void init_xml_layer_switcher(CUIXml& xml, pcstr start_from, bool critical);
    GAME_MAPS& GetGameMaps(EPdaMapLayer layer) { return m_GameMaps[static_cast<size_t>(layer)]; }
    const GAME_MAPS& GetGameMaps(EPdaMapLayer layer) const { return m_GameMaps[static_cast<size_t>(layer)]; }
    CUIGlobalMap* GetGlobalMap(EPdaMapLayer layer) const { return m_GlobalMaps[static_cast<size_t>(layer)]; }
    EPdaMapLayer ResolveLayerForGlobalMap(const CUIGlobalMap* global_map) const;
    CUICustomMap* FindLevelMap(const shared_str& map_name, EPdaMapLayer* layer = nullptr) const;
    // The layer of a level from the maps config of the pack, and from the content of the run where the pack names none
    EPdaMapLayer ResolveLevelMapLayer(pcstr map_name) const;
    bool SetActiveLayer(EPdaMapLayer layer, bool preserveViewport = true);
    void SyncActiveLayerVisibility(bool status);
    void UpdateActiveMapLayout();
    void RefreshLevelMapRects();
    bool CheckForActorLevelChange();
    void ResetMapStateForLevelChange();
    void ClearExternalSpots();
    void RefreshExternalDataSource();
    void RebuildExternalSpots();
    void UpdateExternalSpots();
    bool HandleExternalSpotMouse(float x, float y, EUIMessages mouse_action);
    pcstr ResolveExternalSpotTexture(const SMapPointDesc& point) const;
    bool GetExternalPointDescInternal(u32 logical_id, SMapPointDesc& out) const;
    void SyncLeaderOverlay(SExternalMapSpot& spot);
    void RefreshExternalSpotFlagsFromDataSource(u32 logical_id, SExternalMapSpot& spot);
    void DestroyLeaderIcon(SExternalMapSpot& spot);
    void AttachLeaderIcon(SExternalMapSpot& spot);
    bool ExternalSpotHitTest(const SExternalMapSpot& spot, const Fvector2& cursorPos) const;

    void ResetActionPlanner();

public:
    void ViewGlobalMap();
    void ViewActor();
    void ViewZoomIn();
    void ViewZoomOut();

    void MoveScrollV(float dy);
    void MoveScrollH(float dx);

    // The menu of a spot window (CUILevelMap, MAP_SELECT_SPOT2); w nullptr - only clears the box
    void ActivatePropertiesBox(CUIWindow* w);
    // P46 stage 2: a spot under the cursor got a down of a button (CMapSpot::OnMouseDown, any button, a left double
    // click too; button: 0 left, 1 right, 2 middle). The topmost spot of the down is kept: the click of this press goes
    // to Lua on the up of the button with this spot (then the task of the spot / the menu of the spot)
    void SpotPressed(CMapLocation* location, int button);
    // Right click on an empty place of a level map: calls pda.map_empty_menu(level_name, x, z). true - a level map
    // under the cursor got the click
    bool ActivateEmptyMapMenu();
    // The level map under the cursor and the real point (x, z of the level) there; false - no level map / outside it
    bool CursorToLevelPoint(shared_str& level_name, Fvector2& real);
    // P46 stage 2 (plans/addon_api_ideas/pda_map_input_plan.md): a click of the map to Lua -
    // pda.map_click(button, spot_id, spot_type, level_name, x, z, modifiers) -> true when Lua took it (the engine then
    // does nothing more). button: "left" / "right" / "middle"; spot_id -1 and spot_type "" - an empty place; x, z - the
    // point of the level under the cursor (level_name "" - none: the global map)
    bool MapClickToScript(pcstr button, CMapLocation* location);
    // The spot type a location was added with ("" - not in the map manager any more)
    static shared_str SpotTypeOf(CMapLocation* location);

private:
    // P46 stage 2: a press of the left / right / middle button over the map - where it went down and the spot under the
    // cursor then (location nullptr - an empty place). A click is an up near the down, not a drag of the map. The
    // location is only compared (CMapManager::FindLocationInfo, with its id and spot type) before use on the up: it may
    // be removed and deleted meanwhile
    struct SMapPress
    {
        Fvector2 pos{};
        CMapLocation* location{};
        shared_str spot_type;
        u16 spot_id{};
        bool down{};
    };
    SMapPress m_press[3];
    // The up of a button that went down over the map (press): the click to Lua, then the engine way of the click
    void MapClickUp(int button, const SMapPress& press, const Fvector2& cursor);
    // Fills the properties box for one location; false if it produces no menu items
    bool FillPropertiesBox(CMapLocation* location);
    // The menu of a spot: pda.property_box_add_properties fills the box (no Lua click call)
    void ShowSpotMenu(CMapLocation* location);
    // A left click on a spot: the task of the spot becomes the active one
    void ActivateSpotTask(CMapLocation* location);

public:
    CUICustomMap* m_tgtMap;
    Fvector2 m_tgtCenter;
    UIHint* hint_wnd;

protected:
    CUIPropertiesBox* m_UIPropertiesBox;

protected:
    void init_xml_nav(CUIXml& xml, pcstr start_from, bool critical);
    void ShowHint(bool extra = false);
    void Activated();

public:
    CUIMapWnd(UIHint* hint);
    void SetThemeContext(pcstr context) { m_themeContext = context; }
    virtual ~CUIMapWnd();

    virtual bool Init(cpcstr xml_name, cpcstr start_from, bool critical = true);
    // The maps of the pack the faction editor works on are built at Init: set the root of its gamedata before Init
    void SetMapsGamedataRoot(pcstr gamedata_root);
    virtual void Show(bool status);
    virtual void Draw();
    virtual void Reset();
    virtual void Update();
    void DrawHint();

    /** The block of the map buttons (btn_nav_parent of pda_map.xml: the layer switcher and btn_nav_*), nullptr when
        the XML has none (the SOC tool bar). Its position is the XML one unless a script moves it (CUIPdaWnd
        GetMapNavWnd): the shell of the special modes puts it inside the map. */
    CUIStatic* GetNavParent() const { return m_btn_nav_parent; }

    void MoveMap(Fvector2 const& pos_delta);
    float GetZoom() { return m_currentZoom; }
    void SetZoom(float value);
    bool UpdateZoom(bool b_zoom_in);

    void ShowHintStr(CUIWindow* parent, LPCSTR text);
    void ShowHintSpot(CMapSpot* spot);
    void ShowHintTask(CGameTask* task, CUIWindow* owner);

    void SpotSelected(CUIWindow* spot);

    void HideHint(CUIWindow* parent);
    void HideCurHint();
    /** HideCurHint, unless the hint belongs to a map spot that asked for it this or the previous frame (the cursor is
        still over it): for windows that hide the hint of their own items every frame (CUITaskWnd::Update) */
    void HideHintUnlessSpotHovered();
    void Hint(const shared_str& text);
    virtual bool OnMouseAction(float x, float y, EUIMessages mouse_action);
    virtual bool OnKeyboardAction(int dik, EUIMessages keyboard_action);
    bool OnControllerAction(int axis, const ControllerAxisState& state, EUIMessages controller_action) override;

    virtual void SendMessage(CUIWindow* pWnd, s16 msg, void* pData = NULL);

    void SetTargetMap(CUICustomMap* m, bool bZoomIn = false);
    void SetTargetMap(CUICustomMap* m, const Fvector2& pos, bool bZoomIn = false);
    void SetTargetMap(const shared_str& name, const Fvector2& pos, bool bZoomIn = false);
    void SetTargetMap(const shared_str& name, bool bZoomIn = false);

    void MapLocationRelcase(CMapLocation* ml);
    /** A window is being destroyed (the hook of ~CUIWindow): the hint forgets it as its owner */
    void OnWindowDestroyed(CUIWindow* window);

    Frect ActiveMapRect()
    {
        Frect r;
        m_UILevelFrame->GetAbsoluteRect(r);
        return r;
    };
    void AddMapToRender(CUICustomMap*);
    void RemoveMapToRender(CUICustomMap*);
    CUIGlobalMap* GlobalMap() { return m_GlobalMap; }
    const GAME_MAPS& GameMaps() { return GetGameMaps(m_activeLayer); }
    const GAME_MAPS& GetMapsForLayer(EPdaMapLayer layer) const { return GetGameMaps(layer); }
    CUIGlobalMap* GetGlobalMapForLayer(EPdaMapLayer layer) const { return GetGlobalMap(layer); }
    CUICustomMap* GetLevelMap(const shared_str& map_name, EPdaMapLayer* layer = nullptr) const { return FindLevelMap(map_name, layer); }
    EPdaMapLayer ActiveLayer() const { return m_activeLayer; }
    bool ActivateLayer(EPdaMapLayer layer, bool preserveViewport = true) { return SetActiveLayer(layer, preserveViewport); }
    void SetExternalDataSource(IMapDataSource* source);
    void ClearExternalDataSource();
    void SetSpotFilters(const CUIMapFilters* filters) { m_spotFilters = filters; }
    const CUIMapFilters* SpotFilters() const { return m_spotFilters; }
    bool UsingExternalDataSource() const { return m_externalDataSource != nullptr; }
    bool ConsumeExternalMapClick(u32& logical_id, EUiMapClick& click_type, u32& modifiers);
    bool GetExternalPointDesc(u32 logical_id, SMapPointDesc& out) const { return GetExternalPointDescInternal(logical_id, out); }
    bool SetExternalPointVisual(u32 logical_id, pcstr owner_faction, pcstr icon_texture);
    // Independent read-only runtime overlay; no shared map-location pointers or global spot changes.
    void BeginRuntimePoints();
    void EndRuntimePoints();
    bool SetRuntimePoint(u32 id, pcstr level_name, const Fvector& position, pcstr texture, u32 color, pcstr hint, bool player);
    void RemoveRuntimePoint(u32 id);
    u32 RuntimePointCount() const { return static_cast<u32>(m_evolutionRuntimeSpots.size()); }
    bool HasRuntimePoint(u32 id) const { return m_evolutionRuntimeSpots.find(id) != m_evolutionRuntimeSpots.end(); }
    Fvector RuntimePointPosition(u32 id) const;
    pcstr RuntimePointLevel(u32 id) const;
    pcstr RuntimePointIcon(u32 id) const;
    bool UpdateExternalSpotHint(u32 logical_id, pcstr hint_text);
    void SetPendingFocusActor(bool value) { m_pendingFocusActor = value; }
    void ClearPendingFocusActor() { m_pendingFocusActor = false; m_view_actor = false; }
    void UpdateScroll();
    shared_str cName() const { return "ui_map_wnd"; }

    pcstr GetDebugType() override { return "CUIMapWnd"; }
};
