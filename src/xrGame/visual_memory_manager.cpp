////////////////////////////////////////////////////////////////////////////
//	Module 		: visual_memory_manager.cpp
//	Created 	: 02.10.2001
//  Modified 	: 19.11.2003
//	Author		: Dmitriy Iassenev
//	Description : Visual memory manager
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "npc_cpp_profile.h"
#include "sound_perception.h"
#include "visual_memory_manager.h"
#include "performance_cvars.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/stalker/ai_stalker_impl.h"
#include "memory_space_impl.h"
#include "Include/xrRender/Kinematics.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "xrAICore/Navigation/level_graph.h"
#include "stalker_movement_manager_smart_cover.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "ai_space.h"
#include "xrEngine/profiler.h"
#include "Actor.h"
#include "MutantEvolution.h"
#include "xrEngine/CameraBase.h"
#include "GamePersistent.h"
#include "actor_memory.h"
#include "client_spawn_manager.h"
#include "client_spawn_manager.h"
#include "memory_manager.h"
#include "ai/monsters/basemonster/base_monster.h"
#include "xrServerEntities/smart_cast.h"

#ifndef MASTER_GOLD
#include "Actor.h"
#include "ai_debug.h"
#include "xrEngine/xr_object_list.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#endif // MASTER_GOLD

#if XR_PERF_METRICS
#include "xrCore/Threading/TaskManager.hpp"
#endif

void SetActorVisibility(u16 who, float value);

struct SRemoveOfflinePredicate
{
    // 45-engine-ai-audit.md, F3: the entry's cached ID (m_object_id, written with the pointer) instead of reading it
    // through the stored pointer, and no second read through the live one: the object is kept only when the live
    // object with that ID is the stored pointer itself, and then both reads gave that same ID. A dangling pointer is
    // removed as before (no live object by the ID, or another one)
    static bool stale_or_offline(const CGameObject* stored, const u16 id)
    {
        if (!stored)
            return true;
        if (id == u16(-1))
            return true;
        auto* const raw_go = Level().Objects.net_Find(id);
        if (!raw_go)
            return true;
        CGameObject* const live = smart_cast<CGameObject*>(raw_go);
        if (!live)
            return true;
        // Same id but different pointer => stale ref in the list; remove so vision can re-add a valid ptr.
        if (live != stored)
            return true;

#if defined(XR_PLATFORM_WINDOWS) && defined(_MSC_VER)
        __try
        {
            return (!!live->getDestroy() || live->H_Parent());
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return true;
        }
#else
        return (!!live->getDestroy() || live->H_Parent());
#endif
    }

    bool operator()(const CVisibleObject& object) const { return stale_or_offline(object.m_object, object.m_object_id); }

    bool operator()(const CNotYetVisibleObject& object) const
    {
        return stale_or_offline(object.m_object, object.m_object_id);
    }
};

struct CVisibleObjectPredicate
{
    u32 m_id;
    CVisibleObjectPredicate(u32 id) : m_id(id) {}
    bool operator()(const IGameObject* object) const
    {
        VERIFY(object);
        return (object->ID() == m_id);
    }
};

// 45-engine-ai-audit.md, F3: the ID of the object asked once, the entries by their cached ID (CNotYetVisibleObject::
// m_object_id) - no call and no pointer read per element. Same answer: no object or an entry without one never match
struct CNotYetVisibleObjectPredicate
{
    u16 m_id;

    IC CNotYetVisibleObjectPredicate(const CGameObject* game_object)
        : m_id(game_object ? u16(game_object->ID()) : u16(-1)) {}
    IC bool operator()(const CNotYetVisibleObject& object) const
    {
        if (m_id == u16(-1))
            return false;
        VERIFY(object_id(object.m_object) == u16(-1) || object_id(object.m_object) == object.m_object_id);
        return (object.m_object_id == m_id);
    }
};

CVisualMemoryManager::CVisualMemoryManager(CCustomMonster* object)
{
    m_object = object;
    m_stalker = 0;
    m_client = 0;
    initialize();
}

CVisualMemoryManager::CVisualMemoryManager(CAI_Stalker* stalker)
{
    m_object = stalker;
    m_stalker = stalker;
    m_client = 0;
    initialize();
}

CVisualMemoryManager::CVisualMemoryManager(vision_client* client)
{
    m_object = 0;
    m_stalker = 0;
    m_client = client;
    initialize();

    m_objects = xr_new<VISIBLES>();
}

void CVisualMemoryManager::initialize()
{
    m_max_object_count = 128;
    m_enabled = true;
    m_objects = 0;
}

CVisualMemoryManager::~CVisualMemoryManager()
{
    clear_delayed_objects();

    if (!m_client)
        return;

    xr_delete(m_objects);
}

void CVisualMemoryManager::reinit()
{
    if (!m_client)
        m_objects = 0;
    else
    {
        VERIFY(m_objects);
        m_objects->clear();
    }

    m_visible_objects.clear();
    //	m_visible_objects.reserve			(100);

    m_not_yet_visible_objects.clear();
    //	m_not_yet_visible_objects.reserve	(100);

    if (m_object)
        m_object->feel_vision_clear();

    m_last_update_time = u32(-1);
}

void CVisualMemoryManager::reload(LPCSTR section)
{
    const s32 maxObjectCount = pSettings->read_if_exists<s32>(section, "DynamicObjectsCount", -1);
    if (maxObjectCount > -1)
        m_max_object_count = std::max<u32>(maxObjectCount, m_max_object_count);

    if (m_stalker)
    {
        m_free.Load(pSettings->r_string(section, "vision_free_section"), true);
        m_danger.Load(pSettings->r_string(section, "vision_danger_section"), true);
    }
    else if (m_object)
    {
        m_free.Load(READ_IF_EXISTS(pSettings, r_string, section, "vision_free_section", section), !!m_client);
        m_danger.Load(READ_IF_EXISTS(pSettings, r_string, section, "vision_danger_section", section), !!m_client);
    }
    else
    {
        m_free.Load(section, !!m_client);
    }
}

const CVisionParameters& CVisualMemoryManager::current_state() const
{
    if (m_stalker)
    {
        return (m_stalker->movement().mental_state() == eMentalStateDanger) ? m_danger : m_free;
    }
    else if (m_object)
    {
        return m_object->is_base_monster_with_enemy() ? m_danger : m_free;
    }
    else
    {
        return m_free;
    }
}

u32 CVisualMemoryManager::visible_object_time_last_seen(const IGameObject* object) const
{
    VISIBLES::iterator I = std::find(m_objects->begin(), m_objects->end(), object_id(object));
    if (I != m_objects->end())
        return (I->m_level_time);
    else
        return u32(-1);
}

bool CVisualMemoryManager::visible_right_now(const CGameObject* game_object) const
{
    if (!m_objects)
    {
        // --> owner is dead
        return false;
    }

    if (should_ignore_object(game_object))
    {
        return false;
    }

    VISIBLES::const_iterator I = std::find(objects().begin(), objects().end(), object_id(game_object));
    if ((objects().end() == I))
        return (false);

    if (!(*I).visible(mask()))
        return (false);

    if ((*I).m_level_time < m_last_update_time)
        return (false);

    return (true);
}

bool CVisualMemoryManager::visible_now(const CGameObject* game_object) const
{
    if (!m_objects)
    {
        // --> owner is dead
        return false;
    }

    if (should_ignore_object(game_object))
    {
        return false;
    }

    VISIBLES::const_iterator I = std::find(objects().begin(), objects().end(), object_id(game_object));
    return ((objects().end() != I) && (*I).visible(mask()));
}

void CVisualMemoryManager::enable(const IGameObject* object, bool enable)
{
    VISIBLES::iterator J = std::find(m_objects->begin(), m_objects->end(), object_id(object));
    if (J == m_objects->end())
        return;
    MemorySpace::note_candidate_write();
    (*J).m_enabled = enable;
}

float CVisualMemoryManager::object_visible_distance(const CGameObject* game_object, float& object_distance) const
{
    SEyeView eye;
    return object_visible_distance(game_object, object_distance, eye);
}

// F14: the observer part of object_visible_distance, unchanged (the same calls in the same order; Center of the
// object looked at, which used to sit between the eye and update_range_fov, only reads)
void CVisualMemoryManager::eye_view(SEyeView& eye) const
{
    Fvector eye_position = Fvector().set(0.f, 0.f, 0.f), eye_direction;
    Fmatrix eye_matrix;
    float object_range = flt_max, object_fov = flt_max;

    if (m_object)
    {
        eye_matrix = smart_cast<IKinematics*>(m_object->Visual())->LL_GetTransform(u16(m_object->eye_bone));

        Fvector temp;
        eye_matrix.transform_tiny(temp, eye_position);
        m_object->XFORM().transform_tiny(eye_position, temp);

        if (m_stalker)
        {
            eye_direction.setHP(-m_stalker->movement().m_head.current.yaw, -m_stalker->movement().m_head.current.pitch);
        }
        else
        { // if its a monster
            const MonsterSpace::SBoneRotation& head_orient = m_object->head_orientation();
            eye_direction.setHP(-head_orient.current.yaw, -head_orient.current.pitch);
        }
    }
    else
    {
        Fvector dummy;
        float _0, _1;
        m_client->camera(eye_position, eye_direction, dummy, object_fov, _0, _1, object_range);
    }

    if (m_object)
        m_object->update_range_fov(object_range, object_fov, m_object->eye_range, deg2rad(m_object->eye_fov));

    eye.position = eye_position;
    eye.direction = eye_direction;
    eye.range = object_range;
    eye.fov = object_fov;
    eye.ready = true;
}

float CVisualMemoryManager::object_visible_distance(
    const CGameObject* game_object, float& object_distance, SEyeView& eye) const
{
    if (!eye.ready)
        eye_view(eye);

    const Fvector& eye_position = eye.position;
    const Fvector& eye_direction = eye.direction;
    const float object_range = eye.range, object_fov = eye.fov;

    Fvector object_direction;
    game_object->Center(object_direction);
    object_distance = object_direction.distance_to(eye_position);
    object_direction.sub(eye_position);
    object_direction.normalize_safe();

    float fov = object_fov * .5f;
    float cos_alpha = eye_direction.dotproduct(object_direction);
    clamp(cos_alpha, -.99999f, .99999f);
    float alpha = acosf(cos_alpha);
    clamp(alpha, 0.f, fov);

    float max_view_distance = object_range, min_view_distance = object_range;
    max_view_distance *= current_state().m_max_view_distance;
    min_view_distance *= current_state().m_min_view_distance;

    float distance = (1.f - alpha / fov) * (max_view_distance - min_view_distance) + min_view_distance;
    const float polter_factor=mutant_evolution::polter_visibility_range(game_object);
    if (polter_factor<1.f)
        distance=std::max(current_state().m_always_visible_distance,distance*polter_factor);

    return (distance);
}

float CVisualMemoryManager::object_luminocity(const CGameObject* game_object) const
{
    if (!smart_cast<CEntityAlive const*>(game_object)) //Alundaio
        return (1.f);
    float luminocity = const_cast<CGameObject*>(game_object)->ROS()->get_luminocity();
    float power = log(luminocity > .001f ? luminocity : .001f) * current_state().m_luminocity_factor;
    return (exp(power));
}

float CVisualMemoryManager::get_object_velocity(
    const CGameObject* game_object, const CNotYetVisibleObject& not_yet_visible_object) const
{
    //Alundaio: no need to check velocity on anything but stalkers, mutants and actor
    if (!smart_cast<CEntityAlive const*>(game_object))
        return (0.f);
    //-Alundaio

    if ((game_object->ps_Size() < 2) ||
        (not_yet_visible_object.m_prev_time == game_object->ps_Element(game_object->ps_Size() - 2).dwTime))
        return (0.f);

    GameObjectSavedPosition pos0 = game_object->ps_Element(game_object->ps_Size() - 2);
    GameObjectSavedPosition pos1 = game_object->ps_Element(game_object->ps_Size() - 1);

    return (pos1.vPosition.distance_to(pos0.vPosition) / (float(pos1.dwTime) / 1000.f - float(pos0.dwTime) / 1000.f));
}

namespace
{
// level_weathers.bLevelUnderground of the scripts (set at the level start from the weather config), read once a
// frame: the native get_visible_value needs it for every visibility check
bool LevelUnderground()
{
    static u32 frame = u32(-1);
    static bool underground = false;
    if (frame == Device.dwFrame)
        return underground;
    frame = Device.dwFrame;
    underground = false;
    lua_State* L = GEnv.ScriptEngine ? GEnv.ScriptEngine->lua() : nullptr;
    if (!L)
        return underground;
    const int top = lua_gettop(L);
    lua_getglobal(L, "level_weathers");
    if (lua_istable(L, -1))
    {
        lua_getfield(L, -1, "bLevelUnderground");
        underground = lua_toboolean(L, -1) != 0;
    }
    lua_settop(L, top);
    return underground;
}
} // namespace

float CVisualMemoryManager::get_visible_value(const CGameObject* game_object,
    float distance, float object_distance, float time_delta, float object_velocity, float luminocity) const
{
    float always_visible_distance = current_state().m_always_visible_distance;

    if (object_distance <= always_visible_distance + EPS_L || distance <= always_visible_distance + EPS_L)
        return (current_state().m_visibility_threshold);

    // gwd_skills (spec.md A17): how fast NPCs notice the actor (its visibility multiplier); the "always visible"
    // distance above is not changed
    const float actor_factor =
        ((g_actor && game_object == g_actor) ? g_actor->GwFactor(CActor::gwafVisibility) : 1.f) *
        mutant_evolution::snork_visibility_factor(game_object);

    if (npc_perf_visible_value_native)
    {
        // visual_memory_manager.get_visible_value of the scripts (Alundaio's formula: the distance to the object
        // alone below the line, a clamp of zero distance and light, more light on an underground level), in C++:
        // it runs for every object an NPC is getting to see. npc_perf_visible_value_native 0 calls the script
        const float dist = distance <= 0.f ? 0.00001f : distance;
        float light = luminocity <= 0.f ? 0.0001f : luminocity;
        if (LevelUnderground())
            light += 0.35f;
        return actor_factor * time_delta / current_state().m_time_quant * light *
            (1.f + current_state().m_velocity_factor * object_velocity) * (dist - object_distance) / dist;
    }

    //Alundaio: hijack not_yet_visible_object to lua
    luabind::functor<float> funct;
    if (GEnv.ScriptEngine->functor("visual_memory_manager.get_visible_value", funct))
        return actor_factor * (funct(m_object ? m_object->lua_game_object() : nullptr, game_object ? game_object->lua_game_object() : nullptr, time_delta, current_state().m_time_quant, luminocity, current_state().m_velocity_factor, object_velocity, distance, object_distance, always_visible_distance));
    //-Alundaio

    return actor_factor * (time_delta / current_state().m_time_quant * luminocity *
        (1.f + current_state().m_velocity_factor * object_velocity) * (distance - object_distance) /
        (distance - always_visible_distance));
}

CNotYetVisibleObject* CVisualMemoryManager::not_yet_visible_object(const CGameObject* game_object)
{
    START_PROFILE("Memory Manager/visuals/not_yet_visible_object")
    xr_vector<CNotYetVisibleObject>::iterator I = std::find_if(
        m_not_yet_visible_objects.begin(), m_not_yet_visible_objects.end(), CNotYetVisibleObjectPredicate(game_object));
    if (I == m_not_yet_visible_objects.end())
        return (0);
    return (&*I);
    STOP_PROFILE
}

void CVisualMemoryManager::add_not_yet_visible_object(const CNotYetVisibleObject& not_yet_visible_object)
{
    m_not_yet_visible_objects.push_back(not_yet_visible_object);
}

u32 CVisualMemoryManager::get_prev_time(const CGameObject* game_object) const
{
    if (!game_object->ps_Size())
        return (0);
    if (game_object->ps_Size() == 1)
        return (game_object->ps_Element(0).dwTime);
    return (game_object->ps_Element(game_object->ps_Size() - 2).dwTime);
}

bool CVisualMemoryManager::visible(const CGameObject* game_object, float time_delta)
{
    return visible(game_object, time_delta, nullptr);
}

// F14: eye - the observer of the current update (nullptr: computed here for this object alone, as before)
bool CVisualMemoryManager::visible(const CGameObject* game_object, float time_delta, SEyeView* eye)
{
    VERIFY(game_object);

    if (should_ignore_object(game_object))
    {
        return mutant_evolution::fracture_recognition(m_object,game_object,false);
    }

    if (game_object->getDestroy())
        return mutant_evolution::fracture_recognition(m_object,game_object,false);

#ifndef USE_STALKER_VISION_FOR_MONSTERS
    if (!m_stalker && !m_client)
        return mutant_evolution::fracture_recognition(m_object,game_object,true);
#endif

    SEyeView own_eye;
    float object_distance, distance = object_visible_distance(game_object, object_distance, eye ? *eye : own_eye);

    CNotYetVisibleObject* object = not_yet_visible_object(game_object);

    if (distance < object_distance)
    {
        if (object)
        {
            object->m_value -= current_state().m_decrease_value;
            if (object->m_value < 0.f)
                object->m_value = 0.f;
            else
                object->m_update_time = Device.dwTimeGlobal;
            return mutant_evolution::fracture_recognition(m_object,game_object,object->m_value >= current_state().m_visibility_threshold);
        }
        return mutant_evolution::fracture_recognition(m_object,game_object,false);
    }

    if (!object)
    {
        CNotYetVisibleObject new_object;
        new_object.m_object = game_object;
        new_object.m_object_id = game_object->ID(); // F3: the ID with the pointer (game_object is not null here)
        new_object.m_prev_time = 0;
        new_object.m_value = get_visible_value(game_object, distance, object_distance, time_delta,
            get_object_velocity(game_object, new_object), object_luminocity(game_object));
        clamp(new_object.m_value, 0.f, current_state().m_visibility_threshold + EPS_L);
        new_object.m_update_time = Device.dwTimeGlobal;
        new_object.m_prev_time = get_prev_time(game_object);
        add_not_yet_visible_object(new_object);
        return mutant_evolution::fracture_recognition(m_object,game_object,new_object.m_value >= current_state().m_visibility_threshold);
    }

    object->m_update_time = Device.dwTimeGlobal;
    object->m_value += get_visible_value(game_object, distance, object_distance, time_delta,
        get_object_velocity(game_object, *object), object_luminocity(game_object));
    clamp(object->m_value, 0.f, current_state().m_visibility_threshold + EPS_L);
    object->m_prev_time = get_prev_time(game_object);

    return mutant_evolution::fracture_recognition(m_object,game_object,object->m_value >= current_state().m_visibility_threshold);
}

bool CVisualMemoryManager::should_ignore_object(IGameObject const* object) const
{
    if (!object)
    {
        return true;
    }

#ifndef MASTER_GOLD
    if (smart_cast<CActor const*>(object) && psAI_Flags.test(aiIgnoreActor))
    {
        return true;
    }
#endif

        if (CBaseMonster const* const monster = smart_cast<CBaseMonster const*>(object))
    {
        if (mutant_evolution::bloodsucker_cloaked(object))
            return mutant_evolution::bloodsucker_hidden_from(object,m_object);
        if (!monster->can_be_seen())
        {
            return true;
        }
    }

    return false;
}

void CVisualMemoryManager::add_visible_object(const IGameObject* object, float time_delta, bool fictitious)
{
    add_visible_object(object, time_delta, fictitious, nullptr, nullptr);
}

// 45-engine-ai-audit.md, F4: mask() (the group lookup and a linear search over its members) was taken twice per
// visible object, both times right after the search below, with nothing in between - now once, or not at all when
// update() passes the mask it took at its start (then nothing on the way here can change the group: the native
// get_visible_value runs no Lua; with npc_perf_visible_value_native 0 update() passes nullptr)
void CVisualMemoryManager::add_visible_object(
    const IGameObject* object, float time_delta, bool fictitious, const squad_mask_type* known_mask, SEyeView* eye)
{
    if (!fictitious && should_ignore_object(object))
    {
        return;
    }

    xr_vector<CVisibleObject>::iterator J;
    const CGameObject* game_object;
    const CGameObject* self;

    //	START_PROFILE("Memory Manager/visuals/update/add_visibles/visible")
    game_object = smart_cast<const CGameObject*>(object);
    if (!game_object || (!fictitious && !visible(game_object, time_delta, eye)))
        return;
    //	STOP_PROFILE

    //	START_PROFILE("Memory Manager/visuals/update/add_visibles/find_object_by_id")
    self = m_object;
    J = std::find(m_objects->begin(), m_objects->end(), object_id(game_object));
    //	STOP_PROFILE

    //	START_PROFILE("Memory Manager/visuals/update/add_visibles/fill")
    MemorySpace::note_candidate_write();
    const squad_mask_type object_mask = known_mask ? *known_mask : mask();
    if (m_objects->end() == J)
    {
        if (npc_combat_stats::enabled() && m_stalker && !fictitious)
        {
            const auto* target = smart_cast<const CEntityAlive*>(game_object);
            if (target && target->g_Alive() && m_stalker->is_relation_enemy(target))
                m_stalker->profile_visual_detection(game_object);
        }
        CVisibleObject visible_object;

        visible_object.fill(game_object, self, object_mask, object_mask);
#ifdef USE_FIRST_GAME_TIME
        visible_object.m_first_game_time = Level().GetGameTime();
#endif
#ifdef USE_FIRST_LEVEL_TIME
        visible_object.m_first_level_time = Device.dwTimeGlobal;
#endif

        if (m_max_object_count <= m_objects->size())
        {
            xr_vector<CVisibleObject>::iterator I =
                std::min_element(m_objects->begin(), m_objects->end(), SLevelTimePredicate<CGameObject>());
            VERIFY(m_objects->end() != I);
            SoundPerception::Replace(*m_objects, *I, visible_object);
        }
        else
            SoundPerception::Append(*m_objects, visible_object);
    }
    else
    {
        if (!fictitious)
            (*J).fill(game_object, self, (*J).m_squad_mask.get() | object_mask, (*J).m_visible.get() | object_mask);
        else
        {
            (*J).m_visible.assign((*J).m_visible.get() | object_mask);
            (*J).m_squad_mask.assign((*J).m_squad_mask.get() | object_mask);
            (*J).m_enabled = true;
        }
        SoundPerception::Changed(*m_objects, *J);
    }
    //	STOP_PROFILE
}

void CVisualMemoryManager::add_visible_object(const CVisibleObject visible_object)
{
    if (should_ignore_object(visible_object.m_object))
    {
        return;
    }

    VERIFY(m_objects);
    MemorySpace::note_candidate_write();
    xr_vector<CVisibleObject>::iterator J =
        std::find(m_objects->begin(), m_objects->end(), object_id(visible_object.m_object));
    if (m_objects->end() != J)
        SoundPerception::Replace(*m_objects, *J, visible_object);
    else if (m_max_object_count <= m_objects->size())
    {
        xr_vector<CVisibleObject>::iterator I =
            std::min_element(m_objects->begin(), m_objects->end(), SLevelTimePredicate<CGameObject>());
        VERIFY(m_objects->end() != I);
        SoundPerception::Replace(*m_objects, *I, visible_object);
    }
    else
        SoundPerception::Append(*m_objects, visible_object);
}

#ifdef DEBUG
void CVisualMemoryManager::check_visibles() const
{
    squad_mask_type mask = this->mask();
    xr_vector<CVisibleObject>::iterator I = m_objects->begin();
    xr_vector<CVisibleObject>::iterator E = m_objects->end();
    for (; I != E; ++I)
    {
        if (!(*I).visible(mask))
            continue;

        xr_vector<Feel::Vision::feel_visible_Item>::iterator i = m_object->feel_visible.begin();
        xr_vector<Feel::Vision::feel_visible_Item>::iterator e = m_object->feel_visible.end();
        for (; i != e; ++i)
            if (i->O->ID() == (*I).m_object->ID())
            {
                VERIFY(i->fuzzy > 0.f);
                break;
            }
    }
}
#endif

bool CVisualMemoryManager::visible(u32 _level_vertex_id, float yaw, float eye_fov) const
{
    Fvector direction;
    direction.sub(ai().level_graph().vertex_position(_level_vertex_id), m_object->Position());
    direction.normalize_safe();
    float y, p;
    direction.getHP(y, p);
    if (angle_difference(yaw, y) <= eye_fov * PI / 180.f / 2.f)
        return (ai().level_graph().check_vertex_in_direction(
            m_object->ai_location().level_vertex_id(), m_object->Position(), _level_vertex_id));
    else
        return (false);
}

float CVisualMemoryManager::feel_vision_mtl_transp(IGameObject* O, u32 element)
{
    float vis = 1.f;
    if (O)
    {
        IKinematics* V = smart_cast<IKinematics*>(O->Visual());
        if (0 != V && element < V->LL_BoneCount())
        {
            CBoneData& B = V->LL_GetData(static_cast<u16>(element));
            vis = GMLib.GetMaterialByIdx(B.game_mtl_idx)->fVisTransparencyFactor;
        }
    }
    else
    {
        CDB::TRI* T = Level().ObjectSpace.GetStaticTris() + element;
        vis = GMLib.GetMaterialByIdx(T->material)->fVisTransparencyFactor;
    }
    return vis;
}

struct CVisibleObjectPredicateEx
{
    const IGameObject* m_object;

    CVisibleObjectPredicateEx(const IGameObject* object) : m_object(object) {}
    bool operator()(const MemorySpace::CVisibleObject& visible_object) const
    {
        if (!m_object)
            return (!visible_object.m_object);
        if (!visible_object.m_object)
            return (false);
        // visible_object.m_object may be stale; object_id() uses SEH on Windows for bad pointers.
        const u16 vis_id = object_id(visible_object.m_object);
        if (vis_id == u16(-1))
            return false;
        const CGameObject* go = smart_cast<const CGameObject*>(m_object);
        if (!go)
            return false;
        return go->ID() == vis_id;
    }

    bool operator()(const MemorySpace::CNotYetVisibleObject& not_yet_visible_object) const
    {
        if (!m_object)
            return (!not_yet_visible_object.m_object);
        if (!not_yet_visible_object.m_object)
            return (false);
        const u16 vis_id = object_id(not_yet_visible_object.m_object);
        if (vis_id == u16(-1))
            return false;
        const CGameObject* go = smart_cast<const CGameObject*>(m_object);
        if (!go)
            return false;
        return go->ID() == vis_id;
    }
};

void CVisualMemoryManager::remove(const MemorySpace::CVisibleObject* visible_object)
{
    VISIBLES::iterator I = std::find_if(m_objects->begin(), m_objects->end(), [&](const MemorySpace::CVisibleObject& object)
    {
        return visible_object == &object;
    });
    if (I != m_objects->end())
        SoundPerception::Erase(*m_objects, I);
}

void CVisualMemoryManager::remove_links(IGameObject* object)
{
    // m_objects belongs to the group, and set_squad_objects(0) leaves it null for a member that is
    // not registered in one. The VERIFY below used to be the only guard, and it is compiled out in
    // release builds.
    if (m_objects)
    {
        // P17 (plans/optimization_mt/12-relcase.md), batched relcase: the list is shared by the whole group - the
        // first member that gets here cleans it of every object destroyed this frame in one pass (same match as
        // CVisibleObjectPredicateEx: by ID), the other members and the other destroyed objects skip it.
        const RelcaseBatch* batch = g_pGameLevel ? g_pGameLevel->Objects.relcase_batch() : nullptr;
        if (batch && batch->contains(object))
        {
            if (g_pGameLevel->Objects.relcase_first_visit(m_objects))
            {
                PERF_INC(relcase_shared_purges);
                PERF_ADD(relcase_shared_items, m_objects->size());
                SoundPerception::EraseIf(*m_objects,
                    [batch](const MemorySpace::CVisibleObject& visible_object)
                    {
                        return visible_object.m_object &&
                            batch->contains_id(object_id(visible_object.m_object));
                    });
            }
            else
                PERF_INC(relcase_shared_skips);
        }
        else
        {
            PERF_ADD(relcase_shared_items, m_objects->size());
            VISIBLES::iterator I = std::find_if(m_objects->begin(), m_objects->end(), CVisibleObjectPredicateEx(object));
            if (I != m_objects->end())
                SoundPerception::Erase(*m_objects, I);
        }
    }
    {
        NOT_YET_VISIBLES::iterator I = std::find_if(
            m_not_yet_visible_objects.begin(), m_not_yet_visible_objects.end(), CVisibleObjectPredicateEx(object));
        if (I != m_not_yet_visible_objects.end())
            m_not_yet_visible_objects.erase(I);
    }
}

// R1 (32-frame-spikes.md), inside the relcase pass of CObjectList only: as remove_links for
// every object of the batch. The group list - the batched branch above (the first member cleans it of the whole
// batch); the own not-yet-visible list - by ID as CVisibleObjectPredicateEx (an ID is there at most once, so removing
// every match equals removing the first one per destroyed object).
void CVisualMemoryManager::remove_links_batch(const RelcaseBatch& batch)
{
    if (m_objects)
    {
        if (g_pGameLevel->Objects.relcase_first_visit(m_objects))
        {
            PERF_INC(relcase_shared_purges);
            PERF_ADD(relcase_shared_items, m_objects->size());
            SoundPerception::EraseIf(*m_objects,
                [&batch](const MemorySpace::CVisibleObject& visible_object)
                {
                    return visible_object.m_object &&
                        batch.contains_id(object_id(visible_object.m_object));
                });
        }
        else
            PERF_INC(relcase_shared_skips);
    }
    m_not_yet_visible_objects.erase(std::remove_if(m_not_yet_visible_objects.begin(), m_not_yet_visible_objects.end(),
                                        [&batch](const MemorySpace::CNotYetVisibleObject& object)
                                        {
                                            return object.m_object && batch.contains_id(object_id(object.m_object));
                                        }),
        m_not_yet_visible_objects.end());
}

CVisibleObject* CVisualMemoryManager::visible_object(const CGameObject* game_object)
{
    VISIBLES::iterator I = std::find_if(m_objects->begin(), m_objects->end(), CVisibleObjectPredicateEx(game_object));
    if (I == m_objects->end())
        return (0);
    return (&*I);
}

squad_mask_type CVisualMemoryManager::mask() const
{
    if (!m_stalker)
        return (squad_mask_type(-1));

    return (m_stalker->agent_manager().member().mask(m_stalker));
}

#if XR_PERF_METRICS
namespace
{
struct MemoryExpiryStats
{
    u32 batches{}, remote{}, compared{}, used{}, fallback{}, errors{};
    u64 waitTicks{};
};
thread_local MemoryExpiryStats expiryStats;
}
#endif

void CVisualMemoryManager::update(float time_delta)
{
    START_PROFILE("Memory Manager/visuals/update")

    clear_delayed_objects();

    if (!enabled())
        return;

    m_last_update_time = Device.dwTimeGlobal;

    // The list belongs to the group (set_squad_objects): it is null while the NPC is not registered in one
    // (unregister_in_group_senses). A heavy save on a weak laptop crashed here on the Game logic thread (read of
    // address 0, plans/optimization_mt/50t-null-squad-memory.md); skip the update until the NPC is registered again.
    if (!m_objects)
    {
        static std::atomic_bool s_reported{false};
        if (!s_reported.exchange(true, std::memory_order_relaxed))
            Msg("! [GW] visual memory update of [%s] without a squad list (not registered in a group), skipped",
                m_object ? m_object->cName().c_str() : "?");
        m_visible_objects.clear();
        return;
    }

    squad_mask_type mask = this->mask();
    m_visible_objects.clear();

#if XR_PERF_METRICS
    static const bool shadowExpiry = strstr(Core.Params, "-memory_shadow") != nullptr;
    static const bool batchExpiry = shadowExpiry || strstr(Core.Params, "-memory_batch") != nullptr;
    Task* expiryTask = nullptr;
    thread_local xr_vector<u32> expired;
    struct ExpiryJob
    {
        const VISIBLES* records;
        xr_vector<u32>* result;
        size_t split;
        u32 now;
        u32 stillVisible;
        size_t executor{};
    };
    ExpiryJob expiry{m_objects, &expired, 0, Device.dwTimeGlobal, current_state().m_still_visible_time};
    if (batchExpiry && TaskScheduler && m_stalker && m_objects->size() >= 64)
    {
        expiry.split = m_objects->size() / 2;
        // The sensory read below only copies the feel-vision list. The game thread remains
        // the owner of squad memory and the other half of the expiry pass touches disjoint records.
        expiryTask = &TaskScheduler->AddTask([work = &expiry]
        {
            ZoneScopedN("MemoryBatch/expiry");
            work->executor = TaskManager::GetCurrentWorkerID();
            work->result->clear();
            for (size_t i = work->split; i < work->records->size(); ++i)
                if ((*work->records)[i].m_level_time + work->stillVisible < work->now)
                    work->result->push_back(u32(i));
        });
    }
#endif

    START_PROFILE("Memory Manager/visuals/update/feel_vision_get")
    if (m_object)
        m_object->feel_vision_get(m_visible_objects);
    else
    {
        VERIFY(m_client);
        m_client->feel_vision_get(m_visible_objects);
    }
    STOP_PROFILE

    START_PROFILE("Memory Manager/visuals/update/make_invisible")
    {
        const auto expire = [&](size_t i)
        {
            auto& record = (*m_objects)[i];
            if (record.visible(mask))
            {
                record.visible(mask, false);
                SoundPerception::Changed(*m_objects, record);
            }
        };
        const auto isExpired = [&](size_t i)
        {
            return (*m_objects)[i].m_level_time + current_state().m_still_visible_time < Device.dwTimeGlobal;
        };
        size_t first = 0;
#if XR_PERF_METRICS
        if (expiryTask)
        {
            for (; first < expiry.split; ++first)
                if (isExpired(first))
                    expire(first);

            auto& stats = expiryStats;
            const auto waitStart = xray::perf::Ticks();
            TaskScheduler->Wait(*expiryTask);
            stats.waitTicks += xray::perf::Ticks() - waitStart;
            ++stats.batches;
            stats.remote += expiry.executor != TaskManager::GetCurrentWorkerID();

            if (expiry.now != Device.dwTimeGlobal || expiry.stillVisible != current_state().m_still_visible_time)
                ++stats.fallback;
            else if (shadowExpiry)
            {
                size_t prepared = 0;
                for (size_t i = expiry.split; i < m_objects->size(); ++i)
                {
                    if (isExpired(i))
                    {
                        if (prepared >= expired.size() || expired[prepared] != i)
                        {
                            ++stats.errors;
                            break;
                        }
                        ++prepared;
                    }
                }
                stats.errors += prepared != expired.size();
                ++stats.compared;
            }
            else
            {
                for (const u32 i : expired)
                    expire(i);
                first = m_objects->size();
                ++stats.used;
            }

            if (stats.batches >= 128 || stats.errors)
            {
                Msg("* [memory_expiry] shadow=%d batches=%u remote=%u compared=%u used=%u fallback=%u errors=%u wait_ms=%.3f",
                    int(shadowExpiry), stats.batches, stats.remote, stats.compared, stats.used, stats.fallback,
                    stats.errors, xray::perf::TicksToMilliseconds(stats.waitTicks));
                stats = {};
            }
        }
#endif
        for (; first < m_objects->size(); ++first)
            if (isExpired(first))
                expire(first);
    }
    STOP_PROFILE

    START_PROFILE("Memory Manager/visuals/update/add_visibles")
    {
        xr_vector<IGameObject*>::const_iterator I = m_visible_objects.begin();
        xr_vector<IGameObject*>::const_iterator E = m_visible_objects.end();
        // F4: the mask of the start of the update when nothing on the way can run Lua (see add_visible_object).
        // F14: the same for the observer (eye, view range and fov): nothing in this loop moves the NPC, turns its head
        // or changes its zoom, so one eye serves every object; taken on the first object that needs it
        const bool no_lua_on_the_way = !!npc_perf_visible_value_native;
        const squad_mask_type* known_mask = no_lua_on_the_way ? &mask : nullptr;
        SEyeView eye;
        SEyeView* shared_eye = no_lua_on_the_way ? &eye : nullptr;
        for (; I != E; ++I)
            add_visible_object(*I, time_delta, false, known_mask, shared_eye);
    }
    STOP_PROFILE

    START_PROFILE("Memory Manager/visuals/update/make_not_yet_visible")
    {
        xr_vector<CNotYetVisibleObject>::iterator I = m_not_yet_visible_objects.begin();
        xr_vector<CNotYetVisibleObject>::iterator E = m_not_yet_visible_objects.end();
        for (; I != E; ++I)
            if ((*I).m_update_time < Device.dwTimeGlobal)
                (*I).m_value = 0.f;
    }
    STOP_PROFILE

    START_PROFILE("Memory Manager/visuals/update/removing_offline")
    // verifying if object is online
    {
        SoundPerception::EraseIf(*m_objects, SRemoveOfflinePredicate());
    }

    // verifying if object is online
    {
        m_not_yet_visible_objects.erase(std::remove_if(m_not_yet_visible_objects.begin(),
                                            m_not_yet_visible_objects.end(), SRemoveOfflinePredicate()),
            m_not_yet_visible_objects.end());
    }
    STOP_PROFILE

#if 0 // def DEBUG
	if (m_stalker) {
		CAgentMemberManager::MEMBER_STORAGE::const_iterator	I = m_stalker->agent_manager().member().members().begin();
		CAgentMemberManager::MEMBER_STORAGE::const_iterator	E = m_stalker->agent_manager().member().members().end();
		for ( ; I != E; ++I)
			(*I)->object().memory().visual().check_visibles();
	}
#endif

    if (m_object && g_actor)
    {
        if (m_object->is_relation_enemy(Actor()))
        {
            xr_vector<CNotYetVisibleObject>::iterator I = std::find_if(m_not_yet_visible_objects.begin(),
                m_not_yet_visible_objects.end(), CNotYetVisibleObjectPredicate(Actor()));
            if (I != m_not_yet_visible_objects.end())
            {
                SetActorVisibility(m_object->ID(), clampr((*I).m_value / visibility_threshold(), 0.f, 1.f));
            }
            else
                SetActorVisibility(m_object->ID(), 0.f);
        }
        else
            SetActorVisibility(m_object->ID(), 0.f);
    }

    STOP_PROFILE
}

static inline bool is_object_valuable_to_save(
    CCustomMonster const* const self, MemorySpace::CVisibleObject const& object)
{
    CEntityAlive const* const entity_alive = smart_cast<CEntityAlive const*>(object.m_object);
    if (!entity_alive)
        return false;

    if (!entity_alive->g_Alive())
        return true;

    return self->is_relation_enemy(entity_alive);
}

void CVisualMemoryManager::save(NET_Packet& packet) const
{
    if (m_client)
        return;

    if (!m_object->g_Alive())
        return;

    //	Msg("before saving object %s[%d]", m_object->cName().c_str(), packet.w_tell() );
    u32 count = 0;
    VISIBLES::const_iterator I = objects().begin();
    VISIBLES::const_iterator const E = objects().end();
    for (; I != E; ++I)
    {
        if (is_object_valuable_to_save(m_object, *I))
            ++count;
    }

    packet.w_u8((u8)count);

    if (!count)
        return;

    for (I = objects().begin(); I != E; ++I)
    {
        if (!is_object_valuable_to_save(m_object, *I))
            continue;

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
        packet.w_u64((*I).m_visible.flags);
    }

    //	Msg("after saving object %s[%d]", m_object->cName().c_str(), packet.w_tell() );
}

void CVisualMemoryManager::load(IReader& packet)
{
    if (m_client)
        return;

    if (!m_object->g_Alive())
        return;

    typedef CClientSpawnManager::CALLBACK_TYPE CALLBACK_TYPE;
    CALLBACK_TYPE callback;
    callback.bind(&m_object->memory(), &CMemoryManager::on_requested_spawn);

    int count = packet.r_u8();
    for (int i = 0; i < count; ++i)
    {
        CDelayedVisibleObject delayed_object;
        delayed_object.m_object_id = packet.r_u16();

        CVisibleObject& object = delayed_object.m_visible_object;
        object.set_object(smart_cast<CGameObject*>(Level().Objects.net_Find(delayed_object.m_object_id)));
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
        object.m_visible.assign(packet.r_u64());

        if (object.m_object)
        {
            add_visible_object(object);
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

void CVisualMemoryManager::clear_delayed_objects()
{
    if (m_client)
        return;

    if (m_delayed_objects.empty())
        return;

    CClientSpawnManager& manager = Level().client_spawn_manager();
    DELAYED_VISIBLE_OBJECTS::const_iterator I = m_delayed_objects.begin();
    DELAYED_VISIBLE_OBJECTS::const_iterator E = m_delayed_objects.end();
    for (; I != E; ++I)
        manager.remove((*I).m_object_id, m_object->ID());

    m_delayed_objects.clear();
}

void CVisualMemoryManager::on_requested_spawn(IGameObject* object)
{
    DELAYED_VISIBLE_OBJECTS::iterator I = m_delayed_objects.begin();
    DELAYED_VISIBLE_OBJECTS::iterator E = m_delayed_objects.end();
    for (; I != E; ++I)
    {
        if ((*I).m_object_id != object->ID())
            continue;

        if (m_object->g_Alive())
        {
            (*I).m_visible_object.set_object(smart_cast<CGameObject*>(object));
            VERIFY((*I).m_visible_object.m_object);
            add_visible_object((*I).m_visible_object);
        }

        m_delayed_objects.erase(I);
        return;
    }
}
