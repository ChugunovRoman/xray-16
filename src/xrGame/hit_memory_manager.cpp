////////////////////////////////////////////////////////////////////////////
//	Module 		: hit_memory_manager.cpp
//	Created 	: 02.10.2001
//  Modified 	: 19.11.2003
//	Author		: Dmitriy Iassenev
//	Description : Hit memory manager
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "addon_object_events.h"
#include "hit_memory_manager.h"
#include "sound_perception.h"
#include "memory_space_impl.h"
#include "CustomMonster.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrScriptEngine/script_callback_ex.h"
#include "script_game_object.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/stalker/ai_stalker_impl.h"
#include "game_object_space.h"
#include "xrEngine/profiler.h"
#include "client_spawn_manager.h"
#include "memory_manager.h"
#include "xrEngine/IGame_Persistent.h"
#include "xrEngine/xr_object_list.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "Level.h"
#include "lua_spike_probe.h"

#ifndef MASTER_GOLD
#include "Actor.h"
#include "ai_debug.h"
#include "xrEngine/xr_object_list.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#endif // MASTER_GOLD

struct CHitObjectPredicate
{
    const IGameObject* m_object;

    CHitObjectPredicate(const IGameObject* object) : m_object(object) {}
    bool operator()(const MemorySpace::CHitObject& hit_object) const
    {
        if (!m_object)
            return (!hit_object.m_object);

        if (!hit_object.m_object)
            return (false);

        const u16 hit_id = object_id(hit_object.m_object);
        const u16 rel_id = object_id(m_object);
        if (hit_id != u16(-1) && rel_id != u16(-1))
            return hit_id == rel_id;
        return hit_object.m_object == m_object;
    }
};

CHitMemoryManager::~CHitMemoryManager()
{
    clear_delayed_objects();

#ifdef USE_SELECTED_HIT
    xr_delete(m_selected_hit);
#endif
}

const CHitObject* CHitMemoryManager::hit(const CEntityAlive* object) const
{
    VERIFY(m_hits);
    HITS::const_iterator I = std::find_if(m_hits->begin(), m_hits->end(), CHitObjectPredicate(object));
    if (m_hits->end() != I)
        return (&*I);

    return (0);
}

void CHitMemoryManager::add(const CEntityAlive* entity_alive) { add(0, Fvector().set(0, 0, 1), entity_alive, 0); }
void CHitMemoryManager::Load(LPCSTR section) {}
void CHitMemoryManager::reinit()
{
    m_hits = 0;
    m_last_hit_object_id = ALife::_OBJECT_ID(-1);
    m_last_hit_time = 0;
}

void CHitMemoryManager::reload(LPCSTR section)
{
#ifdef USE_SELECTED_HIT
    xr_delete(m_selected_hit);
#endif
    m_max_hit_count = READ_IF_EXISTS(pSettings, r_s32, section, "DynamicHitCount", 1);
}

void CHitMemoryManager::add(float amount, const Fvector& vLocalDir, const IGameObject* who, s16 element)
{
    add_impl(amount, vLocalDir, who, element, nullptr);
}

void CHitMemoryManager::add_impl(float amount, const Fvector& vLocalDir, const IGameObject* who, s16 element,
    const SoundPerception::Plan* plan)
{
#ifndef MASTER_GOLD
    if (who && smart_cast<CActor const*>(who) && psAI_Flags.test(aiIgnoreActor))
        return;
#endif // MASTER_GOLD

    VERIFY(m_hits);
    if (!object().g_Alive())
        return;

    if (who && (m_object->ID() == who->ID()))
        return;

    if (who && !fis_zero(amount))
    {
        m_last_hit_object_id = who->ID();
        m_last_hit_time = Device.dwTimeGlobal;
    }

    {
        PERF_SCOPE(hit_lua_binder); // 30-game-events.md
        auto& hit_callback = object().callback(GameObject::eHit);
        // npc_perf_lua_spike_us > 0: a call over the threshold goes to the log ("binder_cb")
        lua_State* spike_lua =
            gw::lua_spike::Enabled() && hit_callback ? hit_callback.functor().interpreter() : nullptr;
        gw::lua_spike::Probe spike(spike_lua, gw::lua_spike::ECategory::BinderCallback);
        hit_callback(m_object->lua_game_object(), amount, vLocalDir,
            smart_cast<const CGameObject*>(who)->lua_game_object(), element);
        if (spike.Finish())
        {
            hit_callback.functor().push(spike_lua);
            spike.Report("hit", m_object->ID(), who ? who->ID() : gw::lua_spike::kNoId, true);
        }
    }
    {
        PERF_SCOPE(hit_bus); // 30-game-events.md
        gw::addons::objevents::ObjectHit(m_object, amount, vLocalDir, who, element);
    }

    Fvector direction;
    m_object->XFORM().transform_dir(direction, vLocalDir);

    const CEntityAlive* entity_alive = smart_cast<const CEntityAlive*>(who);
    if (!entity_alive || (m_object->tfGetRelationType(entity_alive) == ALife::eRelationTypeFriend))
        return;

    // Validate the hit placement after Lua and the event bus, never before them.
    if (!m_hits || (plan && SoundPerception::StoreHit(plan, *this, entity_alive)))
        return;

    MemorySpace::note_candidate_write();
    HITS::iterator J = std::find(m_hits->begin(), m_hits->end(), object_id(who));
    if (m_hits->end() == J)
    {
        CHitObject hit_object;

        hit_object.fill(entity_alive, m_object,
            !m_stalker ? squad_mask_type(-1) : m_stalker->agent_manager().member().mask(m_stalker));

#ifdef USE_FIRST_GAME_TIME
        hit_object.m_first_game_time = Level().GetGameTime();
#endif
#ifdef USE_FIRST_LEVEL_TIME
        hit_object.m_first_level_time = Device.dwTimeGlobal;
#endif
        hit_object.m_amount = amount;

        if (m_max_hit_count <= m_hits->size())
        {
            HITS::iterator I = std::min_element(m_hits->begin(), m_hits->end(), SLevelTimePredicate<CEntityAlive>());
            VERIFY(m_hits->end() != I);
            SoundPerception::Replace(*m_hits, *I, hit_object);
        }
        else
            SoundPerception::Append(*m_hits, hit_object);
    }
    else
    {
        (*J).fill(entity_alive, m_object,
            (!m_stalker ? (*J).m_squad_mask.get() :
                          ((*J).m_squad_mask.get() | m_stalker->agent_manager().member().mask(m_stalker))));
        (*J).m_amount = _max(amount, (*J).m_amount);
        SoundPerception::Changed(*m_hits, *J);
    }
}

void CHitMemoryManager::add(const CHitObject& _hit_object)
{
#ifndef MASTER_GOLD
    if (_hit_object.m_object && smart_cast<CActor const*>(_hit_object.m_object) && psAI_Flags.test(aiIgnoreActor))
        return;
#endif // MASTER_GOLD

    VERIFY(m_hits);
    if (!object().g_Alive())
        return;

    CHitObject hit_object = _hit_object;
    hit_object.m_squad_mask.set(
        !m_stalker ? squad_mask_type(-1) : m_stalker->agent_manager().member().mask(m_stalker), TRUE);

    const CEntityAlive* entity_alive = hit_object.m_object;
    MemorySpace::note_candidate_write();
    HITS::iterator J = std::find(m_hits->begin(), m_hits->end(), object_id(entity_alive));
    if (m_hits->end() == J)
    {
        if (m_max_hit_count <= m_hits->size())
        {
            HITS::iterator I = std::min_element(m_hits->begin(), m_hits->end(), SLevelTimePredicate<CEntityAlive>());
            VERIFY(m_hits->end() != I);
            SoundPerception::Replace(*m_hits, *I, hit_object);
        }
        else
            SoundPerception::Append(*m_hits, hit_object);
    }
    else
    {
        hit_object.m_squad_mask.assign(hit_object.m_squad_mask.get() | (*J).m_squad_mask.get());
        SoundPerception::Replace(*m_hits, *J, hit_object);
    }
}

void CHitMemoryManager::update()
{
    START_PROFILE("Memory Manager/hits::update")

    clear_delayed_objects();

    // The list belongs to the group: null while the NPC is not registered in one (see CVisualMemoryManager::update)
    if (!m_hits)
    {
        static std::atomic_bool s_reported{false};
        if (!s_reported.exchange(true, std::memory_order_relaxed))
            Msg("! [GW] hit memory update of [%s] without a squad list (not registered in a group), skipped",
                m_object ? m_object->cName().c_str() : "?");
        return;
    }
    SoundPerception::EraseIf(*m_hits, [](const CHitObject& object)
    {
        VERIFY(object.m_object);
        return !object.m_object || !!object.m_object->getDestroy() || object.m_object->H_Parent();
    });

#ifdef USE_SELECTED_HIT
    xr_delete(m_selected_hit);
    u32 level_time = 0;
    HITS::const_iterator I = m_hits->begin();
    HITS::const_iterator E = m_hits->end();
    for (; I != E; ++I)
    {
        if ((*I).m_level_time > level_time)
        {
            xr_delete(m_selected_hit);
            m_selected_hit = xr_new<CHitObject>(*I);
            level_time = (*I).m_level_time;
        }
    }
#endif
    STOP_PROFILE
}

void CHitMemoryManager::enable(const IGameObject* object, bool enable)
{
    HITS::iterator J = std::find(m_hits->begin(), m_hits->end(), object_id(object));
    if (J == m_hits->end())
        return;

    MemorySpace::note_candidate_write();
    (*J).m_enabled = enable;
}

void CHitMemoryManager::remove(const MemorySpace::CHitObject* hit_object)
{
    HITS::iterator I = std::find_if(m_hits->begin(), m_hits->end(), [&](const MemorySpace::CHitObject& object)
    {
        return hit_object == &object;
    });
    if (I != m_hits->end())
        SoundPerception::Erase(*m_hits, I);
}

void CHitMemoryManager::remove_links(IGameObject* object)
{
    if (!object)
        return;

    if (m_last_hit_object_id == object->ID())
    {
        m_last_hit_object_id = ALife::_OBJECT_ID(-1);
        m_last_hit_time = 0;
    }

    // Group-owned list, null for a member outside any group - see CVisualMemoryManager::remove_links.
    if (m_hits)
    {
        // P17: cleaned of the whole batch by the first member, see CVisualMemoryManager::remove_links.
        // Same match as CHitObjectPredicate: by ID, by pointer when the ID cannot be read.
        const RelcaseBatch* batch = g_pGameLevel ? g_pGameLevel->Objects.relcase_batch() : nullptr;
        if (batch && batch->contains(object))
        {
            if (g_pGameLevel->Objects.relcase_first_visit(m_hits))
            {
                PERF_INC(relcase_shared_purges);
                PERF_ADD(relcase_shared_items, m_hits->size());
                SoundPerception::EraseIf(*m_hits,
                    [batch](const MemorySpace::CHitObject& hit_object)
                    {
                        if (!hit_object.m_object)
                            return false;
                        const u16 id = object_id(hit_object.m_object);
                        if (id != u16(-1))
                            return batch->contains_id(id);
                        return batch->contains(hit_object.m_object);
                    });
            }
            else
                PERF_INC(relcase_shared_skips);
        }
        else
        {
            PERF_ADD(relcase_shared_items, m_hits->size());
            HITS::iterator I = std::find_if(m_hits->begin(), m_hits->end(), CHitObjectPredicate(object));
            if (I != m_hits->end())
                SoundPerception::Erase(*m_hits, I);
        }
    }

#ifdef USE_SELECTED_HIT
    if (!m_selected_hit)
        return;

    if (!m_selected_hit->m_object)
        return;

    {
        const IGameObject* const ho = m_selected_hit->m_object;
        const u16 sel_id = object_id(ho);
        const u16 obj_id = object_id(object);
        const bool match =
            (sel_id != u16(-1) && obj_id != u16(-1)) ? (sel_id == obj_id) : (ho == object);
        if (!match)
            return;
    }

    xr_delete(m_selected_hit);
#endif
}

// R1 (32-frame-spikes.md), inside the relcase pass of CObjectList only: as remove_links for
// every object of the batch (see CSoundMemoryManager::remove_links_batch).
void CHitMemoryManager::remove_links_batch(const RelcaseBatch& batch)
{
    if (batch.contains_id(m_last_hit_object_id))
    {
        m_last_hit_object_id = ALife::_OBJECT_ID(-1);
        m_last_hit_time = 0;
    }

    if (m_hits)
    {
        if (g_pGameLevel->Objects.relcase_first_visit(m_hits))
        {
            PERF_INC(relcase_shared_purges);
            PERF_ADD(relcase_shared_items, m_hits->size());
            SoundPerception::EraseIf(*m_hits,
                [&batch](const MemorySpace::CHitObject& hit_object)
                {
                    if (!hit_object.m_object)
                        return false;
                    const u16 id = object_id(hit_object.m_object);
                    if (id != u16(-1))
                        return batch.contains_id(id);
                    return batch.contains(hit_object.m_object);
                });
        }
        else
            PERF_INC(relcase_shared_skips);
    }

#ifdef USE_SELECTED_HIT
    if (!m_selected_hit || !m_selected_hit->m_object)
        return;
    const IGameObject* const ho = m_selected_hit->m_object;
    const u16 sel_id = object_id(ho);
    if (sel_id != u16(-1) ? batch.contains_id(sel_id) : batch.contains(ho))
        xr_delete(m_selected_hit);
#endif
}

void CHitMemoryManager::save(NET_Packet& packet) const
{
    if (!m_object->g_Alive())
        return;

    packet.w_u8((u8)objects().size());

    HITS::const_iterator I = objects().begin();
    HITS::const_iterator E = objects().end();
    for (; I != E; ++I)
    {
        VERIFY((*I).m_object);
        packet.w_u16((*I).m_object->ID());
        // object params
        packet.w_u32((*I).m_object_params.m_level_vertex_id);
        packet.w_vec3((*I).m_object_params.m_position);
#ifdef USE_ORIENTATION
        packet.w_float((*I).m_object_params.m_orientation.yaw);
        packet.w_float((*I).m_object_params.m_orientation.pitch);
        packet.w_float((*I).m_object_params.m_orientation.roll);
#endif // USE_ORIENTATION
        // self params
        packet.w_u32((*I).m_self_params.m_level_vertex_id);
        packet.w_vec3((*I).m_self_params.m_position);
#ifdef USE_ORIENTATION
        packet.w_float((*I).m_self_params.m_orientation.yaw);
        packet.w_float((*I).m_self_params.m_orientation.pitch);
        packet.w_float((*I).m_self_params.m_orientation.roll);
#endif // USE_ORIENTATION
#ifdef USE_LEVEL_TIME
        packet.w_u32((Device.dwTimeGlobal >= (*I).m_level_time) ? (Device.dwTimeGlobal - (*I).m_level_time) : 0);
#endif // USE_LAST_LEVEL_TIME
#ifdef USE_LEVEL_TIME
        packet.w_u32((Device.dwTimeGlobal >= (*I).m_level_time) ? (Device.dwTimeGlobal - (*I).m_last_level_time) : 0);
#endif // USE_LAST_LEVEL_TIME
#ifdef USE_FIRST_LEVEL_TIME
        packet.w_u32((Device.dwTimeGlobal >= (*I).m_level_time) ? (Device.dwTimeGlobal - (*I).m_first_level_time) : 0);
#endif // USE_FIRST_LEVEL_TIME
        packet.w_vec3((*I).m_direction);
        packet.w_u16((*I).m_bone_index);
        packet.w_float((*I).m_amount);
    }
}

void CHitMemoryManager::load(IReader& packet)
{
    if (!m_object->g_Alive())
        return;

    typedef CClientSpawnManager::CALLBACK_TYPE CALLBACK_TYPE;
    CALLBACK_TYPE callback;
    callback.bind(&m_object->memory(), &CMemoryManager::on_requested_spawn);

    int count = packet.r_u8();
    for (int i = 0; i < count; ++i)
    {
        CDelayedHitObject delayed_object;
        delayed_object.m_object_id = packet.r_u16();

        CHitObject& object = delayed_object.m_hit_object;
        object.set_object(smart_cast<CEntityAlive*>(Level().Objects.net_Find(delayed_object.m_object_id)));
        // object params
        object.m_object_params.m_level_vertex_id = packet.r_u32();
        packet.r_fvector3(object.m_object_params.m_position);
#ifdef USE_ORIENTATION
        packet.r_float(object.m_object_params.m_orientation.yaw);
        packet.r_float(object.m_object_params.m_orientation.pitch);
        packet.r_float(object.m_object_params.m_orientation.roll);
#endif
        // self params
        object.m_self_params.m_level_vertex_id = packet.r_u32();
        packet.r_fvector3(object.m_self_params.m_position);
#ifdef USE_ORIENTATION
        packet.r_float(object.m_self_params.m_orientation.yaw);
        packet.r_float(object.m_self_params.m_orientation.pitch);
        packet.r_float(object.m_self_params.m_orientation.roll);
#endif
#ifdef USE_LEVEL_TIME
        VERIFY(Device.dwTimeGlobal >= object.m_level_time);
        object.m_level_time = packet.r_u32();
        object.m_level_time = Device.dwTimeGlobal - object.m_level_time;
#endif // USE_LEVEL_TIME
#ifdef USE_LAST_LEVEL_TIME
        VERIFY(Device.dwTimeGlobal >= object.m_last_level_time);
        object.m_last_level_time = packet.r_u32();
        object.m_last_level_time = Device.dwTimeGlobal - object.m_last_level_time;
#endif // USE_LAST_LEVEL_TIME
#ifdef USE_FIRST_LEVEL_TIME
        VERIFY(Device.dwTimeGlobal >= (*I).m_first_level_time);
        object.m_first_level_time = packet.r_u32();
        object.m_first_level_time = Device.dwTimeGlobal - object.m_first_level_time;
#endif // USE_FIRST_LEVEL_TIME
        packet.r_fvector3(object.m_direction);
        object.m_bone_index = packet.r_u16();
        object.m_amount = packet.r_float();

        if (object.m_object)
        {
            add(object);
            continue;
        }

        m_delayed_objects.push_back(delayed_object);

        const CClientSpawnManager::CSpawnCallback* spawn_callback =
            Level().client_spawn_manager().callback(delayed_object.m_object_id, m_object->ID());
        if (!spawn_callback || !spawn_callback->m_object_callback)
            if (!GEnv.isDedicatedServer)
                Level().client_spawn_manager().add(delayed_object.m_object_id, m_object->ID(), callback);
#ifdef DEBUG
            else
            {
                if (spawn_callback && spawn_callback->m_object_callback)
                {
                    VERIFY(spawn_callback->m_object_callback == callback);
                }
            }
#endif // DEBUG
    }
}

void CHitMemoryManager::clear_delayed_objects()
{
    if (m_delayed_objects.empty())
        return;

    CClientSpawnManager& manager = Level().client_spawn_manager();
    DELAYED_HIT_OBJECTS::const_iterator I = m_delayed_objects.begin();
    DELAYED_HIT_OBJECTS::const_iterator E = m_delayed_objects.end();
    for (; I != E; ++I)
        if (manager.callback((*I).m_object_id, m_object->ID()))
            manager.remove((*I).m_object_id, m_object->ID());

    m_delayed_objects.clear();
}

void CHitMemoryManager::on_requested_spawn(IGameObject* object)
{
    DELAYED_HIT_OBJECTS::iterator I = m_delayed_objects.begin();
    DELAYED_HIT_OBJECTS::iterator E = m_delayed_objects.end();
    for (; I != E; ++I)
    {
        if ((*I).m_object_id != object->ID())
            continue;

        if (m_object->g_Alive())
        {
            (*I).m_hit_object.set_object(smart_cast<CEntityAlive*>(object));
            VERIFY((*I).m_hit_object.m_object);
            add((*I).m_hit_object);
        }

        m_delayed_objects.erase(I);
        return;
    }
}
