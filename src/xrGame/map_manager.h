#pragma once
#include "Common/object_interfaces.h"
#include "map_location_defs.h"
#include "xrCore/Threading/Lock.hpp"

class CMapLocationWrapper;
class CInventoryOwner;
class CMapLocation;
class CRelationMapLocation;

class CMapManager : public CUIResetNotifier
{
    CMapLocationWrapper* m_locations_wrapper;
    vLocations* m_locations;
    // Released locations with the frame they were released at (Device.dwFrame): deleted by an Update of a later frame
    // only. A location the Game thread releases while Update runs on main (K4) stays alive for the rest of the frame,
    // so its caller up the stack (map_add_object_spot setting the hint) never touches freed memory
    xr_vector<std::pair<CMapLocation*, u32>> m_deffered_destroy_queue;
    // A location added (map_spot_on_added) or removed (map_spot_on_removed) since the last dispatch
    struct SSpotEvent
    {
        u16 id;
        shared_str spot_type;
        bool added;
    };
    // P38 / gwd_compass (spec.md A7): the locations added / removed since the last dispatch, in the order they happened
    // (one queue: a spot removed and added again in one frame comes as removed, then added), sent by DispatchRemovedSpots
    // (CLevel::OnFrame, the game logic frame). An added one is sent then, not right away: the caller has set the hint /
    // the flags by then, and a handler that removes the spot cannot pull it from under the caller. Not from Update: with
    // K4 Update runs on main inside the phase B window of the bones prepass, in parallel with phase 0 of the game logic
    // thread (Lua hit callbacks, the Lua GC step) - a Lua call there raced the Lua state and crashed LuaJIT. Locations
    // may be added / removed on both threads (Update on main, Lua on the logic thread), so the queue is guarded
    xr_vector<SSpotEvent> m_spot_events;
    Lock m_spot_events_lock;
    void QueueSpotEvent(u16 id, const shared_str& spot_type, bool added);
    // Visible relation locations of the running Update by object id: their spots are hidden by the other locations
    // of the same object, matched in one pass over all locations (ResolveRelationSpotChecks)
    xr_vector<std::pair<u16, CRelationMapLocation*>> m_relation_spot_checks;
    // Tech debt K4 (plans/addons_gwd_wave/spec.md 0.5): Update runs on main in the phase B window of the bones prepass,
    // beside phase 0 of the Game thread (sound events -> Lua hear callbacks, the Lua GC step), which may add / remove
    // locations. The list and the destroy queue are guarded by this (recursive) lock: Update holds it, the mutators and
    // the lookups take it. A caller that has to wait for another thread logs it once per site (see map_manager.cpp)
    Lock m_locations_lock;

    void ResolveRelationSpotChecks();

public:
    CMapManager();
    ~CMapManager();
    void Update();
    // Sends map_spot_on_added and map_spot_on_removed for the locations added / removed since the last call, in the
    // order they happened. Game logic frame only (Lua runs here)
    void DispatchRemovedSpots();
    // The actor callback (eMapLocationAdded) right away, the bus event map_spot_on_added queued for the next dispatch
    void NotifyLocationAdded(const shared_str& spot_type, u16 id);
    // The lock of the list (m_locations_lock) for a caller that changes a location it looked up (level.map_change_*):
    // the location must not be updated by Update on main meanwhile
    Lock& LocationsLock() { return m_locations_lock; }
    /*ICF */ vLocations& Locations(); //{return *m_locations;}
    CMapLocation* AddMapLocation(const shared_str& spot_type, u16 id);
    CMapLocation* SetMapLocation(const shared_str& spot_type, u16 id);
    CMapLocation* AddRelationLocation(CInventoryOwner* pInvOwner);
    void RemoveMapLocation(const shared_str& spot_type, u16 id);
    bool HasMapLocation(const shared_str& spot_type, u16 id);
    void RemoveMapLocationByObjectID(u16 id); // call on destroy object
    // CALifeStorageManager::load (09-content-addons-vfs.md section 8, C8): the locations of the saved objects that were
    // not loaded (`ids`, any order) go right after the registries are read, as RemoveMapLocationByObjectID removes them.
    // Without it they would stay till the first Update (no owner: not actual), and a new object given such an id meanwhile
    // would find a location of the old one. Returns how many were removed
    u32 RemoveMapLocationsOfObjects(const xr_vector<u16>& ids);
    void RemoveMapLocation(CMapLocation* ml);
    CMapLocation* GetMapLocation(const shared_str& spot_type, u16 id);
    void GetMapLocations(const shared_str& spot_type, u16 id, xr_vector<CMapLocation*>& res);
    void DisableAllPointers();
    bool GetMapLocationsForObject(u16 id, xr_vector<CMapLocation*>& res);
    // gwd_compass (spec.md A7): a copy of the actual locations - (object id, spot type, location) - of one spot type or
    // of all of them (spot_type empty). The locations stay owned by the manager: use them within the call only
    void CollectLocations(const shared_str& spot_type, xr_vector<SLocationKey>& res);
    // P46 stage 2: the object id and the spot type of a location that is still actual in the list (the same set as
    // CollectLocations), no copy of the list; false - the location is gone (removed / released / not actual). Only the
    // pointer is compared: a location that may be deleted already is never dereferenced
    bool FindLocationInfo(const CMapLocation* location, u16& id, shared_str& spot_type);
    void OnObjectDestroyNotify(u16 id);
    /** Called by CRelationMapLocation::Update of a visible relation location (only inside Update). */
    void QueueRelationSpotCheck(CRelationMapLocation* location);
    void ResetStorage() { m_locations = nullptr; }
#ifdef DEBUG
    void Dump();
#endif
    // spot_type: the type the location was added with (SLocationKey), for map_spot_on_removed
    void Destroy(CMapLocation*, const shared_str& spot_type);

    void OnUIReset() override;

    inline static CUIXml m_uiSpotXml;

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION();
};
