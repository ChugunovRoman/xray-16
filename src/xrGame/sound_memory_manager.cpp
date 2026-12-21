////////////////////////////////////////////////////////////////////////////
//	Module 		: sound_memory_manager.cpp
//	Created 	: 02.10.2001
//  Modified 	: 19.11.2003
//	Author		: Dmitriy Iassenev
//	Description : Sound memory manager
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
#include <xmmintrin.h>
#endif
#include "sound_memory_manager.h"
#include "sound_perception.h"
#include "memory_manager.h"
#include "hit_memory_manager.h"
#include "visual_memory_manager.h"
#include "enemy_manager.h"
#include "memory_space_impl.h"
#include "CustomMonster.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "xrAICore/Navigation/level_graph.h"
#include "sound_user_data_visitor.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "ai/stalker/ai_stalker.h"
#include "xrEngine/xr_object_list.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "ai/stalker/ai_stalker_impl.h"
#include "xrEngine/profiler.h"
#include "client_spawn_manager.h"
#include "memory_manager.h"
#include "xrEngine/IGame_Persistent.h"
#include "Actor.h"

#ifndef MASTER_GOLD
#include "ai_debug.h"
#endif // MASTER_GOLD

#define SILENCE
//#define SAVE_OWN_SOUNDS
//#define SAVE_OWN_ITEM_SOUNDS
#define SAVE_NON_ALIVE_OBJECT_SOUNDS
#define SAVE_FRIEND_ITEM_SOUNDS
#define SAVE_FRIEND_SOUNDS
//#define SAVE_VISIBLE_OBJECT_SOUNDS

const float COMBAT_SOUND_PERCEIVE_RADIUS_SQR = _sqr(5.f);

CSoundMemoryManager::~CSoundMemoryManager()
{
    clear_delayed_objects();
#ifdef USE_SELECTED_SOUND
    xr_delete(m_selected_sound);
#endif
}

void CSoundMemoryManager::Load(LPCSTR section) {}
void CSoundMemoryManager::reinit()
{
    SoundPerception::Invalidate(*this);
    m_sounds = 0;
    m_priorities.clear();
    m_last_sound_time = 0;
    m_sound_threshold = m_min_sound_threshold;
    VERIFY(_valid(m_sound_threshold));
#ifdef USE_SELECTED_SOUND
    xr_delete(m_selected_sound);
#endif
}

void CSoundMemoryManager::reload(LPCSTR section)
{
    SoundPerception::Invalidate(*this);
    m_max_sound_count = READ_IF_EXISTS(pSettings, r_s32, section, "DynamicSoundsCount", 1);
    m_min_sound_threshold = READ_IF_EXISTS(pSettings, r_float, section, "sound_threshold", 0.05f);
    m_self_sound_factor = READ_IF_EXISTS(pSettings, r_float, section, "self_sound_factor", 0.f);
    m_sound_decrease_quant = READ_IF_EXISTS(pSettings, r_u32, section, "self_decrease_quant", 250);
    m_decrease_factor = READ_IF_EXISTS(pSettings, r_float, section, "self_decrease_factor", .95f);

    LPCSTR sound_perceive_section = READ_IF_EXISTS(pSettings, r_string, section, "sound_perceive_section", section);
    m_weapon_factor = READ_IF_EXISTS(pSettings, r_float, sound_perceive_section, "weapon", 10.f);
    m_item_factor = READ_IF_EXISTS(pSettings, r_float, sound_perceive_section, "item", 1.f);
    m_npc_factor = READ_IF_EXISTS(pSettings, r_float, sound_perceive_section, "npc", 1.f);
    m_anomaly_factor = READ_IF_EXISTS(pSettings, r_float, sound_perceive_section, "anomaly", 1.f);
    m_world_factor = READ_IF_EXISTS(pSettings, r_float, sound_perceive_section, "world", 1.f);
}

namespace SoundDecay
{
static float Exponent(u32 elapsed, u32 quant, float factor)
{
    return !elapsed && quant && factor > 0.f && std::isfinite(factor)
        ? 1.f
        : std::exp(float(elapsed) / float(quant) * std::log(factor));
}

// Predict the common decay for listeners last updated on recent frames. The threshold
// itself, the per-sound multiplier and all changes made by callbacks stay on the owner.
constexpr u32 capacity = 16;
struct History
{
    u32 times[capacity]{};
    u32 count = 0;
    u32 quant = 0;
    float factor = 0.f;
};
static History history, snapshot;
static float results[capacity];
static u32 timestamp;
static bool enabled, verify, stats, need_sample;
static u32 used, missed;

void Capture(u32 now)
{
    snapshot = history;
    timestamp = now;
}

void Compute()
{
    if (snapshot.quant)
        for (u32 i = 0; i < snapshot.count; ++i)
            results[i] = Exponent(timestamp - snapshot.times[i], snapshot.quant, snapshot.factor);
}

void Use(bool ready, bool check, bool trace, u32& hits, u32& misses)
{
    hits = used;
    misses = missed;
    used = missed = 0;
    enabled = ready;
    need_sample = ready;
    verify = check;
    stats = trace;
    // Track all dispatch timestamps, including small batches and serial trials.
    // Only the owner writes history. The worker has a separate copy.
    const u32 now = Device.dwTimeGlobal;
    if (!history.count || history.times[0] != now)
    {
        history.count = std::min(capacity, history.count + 1);
        std::move_backward(history.times, history.times + history.count - 1, history.times + history.count);
        history.times[0] = now;
    }
}

static float Lookup(u32 now, u32 last, u32 quant, float factor)
{
    if (need_sample && quant && factor > 0.f && std::isfinite(factor))
    {
        history.quant = quant;
        history.factor = factor;
        need_sample = false;
    }
    if (snapshot.quant && quant == snapshot.quant && factor == snapshot.factor && now == timestamp)
    {
        for (u32 i = 0; i < snapshot.count; ++i)
        {
            if (snapshot.times[i] != last)
                continue;
            if (stats)
                ++used;
            if (verify)
            {
                const float exact = Exponent(now - last, quant, factor);
                if (std::memcmp(&exact, &results[i], sizeof(float)) != 0)
                {
                    Msg("! [sound_job] decay mismatch frame=%u errors=1", Device.dwFrame);
                    return exact;
                }
            }
            return results[i];
        }
    }
    if (stats)
        ++missed;
    return Exponent(now - last, quant, factor);
}
} // namespace SoundDecay

float CSoundMemoryManager::decayed_threshold() const
{
    VERIFY(_valid(m_self_sound_factor));
    VERIFY(_valid(m_sound_threshold));
    VERIFY(_valid(m_min_sound_threshold));
    VERIFY(!fis_zero(m_decrease_factor));
    VERIFY(m_sound_decrease_quant);
    // t = std::max(t*f^((tc - tl)/tq),min_threshold)

    // Deliveries to one listener often share a timestamp. Only the time decay is unity then.
    // Keep the per-sound multiplier and clamp, including for repeated shots in the same frame.
    const u32 elapsed = Device.dwTimeGlobal - m_last_sound_time;
    const float exponent = SoundDecay::enabled && elapsed
        ? SoundDecay::Lookup(Device.dwTimeGlobal, m_last_sound_time, m_sound_decrease_quant, m_decrease_factor)
        : SoundDecay::Exponent(elapsed, m_sound_decrease_quant, m_decrease_factor);

    const float threshold = std::max(m_self_sound_factor * m_sound_threshold * exponent, m_min_sound_threshold);
    VERIFY(_valid(threshold));
    return threshold;
}

IC u32 CSoundMemoryManager::priority(const MemorySpace::CSoundObject& sound) const
{
    u32 priority = u32(-1);
    for (const auto [type, prio] : m_priorities)
        if ((prio < priority) && (type & sound.m_sound_type) == type)
            priority = prio;

    return (priority);
}

void CSoundMemoryManager::enable(const IGameObject* object, bool enable)
{
    xr_vector<CSoundObject>::iterator J = std::find(m_sounds->begin(), m_sounds->end(), object_id(object));
    if (J == m_sounds->end())
        return;
    MemorySpace::note_candidate_write();
    (*J).m_enabled = enable;
}

IC bool is_sound_type(int s, const ESoundTypes& t) { return ((s & t) == t); }
float CSoundMemoryManager::perceived_power(int sound_type, float sound_power) const
{
    VERIFY(_valid(sound_power));
    if (is_sound_type(sound_type, SOUND_TYPE_WEAPON))
        sound_power *= m_weapon_factor;

    VERIFY(_valid(sound_power));
    if (is_sound_type(sound_type, SOUND_TYPE_ITEM))
        sound_power *= m_item_factor;

    VERIFY(_valid(sound_power));
    if (is_sound_type(sound_type, SOUND_TYPE_MONSTER))
        sound_power *= m_npc_factor;

    VERIFY(_valid(sound_power));
    if (is_sound_type(sound_type, SOUND_TYPE_ANOMALY))
        sound_power *= m_anomaly_factor;

    VERIFY(_valid(sound_power));
    if (is_sound_type(sound_type, SOUND_TYPE_WORLD))
        sound_power *= m_world_factor;

    VERIFY(_valid(sound_power));
    return sound_power;
}

void CSoundMemoryManager::feel_sound_new(
    IGameObject* object, int sound_type, CSound_UserDataPtr user_data, const Fvector& position, float sound_power)
{
    // 24-critical-path.md, G3: where the ~1.3 us of a delivery go (with npc/sound/t_callback, t_add, t_visible inside;
    // the rest of game/sound_dispatch is the dispatch loop, CCustomMonster::feel_sound_new and npc/sound/filter)
    PERF_SCOPE(npc_sound_t_memory);
#ifndef MASTER_GOLD
    if (object && smart_cast<CActor*>(object) && psAI_Flags.test(aiIgnoreActor))
        return;
#endif // MASTER_GOLD

    VERIFY(_valid(sound_power));
    if (!m_sounds)
        return;

#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
    // Warm up the squad lists and the threshold while the visitor and callback run.
    _mm_prefetch(reinterpret_cast<const char*>(m_sounds), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(&m_object->memory().visual()), _MM_HINT_T0);
    _mm_prefetch(reinterpret_cast<const char*>(&m_sound_threshold), _MM_HINT_T0);
#endif

    const auto* plan = SoundPerception::Enabled()
        ? SoundPerception::Find(*this, object, sound_type, sound_power) : nullptr;
    if (!plan && SoundPerception::Enabled())
        SoundPerception::Flush();
    if (user_data)
    {
        PERF_SCOPE(npc_sound_t_visitor); // 26-framemove-game-next.md: the rest of t_memory
        user_data->accept(m_visitor);
    }

    IGameObject* self = m_object;
    VERIFY(self);
#ifndef SILENCE
    Msg("%s (%d) - sound type %x from %s at %d in (%.2f,%.2f,%.2f) with power %.2f", *self->cName(),
        Device.dwTimeGlobal, sound_type, object ? *object->cName() : "world", Device.dwTimeGlobal, position.x,
        position.y, position.z, sound_power);
#endif

    VERIFY(_valid(m_sound_threshold));
    // gwd_skills (spec.md A17): the noise multiplier of the actor - its steps and the sounds of its items, not its shots
    const bool actor_noise = g_actor && object && !is_sound_type(sound_type, SOUND_TYPE_WEAPON_SHOOTING) &&
        (object == g_actor || object->H_Parent() == g_actor);
    const float noise = actor_noise ? g_actor->GwFactor(CActor::gwafNoise) : 1.f;
    if ((!plan || !SoundPerception::CallbackPower(plan, noise, sound_power)) && actor_noise)
        sound_power *= noise;
    {
        PERF_SCOPE(npc_sound_t_callback); // the hear callback queue (CScriptEntity::sound_callback)
        m_object->sound_callback(object, sound_type, position, sound_power);
    }
    VERIFY(_valid(m_sound_threshold));

#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
    // The squad can be detached. Re-read the lists here and keep no pointers across callbacks.
    if (m_sounds && !m_sounds->empty())
        _mm_prefetch(reinterpret_cast<const char*>(m_sounds->data()), _MM_HINT_T0);
    const auto& visual = m_object->memory().visual();
    if (visual.has_objects() && !visual.objects().empty())
        _mm_prefetch(reinterpret_cast<const char*>(visual.objects().data()), _MM_HINT_T0);
#endif

    CEntityAlive* entity_alive = m_object;
    if (!plan || !entity_alive->g_Alive() || !SoundPerception::Threshold(plan, *this, sound_power))
    {
        m_sound_threshold = decayed_threshold();
        if (!entity_alive->g_Alive())
        {
            SoundPerception::HearingChanged(*this);
            return;
        }

        sound_power = perceived_power(sound_type, sound_power);
    }
    if (sound_power >= m_sound_threshold)
    {
        if (is_sound_type(sound_type, SOUND_TYPE_WEAPON_SHOOTING))
        {
            // this is fake!
            CEntityAlive* _entity_alive = smart_cast<CEntityAlive*>(object);
            if (_entity_alive && (self->ID() != _entity_alive->ID()) &&
                (_entity_alive->g_Team() != entity_alive->g_Team()))
            {
                // The hit callback and the event bus may read or change any
                // squad. Publish all preceding writes before entering either.
                if (SoundPerception::Enabled())
                    SoundPerception::Flush();
                PERF_SCOPE(npc_sound_t_hit_add);
                m_object->memory().hit().add_impl(0, Fvector().set(0, 0, 1), _entity_alive, 0, plan);
            }
        }
        // A selected enemy suppresses only sounds with no source object.
        // A hit callback can detach the listener from its group.
        if (m_sounds && (object || !m_stalker || !m_stalker->memory().enemy().selected()))
        {
            if (!plan || !SoundPerception::StoreSound(plan, *this, object, sound_type, position, sound_power))
                add(object, sound_type, position, sound_power);
        }
    }
    else
    {
        // 22-game-thread.md, step 2: a delivery too quiet for the sound memory (it only reaches the hear callbacks)
        PERF_INC(npc_sound_below_threshold);
    }

    m_last_sound_time = Device.dwTimeGlobal;
    VERIFY(_valid(m_sound_threshold));
    m_sound_threshold = _max(m_sound_threshold, sound_power);
    SoundPerception::HearingChanged(*this);
    VERIFY(_valid(m_sound_threshold));
}

void CSoundMemoryManager::add(const CSoundObject& sound_object, bool check_for_existance)
{
    if (check_for_existance)
    {
        if (m_sounds->end() != std::find(m_sounds->begin(), m_sounds->end(), object_id(sound_object.m_object)))
            return;
    }

    MemorySpace::note_candidate_write();
    VERIFY(m_max_sound_count);
    if (m_max_sound_count <= m_sounds->size())
    {
        xr_vector<CSoundObject>::iterator I =
            std::min_element(m_sounds->begin(), m_sounds->end(), SLevelTimePredicate<CGameObject>());
        VERIFY(m_sounds->end() != I);
        SoundPerception::Replace(*m_sounds, *I, sound_object);
    }
    else
        SoundPerception::Append(*m_sounds, sound_object);
}

void CSoundMemoryManager::add(const IGameObject* object, int sound_type, const Fvector& position, float sound_power)
{
    PERF_SCOPE(npc_sound_t_add); // 24-critical-path.md, G3: the sound memory part of a delivery
#ifndef SAVE_OWN_SOUNDS
    // we do not want to save our own sounds
    if (object && (m_object->ID() == object->ID()))
        return;
#endif

#ifndef SAVE_OWN_ITEM_SOUNDS
    // we do not want to save the sounds which was from the items we own
    if (object && object->H_Parent() && (object->H_Parent()->ID() == m_object->ID()))
        return;
#endif

#ifndef SAVE_NON_ALIVE_OBJECT_SOUNDS
    // we do not want to save sounds from the non-alive objects (?!)
    if (object && !m_object->memory().enemy().selected() && !smart_cast<const CEntityAlive*>(object))
        return;
#endif

#ifndef SAVE_FRIEND_ITEM_SOUNDS
    // we do not want to save sounds from the teammates items
    CEntityAlive* me = m_object;
    if (object && object->H_Parent() &&
        (me->tfGetRelationType(smart_cast<const CEntityAlive*>(object->H_Parent())) == ALife::eRelationTypeFriend))
        return;
#endif

#ifndef SAVE_FRIEND_SOUNDS
    const CEntityAlive* entity_alive = smart_cast<const CEntityAlive*>(object);
    // we do not want to save sounds from the teammates
    if (entity_alive && me && (me->tfGetRelationType(entity_alive) == ALife::eRelationTypeFriend))
        return;
#endif

#ifndef SAVE_VISIBLE_OBJECT_SOUNDS
#ifdef SAVE_FRIEND_SOUNDS
    const CEntityAlive* entity_alive = smart_cast<const CEntityAlive*>(object);
#endif
    // we do not save sounds from the objects we see (?!)
    bool seen;
    {
        PERF_SCOPE(npc_sound_t_visible); // 24-critical-path.md, G3: a linear search in the visual memory
        seen = m_object->memory().visual().visible_now(entity_alive);
    }
    if (seen)
        return;
#endif

    const CGameObject* game_object = smart_cast<const CGameObject*>(object);
    if (!game_object && object)
        return;

    const CGameObject* self = m_object;

    xr_vector<CSoundObject>::iterator J = std::find(m_sounds->begin(), m_sounds->end(), object_id(object));
    if (m_sounds->end() == J)
    {
        CSoundObject sound_object;

        sound_object.fill(game_object, self, ESoundTypes(sound_type), sound_power,
            !m_stalker ? squad_mask_type(-1) : m_stalker->agent_manager().member().mask(m_stalker));
        if (!game_object)
            sound_object.m_object_params.m_position = position;
#ifdef USE_FIRST_GAME_TIME
        sound_object.m_first_game_time = Level().GetGameTime();
#endif
#ifdef USE_FIRST_LEVEL_TIME
        sound_object.m_first_level_time = Device.dwTimeGlobal;
#endif
        add(sound_object);
    }
    else
    {
        MemorySpace::note_candidate_write();
        (*J).fill(game_object, self, ESoundTypes(sound_type), sound_power,
            (!m_stalker ? (*J).m_squad_mask.get() :
                          ((*J).m_squad_mask.get() | m_stalker->agent_manager().member().mask(m_stalker))));
        if (!game_object)
            (*J).m_object_params.m_position = position;
        SoundPerception::Changed(*m_sounds, *J);
    }
}

void CSoundMemoryManager::update()
{
    START_PROFILE("Memory Manager/sounds::update")

    clear_delayed_objects();

    // The list belongs to the group: null while the NPC is not registered in one (see CVisualMemoryManager::update)
    if (!m_sounds)
    {
        static std::atomic_bool s_reported{false};
        if (!s_reported.exchange(true, std::memory_order_relaxed))
            Msg("! [GW] sound memory update of [%s] without a squad list (not registered in a group), skipped",
                m_object ? m_object->cName().c_str() : "?");
        return;
    }
    SoundPerception::EraseIf(*m_sounds, [](const CSoundObject& object)
    {
        if (!object.m_object)
            return false;

        return !!object.m_object->H_Parent();
    });

#ifdef USE_SELECTED_SOUND
    xr_delete(m_selected_sound);
    u32 priority = u32(-1);
    xr_vector<CSoundObject>::const_iterator I = m_sounds->begin();
    xr_vector<CSoundObject>::const_iterator E = m_sounds->end();
    for (; I != E; ++I)
    {
        u32 cur_priority = this->priority(*I);
        if (cur_priority < priority)
        {
            m_selected_sound = xr_new<CSoundObject>(*I);
            priority = cur_priority;
        }
    }
#endif

    STOP_PROFILE
}

void CSoundMemoryManager::remove(const MemorySpace::CSoundObject* sound_object)
{
    SOUNDS::iterator I = std::find_if(m_sounds->begin(), m_sounds->end(), [&](const MemorySpace::CSoundObject& object)
    {
        return sound_object == &object;
    });
    if (I != m_sounds->end())
        SoundPerception::Erase(*m_sounds, I);
}

struct CSoundObjectPredicate
{
    const IGameObject* m_object;

    CSoundObjectPredicate(const IGameObject* object) : m_object(object) {}
    bool operator()(const MemorySpace::CSoundObject& sound_object) const
    {
        if (!m_object)
            return (!sound_object.m_object);

        if (!sound_object.m_object)
            return (false);

        // sound_object.m_object may be stale; object_id() uses SEH on Windows for bad pointers.
        const u16 snd_id = object_id(sound_object.m_object);
        const u16 rel_id = object_id(m_object);
        if (snd_id != u16(-1) && rel_id != u16(-1))
            return snd_id == rel_id;
        return sound_object.m_object == m_object;
    }
};

void CSoundMemoryManager::remove_links(IGameObject* object)
{
    // Group-owned list, null for a member outside any group - see CVisualMemoryManager::remove_links.
    if (m_sounds)
    {
        // P17: cleaned of the whole batch by the first member, see CVisualMemoryManager::remove_links.
        // Same match as CSoundObjectPredicate: by ID, by pointer when the ID cannot be read.
        const RelcaseBatch* batch = g_pGameLevel ? g_pGameLevel->Objects.relcase_batch() : nullptr;
        if (batch && batch->contains(object))
        {
            if (g_pGameLevel->Objects.relcase_first_visit(m_sounds))
            {
                PERF_INC(relcase_shared_purges);
                PERF_ADD(relcase_shared_items, m_sounds->size());
                SoundPerception::EraseIf(*m_sounds,
                    [batch](const MemorySpace::CSoundObject& sound_object)
                    {
                        if (!sound_object.m_object)
                            return false;
                        const u16 id = object_id(sound_object.m_object);
                        if (id != u16(-1))
                            return batch->contains_id(id);
                        return batch->contains(sound_object.m_object);
                    });
            }
            else
                PERF_INC(relcase_shared_skips);
        }
        else
        {
            PERF_ADD(relcase_shared_items, m_sounds->size());
            SOUNDS::iterator I = std::find_if(m_sounds->begin(), m_sounds->end(), CSoundObjectPredicate(object));
            if (I != m_sounds->end())
                SoundPerception::Erase(*m_sounds, I);
        }
    }

#ifdef USE_SELECTED_SOUND
    if (!m_selected_sound)
        return;

    if (!m_selected_sound->m_object)
        return;

    {
        const IGameObject* const so = m_selected_sound->m_object;
        const u16 sel_id = object_id(so);
        const u16 obj_id = object_id(object);
        const bool match =
            (sel_id != u16(-1) && obj_id != u16(-1)) ? (sel_id == obj_id) : (so == object);
        if (!match)
            return;
    }

    xr_delete(m_selected_sound);
#endif
}

// R1 (32-frame-spikes.md), inside the relcase pass of CObjectList only: as remove_links for
// every object of the batch - the group list as its batched branch, the selected sound by the same match (by ID, by
// pointer when the ID of the stored object cannot be read; the ID of a batch object always can).
void CSoundMemoryManager::remove_links_batch(const RelcaseBatch& batch)
{
    if (m_sounds)
    {
        if (g_pGameLevel->Objects.relcase_first_visit(m_sounds))
        {
            PERF_INC(relcase_shared_purges);
            PERF_ADD(relcase_shared_items, m_sounds->size());
            SoundPerception::EraseIf(*m_sounds,
                [&batch](const MemorySpace::CSoundObject& sound_object)
                {
                    if (!sound_object.m_object)
                        return false;
                    const u16 id = object_id(sound_object.m_object);
                    if (id != u16(-1))
                        return batch.contains_id(id);
                    return batch.contains(sound_object.m_object);
                });
        }
        else
            PERF_INC(relcase_shared_skips);
    }

#ifdef USE_SELECTED_SOUND
    if (!m_selected_sound || !m_selected_sound->m_object)
        return;
    const IGameObject* const so = m_selected_sound->m_object;
    const u16 sel_id = object_id(so);
    if (sel_id != u16(-1) ? batch.contains_id(sel_id) : batch.contains(so))
        xr_delete(m_selected_sound);
#endif
}

void CSoundMemoryManager::save(NET_Packet& packet) const
{
    if (!m_object->g_Alive())
        return;

    packet.w_u8((u8)objects().size());

    SOUNDS::const_iterator I = objects().begin();
    SOUNDS::const_iterator E = objects().end();
    for (; I != E; ++I)
    {
        packet.w_u16((*I).m_object ? (*I).m_object->ID() : ALife::_OBJECT_ID(-1));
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
        packet.w_u32((*I).m_sound_type);
        packet.w_float((*I).m_power);
    }
}

void CSoundMemoryManager::load(IReader& packet)
{
    if (!m_object->g_Alive())
        return;

    typedef CClientSpawnManager::CALLBACK_TYPE CALLBACK_TYPE;
    CALLBACK_TYPE callback;
    callback.bind(&m_object->memory(), &CMemoryManager::on_requested_spawn);

    int count = packet.r_u8();
    for (int i = 0; i < count; ++i)
    {
        CDelayedSoundObject delayed_object;
        delayed_object.m_object_id = packet.r_u16();

        CSoundObject& object = delayed_object.m_sound_object;
        if (delayed_object.m_object_id != ALife::_OBJECT_ID(-1))
            object.set_object(smart_cast<CGameObject*>(Level().Objects.net_Find(delayed_object.m_object_id)));
        else
            object.set_object(nullptr);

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
        object.m_sound_type = (ESoundTypes)packet.r_u32();
        object.m_power = packet.r_float();

        if (object.m_object || (delayed_object.m_object_id == ALife::_OBJECT_ID(-1)))
        {
            add(object, true);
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

void CSoundMemoryManager::clear_delayed_objects()
{
    if (m_delayed_objects.empty())
        return;

    CClientSpawnManager& manager = Level().client_spawn_manager();
    DELAYED_SOUND_OBJECTS::const_iterator I = m_delayed_objects.begin();
    DELAYED_SOUND_OBJECTS::const_iterator E = m_delayed_objects.end();
    for (; I != E; ++I)
        if (manager.callback((*I).m_object_id, m_object->ID()))
            manager.remove((*I).m_object_id, m_object->ID());

    m_delayed_objects.clear();
}

void CSoundMemoryManager::on_requested_spawn(IGameObject* object)
{
    DELAYED_SOUND_OBJECTS::iterator I = m_delayed_objects.begin();
    DELAYED_SOUND_OBJECTS::iterator E = m_delayed_objects.end();
    for (; I != E; ++I)
    {
        if ((*I).m_object_id != object->ID())
            continue;

        if (m_object->g_Alive())
        {
            (*I).m_sound_object.set_object(smart_cast<CGameObject*>(object));
            VERIFY((*I).m_sound_object.m_object);
            add((*I).m_sound_object, true);
        }

        m_delayed_objects.erase(I);
        return;
    }
}
