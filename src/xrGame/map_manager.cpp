#include "pch_script.h"
#include "map_manager.h"
#include "alife_registry_wrappers.h"
#include "InventoryOwner.h"
#include "Level.h"
#include "Actor.h"
#include "relation_registry.h"
#include "GameObject.h"
#include "map_location.h"
#include "GametaskManager.h"
#include "xrServer.h"
#include "game_object_space.h"
#include "xrScriptEngine/script_callback_ex.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "addon_object_events.h"
#include "xrCore/Threading/ScopeLock.hpp"

struct FindLocationBySpotID
{
    shared_str spot_id;
    u16 object_id;
    FindLocationBySpotID(const shared_str& s, u16 id) : spot_id(s), object_id(id) {}
    bool operator()(const SLocationKey& key) { return (spot_id == key.spot_type) && (object_id == key.object_id); }
};
struct FindLocationByID
{
    u16 object_id;
    FindLocationByID(u16 id) : object_id(id) {}
    bool operator()(const SLocationKey& key) { return (object_id == key.object_id); }
};

struct FindLocation
{
    CMapLocation* ml;
    FindLocation(CMapLocation* m) : ml(m) {}
    bool operator()(const SLocationKey& key) { return (ml == key.location); }
};

void SLocationKey::save(IWriter& stream)
{
    stream.w(&object_id, sizeof(object_id));

    stream.w_stringZ(spot_type);
    stream.w_u8(0);
    location->save(stream);
}

void SLocationKey::load(IReader& stream)
{
    stream.r(&object_id, sizeof(object_id));

    stream.r_stringZ(spot_type);
    stream.r_u8();

    location = xr_new<CMapLocation>(spot_type.c_str(), object_id);

    location->load(stream);
}

void SLocationKey::destroy() { delete_data(location); }
void CMapLocationRegistry::save(IWriter& stream)
{
    stream.w_u32((u32)objects().size());
    iterator I = m_objects.begin();
    iterator E = m_objects.end();
    for (; I != E; ++I)
    {
        u32 size = 0;
        vLocations::iterator i = (*I).second.begin();
        vLocations::iterator e = (*I).second.end();
        for (; i != e; ++i)
        {
            VERIFY((*i).location);
            if ((*i).location->Serializable())
                ++size;
        }
        stream.w(&(*I).first, sizeof((*I).first));
        stream.w_u32(size);
        i = (*I).second.begin();
        for (; i != e; ++i)
            if ((*i).location->Serializable())
                (*i).save(stream);
    }
}

CMapManager::CMapManager()
{
    m_uiSpotXml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "map_spots.xml");
    m_locations_wrapper = xr_new<CMapLocationWrapper>();
    m_locations_wrapper->registry().init(1);
    m_locations = NULL;
}

CMapManager::~CMapManager()
{
    for (auto& [location, frame] : m_deffered_destroy_queue)
        xr_delete(location);
    m_deffered_destroy_queue.clear();
    delete_data(m_locations_wrapper);
    m_uiSpotXml.ClearInternal();
}

namespace
{
// Tech debt K4 (CMapManager::m_locations_lock): takes the lock of the list. A wait means another thread held it right
// then - Update in the bones prepass window against Lua of phase 0 of the Game thread, the race this lock closes; the
// first wait of a site goes to the log (the confirmation of the race in the field)
class LocationsGuard
{
    Lock& m_lock;

public:
    LocationsGuard(Lock& lock, pcstr site, std::atomic_bool& logged) : m_lock(lock)
    {
        if (m_lock.TryEnter())
            return;
        if (!logged.exchange(true, std::memory_order_relaxed))
            Msg("! [map] %s waited for the map locations held by another thread (K4 race, now guarded)", site);
        m_lock.Enter();
    }
    ~LocationsGuard() { m_lock.Leave(); }
    LocationsGuard(const LocationsGuard&) = delete;
    LocationsGuard& operator=(const LocationsGuard&) = delete;
};
} // namespace

void CMapManager::QueueSpotEvent(u16 id, const shared_str& spot_type, bool added)
{
    // Main (Update inside the bones prepass) and the game logic thread (Lua) may both get here
    ScopeLock lock(&m_spot_events_lock);
    m_spot_events.push_back(SSpotEvent{id, spot_type, added});
}

// After the lock of the list is left: the Lua of the actor callback may add and remove spots itself. The bus event goes
// with the next dispatch (m_spot_events); it is queued before the actor callback runs, so a removal made by the callback
// comes after this addition
void CMapManager::NotifyLocationAdded(const shared_str& spot_type, u16 id)
{
    if (gw::addons::objevents::WantsMapSpotAdded())
        QueueSpotEvent(id, spot_type, true);
    if (IsGameTypeSingle() && g_actor)
        Actor()->callback(GameObject::eMapLocationAdded)(spot_type.c_str(), id);
}

CMapLocation* CMapManager::AddMapLocation(const shared_str& spot_type, u16 id)
{
    CMapLocation* l = xr_new<CMapLocation>(spot_type.c_str(), id);
    {
        static std::atomic_bool s_logged{false};
        LocationsGuard guard(m_locations_lock, "AddMapLocation", s_logged);
        Locations().push_back(SLocationKey(spot_type, id));
        Locations().back().location = l;
    }
    NotifyLocationAdded(spot_type, id);
    return l;
}
CMapLocation* CMapManager::SetMapLocation(const shared_str& spot_type, u16 id)
{
    CMapLocation* l = xr_new<CMapLocation>(spot_type.c_str(), id);
    {
        static std::atomic_bool s_logged{false};
        LocationsGuard guard(m_locations_lock, "SetMapLocation", s_logged);
        RemoveMapLocationByObjectID(id);
        Locations().push_back(SLocationKey(spot_type, id));
        Locations().back().location = l;
    }
    NotifyLocationAdded(spot_type, id);
    return l;
}

CMapLocation* CMapManager::AddRelationLocation(CInventoryOwner* pInvOwner)
{
    if (!Level().CurrentViewEntity())
        return NULL;

    ALife::ERelationType relation = ALife::eRelationTypeFriend;
    CInventoryOwner* pActor = smart_cast<CInventoryOwner*>(Level().CurrentViewEntity());
    relation = RELATION_REGISTRY().GetRelationType(pInvOwner, pActor);
    shared_str sname = RELATION_REGISTRY().GetSpotName(relation);

    CEntityAlive* pEntAlive = smart_cast<CEntityAlive*>(pInvOwner);
    if (!pEntAlive->g_Alive())
        sname = "deadbody_location";

    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "AddRelationLocation", s_logged);
    if (CMapLocation* location = GetMapLocation(sname, pInvOwner->object_id()); location)
    {
#ifdef DEBUG
        const bool isCorrect = smart_cast<CRelationMapLocation*>(location);
        Msg("~ CMapManager: Someone has already added relation location%s. [%s of %s]",
            (isCorrect ? "" : " as map location"), sname.c_str(), pInvOwner->Name());
#endif
        location->UpdateTTL();
        return location;
    }
    CMapLocation* l = xr_new<CRelationMapLocation>(sname, pInvOwner->object_id(), pActor->object_id());
    Locations().push_back(SLocationKey(sname, pInvOwner->object_id()));
    Locations().back().location = l;
    return l;
}

// Deleted by an Update of a later frame: a caller up the stack (a hint provider removed its own spot, CMapLocation::GetHint;
// the Game thread while Update runs on main) may still touch the location this frame; Released() tells it not to keep
// the location or its spots
void CMapManager::Destroy(CMapLocation* ml, const shared_str& spot_type)
{
    ml->MarkReleased();
    m_deffered_destroy_queue.emplace_back(ml, Device.dwFrame);
    if (gw::addons::objevents::WantsMapSpotRemoved())
        QueueSpotEvent(ml->ObjectID(), spot_type, false);
}

// P38 / A7: map_spot_on_added / map_spot_on_removed of the locations added / removed since the last call, in the order
// they happened. Called from CLevel::OnFrame (the game logic frame, where Lua may run) - never from Update, see
// m_spot_events. Swapped out first: a handler may add / remove more spots (they come with the next call)
void CMapManager::DispatchRemovedSpots()
{
    xr_vector<SSpotEvent> events;
    {
        ScopeLock lock(&m_spot_events_lock);
        if (m_spot_events.empty())
            return;
        events.swap(m_spot_events);
    }
    for (const SSpotEvent& event : events)
    {
        if (event.added)
            gw::addons::objevents::MapSpotAdded(event.id, event.spot_type.c_str());
        else
            gw::addons::objevents::MapSpotRemoved(event.id, event.spot_type.c_str());
    }
}

void CMapManager::OnUIReset()
{
    m_uiSpotXml.ClearInternal();
    m_uiSpotXml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "map_spots.xml");
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "OnUIReset", s_logged);
    for (const SLocationKey& locationKey : Locations())
    {
        CMapLocation* loc = locationKey.location;
        if (pcstr spot = loc->SpotTypeForXmlReload())
            loc->LoadSpot(spot, true);
        else
            loc->LoadSpot(locationKey.spot_type.c_str(), true);
    }
}

void CMapManager::RemoveMapLocation(const shared_str& spot_type, u16 id)
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "RemoveMapLocation", s_logged);
    FindLocationBySpotID key(spot_type, id);
    auto it = std::find_if(Locations().begin(), Locations().end(), key);
    if (it != Locations().end())
    {
        if (IsGameTypeSingle())
            Level().GameTaskManager().MapLocationRelcase((*it).location);

        Destroy((*it).location, (*it).spot_type);
        Locations().erase(it);
    }
}

void CMapManager::RemoveMapLocationByObjectID(u16 id) // call on destroy object
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "RemoveMapLocationByObjectID", s_logged);
    FindLocationByID key(id);
    auto it = std::find_if(Locations().begin(), Locations().end(), key);
    while (it != Locations().end())
    {
        if (IsGameTypeSingle())
            Level().GameTaskManager().MapLocationRelcase((*it).location);

        Destroy((*it).location, (*it).spot_type);
        Locations().erase(it);

        it = std::find_if(Locations().begin(), Locations().end(), key);
    }
}

u32 CMapManager::RemoveMapLocationsOfObjects(const xr_vector<u16>& ids)
{
    if (ids.empty())
        return 0;
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "RemoveMapLocationsOfObjects", s_logged);
    xr_vector<u16> sorted(ids);
    std::sort(sorted.begin(), sorted.end());
    const auto skipped = [&sorted](const SLocationKey& key) {
        return std::binary_search(sorted.begin(), sorted.end(), key.object_id);
    };
    // The same release as RemoveMapLocationByObjectID: the objectives of the tasks that took a location on their load
    // (SGameTaskObjective::CreateMapLocation) drop it, the location is deleted in the next Update
    u32 removed = 0;
    for (const SLocationKey& key : Locations())
    {
        if (!skipped(key))
            continue;
        if (IsGameTypeSingle())
            Level().GameTaskManager().MapLocationRelcase(key.location);
        Destroy(key.location, key.spot_type);
        ++removed;
    }
    if (removed)
        Locations().erase(std::remove_if(Locations().begin(), Locations().end(), skipped), Locations().end());
    return removed;
}

void CMapManager::RemoveMapLocation(CMapLocation* ml)
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "RemoveMapLocation(ml)", s_logged);
    FindLocation key(ml);

    auto it = std::find_if(Locations().begin(), Locations().end(), key);
    if (it != Locations().end())
    {
        if (IsGameTypeSingle())
            Level().GameTaskManager().MapLocationRelcase((*it).location);

        Destroy((*it).location, (*it).spot_type);
        Locations().erase(it);
    }
}

bool CMapManager::GetMapLocationsForObject(u16 id, xr_vector<CMapLocation*>& res)
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "GetMapLocationsForObject", s_logged);
    res.clear();
    auto it = Locations().begin();
    auto it_e = Locations().end();
    for (; it != it_e; ++it)
    {
        if ((*it).actual && (*it).object_id == id)
            res.push_back((*it).location);
    }
    return (res.size() != 0);
}

bool CMapManager::HasMapLocation(const shared_str& spot_type, u16 id)
{
    CMapLocation* l = GetMapLocation(spot_type, id);

    return (l != NULL);
}

CMapLocation* CMapManager::GetMapLocation(const shared_str& spot_type, u16 id)
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "GetMapLocation", s_logged);
    FindLocationBySpotID key(spot_type, id);
    auto it = std::find_if(Locations().begin(), Locations().end(), key);
    if (it != Locations().end())
        return (*it).location;

    return 0;
}

void CMapManager::GetMapLocations(const shared_str& spot_type, u16 id, xr_vector<CMapLocation*>& res)
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "GetMapLocations", s_logged);
    FindLocationBySpotID key(spot_type, id);
    auto it = std::find_if(Locations().begin(), Locations().end(), key);

    while (it != Locations().end())
    {
        res.push_back((*it).location);
        it = std::find_if(++it, Locations().end(), key);
    }
}

void CMapManager::QueueRelationSpotCheck(CRelationMapLocation* location)
{
    m_relation_spot_checks.emplace_back(location->ObjectID(), location);
}

void CMapManager::ResolveRelationSpotChecks()
{
    if (m_relation_spot_checks.empty())
        return;

    PERF_ADD(mapmgr_relation_checks, m_relation_spot_checks.size());
    const auto by_id = [](const std::pair<u16, CRelationMapLocation*>& a, const std::pair<u16, CRelationMapLocation*>& b) {
        return a.first < b.first;
    };
    std::sort(m_relation_spot_checks.begin(), m_relation_spot_checks.end(), by_id);
    const u16 min_id = m_relation_spot_checks.front().first;
    const u16 max_id = m_relation_spot_checks.back().first;

    // Same set as GetMapLocationsForObject per relation location: the actual locations of the object, but one pass
    for (const SLocationKey& key : Locations())
    {
        if (!key.actual || key.object_id < min_id || key.object_id > max_id)
            continue;

        const std::pair<u16, CRelationMapLocation*> probe(key.object_id, nullptr);
        auto range = std::equal_range(m_relation_spot_checks.begin(), m_relation_spot_checks.end(), probe, by_id);
        for (auto it = range.first; it != range.second; ++it)
            it->second->HideSpotsCoveredBy(key.location);
    }
    m_relation_spot_checks.clear();
}

// 26-framemove-game-next.md (FrameMove after the pipelined prepass), a temporary A/B switch, not saved, 0 = as before:
// map_update_lod N (2..16, try 4). In a big fight this update walks ~3500 locations a frame (map/locations_time
// ~1.9 ms on main; with K4 it runs inside the phase B window of the bones prepass, which the pipelined
// prepass made too short to hide it). With N a location that is not hot is updated on every N-th frame only; hot ones
// (CMapLocation::UpdateLodSkippable: new, TTL, actor-bound, on this level within 100 m of the camera) every frame.
// What a skipped location keeps for up to N - 1 frames: its actuality (a location whose owner is gone goes away a few
// frames later), the relation spot (friend / enemy / dead body icon), the "seen now" of an enemy spot. The positions do
// not lag: the maps compute them on demand (CMapLocation::RefreshPosition). map/lod_skipped = the updates skipped
int map_update_lod = 4; // a tunable, not saved (the default since 2026-10-16, 41-cvar-cleanup.md)

void CMapManager::Update()
{
    ZoneScoped;
    // K4: the whole update under the lock of the list - Lua of phase 0 of the Game thread may add / remove locations.
    // It is not shortened to a copy of the list updated outside the lock: the lock guards the locations themselves too
    // (level.map_change_* changes a looked up location under LocationsLock, so that CMapLocation::Update does not run
    // on it meanwhile), Update writes SLocationKey::actual back into the list, fills m_relation_spot_checks and sorts /
    // trims the list - all of it would race the Game thread without the lock. The Game thread waits for it only when it
    // touches the map in the bones prepass window (logged once per site by LocationsGuard)
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "Update", s_logged);
    {
        PERF_SCOPE(map_tail); // 26-framemove-game-next.md, M7: map/*
        // only what was released on an earlier frame: the Game thread may have released a location this very frame
        // (beside this Update, K4) and still be using it up its stack
        const u32 frame = Device.dwFrame;
        const auto old_end = std::remove_if(m_deffered_destroy_queue.begin(), m_deffered_destroy_queue.end(),
            [frame](std::pair<CMapLocation*, u32>& entry) {
                if (entry.second >= frame)
                    return false;
                xr_delete(entry.first);
                return true;
            });
        m_deffered_destroy_queue.erase(old_end, m_deffered_destroy_queue.end());
    }
    // P38: map_spot_on_removed is NOT sent here - no Lua in Update (K4 runs it in the bones prepass window, in parallel
    // with Lua on the game logic thread). CLevel::OnFrame sends it via DispatchRemovedSpots

    // CMapLocation::Update computes the position only for the current level (and ePosToActor): the PDA maps compute
    // the others on demand. The old extra CalcPosition of every third location here repeated the one in Update.
    const shared_str current_level = Level().name();
    vLocations& locations = Locations();
    PERF_ADD(mapmgr_locations, locations.size());
    {
        PERF_SCOPE(map_locations_time);
        // map_update_lod N >= 2: a location that is not hot (CMapLocation::UpdateLodSkippable) is updated on its own
        // frame of every N - by the object ID, so the locations of a frame are spread evenly and none waits longer
        const u32 lod = map_update_lod >= 2 ? u32(map_update_lod) : 0;
        if (!lod)
        {
            for (SLocationKey& key : locations)
                key.actual = key.location->Update(current_level);
        }
        else
        {
            const u32 frame = Device.dwFrame;
            const Fvector& camera = Device.vCameraPosition;
            for (SLocationKey& key : locations)
            {
                if ((frame + key.object_id) % lod != 0 &&
                    key.location->UpdateLodSkippable(lod, camera, current_level))
                {
                    PERF_INC(map_lod_skipped);
                    continue;
                }
                key.actual = key.location->Update(current_level);
            }
        }
    }

    {
        PERF_SCOPE(map_relation_time);
        ResolveRelationSpotChecks();
    }

    PERF_SCOPE(map_tail);
    // Usually already sorted (no new or expired locations): skip the resort, the order is the same either way
    if (!std::is_sorted(Locations().begin(), Locations().end()))
        std::sort(Locations().begin(), Locations().end());

    while ((!Locations().empty()) && (!Locations().back().actual))
    {
        if (IsGameTypeSingle())
            Level().GameTaskManager().MapLocationRelcase(Locations().back().location);

        Destroy(Locations().back().location, Locations().back().spot_type);
        Locations().pop_back();
    }
}

void CMapManager::DisableAllPointers()
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "DisableAllPointers", s_logged);
    auto it = Locations().begin();
    auto it_e = Locations().end();

    for (; it != it_e; ++it)
        (*it).location->DisablePointer();
}

void CMapManager::CollectLocations(const shared_str& spot_type, xr_vector<SLocationKey>& res)
{
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "CollectLocations", s_logged);
    for (const SLocationKey& key : Locations())
    {
        if (!key.actual || !key.location || key.location->Released())
            continue;
        if (spot_type.size() && key.spot_type != spot_type)
            continue;
        res.push_back(key);
    }
}

bool CMapManager::FindLocationInfo(const CMapLocation* location, u16& id, shared_str& spot_type)
{
    if (!location)
        return false;
    static std::atomic_bool s_logged{false};
    LocationsGuard guard(m_locations_lock, "FindLocationInfo", s_logged);
    for (const SLocationKey& key : Locations())
    {
        if (key.location != location)
            continue;
        if (!key.actual || key.location->Released())
            return false;
        id = key.object_id;
        spot_type = key.spot_type;
        return true;
    }
    return false;
}

vLocations& CMapManager::Locations()
{
    if (!m_locations)
    {
        m_locations = &m_locations_wrapper->registry().objects();
#ifdef DEBUG
        Msg("m_locations size=%d", m_locations->size());
#endif // #ifdef DEBUG
    }
    return *m_locations;
}

void CMapManager::OnObjectDestroyNotify(u16 id) { RemoveMapLocationByObjectID(id); }
#ifdef DEBUG
void CMapManager::Dump()
{
    Msg("begin of map_locations dump");
    auto it = Locations().begin();
    auto it_e = Locations().end();
    for (; it != it_e; ++it)
    {
        Msg("spot_type=[%s] object_id=[%d]", (*it).spot_type.c_str(), (*it).object_id);
        (*it).location->Dump();
    }

    Msg("end of map_locations dump");
}
#endif
