////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_online_offline_group.cpp
//	Created 	: 25.10.2005
//  Modified 	: 25.10.2005
//	Author		: Dmitriy Iassenev
//	Description : ALife Online Offline Group class
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "alife_graph_registry.h"
#include "alife_schedule_registry.h"
#include "xrAICore/Navigation/game_level_cross_table.h"
#include "xrAICore/Navigation/game_graph.h"
#include "alife_online_offline_group_brain.h"
#include "xrAICore/Navigation/level_graph.h"
#include "alife_monster_movement_manager.h"
#include "alife_monster_detail_path_manager.h"
#include "alife_time_skip.h"
#include "npc_cpp_profile.h"
#include <cstring>

extern void setup_location_types_line(GameGraph::TERRAIN_VECTOR& m_vertex_types, LPCSTR string);

namespace
{
bool squad_trace_enabled()
{
    // 33-gw-eoc-alife-switch.md N6: the command line does not change in a session - searched once, not on every call
    // (log_squad_trace_basic: 1-2 calls a squad a switch pass)
    static const bool enabled = Core.Params && std::strstr(Core.Params, "-squad_trace");
    return enabled;
}

// 33-gw-eoc-alife-switch.md section 9 (always on since 2026-10-25): the squad whose members synchronize_location has just
// checked against the registry (sanitize_members). The switch pass (CALifeSwitchManager::switch_object, the only
// caller of both) calls try_switch_online / try_switch_offline of the squad right after it, with nothing in between
// that could touch the registry or the members: their own sanitize_members would find nothing and change nothing, it is
// skipped once. Any other way to these calls finds another squad (or none) here and checks as before
thread_local const CSE_ALifeOnlineOfflineGroup* g_squad_members_checked = nullptr;

bool squad_members_just_checked(const CSE_ALifeOnlineOfflineGroup* squad)
{
    const bool checked = g_squad_members_checked == squad;
    g_squad_members_checked = nullptr;
    return checked;
}

// Rate limit for the repair diagnostics: the first occurrences verbatim, then one in 512.
// A broken squad must not be able to flood the log from the ALife update loop.
bool log_rare_squad(u32& counter)
{
    ++counter;
    return (counter <= 16) || ((counter % 512) == 0);
}

void log_squad_trace_basic(const char* tag, const CSE_ALifeOnlineOfflineGroup* squad, ALife::_OBJECT_ID memberId = 0xffff)
{
    if (!squad_trace_enabled() || !squad)
        return;

    const ALife::_OBJECT_ID commander = !squad->squad_members().empty() ? squad->squad_members().begin()->first : 0xffff;
    Msg("[SQUAD_TRACE][%s] squad_id=%u name=%s online=%s members=%u commander=%u member=%u",
        tag, squad->ID, squad->name_replace(), squad->m_bOnline ? "true" : "false", squad->npc_count(), commander, memberId);
}

// 50y (plans/optimization_mt/50y-invalid-dest-level-vertex.md): an online member whose game path crosses a level
// changer is teleported by its movement manager (CMovementManager::teleport -> CALifeUpdateManager::teleport_object):
// it goes offline alone, onto the game vertex of the other level, and stays in m_members of its squad. When the squad
// comes online again (a load of the save, or the actor coming back) the member is spawned on this level with the game
// vertex, the level vertex and the position of the other one, and its path build asserts on the level vertex of the
// other level. The member is put back to its squad (as update() of an offline squad does) before it goes online.
void pull_member_to_squad_level(
    CALifeSimulator& alife, const CSE_ALifeOnlineOfflineGroup& squad, CSE_ALifeMonsterAbstract& member)
{
    const CGameGraph& game_graph = ai().game_graph();
    if (!game_graph.valid_vertex_id(squad.m_tGraphID) || !game_graph.valid_vertex_id(member.m_tGraphID))
        return;

    const GameGraph::_LEVEL_ID squad_level = game_graph.vertex(squad.m_tGraphID)->level_id();
    const GameGraph::_LEVEL_ID member_level = game_graph.vertex(member.m_tGraphID)->level_id();
    if (squad_level == member_level)
        return;

    Msg("! [GW] squad [%s] id=%u: member [%s] id=%u is on level [%s] (game vertex %u, level vertex %u), the squad on "
        "[%s] (game vertex %u): the member is moved to the squad",
        squad.name_replace(), u32(squad.ID), member.name_replace(), u32(member.ID),
        game_graph.header().level(member_level).name().c_str(), u32(member.m_tGraphID), member.m_tNodeID,
        game_graph.header().level(squad_level).name().c_str(), u32(squad.m_tGraphID));

    // the teleport registered the member on its own (graph registry, scheduler) as register_member had not: undone
    // here as register_member does it for an offline member. review2 G-m4: the precheck now asks the id -> vertex
    // index (is_registered, O(1)) whether the member is registered at ALL, not whether it sits at the CLAIMED
    // vertex (member.m_tGraphID) - on a desync the registration can sit at a DIFFERENT vertex (exactly what a
    // teleport mid-flight can leave behind: CALifeUpdateManager::teleport_object registers the member at the OTHER
    // level's vertex through graph().change(), and nothing resets that until this function runs), and the old
    // per-vertex precheck found nothing there and skipped remove() entirely, leaving that registration in place -
    // the #2058 reports on sim_default_zombied_426712/426720 (run 8/9, quicksave5, next to a squad 26711
    // "long jump" into that very vertex). remove() itself still resolves the real vertex through the same index, so
    // it is passed member.m_tGraphID only as the "expected" vertex for its own desync log line.
    if (alife.graph().is_registered(member.ID))
        alife.graph().remove(&member, member.m_tGraphID);
    if (alife.scheduled().object(member.ID, true))
        alife.scheduled().remove(&member);

    member.o_Position = squad.o_Position;
    member.m_tNodeID = squad.m_tNodeID;
    member.m_tGraphID = squad.m_tGraphID;
    member.m_fDistance = squad.m_fDistance;
    member.m_tNextGraphID = member.m_tPrevGraphID = squad.m_tGraphID;
}
}

CSE_ALifeItemWeapon* CSE_ALifeOnlineOfflineGroup::tpfGetBestWeapon(ALife::EHitType& tHitType, float& fHitPower)
{
    return (0);
}

ALife::EMeetActionType CSE_ALifeOnlineOfflineGroup::tfGetActionType(
    CSE_ALifeSchedulable* tpALifeSchedulable, int iGroupIndex, bool bMutualDetection)
{
    return (ALife::eMeetActionTypeIgnore);
}

bool CSE_ALifeOnlineOfflineGroup::bfActive() { return (!m_bOnline && !m_members.empty()); }
CSE_ALifeDynamicObject* CSE_ALifeOnlineOfflineGroup::tpfGetBestDetector() { return (0); }
bool CSE_ALifeOnlineOfflineGroup::need_update(CSE_ALifeDynamicObject* object) { return true; }
u32 CSE_ALifeOnlineOfflineGroup::sanitize_members(const char* where)
{
    if (m_members.empty())
        return 0;

    u32 problems = 0;
    // Erasing inside the loop would invalidate the AssociativeVector iterators - collect first.
    xr_vector<ALife::_OBJECT_ID> lost;

    MEMBERS::iterator I = m_members.begin();
    MEMBERS::iterator E = m_members.end();
    for (; I != E; ++I)
    {
        const ALife::_OBJECT_ID member_id = (*I).first;
        // The ALife object registry is the authority. Never dereference the stored pointer before
        // it has been confirmed against the registry: a destroyed member leaves a dangling one.
        MEMBER* registered = smart_cast<MEMBER*>(ai().alife().objects().object(member_id, true));

        if ((*I).second == registered && registered)
            continue;

        ++problems;
        static u32 s_reported = 0;
        const bool report = log_rare_squad(s_reported);

        if (!registered)
        {
            lost.push_back(member_id);
            if (report)
                Msg("! [GW] squad [%s] id=%u: member %u is not in the ALife object registry (%s), "
                    "the entry is dropped (stored pointer %p)",
                    name_replace(), u32(ID), u32(member_id), where, (void*)(*I).second);
            continue;
        }

        if (report)
            Msg("! [GW] squad [%s] id=%u: member %u pointer %s (%p -> %p) (%s), repaired from the registry",
                name_replace(), u32(ID), u32(member_id), (*I).second ? "is stale" : "was not resolved",
                (void*)(*I).second, (void*)registered, where);
        (*I).second = registered;
    }

    for (const ALife::_OBJECT_ID member_id : lost)
        m_members.erase(member_id);

    // Mirrors unregister_member: an empty squad no longer occupies AI locations. redundant() then
    // reports the squad as disposable and the simulation releases it on its own.
    if (!lost.empty() && m_members.empty())
        m_flags.set(flUsedAI_Locations, FALSE);

    return problems;
}

u32 CSE_ALifeOnlineOfflineGroup::drop_unloaded_members()
{
    xr_vector<ALife::_OBJECT_ID> lost;
    for (const auto& member : m_members)
    {
        if (!ai().alife().objects().object(member.first, true))
            lost.push_back(member.first);
    }

    for (const ALife::_OBJECT_ID member_id : lost)
    {
        Msg("~ [save] squad [%s] id=%u: member %u is not loaded (skipped object), dropped from the squad",
            name_replace(), u32(ID), u32(member_id));
        m_members.erase(member_id);
    }

    return u32(lost.size());
}

void CSE_ALifeOnlineOfflineGroup::update()
{
    // plans/lua_to_cpp/57-gw-eoc-next-steps.md, E0 (diagnostics only, -npc_cpp_profile): alife/squad_update/members -
    // the member part of the update around the brain (sanitize_members and the copy of the position to the members);
    // the brain itself is alife/squad_brain/update
    const bool profile = npc_cpp_profile::enabled();
    u64 members_qpc = profile ? CPU::QPC() : 0;

    sanitize_members("update");

    if (m_bOnline && !m_members.empty())
    {
        MEMBER* commander = (*m_members.begin()).second;
        o_Position = commander->o_Position;
        m_tNodeID = commander->m_tNodeID;
        m_tGraphID = commander->m_tGraphID;
    }
    if (profile)
        members_qpc = CPU::QPC() - members_qpc;
    if (!bfActive())
    {
        if (profile)
            npc_cpp_profile::add(ENpcCppProfileStage::AlifeSquadUpdateMembers, members_qpc);
        return;
    }

    brain().update();

    const u64 sync_start = profile ? CPU::QPC() : 0;
    sync_members_position();
    if (profile)
        npc_cpp_profile::add(ENpcCppProfileStage::AlifeSquadUpdateMembers, members_qpc + CPU::QPC() - sync_start);
    return;
}

void CSE_ALifeOnlineOfflineGroup::sync_members_position()
{
    for (auto& entry : m_members)
    {
        MEMBER* m = entry.second;
        if (!m)
            continue;
        m->o_Position = o_Position;
        m->m_tNodeID = m_tNodeID;
        m->m_tGraphID = m_tGraphID;
        m->m_fDistance = m_fDistance;
    }
}

void CSE_ALifeOnlineOfflineGroup::update_position()
{
    if (!bfActive())
        return;
    const Fvector prev_pos = o_Position;
    const GameGraph::_GRAPH_ID prev_graph = m_tGraphID;
    brain().update_position();
    if (!m_bOnline && !m_members.empty())
    {
        sanitize_members("update_position");
        if (!m_members.empty() &&
            (prev_graph != m_tGraphID || !prev_pos.similar(o_Position, EPS_L) ||
                m_members.begin()->second->m_tGraphID != m_tGraphID))
        {
            sync_members_position();
        }
    }
}

void CSE_ALifeOnlineOfflineGroup::on_location_change() const { brain().on_location_change(); }

Fvector CSE_ALifeOnlineOfflineGroup::draw_level_position() const
{
    if (m_bOnline || m_members.empty())
        return (Position());
    return (brain().movement().detail().draw_level_position());
}

void CSE_ALifeOnlineOfflineGroup::register_member(ALife::_OBJECT_ID member_id)
{
    log_squad_trace_basic("register_member:begin", this, member_id);
    VERIFY(m_members.find(member_id) == m_members.end());
    CSE_ALifeDynamicObject* object = ai().alife().objects().object(member_id);
    CSE_ALifeMonsterAbstract* monster = smart_cast<CSE_ALifeMonsterAbstract*>(object);
    VERIFY(monster);
    VERIFY(monster->g_Alive());

    bool empty = m_members.empty();
    if (!object->m_bOnline)
    {
        if (m_bOnline)
        {
            object->switch_online();
            VERIFY(object->ID_Parent == 0xffff);
            alife().graph().level().remove(object);
        }
        else
        {
            alife().graph().remove(object, object->m_tGraphID);
            alife().scheduled().remove(object);
        }
    }
    else
    {
        if (!m_bOnline)
        {
            switch_online();
        }
        VERIFY(object->ID_Parent == 0xffff);
        alife().graph().level().remove(object);
    }
    VERIFY((monster->m_group_id == 0xffff) || (monster->m_group_id == ID));
    if (squad_trace_enabled())
    {
        Msg("[SQUAD_TRACE][register_member:group_id] squad_id=%u member=%u prev_group=%u new_group=%u obj_online=%s obj_graph=%u",
            ID, member_id, monster->m_group_id, ID, object->m_bOnline ? "true" : "false", object->m_tGraphID);
    }
    monster->m_group_id = ID;
    m_members.emplace(member_id, monster);

    if (!empty)
        return;

    o_Position = monster->o_Position;
    m_tNodeID = monster->m_tNodeID;
    m_tGraphID = monster->m_tGraphID;
    m_fGoingSpeed = monster->m_fGoingSpeed;
    m_fCurrentLevelGoingSpeed = monster->m_fCurrentLevelGoingSpeed;
    m_flags.set(flUsedAI_Locations, TRUE);
    alife().graph().update(this);
    log_squad_trace_basic("register_member:end", this, member_id);
}

void CSE_ALifeOnlineOfflineGroup::unregister_member(ALife::_OBJECT_ID member_id)
{
    // DebugBreak();
    log_squad_trace_basic("unregister_member:begin", this, member_id);
    CALifeGraphRegistry& graph = alife().graph();
    //	CALifeLevelRegistry			&level = graph.level();

    MEMBERS::iterator I = m_members.find(member_id);
    if (I == m_members.end())
    {
        // Unregistering the same member twice is reachable by design: the engine does it from
        // CSE_ALifeMonsterAbstract::on_unregister/kill and from CALifeSimulatorBase::on_death,
        // the scripts do it from sim_squad_scripted:on_npc_death/remove_npc/remove_squad. The old
        // VERIFY was compiled out in release, and the code below then dereferenced end(): it wrote
        // 0xffff through a garbage pointer, handed that pointer to the graph and to the ALife
        // scheduler, and finished with erase(end()) - silent container corruption whose crash
        // surfaces much later, in whatever iterates m_members next.
        static u32 s_reported = 0;
        if (log_rare_squad(s_reported))
            Msg("~ [GW] squad [%s] id=%u: unregister_member(%u) - no such member, ignored",
                name_replace(), u32(ID), u32(member_id));
        return;
    }

    MEMBER* member = (*I).second;
    // Only a pointer the registry still vouches for may be dereferenced (see sanitize_members).
    if (!member || smart_cast<MEMBER*>(ai().alife().objects().object(member_id, true)) != member)
    {
        static u32 s_reported = 0;
        if (log_rare_squad(s_reported))
            Msg("! [GW] squad [%s] id=%u: unregister_member(%u) - %s member pointer %p, "
                "the entry is dropped without touching the object",
                name_replace(), u32(ID), u32(member_id), member ? "stale" : "unresolved", (void*)member);
        member = nullptr;
    }

    if (member)
    {
        VERIFY(member->m_group_id == ID);
        if (squad_trace_enabled())
        {
            Msg("[SQUAD_TRACE][unregister_member:group_id] squad_id=%u member=%u prev_group=%u new_group=%u member_alive=%s",
                ID, member_id, member->m_group_id, u16(0xffff), member->g_Alive() ? "true" : "false");
        }
        member->m_group_id = 0xffff;

        graph.update(member);
        alife().scheduled().add(member);
    }

    m_members.erase(I);

    if (m_members.empty())
    {
        m_flags.set(flUsedAI_Locations, FALSE);
    }
    log_squad_trace_basic("unregister_member:end", this, member_id);
}

CSE_ALifeOnlineOfflineGroup::MEMBER* CSE_ALifeOnlineOfflineGroup::member(ALife::_OBJECT_ID member_id, bool no_assert)
{
    MEMBERS::iterator I = m_members.find(member_id);
    if (I == m_members.end())
    {
        if (!no_assert)
            Msg("! There is no member with id %d in the OnlineOfflineGroup id %d", member_id, ID);
        VERIFY(no_assert);
        return (0);
    }
    return ((*I).second);
}

bool CSE_ALifeOnlineOfflineGroup::synchronize_location()
{
    sanitize_members("synchronize_location");
    g_squad_members_checked = this; // section 9: for try_switch_* right after

    if (m_bOnline && !m_members.empty())
    {
        MEMBER* member = (*m_members.begin()).second;
        o_Position = member->o_Position;
        m_tNodeID = member->m_tNodeID;
        m_tGraphID = member->m_tGraphID;
        m_fDistance = member->m_fDistance;
    }

    return (true);
}

void CSE_ALifeOnlineOfflineGroup::try_switch_online()
{
    log_squad_trace_basic("try_switch_online", this);
    if (!squad_members_just_checked(this))
        sanitize_members("try_switch_online");
    if (m_members.empty())
        return;

    // alife_switch_profiled_*: the virtual can_switch_* (Lua: sim_squad_scripted), timed with -npc_cpp_profile
    // (33-gw-eoc-alife-switch.md)
    const CSE_ALifeCreatureActor* actor = alife().graph().actor();
    if (!actor || !alife_switch_profiled_can_online(this))
        return;

    const auto switch_group = [this]
    {
        // Match the base class schedule check before switch_online() removes the offline entry.
        if (!alife().scheduled().object(ID, true))
            alife().scheduled().add(this);
        alife().switch_online(this);
    };

    // Check both virtual gates once. The base distance test uses the stale group origin.
    if (!alife_switch_profiled_can_offline(this))
    {
        switch_group();
        return;
    }

    const float online = alife().online_distance(this);
    MEMBERS::iterator I = m_members.begin();
    MEMBERS::iterator E = m_members.end();
    float nearest_member = flt_max; // 36-spawn-model-load.md
    for (; I != E; ++I)
    {
        VERIFY3((*I).second->g_Alive(), "Incorrect situation : some of the OnlineOffline group members is dead",
            (*I).second->name_replace());
        VERIFY3((*I).second->can_switch_online(),
            "Incorrect situation : some of the OnlineOffline group members cannot be switched online due to their "
            "personal "
            "properties",
            (*I).second->name_replace());
        VERIFY3((*I).second->can_switch_offline(),
            "Incorrect situation : some of the OnlineOffline group members cannot be switched online due to their "
            "personal "
            "properties",
            (*I).second->name_replace());
        const float distance = actor->o_Position.distance_to((*I).second->o_Position);
        if (distance <= online)
        {
            switch_group();
            return;
        }
        nearest_member = std::min(nearest_member, distance);
    }

    // The marker interpolates the squad's progress between game vertices. Keep a real member inside
    // the offline radius too, otherwise the next switch pass would immediately send it back offline.
    const CGameGraph& game_graph = ai().game_graph();
    if (game_graph.valid_vertex_id(m_tGraphID) && game_graph.valid_vertex_id(actor->m_tGraphID) &&
        game_graph.vertex(m_tGraphID)->level_id() == game_graph.vertex(actor->m_tGraphID)->level_id())
    {
        const float draw_distance = actor->o_Position.distance_to(draw_level_position());
        if (draw_distance <= online && nearest_member <= alife().offline_distance(this) - 25.f)
        {
            switch_group();
            return;
        }
        nearest_member = std::min(nearest_member, draw_distance);
    }

    if (model_prefetch_in_margin(nearest_member, online))
    {
        for (auto& member : m_members)
            model_prefetch_object(member.second);
    }
    on_failed_switch_online();
}

void CSE_ALifeOnlineOfflineGroup::try_switch_offline()
{
    log_squad_trace_basic("try_switch_offline", this);
    if (!squad_members_just_checked(this))
        sanitize_members("try_switch_offline");
    if (m_members.empty())
        return;

    // 33-gw-eoc-alife-switch.md, N2 (always on since 2026-10-25, its switch gw_alife_switch_skip_lua removed), the
    // result of the old full sequence (can_switch_offline, can_switch_online, then a member within offline_distance
    // keeps the squad), "near" = a member within offline_distance: near - offline iff can_switch_offline &&
    // !can_switch_online, can_switch_online first (true settles it); far - offline iff can_switch_offline. Without the
    // actor - as near (the old sequence read the position of the actor there). (try_switch_online of a squad keeps its
    // sequence: !can_switch_online returns there without on_failed_switch_online.) The old member VERIFYs (debug-only)
    // were not a part of the decision
    const CSE_ALifeCreatureActor* switch_actor = alife().graph().actor();
    bool near_member = !switch_actor;
    if (switch_actor)
    {
        const float offline = alife().offline_distance(this);
        for (const auto& member : m_members)
        {
            if (switch_actor->o_Position.distance_to(member.second->o_Position) <= offline)
            {
                near_member = true;
                break;
            }
        }
    }
    if (near_member)
    {
        if (alife_switch_profiled_can_online(this))
        {
            alife_switch_count_skipped(); // can_switch_offline
            return;
        }
        if (alife_switch_profiled_can_offline(this))
            alife().switch_offline(this);
        return;
    }
    // Counted after the answer: the full sequence asks can_switch_online only after can_switch_offline == true
    if (alife_switch_profiled_can_offline(this))
    {
        alife_switch_count_skipped(); // can_switch_online
        alife().switch_offline(this);
    }
}

void CSE_ALifeOnlineOfflineGroup::switch_online()
{
    log_squad_trace_basic("switch_online:begin", this);
    sanitize_members("switch_online");
    R_ASSERT(!m_bOnline);
    m_bOnline = true;

    MEMBERS::iterator I = m_members.begin();
    MEMBERS::iterator E = m_members.end();
    for (; I != E; ++I)
    {
        if ((*I).second->m_bOnline == false)
        {
            pull_member_to_squad_level(alife(), *this, *(*I).second); // 50y
            alife().add_online((*I).second, false);
        }
    }

    alife().scheduled().remove(this);
    alife().graph().remove(this, m_tGraphID, false);
    log_squad_trace_basic("switch_online:end", this);
}

void CSE_ALifeOnlineOfflineGroup::switch_offline()
{
    log_squad_trace_basic("switch_offline:begin", this);
    sanitize_members("switch_offline");
    R_ASSERT(m_bOnline);
    m_bOnline = false;

    if (!m_members.empty())
    {
        MEMBER* member = (*m_members.begin()).second;

        member->synchronize_location();

        o_Position = member->o_Position;
        m_tNodeID = member->m_tNodeID;
        m_tGraphID = member->m_tGraphID;
        m_fDistance = member->m_fDistance;
    }

    MEMBERS::iterator I = m_members.begin();
    MEMBERS::iterator E = m_members.end();
    for (; I != E; ++I)
    {
        if ((*I).second->m_bOnline == true)
        {
            (*I).second->clear_client_data();
            alife().remove_online((*I).second, false);
        }
    }

    alife().scheduled().add(this);
    alife().graph().add(this, m_tGraphID, false);
    // plans/lua_to_cpp/55-timeskip-squad-movement.md, E2: the scheduled update of the squad comes in the next part of
    // the ALife update (its target, then it walks on), not at its turn 22-410 s later
    alife_time_skip::NoteFreshOffline(ID);
    log_squad_trace_basic("switch_offline:end", this);
}

bool CSE_ALifeOnlineOfflineGroup::redundant() const { return (m_members.empty()); }
void CSE_ALifeOnlineOfflineGroup::notify_on_member_death(MEMBER* member)
{
    if (squad_trace_enabled() && member)
    {
        Msg("[SQUAD_TRACE][notify_on_member_death] squad_id=%u member=%u member_name=%s",
            ID, member->ID, member->name_replace());
    }
    unregister_member(member->ID);
}
void CSE_ALifeOnlineOfflineGroup::on_before_register()
{
    m_tGraphID = GameGraph::_GRAPH_ID(-1);
    m_flags.set(flUsedAI_Locations, FALSE);
}

void CSE_ALifeOnlineOfflineGroup::on_after_game_load()
{
    log_squad_trace_basic("on_after_game_load:begin", this);
    if (m_members.empty())
        return;

    ALife::_OBJECT_ID* temp = (ALife::_OBJECT_ID*)xr_alloca(m_members.size() * sizeof(ALife::_OBJECT_ID));
    ALife::_OBJECT_ID *i = temp, *e = temp + m_members.size();

    {
        MEMBERS::const_iterator I = m_members.begin();
        MEMBERS::const_iterator E = m_members.end();
        for (; I != E; ++I, ++i)
        {
            // No VERIFY(!(*I).second) here any more: sanitize_members may have resolved the
            // pointers from the registry before this runs. Only the ids matter - the members are
            // re-registered from scratch below.
            *i = (*I).first;
        }
    }

    m_members.clear();

    for (i = temp; i != e; ++i)
    {
        // C8: register_member asserts on an id the registry has no object for (drop_unloaded_members has dropped the
        // skipped ones; this keeps any other missing one from a null dereference in release)
        if (!smart_cast<MEMBER*>(ai().alife().objects().object(*i, true)))
        {
            Msg("! [GW] squad [%s] id=%u: on_after_game_load - member %u is not in the ALife object registry, dropped",
                name_replace(), u32(ID), u32(*i));
            continue;
        }
        register_member(*i);
    }

    log_squad_trace_basic("on_after_game_load:end", this);
}

ALife::_OBJECT_ID CSE_ALifeOnlineOfflineGroup::commander_id()
{
    if (!m_members.empty())
        return (*m_members.begin()).first;
    return 0xffff;
}

CSE_ALifeOnlineOfflineGroup::MEMBERS const& CSE_ALifeOnlineOfflineGroup::squad_members() const { return m_members; }
u32 CSE_ALifeOnlineOfflineGroup::npc_count() const { return m_members.size(); }
void CSE_ALifeOnlineOfflineGroup::clear_location_types()
{
    // Called from the scripts (sim_squad_scripted:set_location_types) on every smart-terrain
    // arrival, i.e. long after any of the ways a member can disappear from under us.
    sanitize_members("clear_location_types");

    m_tpaTerrain.clear();
    MEMBERS::iterator I = m_members.begin();
    MEMBERS::iterator E = m_members.end();
    for (; I != E; ++I)
    {
        (*I).second->m_tpaTerrain.clear();
    }
}

void CSE_ALifeOnlineOfflineGroup::add_location_type(LPCSTR mask)
{
    sanitize_members("add_location_type");

    setup_location_types_line(m_tpaTerrain, mask);
    MEMBERS::iterator I = m_members.begin();
    MEMBERS::iterator E = m_members.end();
    for (; I != E; ++I)
    {
        setup_location_types_line((*I).second->m_tpaTerrain, mask);
    }
}

void CSE_ALifeOnlineOfflineGroup::force_change_position(Fvector position)
{
    u32 new_level_vertex = ai().level_graph().vertex_id(position);
    GameGraph::_GRAPH_ID new_graph_vertex = ai().cross_table().vertex(new_level_vertex).game_vertex_id();
    o_Position = position;
    m_tNodeID = new_level_vertex;
    if (m_tGraphID != new_graph_vertex)
    {
        alife().graph().change(this, m_tGraphID, new_graph_vertex);
    }

    // m_tGraphID				= new_graph_vertex;
}

void CSE_ALifeOnlineOfflineGroup::on_failed_switch_online()
{
    sanitize_members("on_failed_switch_online");

    MEMBERS::const_iterator I = m_members.begin();
    MEMBERS::const_iterator E = m_members.end();
    for (; I != E; ++I)
    {
        (*I).second->clear_client_data();
    }
}
