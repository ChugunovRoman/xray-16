////////////////////////////////////////////////////////////////////////////
//  Module      : alife_simulator_base.cpp
//  Created     : 25.12.2002
//  Modified    : 12.05.2004
//  Author      : Dmitriy Iassenev
//  Description : ALife Simulator base class
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "alife_simulator_base.h"
#include "alife_simulator_header.h"
#include "alife_time_manager.h"
#include "alife_spawn_registry.h"
#include "alife_object_registry.h"
#include "alife_graph_registry.h"
#include "alife_schedule_registry.h"
#include "alife_story_registry.h"
#include "alife_smart_terrain_registry.h"
#include "alife_group_registry.h"
#include "alife_registry_container.h"
#include "xrServer.h"
#include "xrAICore/Navigation/level_graph.h"
#include "inventory_upgrade_manager.h"
#include "Level.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "npc_cpp_profile.h"
#include <algorithm>

#ifdef DEBUG
#include "alife_simulator_base_inline.h"
#endif

using namespace ALife;

CALifeSimulatorBase::CALifeSimulatorBase(IPureServer* server, LPCSTR section)
{
    m_server = server;
    m_initialized = false;
    m_header = 0;
    m_time_manager = 0;
    m_spawns = 0;
    m_objects = 0;
    m_graph_objects = 0;
    m_scheduled = 0;
    m_story_objects = 0;
    m_smart_terrains = 0;
    m_groups = 0;
    m_registry_container = 0;
    m_upgrade_manager = 0;
    m_destruction_lock = 0;

    random().seed(u32(CPU::QPC() & 0xffffffff));
    m_can_register_objects = true;
}

CALifeSimulatorBase::~CALifeSimulatorBase() { VERIFY(!m_initialized); }
void CALifeSimulatorBase::destroy() { unload(); }
void CALifeSimulatorBase::lock_destruction() { ++m_destruction_lock; }

void CALifeSimulatorBase::unlock_destruction()
{
    VERIFY(m_destruction_lock);
    if (!m_destruction_lock)
        return;

    --m_destruction_lock;
    if (!m_destruction_lock)
        flush_deferred_destruction();
}

void CALifeSimulatorBase::flush_deferred_destruction()
{
    // entity_Destroy can run script destructors, which in theory can release something else -
    // pop before destroying so that a nested push does not invalidate what we are iterating.
    while (!m_deferred_destruction.empty())
    {
        CSE_Abstract* object = m_deferred_destruction.back();
        m_deferred_destruction.pop_back();
        server().entity_Destroy(object);
    }
}

void CALifeSimulatorBase::unload()
{
    // The objects are already out of every registry, so nobody else is going to free them.
    m_destruction_lock = 0;
    flush_deferred_destruction();

    xr_delete(m_objects);
    xr_delete(m_header);
    xr_delete(m_time_manager);
    xr_delete(m_spawns);
    xr_delete(m_graph_objects);
    xr_delete(m_scheduled);
    xr_delete(m_story_objects);
    xr_delete(m_smart_terrains);
    xr_delete(m_groups);
    xr_delete(m_registry_container);
    xr_delete(m_upgrade_manager);
    m_initialized = false;

    if (g_pGameLevel)
        Level().OnAlifeSimulatorUnLoaded();
}

void CALifeSimulatorBase::reload(LPCSTR section)
{
    m_header = xr_new<CALifeSimulatorHeader>(section);
    m_time_manager = xr_new<CALifeTimeManager>(section);
    m_spawns = xr_new<CALifeSpawnRegistry>(section);
    m_objects = xr_new<CALifeObjectRegistry>(section);
    m_graph_objects = xr_new<CALifeGraphRegistry>();
    m_scheduled = xr_new<CALifeScheduleRegistry>();
    m_story_objects = xr_new<CALifeStoryRegistry>();
    m_smart_terrains = xr_new<CALifeSmartTerrainRegistry>();
    m_groups = xr_new<CALifeGroupRegistry>();
    m_registry_container = xr_new<CALifeRegistryContainer>();
    m_upgrade_manager = xr_new<inventory::upgrade::Manager>();
    m_initialized = true;
}

// 53-create-squad-engine.md: the rows of -npc_cpp_profile of a created object by its kind - the whole spawn_item and,
// for the stalkers and the monsters, its register (on_register) and spawn_supplies parts; only with the profiler on
struct GwAlifeCreateProfileStages
{
    ENpcCppProfileStage whole;
    ENpcCppProfileStage register_part;
    ENpcCppProfileStage supplies_part;
    bool parts;
};

static GwAlifeCreateProfileStages gw_alife_create_profile_stages(CSE_Abstract* abstract)
{
    if (smart_cast<CSE_ALifeHumanAbstract*>(abstract))
        return {ENpcCppProfileStage::AlifeCreateStalker, ENpcCppProfileStage::AlifeCreateStalkerRegister,
            ENpcCppProfileStage::AlifeCreateStalkerSupplies, true};
    if (smart_cast<CSE_ALifeMonsterAbstract*>(abstract))
        return {ENpcCppProfileStage::AlifeCreateMonster, ENpcCppProfileStage::AlifeCreateMonsterRegister,
            ENpcCppProfileStage::AlifeCreateMonsterSupplies, true};
    if (smart_cast<CSE_ALifeOnlineOfflineGroup*>(abstract))
        return {ENpcCppProfileStage::AlifeCreateSquad, ENpcCppProfileStage::AlifeCreateSquad,
            ENpcCppProfileStage::AlifeCreateSquad, false};
    return {ENpcCppProfileStage::AlifeCreateOther, ENpcCppProfileStage::AlifeCreateOther,
        ENpcCppProfileStage::AlifeCreateOther, false};
}

CSE_Abstract* CALifeSimulatorBase::spawn_item(LPCSTR section, const Fvector& position, u32 level_vertex_id,
    GameGraph::_GRAPH_ID game_vertex_id, u16 parent_id, bool registration, pcstr stable_name)
{
    const bool profile = npc_cpp_profile::enabled();
    const u64 create_start = profile ? CPU::QPC() : 0;

    CSE_Abstract* abstract = F_entity_Create(section);
    R_ASSERT3(abstract, "Cannot find item with section", section);

    abstract->s_name = section;
    //. abstract->s_gameid          = u8(GAME_SINGLE);
    abstract->s_RP = 0xff;
    abstract->ID = server().PerformIDgen(0xffff);
    abstract->ID_Parent = parent_id;
    abstract->ID_Phantom = 0xffff;
    abstract->o_Position = position;
    abstract->m_wVersion = SPAWN_VERSION;

    string256 s_name_replace;
    xr_strcpy(s_name_replace, abstract->s_name.c_str());
    if (abstract->ID < 1000)
        xr_strcat(s_name_replace, "0");
    if (abstract->ID < 100)
        xr_strcat(s_name_replace, "0");
    if (abstract->ID < 10)
        xr_strcat(s_name_replace, "0");
    string16 S1;
    xr_strcat(s_name_replace, xr_itoa(abstract->ID, S1, 10));
    abstract->set_name_replace(stable_name ? stable_name : s_name_replace);

    CSE_ALifeDynamicObject* dynamic_object = smart_cast<CSE_ALifeDynamicObject*>(abstract);
    VERIFY(dynamic_object);

    //оружие спавним с полным магазинои
    CSE_ALifeItemWeapon* weapon = smart_cast<CSE_ALifeItemWeapon*>(dynamic_object);
    if (weapon)
        weapon->a_elapsed = weapon->get_ammo_magsize();

    dynamic_object->m_tNodeID = level_vertex_id;
    dynamic_object->m_tGraphID = game_vertex_id;
    dynamic_object->m_tSpawnID = u16(-1);

    const GwAlifeCreateProfileStages stages = profile ? gw_alife_create_profile_stages(abstract) :
        GwAlifeCreateProfileStages{ENpcCppProfileStage::AlifeCreateOther, ENpcCppProfileStage::AlifeCreateOther,
            ENpcCppProfileStage::AlifeCreateOther, false};

    if (registration)
    {
        const u64 register_start = profile ? CPU::QPC() : 0;
        register_object(dynamic_object, true);
        if (profile && stages.parts)
            npc_cpp_profile::add(stages.register_part, CPU::QPC() - register_start);
    }

    const u64 supplies_start = profile ? CPU::QPC() : 0;
    dynamic_object->spawn_supplies();
    if (profile && stages.parts)
        npc_cpp_profile::add(stages.supplies_part, CPU::QPC() - supplies_start);
    dynamic_object->on_spawn();

    if (profile)
        npc_cpp_profile::add(stages.whole, CPU::QPC() - create_start);

    //  Msg                         ("LSS : SPAWN : [%s],[%s], level
    //%s",*dynamic_object->s_name,dynamic_object->name_replace(),*ai().game_graph().header().level(ai().game_graph().vertex(dynamic_object->m_tGraphID)->level_id()).name());
    return (dynamic_object);
}

CSE_Abstract* CALifeSimulatorBase::create(CSE_ALifeGroupAbstract* tpALifeGroupAbstract, CSE_ALifeDynamicObject* j)
{
    NET_Packet tNetPacket;
    LPCSTR S = pSettings->r_string(tpALifeGroupAbstract->base()->s_name, "monster_section");
    CSE_Abstract* l_tpAbstract = F_entity_Create(S);
    R_ASSERT2(l_tpAbstract, "Can't create entity.");
    CSE_ALifeDynamicObject* k = smart_cast<CSE_ALifeDynamicObject*>(l_tpAbstract);
    R_ASSERT2(k, "Non-ALife object in the 'game.spawn'");

    j->Spawn_Write(tNetPacket, TRUE);
    k->Spawn_Read(tNetPacket);
    tNetPacket.w_begin(M_UPDATE);
    j->UPDATE_Write(tNetPacket);
    u16 id;
    tNetPacket.r_begin(id);
    k->UPDATE_Read(tNetPacket);
    k->s_name = S;
    k->m_tSpawnID = j->m_tSpawnID;
    k->ID = server().PerformIDgen(0xffff);
    k->m_bDirectControl = false;
    k->m_bALifeControl = true;

    string256 s_name_replace;
    xr_strcpy(s_name_replace, k->s_name.c_str());
    if (k->ID < 1000)
        xr_strcat(s_name_replace, "0");
    if (k->ID < 100)
        xr_strcat(s_name_replace, "0");
    if (k->ID < 10)
        xr_strcat(s_name_replace, "0");
    string16 S1;
    xr_strcat(s_name_replace, xr_itoa(k->ID, S1, 10));
    k->set_name_replace(s_name_replace);

    register_object(k, true);
    k->spawn_supplies();
    k->on_spawn();
    return (k);
}

void CALifeSimulatorBase::create(CSE_ALifeDynamicObject*& i, CSE_ALifeDynamicObject* j, const _SPAWN_ID& tSpawnID)
{
    CSE_Abstract* tpSE_Abstract = F_entity_Create(j->s_name.c_str());
    R_ASSERT3(tpSE_Abstract, "Cannot find item with section", j->s_name.c_str());
    i = smart_cast<CSE_ALifeDynamicObject*>(tpSE_Abstract);
    R_ASSERT2(i, "Non-ALife object in the 'game.spawn'");

    NET_Packet tNetPacket;
    j->Spawn_Write(tNetPacket, TRUE);
    i->Spawn_Read(tNetPacket);
    tNetPacket.w_begin(M_UPDATE);
    j->UPDATE_Write(tNetPacket);
    u16 id;
    tNetPacket.r_begin(id);
    i->UPDATE_Read(tNetPacket);

    R_ASSERT3(!(i->used_ai_locations()) || (i->m_tNodeID != u32(-1)), "Invalid vertex for object ", i->name_replace());

    i->m_tSpawnID = tSpawnID;
    if (!graph().actor() && smart_cast<CSE_ALifeCreatureActor*>(i))
        i->ID = 0;
    else
        i->ID = server().PerformIDgen(0xffff);

    register_object(i, true);
    i->m_bALifeControl = true;

    CSE_ALifeMonsterAbstract* monster = smart_cast<CSE_ALifeMonsterAbstract*>(i);
    if (monster)
        graph().assign(monster);

    CSE_ALifeGroupAbstract* group = smart_cast<CSE_ALifeGroupAbstract*>(i);
    if (group)
    {
        group->m_tpMembers.resize(group->m_wCount);
        OBJECT_IT I = group->m_tpMembers.begin();
        OBJECT_IT E = group->m_tpMembers.end();
        for (; I != E; ++I)
        {
            CSE_Abstract* object = create(group, j);
            *I = object->ID;
        }
    }
    else
        i->spawn_supplies();

    i->on_spawn();
}

void CALifeSimulatorBase::create(CSE_ALifeObject* object)
{
    CSE_ALifeDynamicObject* dynamic_object = smart_cast<CSE_ALifeDynamicObject*>(object);
    if (!dynamic_object)
        return;

    if (!dynamic_object->can_save())
    {
        dynamic_object->m_bALifeControl = false;
        return;
    }
    VERIFY(dynamic_object->m_bOnline);

#ifdef DEBUG
//  Msg                         ("Creating object from client spawn
//[%d][%d][%s][%s]",dynamic_object->ID,dynamic_object->ID_Parent,dynamic_object->name(),dynamic_object->name_replace());
#endif

    if (0xffff != dynamic_object->ID_Parent)
    {
        u16 id = dynamic_object->ID_Parent;
        CSE_ALifeDynamicObject* parent = objects().object(id);
        VERIFY(parent);
        dynamic_object->m_tGraphID = parent->m_tGraphID;
        dynamic_object->o_Position = parent->o_Position;
        dynamic_object->m_tNodeID = parent->m_tNodeID;
        dynamic_object->ID_Parent = 0xffff;
        register_object(dynamic_object, true);
        dynamic_object->ID_Parent = id;
    }
    else
        register_object(dynamic_object, true);
}

void CALifeSimulatorBase::release(CSE_Abstract* abstract, bool alife_query)
{
#ifdef DEBUG
    if (psAI_Flags.test(aiALife))
    {
        Msg("[LSS] Releasing object [%s][%s][%d][%x]", abstract->name_replace(), abstract->s_name.c_str(), abstract->ID,
            smart_cast<void*>(abstract));
    }
#endif
    CSE_ALifeDynamicObject* object = objects().object(abstract->ID, true);
    if (!object)
    {
        // Already released - a second release() used to throw from the object registry. The window
        // for this got wider once destruction is postponed (see m_destruction_lock), so just say so
        // and leave: the object is out of every registry and its delete is already scheduled.
        Msg("! [GW] CALifeSimulator::release: object [%s] id=%u is not registered any more, ignored",
            abstract->name_replace(), u32(abstract->ID));
        return;
    }

    if (!object->children.empty())
    {
        u32 children_count = object->children.size();
        u32 bytes = children_count * sizeof(ALife::_OBJECT_ID);
        ALife::_OBJECT_ID* children = (ALife::_OBJECT_ID*)xr_alloca(bytes);
        CopyMemory(children, &*object->children.begin(), bytes);

        ALife::_OBJECT_ID* I = children;
        ALife::_OBJECT_ID* E = children + children_count;
        for (; I != E; ++I)
        {
            CSE_ALifeDynamicObject* child = objects().object(*I, true);
            if (!child)
                continue;

            release(child, alife_query);
        }
    }

    unregister_object(object, alife_query);

    object->m_bALifeControl = false;

    if (!alife_query)
        return;

    if (m_destruction_lock)
    {
        // Somebody up the stack (C++ update or the script frames it called into) may still be
        // holding this object - see lock_destruction(). It is unregistered already, only the
        // delete is postponed until the pass is over.
        if (std::find(m_deferred_destruction.begin(), m_deferred_destruction.end(), abstract) ==
            m_deferred_destruction.end())
            m_deferred_destruction.push_back(abstract);

        return;
    }

    server().entity_Destroy(abstract);
}

void CALifeSimulatorBase::append_item_vector(OBJECT_VECTOR& tObjectVector, ITEM_P_VECTOR& tItemList)
{
    OBJECT_IT I = tObjectVector.begin();
    OBJECT_IT E = tObjectVector.end();
    for (; I != E; ++I)
    {
        CSE_ALifeInventoryItem* l_tpALifeInventoryItem = smart_cast<CSE_ALifeInventoryItem*>(objects().object(*I));
        if (l_tpALifeInventoryItem)
            tItemList.push_back(l_tpALifeInventoryItem);
    }
}

void CALifeSimulatorBase::assign_death_position(CSE_ALifeCreatureAbstract* tpALifeCreatureAbstract,
    GameGraph::_GRAPH_ID tGraphID, CSE_ALifeSchedulable* tpALifeSchedulable)
{
    tpALifeCreatureAbstract->set_health(0.f);

    if (tpALifeSchedulable)
    {
        CSE_ALifeAnomalousZone* l_tpALifeAnomalousZone = smart_cast<CSE_ALifeAnomalousZone*>(tpALifeSchedulable);
        if (l_tpALifeAnomalousZone)
        {
            spawns().assign_artefact_position(l_tpALifeAnomalousZone, tpALifeCreatureAbstract);
            CSE_ALifeMonsterAbstract* l_tpALifeMonsterAbstract =
                smart_cast<CSE_ALifeMonsterAbstract*>(tpALifeCreatureAbstract);
            if (l_tpALifeMonsterAbstract)
                l_tpALifeMonsterAbstract->m_tPrevGraphID = l_tpALifeMonsterAbstract->m_tNextGraphID =
                    l_tpALifeMonsterAbstract->m_tGraphID;
            return;
        }
    }

    CGameGraph::const_spawn_iterator i, e;
    ai().game_graph().begin_spawn(tGraphID, i, e);
    VERIFY(e == i + ai().game_graph().vertex(tGraphID)->death_point_count());
    i += (e != i) ? random().random(s32(e - i)) : 0;
    tpALifeCreatureAbstract->m_tGraphID = tGraphID;
#ifdef DEBUG
    if (psAI_Flags.test(aiALife))
    {
        Msg("[LSS] Generated death position %s[%f][%f][%f] -> [%f][%f][%f] : [%d]",
            tpALifeCreatureAbstract->name_replace(), VPUSH(tpALifeCreatureAbstract->o_Position),
            VPUSH((*i).level_point()), (*i).level_vertex_id());
    }
#endif
    tpALifeCreatureAbstract->o_Position = (*i).level_point();
    tpALifeCreatureAbstract->m_tNodeID = (*i).level_vertex_id();
    R_ASSERT2((ai().game_graph().vertex(tGraphID)->level_id() != graph().level().level_id()) ||
            ai().level_graph().valid_vertex_id(tpALifeCreatureAbstract->m_tNodeID),
        "Invalid vertex");
    tpALifeCreatureAbstract->m_fDistance = (*i).distance();
    CSE_ALifeMonsterAbstract* l_tpALifeMonsterAbstract = smart_cast<CSE_ALifeMonsterAbstract*>(tpALifeCreatureAbstract);
    if (l_tpALifeMonsterAbstract)
        l_tpALifeMonsterAbstract->m_tPrevGraphID = l_tpALifeMonsterAbstract->m_tNextGraphID =
            l_tpALifeMonsterAbstract->m_tGraphID;
}

shared_str CALifeSimulatorBase::level_name() const
{
    return (ai().game_graph().header().level(ai().level_graph().level_id()).name());
}
