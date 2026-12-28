
#pragma once
#include "Common/object_interfaces.h"
#include "alife_space.h"
#include "xrAICore/Navigation/game_graph_space.h"

class CMapSpot;
class CMiniMapSpot;
class CMapSpotPointer;
class CComplexMapSpot;
class CUICustomMap;
class CInventoryOwner;

class CMapLocation : public IPureDestroyableObject
{
public:
    enum ELocationFlags
    {
        eSerailizable = (1 << 0),
        eHideInOffline = (1 << 1),
        eTTL = (1 << 2),
        ePosToActor = (1 << 3),
        ePointerEnabled = (1 << 4),
        eSpotEnabled = (1 << 5),
        eCollidable = (1 << 6),
        eHintEnabled = (1 << 7),
        eUserDefined = (1 << 8),
    };

protected:
    flags32 m_flags{};
    shared_str m_hint;
    // The script function ("module.function") that builds the hint text when it is shown (SetHintProvider); empty -
    // the text of SetHint
    shared_str m_hint_provider;
    // CMapManager::Destroy queued the location (deleted in the next CMapManager::Update): see Released()
    bool m_released{};
    // PullHint runs the hint provider: a nested GetHint (the provider asks CMapLocation:GetHint) does not call it again
    bool m_pulling_hint{};
    // The provider was called (GetHint) and when, Device.dwTimeContinual: it is called again only after
    // kHintPullPeriodMs of real time (the PDA asks GetHint on every show of the hint), the text between the calls is
    // the last one built. SetHintProvider drops it: the first GetHint after it calls the provider at once
    bool m_hint_pulled{};
    u32 m_hint_pull_time{};
    CMapSpot* m_level_spot{};
    CMapSpotPointer* m_level_spot_pointer{};
    CMiniMapSpot* m_minimap_spot{};
    CMapSpotPointer* m_minimap_spot_pointer{};
    CComplexMapSpot* m_complex_spot{};
    CMapSpotPointer* m_complex_spot_pointer{};

    shared_str m_spot_border_names[6];
    CMapSpot* m_level_map_spot_border{};
    CMapSpot* m_mini_map_spot_border{};
    CMapSpot* m_complex_spot_border{};

    CMapSpot* m_level_map_spot_border_na{};
    CMapSpot* m_mini_map_spot_border_na{};
    CMapSpot* m_complex_spot_border_na{};

    u16 m_objectID;
    CSE_ALifeDynamicObject* m_owner_se_object{};
    int m_ttl;
    u32 m_actual_time{};
    Fvector m_position_global; // last global position, actual time only current frame
    Fvector2 m_position_on_map; // last position on parent map, actual time only current frame
    struct SCachedValues
    {
        u32 m_updatedFrame{ u32(-1) };
        GameGraph::_GRAPH_ID m_graphID{ GameGraph::_GRAPH_ID(-1) };
        Fvector2 m_Position{ 10000, 10000 };
        Fvector2 m_Direction;
        shared_str m_LevelName;
        bool m_Actuality;
    };
    SCachedValues m_cached;

    // Smoothed position for map spot display (offline ALife objects only; online squads use the commander's
    // client object position without smoothing)
    Fvector2 m_display_position{10000, 10000};
    bool m_display_position_valid{false};
    // Frame and time of the last CalcPosition: positions are computed on demand (RefreshPosition), and the smoothing
    // steps by the time elapsed since the previous call, not by one frame
    u32 m_position_frame{u32(-1)};
    u32 m_position_time{};

protected:
    void UpdateSpot(CUICustomMap* map, CMapSpot* sp);
    void UpdateSpotPointer(CUICustomMap* map, CMapSpotPointer* sp);
    void CalcLevelName();
    // GetHint with a hint provider: the text of the script into m_hint
    void PullHint();
    CMapSpotPointer* GetSpotPointer(CMapSpot* sp);
    CMapSpot* GetSpotBorder(CMapSpot* sp);

public:
    CMapLocation(pcstr type, u16 object_id);

    CMapLocation(const CMapLocation&) = delete;

    void destroy() override;

    void LoadSpot(pcstr type, bool reload = false);
    /** After map_spots.xml reload (OnUIReset); nullptr => use registry spot_type. */
    virtual pcstr SpotTypeForXmlReload() const { return nullptr; }

    IC bool HintEnabled() const { return !!m_flags.test(eHintEnabled); }
    /** The hint text; with a hint provider (SetHintProvider) it is built by the script right now. The provider may
        remove this location (level.map_remove_object_spot / map_set_object_spot): its memory stays valid till the
        next CMapManager::Update (CMapManager::Destroy only queues it), but a caller that keeps the location or its
        spot after GetHint (the hint owner, the properties box) must check Released() first. */
    pcstr GetHint() const;
    void SetHint(const shared_str& hint);
    /** H2 (plans/lua_to_cpp/36-gw-eoc-e8-spots.md): the hint text is built lazily, only when the hint is shown
        (GetHint: the hint of the PDA map, the properties of a spot): function(object_id) -> string, called by its name
        ("module.function"), at most once per kHintPullPeriodMs of real time per location (the text in between is the
        last one built); the string becomes the hint text as is (plain text: "disable_hint" of SetHint has no
        special meaning here), so the hint of the save is the last text built. A failed call or a non-string answer
        keeps the last text. Empty or nullptr - no provider. Not saved: the owner of the spot sets it again with the
        spot (level.map_set_spot_hint_provider). */
    void SetHintProvider(pcstr function);
    const shared_str& HintProvider() const { return m_hint_provider; }
    bool HasHintProvider() const { return m_hint_provider.size() != 0; }
    /** The location is removed from the map manager and queued for deletion (CMapManager::Destroy): it is deleted in
        the next CMapManager::Update, so nothing may keep a pointer to it or to its spots past this frame. */
    bool Released() const { return m_released; }
    void MarkReleased() { m_released = true; }
    void SetSize(const float width, const float height);
    void SetTexture(LPCSTR path);
    void SetTextureRect(Frect rect);
    void SetTextureOffset(float x, float y);
    void SetTextureOffsetX(float x);
    void SetTextureOffsetY(float y);
    void SetColor(u32 color);
    CComplexMapSpot* complex_spot() const { return m_complex_spot; }
    const CMapSpot* LevelMapSpot() const { return m_level_spot; }
    CMiniMapSpot* MiniMapSpot() { return m_minimap_spot; }
    Fvector2 SpotSize();
    void InitUserSpot(const shared_str& level_name, const Fvector& pos);
    void HighlightSpot(bool state, const Fcolor& color);
    IC bool IsUserDefined() const { return !!m_flags.test(eUserDefined); }
    IC void SetUserDefinedFlag(BOOL state) { m_flags.set(eUserDefined, state); }
    IC bool PointerEnabled() const { return SpotEnabled() && !!m_flags.test(ePointerEnabled); }
    IC void EnablePointer() { m_flags.set(ePointerEnabled, TRUE); };
    IC void DisablePointer() { m_flags.set(ePointerEnabled, FALSE); };
    IC bool Collidable() const { return !!m_flags.test(eCollidable); }
    IC bool SpotEnabled() const { return !!m_flags.test(eSpotEnabled); }
    void EnableSpot() { m_flags.set(eSpotEnabled, TRUE); };
    void DisableSpot() { m_flags.set(eSpotEnabled, FALSE); };
    virtual void UpdateMiniMap(CUICustomMap* map);
    virtual void UpdateLevelMap(CUICustomMap* map);

    void CalcPosition();
    /** CalcPosition if it was not done this frame: CMapManager::Update keeps only locations of the current level fresh. */
    void RefreshPosition();
    const Fvector2& CalcDirection();
    IC const shared_str& GetLevelName() { return m_cached.m_LevelName; }
    const Fvector2& GetPosition() const { return m_cached.m_Position; }
    /** Smoothed position for drawing map spots; equals GetPosition() for online objects. */
    const Fvector2& GetDisplayPosition() const;

    u16 ObjectID() { return m_objectID; }
    /** Returns actual. current_level = Level().name(): the position is computed only for locations on it. */
    virtual bool Update(const shared_str& current_level);
    void UpdateTTL();
    /** map_update_lod (CMapManager::Update): may the Update of this frame be skipped - not hot (see map_manager.cpp). */
    bool UpdateLodSkippable(u32 interval, const Fvector& camera, const shared_str& current_level) const;
    /** The minimap cull (CUIMiniMap::UpdateSpots): the minimap spot is surely out of the map, nothing else to do. */
    bool MiniMapFarAway(const shared_str& map_name, const Fvector2& center, float dist_sqr) const;
    Fvector GetLastPosition() const { return m_position_global; }
    bool Serializable() const { return !!m_flags.test(eSerailizable); }
    void SetSerializable(bool b) { m_flags.set(eSerailizable, b); }

    virtual void save(IWriter& stream);
    virtual void load(IReader& stream);

    shared_str m_owner_task_id;

#ifdef DEBUG
    virtual void Dump(){};
#endif

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION();
};

class CRelationMapLocation : public CMapLocation
{
    typedef CMapLocation inherited;
    shared_str m_curr_spot_name;
    u16 m_pInvOwnerActorID;
    ALife::ERelationType m_last_relation;
    bool m_b_visible;
    bool m_b_minimap_visible;
    bool m_b_levelmap_visible;

protected:
    bool IsVisible() const { return m_b_visible; };
public:
    CRelationMapLocation(const shared_str& type, u16 object_id, u16 pInvOwnerActorID);

    pcstr SpotTypeForXmlReload() const override { return m_curr_spot_name.c_str(); }

    virtual bool Update(const shared_str& current_level);
    /** Another actual location of the same object: its spots hide the relation spots (CMapManager::Update). */
    void HideSpotsCoveredBy(CMapLocation* other);

    virtual void UpdateMiniMap(CUICustomMap* map);
    virtual void UpdateLevelMap(CUICustomMap* map);

#ifdef DEBUG
    virtual void Dump();
#endif
};
