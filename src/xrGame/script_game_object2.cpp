////////////////////////////////////////////////////////////////////////////
//	Module 		: script_game_object_script2.cpp
//	Created 	: 17.11.2004
//  Modified 	: 17.11.2004
//	Author		: Dmitriy Iassenev
//	Description : Script game object class script export
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "sound_perception.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"
#include "xrPhysics/PHStepDefer.h"
#include "ai_space.h"
#include "xrScriptEngine/script_engine.hpp"
#include "Explosive.h"
#include "script_zone.h"
#include "object_handler.h"
#include "script_hit.h"
#include "Include/xrRender/Kinematics.h"
#include "PDA.h"
#include "InfoPortion.h"
#include "memory_manager.h"
#include "AI_PhraseDialogManager.h"
#include "xrMessages.h"
#include "CustomMonster.h"
#include "memory_manager.h"
#include "visual_memory_manager.h"
#include "sound_memory_manager.h"
#include "hit_memory_manager.h"
#include "enemy_manager.h"
#include "item_manager.h"
#include "danger_manager.h"
#include "memory_space.h"
#include "Actor.h"
#include "Include/xrRender/Kinematics.h"
#include "xrEngine/CameraBase.h"
#include "ai/stalker/ai_stalker.h"
#include "Car.h"
#include "movement_manager.h"
#include "detail_path_manager.h"
#include "Level.h"
#include "xrPhysics/IPHWorld.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "xrServerEntities/xrServer_Objects_Abstract.h"

namespace
{
// CDangerObject can keep stale IGameObject* after entity destroy (race with remove_links); virtual ID() then jumps via null vptr.
u16 script_danger_object_net_id(const IGameObject* o)
{
    if (!o)
        return u16(-1);
#if defined(XR_PLATFORM_WINDOWS) && defined(_MSC_VER)
    __try { return o->ID(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return u16(-1); }
#else
    return o->ID();
#endif
}

// CEnemyManager::selected() can race entity destroy during unload / mass deletes; read ID only inside SEH when needed.
u16 script_enemy_selected_net_id(const CCustomMonster* monster)
{
    if (!monster)
        return u16(-1);
    const CEntityAlive* selected = monster->memory().enemy().selected();
    if (!selected)
        return u16(-1);
#if defined(XR_PLATFORM_WINDOWS) && defined(_MSC_VER)
    __try
    {
        const CGameObject* go = smart_cast<const CGameObject*>(selected);
        if (!go || !selected->g_Alive() || selected->getDestroy())
            return u16(-1);
        return go->ID();
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return u16(-1); }
#else
    const CGameObject* go = smart_cast<const CGameObject*>(selected);
    if (!go || !selected->g_Alive() || selected->getDestroy())
        return u16(-1);
    return go->ID();
#endif
}

u16 script_item_selected_net_id(const CCustomMonster* monster)
{
    if (!monster)
        return u16(-1);
    const CGameObject* sel = monster->memory().item().selected();
    if (!sel)
        return u16(-1);
#if defined(XR_PLATFORM_WINDOWS) && defined(_MSC_VER)
    __try
    {
        if (sel->getDestroy())
            return u16(-1);
        return sel->ID();
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return u16(-1); }
#else
    if (sel->getDestroy())
        return u16(-1);
    return sel->ID();
#endif
}

// True if danger's object()/dependent_object() still resolve in the level registry (or are null).
bool script_danger_references_resolved(const CDangerObject* danger)
{
#if defined(XR_PLATFORM_WINDOWS) && defined(_MSC_VER)
    __try
    {
#endif
        if (!danger)
            return false;

        const CEntityAlive* ent = danger->object();
        if (ent)
        {
            const u16 id = script_danger_object_net_id(ent);
            if (id == u16(-1))
                return false;
            IGameObject* go = Level().Objects.net_Find(id);
            if (go != static_cast<const IGameObject*>(ent))
                return false;
        }

        const IGameObject* dep = danger->dependent_object();
        if (dep)
        {
            const u16 id = script_danger_object_net_id(dep);
            if (id == u16(-1))
                return false;
            IGameObject* go = Level().Objects.net_Find(id);
            if (go != dep)
                return false;
        }

        return true;
#if defined(XR_PLATFORM_WINDOWS) && defined(_MSC_VER)
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
#endif
}
} // namespace

void CScriptGameObject::explode(u32 level_time)
{
    CExplosive* explosive = smart_cast<CExplosive*>(&object());
    if (object().H_Parent())
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CExplosive : cannot explode object wiht parent!");
        return;
    }

    if (!explosive)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CExplosive : cannot access class member explode!");
    else
    {
        Fvector normal;
        explosive->FindNormal(normal);
        explosive->SetInitiator(object().ID());
        explosive->GenExplodeEvent(object().Position(), normal);
    }
}

bool CScriptGameObject::active_zone_contact(u16 id)
{
    CScriptZone* script_zone = smart_cast<CScriptZone*>(&object());
    if (!script_zone)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CScriptZone : cannot access class member active_zone_contact!");
        return (false);
    }
    return (script_zone->active_contact(id));
}

CScriptGameObject* CScriptGameObject::best_weapon()
{
    CObjectHandler* object_handler = smart_cast<CAI_Stalker*>(&object());
    if (!object_handler)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CScriptEntity : cannot access class member best_weapon!");
        return (0);
    }
    else
    {
        //Alundaio: extra security
        // 45-engine-ai-audit.md, N12: one best_weapon() call (each one runs update_best_item_info: the Lua lookup
        // and a full inventory scan); the three former calls also could return different items.
        CInventoryItem* inv_object = object_handler->best_weapon();
        CGameObject* game_object = inv_object ? &inv_object->object() : nullptr;
        if (!game_object)
            return nullptr;
        if (!inv_object)
            return nullptr;
        if (!inv_object->m_section_id.c_str())
            return nullptr;
        if (!inv_object->m_pInventory)
            return nullptr;
        if (!game_object->NameSection)
            return nullptr;
        if (!pSettings->section_exist(game_object->NameSection))
            return nullptr;
        if (!pSettings->section_exist(inv_object->m_section_id))
        {
            Msg("CScriptGameObject::best_weapon 1, inv_object=[%s]", inv_object->m_name.c_str());
            Msg("CScriptGameObject::best_weapon 2, inv_object=[%d]", pSettings->section_exist(inv_object->m_section_id));
            Msg("CScriptGameObject::best_weapon 3, inv_object=[%s]", inv_object->m_section_id.c_str());
            return nullptr;
        }

        if (!game_object->cNameSect())
            return nullptr;
        if (!game_object->H_Parent())
            return nullptr;


        if (game_object->H_Parent()->ID() != object().ID())
            return nullptr;
        //-Alundaio
        return game_object->lua_game_object();
    }
}

void CScriptGameObject::set_item(MonsterSpace::EObjectAction object_action)
{
    CObjectHandler* object_handler = smart_cast<CAI_Stalker*>(&object());
    if (!object_handler)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CObjectHandler : cannot access class member set_item!");
    else
        object_handler->set_goal(object_action);
}

void CScriptGameObject::set_item(MonsterSpace::EObjectAction object_action, CScriptGameObject* lua_game_object)
{
    CObjectHandler* object_handler = smart_cast<CAI_Stalker*>(&object());
    if (!object_handler)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CObjectHandler : cannot access class member set_item!");
    else
        object_handler->set_goal(object_action, lua_game_object ? &lua_game_object->object() : 0);
}

void CScriptGameObject::set_item(
    MonsterSpace::EObjectAction object_action, CScriptGameObject* lua_game_object, u32 queue_size)
{
    CObjectHandler* object_handler = smart_cast<CAI_Stalker*>(&object());
    if (!object_handler)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CObjectHandler : cannot access class member set_item!");
    else
        object_handler->set_goal(
            object_action, lua_game_object ? &lua_game_object->object() : 0, queue_size, queue_size);
}

void CScriptGameObject::set_item(
    MonsterSpace::EObjectAction object_action, CScriptGameObject* lua_game_object, u32 queue_size, u32 queue_interval)
{
    CObjectHandler* object_handler = smart_cast<CAI_Stalker*>(&object());
    if (!object_handler)
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CObjectHandler : cannot access class member set_item!");
    else
        object_handler->set_goal(object_action, lua_game_object ? &lua_game_object->object() : 0, queue_size,
            queue_size, queue_interval, queue_interval);
}

void CScriptGameObject::play_cycle(LPCSTR anim, bool mix_in)
{
    IKinematicsAnimated* sa = smart_cast<IKinematicsAnimated*>(object().Visual());
    if (sa)
    {
        MotionID m = sa->ID_Cycle(anim);
        if (m)
            sa->PlayCycle(m, (BOOL)mix_in);
        else
        {
            GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CGameObject : has not cycle %s", anim);
        }
    }
    else
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CGameObject : is not animated object");
    }
}

void CScriptGameObject::play_cycle(LPCSTR anim) { play_cycle(anim, true); }
void CScriptGameObject::Hit(CScriptHit* tpLuaHit)
{
    CScriptHit& tLuaHit = *tpLuaHit;
    NET_Packet P;
    SHit HS;
    HS.GenHeader(GE_HIT, object().ID()); //	object().u_EventGen(P,GE_HIT,object().ID());
    THROW2(tLuaHit.m_tpDraftsman,
        "Where is hit initiator??!"); //	THROW2			(tLuaHit.m_tpDraftsman,"Where is hit initiator??!");
    HS.whoID = u16(tLuaHit.m_tpDraftsman->ID()); //	P.w_u16			(u16(tLuaHit.m_tpDraftsman->ID()));
    HS.weaponID = 0; //	P.w_u16			(0);
    HS.dir = tLuaHit.m_tDirection; //	P.w_dir			(tLuaHit.m_tDirection);
    HS.power = tLuaHit.m_fPower; //	P.w_float		(tLuaHit.m_fPower);
    IKinematics* V = smart_cast<IKinematics*>(
        object().Visual()); //	IKinematics		*V = smart_cast<IKinematics*>(object().Visual());
    VERIFY(V); //	VERIFY			(V);
    if (xr_strlen(tLuaHit.m_caBoneName)) //	if (xr_strlen	(tLuaHit.m_caBoneName))
        HS.boneID = (V->LL_BoneID(tLuaHit.m_caBoneName)); //		P.w_s16		(V->LL_BoneID(tLuaHit.m_caBoneName));
    else //	else
        HS.boneID = (s16(0)); //		P.w_s16		(s16(0));
    HS.p_in_bone_space = Fvector().set(0, 0, 0); //	P.w_vec3		(Fvector().set(0,0,0));
    HS.impulse = tLuaHit.m_fImpulse; //	P.w_float		(tLuaHit.m_fImpulse);
    HS.hit_type = (ALife::EHitType)(tLuaHit.m_tHitType); //	P.w_u16			(u16(tLuaHit.m_tHitType));
    HS.Write_Packet(P);

    object().u_EventSend(P);
}

#pragma todo("Dima to Dima : find out why user defined conversion operators work incorrect")

CScriptGameObject::operator IGameObject*() { return (&object()); }
CScriptGameObject* CScriptGameObject::GetBestEnemy()
{
    const u32 now = Device.dwTimeGlobal;
    const CCustomMonster* monster = smart_cast<const CCustomMonster*>(&object());
    if (!monster)
    {
        m_best_enemy_cache_time = now;
        m_best_enemy_cache_id = u16(-1);
        return nullptr;
    }

    const u16 resolved_id = script_enemy_selected_net_id(monster);

    if (m_best_enemy_cache_time == now && m_best_enemy_cache_id == resolved_id)
    {
        if (resolved_id == u16(-1))
            return nullptr;
        CEntityAlive* alive = smart_cast<CEntityAlive*>(Level().Objects.net_Find(resolved_id));
        if (!alive || !alive->g_Alive() || alive->getDestroy())
            return nullptr;
        return alive->lua_game_object();
    }

    m_best_enemy_cache_time = now;
    m_best_enemy_cache_id = resolved_id;

    if (resolved_id == u16(-1))
        return nullptr;

    CGameObject* go = smart_cast<CGameObject*>(Level().Objects.net_Find(resolved_id));
    if (!go || go->getDestroy())
        return nullptr;

    CEntityAlive* alive = smart_cast<CEntityAlive*>(go);
    if (!alive || !alive->g_Alive())
        return nullptr;

    return alive->lua_game_object();
}

// 48-engine-lua-userdata.md: for scripts that need only the id or the presence of the best enemy. GetBestEnemy() itself
// (the same per-frame cache and the alive/destroy checks), the enemy's id instead of its game_object.
u16 CScriptGameObject::GetBestEnemyId()
{
    const CScriptGameObject* enemy = GetBestEnemy();
    return enemy ? enemy->ID() : u16(-1);
}

bool CScriptGameObject::HasBestEnemy() { return GetBestEnemy() != nullptr; }

// 48-engine-lua-userdata.md: best_weapon() (the same checks and its error for a non-stalker), the weapon's id
u16 CScriptGameObject::best_weapon_id()
{
    const CScriptGameObject* weapon = best_weapon();
    return weapon ? weapon->ID() : u16(-1);
}

// 48-engine-lua-userdata.md: what a:position():distance_to(b:position()) computes, from the same Position() values
float CScriptGameObject::DistanceTo(const CScriptGameObject& other) const
{
    return Position().distance_to(other.Position());
}

float CScriptGameObject::DistanceToSqr(const CScriptGameObject& other) const
{
    return Position().distance_to_sqr(other.Position());
}

const CDangerObject* CScriptGameObject::GetBestDanger() const
{
    const CCustomMonster* monster = smart_cast<const CCustomMonster*>(&object());
    if (!monster)
        return nullptr;

    const CDangerObject* result = monster->memory().danger().selected();
    if (!result)
        return nullptr;

    // Do not cache: m_selected can point at reallocated vector storage; embedded entity ptrs can dangle after unload.
    if (!script_danger_references_resolved(result))
        return nullptr;

    return result;
}

SScriptBestDangerSnapshot CScriptGameObject::GetBestDangerSnapshot() const
{
    SScriptBestDangerSnapshot result;
    const CDangerObject* danger = GetBestDanger();
    if (!danger)
        return result;

    result.m_valid = true;
    result.m_type = u32(danger->type());
    result.m_perceive_type = u32(danger->perceive_type());
    result.m_time = danger->time();
    result.m_position = danger->position();

    const CEntityAlive* danger_object = danger->object();
    result.m_object_id = script_danger_object_net_id(danger_object);

    const IGameObject* dependent_object = danger->dependent_object();
    result.m_dependent_object_id = script_danger_object_net_id(dependent_object);

    return result;
}

CScriptGameObject* CScriptGameObject::GetBestItem()
{
    const u32 now = Device.dwTimeGlobal;
    const CCustomMonster* monster = smart_cast<const CCustomMonster*>(&object());
    if (!monster)
    {
        m_best_item_cache_time = now;
        m_best_item_cache_id = u16(-1);
        return nullptr;
    }

    const u16 resolved_id = script_item_selected_net_id(monster);

    if (m_best_item_cache_time == now && m_best_item_cache_id == resolved_id)
    {
        if (resolved_id == u16(-1))
            return nullptr;
        CGameObject* go = smart_cast<CGameObject*>(Level().Objects.net_Find(resolved_id));
        if (!go || go->getDestroy())
            return nullptr;
        return go->lua_game_object();
    }

    m_best_item_cache_time = now;
    m_best_item_cache_id = resolved_id;

    if (resolved_id == u16(-1))
        return nullptr;

    CGameObject* go = smart_cast<CGameObject*>(Level().Objects.net_Find(resolved_id));
    if (!go || go->getDestroy())
        return nullptr;

    return go->lua_game_object();
}

u32 CScriptGameObject::memory_time(const CScriptGameObject& lua_game_object)
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CScriptEntity : cannot access class member memory!");
        return (0);
    }
    else
        return (monster->memory().memory_time(&lua_game_object.object()));
}

Fvector CScriptGameObject::memory_position(const CScriptGameObject& lua_game_object)
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CScriptEntity : cannot access class member memory!");
        return (Fvector().set(0.f, 0.f, 0.f));
    }
    else
        return (monster->memory().memory_position(&lua_game_object.object()));
}

void CScriptGameObject::enable_memory_object(CScriptGameObject* game_object, bool enable)
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CGameObject : cannot access class member enable_memory_object!");
    else
        monster->memory().enable(&game_object->object(), enable);
}

const xr_vector<CNotYetVisibleObject>& CScriptGameObject::not_yet_visible_objects() const
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CGameObject : cannot access class member not_yet_visible_objects!");
        NODEFAULT;
    }
    return (monster->memory().visual().not_yet_visible_objects());
}

float CScriptGameObject::visibility_threshold() const
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CGameObject : cannot access class member visibility_threshold!");
        NODEFAULT;
    }
    return (monster->memory().visual().visibility_threshold());
}

void CScriptGameObject::enable_vision(bool value)
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CVisualMemoryManager : cannot access class member enable_vision!");
        return;
    }
    monster->memory().visual().enable(value);
}

bool CScriptGameObject::vision_enabled() const
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CVisualMemoryManager : cannot access class member vision_enabled!");
        return (false);
    }
    return (monster->memory().visual().enabled());
}

void CScriptGameObject::set_sound_threshold(float value)
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CSoundMemoryManager : cannot access class member set_sound_threshold!");
        return;
    }
    monster->memory().sound().set_threshold(value);
    SoundPerception::HearingChanged(monster->memory().sound());
}

void CScriptGameObject::restore_sound_threshold()
{
    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CSoundMemoryManager : cannot access class member restore_sound_threshold!");
        return;
    }
    monster->memory().sound().restore_threshold();
    SoundPerception::HearingChanged(monster->memory().sound());
}

void CScriptGameObject::SetStartDialog(LPCSTR dialog_id)
{
    CAI_PhraseDialogManager* pDialogManager = smart_cast<CAI_PhraseDialogManager*>(&object());
    if (!pDialogManager)
        return;
    pDialogManager->SetStartDialog(dialog_id);
}

void CScriptGameObject::GetStartDialog()
{
    CAI_PhraseDialogManager* pDialogManager = smart_cast<CAI_PhraseDialogManager*>(&object());
    if (!pDialogManager)
        return;
    pDialogManager->GetStartDialog();
}
void CScriptGameObject::RestoreDefaultStartDialog()
{
    CAI_PhraseDialogManager* pDialogManager = smart_cast<CAI_PhraseDialogManager*>(&object());
    if (!pDialogManager)
        return;
    pDialogManager->RestoreDefaultStartDialog();
}

bool CScriptGameObject::DeferWhilePhysicsStep(const std::function<void(CScriptGameObject&)>& op)
{
    // Only while a step really runs beside this thread (B6 early physics kick: Game thread Lua, ALife Lua in
    // seqParallel, the render): with no step in flight the teleport stays immediate, as before.
    // (ph_step_defer::DeferForObject: the same queue and object lookup by ID as the physics API deferrals,
    // counted as physics/defer/teleport.)
    ph_step_defer::ScriptCallScope script_call;
    return ph_step_defer::DeferForObject(ph_step_defer::Kind::Teleport, object().ID(), [op](IGameObject& owner)
    {
        // Main thread, after the step: no step in flight any more, so the call below runs for real.
        if (CGameObject* obj = smart_cast<CGameObject*>(&owner))
            op(*obj->lua_game_object());
    });
}

void CScriptGameObject::SetActorPosition(Fvector pos)
{
    if (DeferWhilePhysicsStep([pos](CScriptGameObject& o) { o.SetActorPosition(pos); }))
        return;
    CActor* actor = smart_cast<CActor*>(&object());
    if (actor)
    {
        Fmatrix F = actor->XFORM();
        F.c = pos;
        actor->ForceTransform(F);
        //		actor->XFORM().c = pos;
    }
    else
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "ScriptGameObject : attempt to call SetActorPosition method for non-actor object");
}

void CScriptGameObject::SetNpcPosition(Fvector pos)
{
    if (DeferWhilePhysicsStep([pos](CScriptGameObject& o) { o.SetNpcPosition(pos); }))
        return;
    CCustomMonster* obj = smart_cast<CCustomMonster*>(&object());
    if (obj)
    {
        Fmatrix F = obj->XFORM();
        F.c = pos;
        obj->movement().detail().make_inactual();
        if (obj->animation_movement_controlled())
            obj->destroy_anim_mov_ctrl();
        obj->ForceTransform(F);
        //		actor->XFORM().c = pos;
    }
    else
        GEnv.ScriptEngine->script_log(LuaMessageType::Error,
            "ScriptGameObject : attempt to call SetActorPosition method for non-CCustomMonster object");
}

void CScriptGameObject::SetActorDirection(float dir)
{
    CActor* actor = smart_cast<CActor*>(&object());
    if (actor)
    {
        actor->cam_Active()->Set(dir, 0, 0);
        //		actor->XFORM().setXYZ(0,dir,0);
    }
    else
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "ScriptGameObject : attempt to call SetActorDirection method for non-actor object");
}

void CScriptGameObject::DisableHitMarks(bool disable)
{
    CActor* actor = smart_cast<CActor*>(&object());
    if (actor)
        actor->DisableHitMarks(disable);
    else
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "ScriptGameObject : attempt to call DisableHitMarks method for non-actor object");
}

bool CScriptGameObject::DisableHitMarks() const
{
    CActor* actor = smart_cast<CActor*>(&object());
    if (actor)
        return actor->DisableHitMarks();
    else
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "ScriptGameObject : attempt to call DisableHitMarks method for non-actor object");
        return false;
    }
}

Fvector CScriptGameObject::GetMovementSpeed() const
{
    CActor* actor = smart_cast<CActor*>(&object());
    if (!actor)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "ScriptGameObject : attempt to call GetMovementSpeed method for non-actor object");
        NODEFAULT;
    }
    return actor->GetMovementSpeed();
}

CHolderCustom* CScriptGameObject::get_current_holder()
{
    CActor* actor = smart_cast<CActor*>(&object());

    if (actor)
        return actor->Holder();
    else
        return NULL;
}

void CScriptGameObject::set_ignore_monster_threshold(float ignore_monster_threshold)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member set_ignore_monster_threshold!");
        return;
    }
    clamp(ignore_monster_threshold, 0.f, 1.f);
    stalker->memory().enemy().ignore_monster_threshold(ignore_monster_threshold);
}

void CScriptGameObject::restore_ignore_monster_threshold()
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member restore_ignore_monster_threshold!");
        return;
    }
    stalker->memory().enemy().restore_ignore_monster_threshold();
}

float CScriptGameObject::ignore_monster_threshold() const
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member ignore_monster_threshold!");
        return (0.f);
    }
    return (stalker->memory().enemy().ignore_monster_threshold());
}

void CScriptGameObject::set_max_ignore_monster_distance(const float& max_ignore_monster_distance)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member set_max_ignore_monster_distance!");
        return;
    }
    stalker->memory().enemy().max_ignore_monster_distance(max_ignore_monster_distance);
}

void CScriptGameObject::restore_max_ignore_monster_distance()
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member restore_max_ignore_monster_distance!");
        return;
    }
    stalker->memory().enemy().restore_max_ignore_monster_distance();
}

float CScriptGameObject::max_ignore_monster_distance() const
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member max_ignore_monster_distance!");
        return (0.f);
    }
    return (stalker->memory().enemy().max_ignore_monster_distance());
}

CCar* CScriptGameObject::get_car()
{
    CCar* car = smart_cast<CCar*>(&object());
    if (!car)
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "CGameObject : cannot access class member get_car!");
        NODEFAULT;
    }
    return car;
}

#ifdef DEBUG
void CScriptGameObject::debug_planner(const script_planner* planner)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member debug_planner!");
        return;
    }

    stalker->debug_planner(planner);
}
#endif

u32 CScriptGameObject::location_on_path(float distance, Fvector* location)
{
    if (!location)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : location_on_path -> specify destination location!");
        return (u32(-1));
    }

    CCustomMonster* monster = smart_cast<CCustomMonster*>(&object());
    if (!monster)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member location_on_path!");
        return (u32(-1));
    }

    VERIFY(location);
    return (monster->movement().detail().location_on_path(monster, distance, *location));
}

bool CScriptGameObject::is_there_items_to_pickup() const
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member is_there_items_to_pickup!");
        return false;
    }
    return (!!stalker->memory().item().selected());
}

void CScriptGameObject::RemoveDanger(const CDangerObject& dobject)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
        return;

    stalker->memory().danger().remove(dobject);
}

void CScriptGameObject::RemoveMemorySoundObject(const MemorySpace::CSoundObject& memory_object)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
        return;

    stalker->memory().sound().remove(&memory_object);
}

void CScriptGameObject::RemoveMemoryHitObject(const MemorySpace::CHitObject& memory_object)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
        return;

    stalker->memory().hit().remove(&memory_object);
}

void CScriptGameObject::RemoveMemoryVisibleObject(const MemorySpace::CVisibleObject& memory_object)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
        return;

    stalker->memory().visual().remove(&memory_object);
}

void CScriptGameObject::ResetBoneProtections(pcstr imm_sect, pcstr bone_sect)
{
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object());
    if (!stalker)
    {
        GEnv.ScriptEngine->script_log(
            LuaMessageType::Error, "CAI_Stalker : cannot access class member ResetBoneProtections!");
        return;
    }

    stalker->ResetBoneProtections(imm_sect, bone_sect);
}

void CScriptGameObject::set_visual_name(pcstr visual)
{
    // A live stalker: the whole model change (animations, bones, physics), else the model rolled into a ball - the
    // managers kept the old one (plans/addon_companion_extended/npc_visual.md). Online only, as before: the server
    // object is not touched. ChangeVisual defers to the end of the frame itself (B2.2 below)
    if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object()); stalker && stalker->g_Alive() && visual && *visual)
    {
        stalker->ChangeVisual(visual);
        return;
    }
    // B2.2 (plans/optimization_mt/16-b2-overlap-races.md): Lua on the Game thread runs beside the render, which reads
    // renderable.visual (published before its callbacks and OnChangeVisual, null for an empty name): the model is
    // changed at the end of the frame, get_visual_name returns the old one until then
    if (CGameObject::ShouldDeferToPostJoin())
    {
        const shared_str name = visual;
        CGameObject::PostJoinForObject(object().ID(), [name](CGameObject& obj) { obj.cNameVisual_set(name); });
        return;
    }
    object().cNameVisual_set(visual);
}

bool CScriptGameObject::set_visual(pcstr visual)
{
    // plans/addon_companion_extended/npc_visual.md. The name as the server object keeps it (CSE_Visual::set_visual):
    // without ".ogf", lower case, backslashes - so get_visual_name and the save agree
    string_path name{};
    if (visual)
    {
        xr_strcpy(name, visual);
        _Trim(name);
        for (char* c = name; *c; ++c)
            if (*c == '/')
                *c = '\\';
        xr_strlwr(name);
        const size_t length = xr_strlen(name);
        if (length > 4 && 0 == xr_strcmp(name + length - 4, ".ogf"))
            name[length - 4] = 0;
    }
    string_path file;
    if (!*name || xr_strlen(name) + 5 > sizeof(file))
    {
        Msg("! [visual] set_visual [%s]: an empty or too long model name", object().cName().c_str());
        return false;
    }
    strconcat(file, name, ".ogf");
    if (!FS.exist("$game_meshes$", file))
    {
        Msg("! [visual] set_visual [%s]: no model file meshes\\%s", object().cName().c_str(), file);
        return false;
    }

    // A live stalker (traders too): bones, animations, physics are rebuilt, the server object is written once the model
    // is set; on the Game thread beside the render - at the end of the frame (true is returned at once)
    if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(&object()))
        return stalker->ChangeVisual(name, true);

    // The actor: the path of an outfit (CActor::ChangeVisual defers itself). An outfit with its own actor visual puts
    // its model back when it is put on or taken off and on a load
    if (CActor* actor = smart_cast<CActor*>(&object()))
    {
        actor->ChangeVisual(name);
        if (ai().get_alife())
        {
            CSE_Abstract* const server = ai().alife().objects().object(actor->ID(), true);
            if (CSE_Visual* const server_visual = server ? smart_cast<CSE_Visual*>(server) : nullptr)
                server_visual->set_visual(name);
        }
        return true;
    }

    Msg("! [visual] set_visual [%s]: only a live stalker or the actor changes its model online, [%s] refused",
        object().cName().c_str(), name);
    return false;
}

pcstr CScriptGameObject::get_visual_name() const { return object().cNameVisual().c_str(); }
