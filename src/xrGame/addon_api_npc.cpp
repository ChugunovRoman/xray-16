#include "StdAfx.h"

#include <string_view>

// Plugin API, groups "npc" (what an NPC knows) and "script" (calling Lua from a plugin).
// The npc functions go through CScriptGameObject, the object Lua sees, so a plugin gets exactly the values of
// npc:best_enemy(), npc:best_danger(), npc:memory_time(...) - including their filters of dead or unloaded objects.
// Docs: wiki/doc/plugins/api/npc.md, wiki/doc/plugins/api/script.md

#include "addon_api_common.h"
#include "addon_api_alife_ext.h"
#include "addon_binders.h"
#include "addon_event_bus.h"
#include "addon_host.h"
// CScriptGameObject::object() is an inline defined in script_game_object_impl.h: without it the CMake
// unity builds (Linux, macOS) that group this file apart from that header fail to link
#include "script_game_object_impl.h"
#include "lua_spike_probe.h"

#include "ai_space.h"
#include "alife_object_registry.h"
#include "alife_simulator.h"
#include "xrCore/clsid.h"
#include "xrAICore/Navigation/game_graph.h"
#include <luabind/wrapper_base.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "CustomMonster.h"
#include "Inventory.h"
#include "inventory_item.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "danger_object.h"

// The danger types of gwp_api.h are CDangerObject::EDangerType (npc_best_danger hands the engine value on)
static_assert(GWP_DANGER_BULLET_RICOCHET == CDangerObject::eDangerTypeBulletRicochet);
static_assert(GWP_DANGER_ATTACK_SOUND == CDangerObject::eDangerTypeAttackSound);
static_assert(GWP_DANGER_ENTITY_ATTACKED == CDangerObject::eDangerTypeEntityAttacked);
static_assert(GWP_DANGER_ENTITY_DEATH == CDangerObject::eDangerTypeEntityDeath);
static_assert(GWP_DANGER_FRESH_ENTITY_CORPSE == CDangerObject::eDangerTypeFreshEntityCorpse);
static_assert(GWP_DANGER_ATTACKED == CDangerObject::eDangerTypeAttacked);
static_assert(GWP_DANGER_GRENADE == CDangerObject::eDangerTypeGrenade);
static_assert(GWP_DANGER_ENEMY_SOUND == CDangerObject::eDangerTypeEnemySound);
#include "entity_alive.h"
#include "EntityCondition.h"
#include "memory_manager.h"
#include "memory_space_impl.h"
#include "visual_memory_manager.h"
#include "Include/xrRender/Kinematics.h"
#include "InventoryOwner.h"
#include "HudItem.h"
#include "Weapon.h"
#include "Actor.h"
#include "ai/stalker/ai_stalker.h"
#include "stalker_movement_manager_smart_cover.h"
#include "Level.h"
#include "script_game_object.h"
#include "stalker_planner.h"
#include "xrScriptEngine/script_engine.hpp"
#include "xr_time.h"
#include "date_time.h"

// The item states of gwp_api.h are CHUDState::EHudStates and CWeapon::EWeaponStates (item_state hands the engine
// value on)
static_assert(GWP_ITEM_STATE_HIDDEN == CHUDState::eHidden);
static_assert(GWP_ITEM_STATE_IDLE == CHUDState::eIdle);
static_assert(GWP_ITEM_STATE_SHOWING == CHUDState::eShowing);
static_assert(GWP_ITEM_STATE_HIDING == CHUDState::eHiding);
static_assert(GWP_ITEM_STATE_BORE == CHUDState::eBore);
static_assert(GWP_ITEM_STATE_BOLT_THROW_START == CHUDState::eBoltThrowStart);
static_assert(GWP_ITEM_STATE_BOLT_THROW_IDLE == CHUDState::eBoltThrowIdle);
static_assert(GWP_ITEM_STATE_BOLT_THROW_END == CHUDState::eBoltThrowEnd);
static_assert(GWP_ITEM_STATE_ZOOM_START == CHUDState::eWpnZoomStart);
static_assert(GWP_ITEM_STATE_ZOOM_IDLE == CHUDState::eWpnZoomIdle);
static_assert(GWP_ITEM_STATE_ZOOM_END == CHUDState::eWpnZoomEnd);
static_assert(GWP_ITEM_STATE_LAST_BASE == CHUDState::eLastBaseState);
static_assert(GWP_ITEM_STATE_FIRE == CWeapon::eFire);
static_assert(GWP_ITEM_STATE_FIRE2 == CWeapon::eFire2);
static_assert(GWP_ITEM_STATE_RELOAD == CWeapon::eReload);
static_assert(GWP_ITEM_STATE_MISFIRE == CWeapon::eMisfire);
static_assert(GWP_ITEM_STATE_MAG_EMPTY == CWeapon::eMagEmpty);
static_assert(GWP_ITEM_STATE_SWITCH == CWeapon::eSwitch);
static_assert(GWP_ITEM_STATE_UNMISFIRE == CWeapon::eUnMisfire);
static_assert(GWP_ITEM_STATE_AIM_START == CWeapon::eAimStart);
static_assert(GWP_ITEM_STATE_AIM_END == CWeapon::eAimEnd);

namespace gw::addons
{
namespace
{
bool CheckNpcCall(pcstr group, pcstr function)
{
    if (IsMainThread())
        return true;
    Msg("! [%s] %s called outside the main thread, ignored", group, function);
    return false;
}

CGameObject* FindOnline(GwpObjectId id)
{
    if (!g_pGameLevel || id == GWP_INVALID_OBJECT_ID)
        return nullptr;
    CGameObject* object = smart_cast<CGameObject*>(Level().Objects.net_Find(id));
    return object && !object->getDestroy() ? object : nullptr;
}

// The Lua view of an NPC (stalker or monster), or nullptr.
CScriptGameObject* FindNpc(GwpObjectId id, pcstr function)
{
    if (!CheckNpcCall("npc", function))
        return nullptr;
    CGameObject* object = FindOnline(id);
    return object && smart_cast<CCustomMonster*>(object) ? object->lua_game_object() : nullptr;
}

// ---------------------------------------------------------------------------------------------
// Plugin API (group npc)
// ---------------------------------------------------------------------------------------------

GwpObjectId GWP_CALL ApiNpcBestEnemy(GwpObjectId id)
{
    CScriptGameObject* npc = FindNpc(id, "npc_best_enemy");
    const CScriptGameObject* enemy = npc ? npc->GetBestEnemy() : nullptr;
    return enemy ? enemy->ID() : GWP_INVALID_OBJECT_ID;
}

GwpObjectId GWP_CALL ApiNpcCurrentEnemy(GwpObjectId id)
{
    CScriptGameObject* npc = FindNpc(id, "npc_current_enemy");
    auto* monster = npc ? smart_cast<CCustomMonster*>(&npc->object()) : nullptr;
    // GetEnemy logs a script error for a dead NPC: answered "none" here without it
    if (!monster || !monster->g_Alive())
        return GWP_INVALID_OBJECT_ID;
    const CScriptGameObject* enemy = npc->GetEnemy();
    return enemy ? enemy->ID() : GWP_INVALID_OBJECT_ID;
}

int GWP_CALL ApiNpcBestDanger(GwpObjectId id, GwpDanger* out)
{
    // out->size is the sizeof(GwpDanger) of the plugin: a struct of an older (shorter) version gets its own bytes
    // only, one without even the type field gets nothing
    if (!out || out->size < offsetof(GwpDanger, type) + sizeof(uint32_t))
        return 0;
    const uint32_t size = out->size;
    GwpDanger result{};
    result.object = GWP_INVALID_OBJECT_ID;
    CScriptGameObject* npc = FindNpc(id, "npc_best_danger");
    const CDangerObject* danger = npc ? npc->GetBestDanger() : nullptr;
    if (danger)
    {
        result.type = static_cast<uint32_t>(danger->type());
        result.time = danger->time();
        result.object = danger->object() ? danger->object()->ID() : GWP_INVALID_OBJECT_ID;
        const Fvector& position = danger->position();
        result.position[0] = position.x;
        result.position[1] = position.y;
        result.position[2] = position.z;
    }
    std::memcpy(out, &result, std::min<size_t>(size, sizeof(GwpDanger)));
    // The bytes written, as *_stats answer: a plugin newer than the engine sees which fields it got
    out->size = static_cast<uint32_t>(std::min<size_t>(size, sizeof(GwpDanger)));
    return danger ? 1 : 0;
}

uint32_t GWP_CALL ApiNpcMemoryTime(GwpObjectId id, GwpObjectId other)
{
    CScriptGameObject* npc = FindNpc(id, "npc_memory_time");
    CGameObject* object = npc ? FindOnline(other) : nullptr;
    return object ? npc->memory_time(*object->lua_game_object()) : 0;
}

int GWP_CALL ApiNpcMemoryPosition(GwpObjectId id, GwpObjectId other, float out_xyz[3])
{
    if (out_xyz)
        out_xyz[0] = out_xyz[1] = out_xyz[2] = 0.f;
    CScriptGameObject* npc = FindNpc(id, "npc_memory_position");
    CGameObject* object = npc && out_xyz ? FindOnline(other) : nullptr;
    if (!object || !npc->memory_time(*object->lua_game_object()))
        return 0; // never seen, heard or hit: Lua gets a zero vector here
    const Fvector position = npc->memory_position(*object->lua_game_object());
    out_xyz[0] = position.x;
    out_xyz[1] = position.y;
    out_xyz[2] = position.z;
    return 1;
}

const char* GWP_CALL ApiCharacterCommunity(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "character_community"))
        return nullptr;
    // An inventory owner only (a stalker, the actor, a trader): CharacterCommunity logs a script error for
    // anything else.
    const CInventoryOwner* owner = smart_cast<const CInventoryOwner*>(FindOnline(id));
    return owner ? owner->CharacterInfo().Community().id().c_str() : nullptr;
}

GwpObjectId GWP_CALL ApiInventoryActiveItem(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "inventory_active_item"))
        return GWP_INVALID_OBJECT_ID;
    // An inventory owner only: GetActiveItem logs a script error for anything else.
    CInventoryOwner* owner = smart_cast<CInventoryOwner*>(FindOnline(id));
    const PIItem item = owner ? owner->inventory().ActiveItem() : nullptr;
    return item ? item->object().ID() : GWP_INVALID_OBJECT_ID;
}

uint32_t GWP_CALL ApiNpcFeelTouch(GwpObjectId id, GwpObjectId* out, uint32_t max)
{
    if (!CheckNpcCall("npc", "npc_feel_touch"))
        return 0;
    Feel::Touch* touch = smart_cast<Feel::Touch*>(FindOnline(id));
    if (!touch)
        return 0;
    const u32 count = static_cast<u32>(touch->feel_touch.size());
    for (u32 i = 0; out && i < count && i < max; ++i)
        out[i] = touch->feel_touch[i]->ID();
    return count;
}

int GWP_CALL ApiNpcCriticallyWounded(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "npc_critically_wounded"))
        return 0;
    CCustomMonster* npc = smart_cast<CCustomMonster*>(FindOnline(id)); // critically_wounded is not const
    return npc && npc->critically_wounded() ? 1 : 0;
}

int GWP_CALL ApiNpcInSmartCover(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "npc_in_smart_cover"))
        return 0;
    // A stalker only: the Lua method answers "" (true in Lua) with a script error for anything else
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(FindOnline(id));
    return stalker && stalker->movement().in_smart_cover() ? 1 : 0;
}

int GWP_CALL ApiCharacterIsTalking(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "character_is_talking"))
        return 0;
    // CScriptGameObject::IsTalking: an inventory owner in a dialog (the actor answers here too), false for
    // anything else, without the script error Lua logs. IsTalking is not const there either
    CInventoryOwner* owner = smart_cast<CInventoryOwner*>(FindOnline(id));
    return owner && owner->IsTalking() ? 1 : 0;
}

uint32_t GWP_CALL ApiNpcMainAction(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "npc_main_action"))
        return GWP_INVALID_ACTION_ID;
    CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(FindOnline(id));
    if (!stalker || !stalker->g_Alive())
        return GWP_INVALID_ACTION_ID;
    // motivation_action_manager() of Lua is this planner; current_action_id() asserts on an idle planner
    const CStalkerPlanner& brain = stalker->brain();
    return brain.initialized() ? static_cast<uint32_t>(brain.current_action_id()) : GWP_INVALID_ACTION_ID;
}

int GWP_CALL ApiNpcSee(GwpObjectId id, GwpObjectId other)
{
    if (!CheckNpcCall("npc", "npc_see"))
        return 0;
    CGameObject* npc = FindOnline(id);
    CGameObject* object = npc ? FindOnline(other) : nullptr;
    if (!object)
        return 0;
    // CheckObjectVisibility logs a script error for a dead NPC and for an object that is neither a script entity
    // nor the actor: answered here as it answers, without the log
    const CEntityAlive* alive = smart_cast<const CEntityAlive*>(npc);
    if (alive && !alive->g_Alive())
        return 0;
    if (!smart_cast<CCustomMonster*>(npc) && !smart_cast<CActor*>(npc))
        return 0;
    return npc->lua_game_object()->CheckObjectVisibility(object->lua_game_object()) ? 1 : 0;
}

uint32_t GWP_CALL ApiNpcMemoryVisibleObjects(GwpObjectId id, GwpObjectId* out, uint32_t max)
{
    if (!CheckNpcCall("npc", "npc_memory_visible_objects"))
        return 0;
    const CCustomMonster* monster = smart_cast<const CCustomMonster*>(FindOnline(id));
    // The list belongs to the engine group of the NPC: a member outside a group has none (Lua would crash there)
    if (!monster || !monster->memory().visual().has_objects())
        return 0;
    u32 count = 0;
    for (const MemorySpace::CVisibleObject& visible : monster->memory().visual().objects())
    {
        // An entry may outlive its object until the visual memory drops it: object_id reads the id without
        // trusting the pointer, and the entry counts only while that id names the same online object (the check
        // of SRemoveOfflinePredicate in the visual memory manager)
        const CGameObject* object = FindOnline(object_id(visible.m_object));
        if (!object || object != visible.m_object)
            continue;
        if (out && count < max)
            out[count] = object->ID();
        ++count;
    }
    return count;
}

int GWP_CALL ApiCreatureRelation(GwpObjectId id, GwpObjectId other)
{
    if (!CheckNpcCall("npc", "creature_relation"))
        return -1;
    // GetRelationType logs a script error unless both are creatures: checked here, without the log
    CEntityAlive* npc = smart_cast<CEntityAlive*>(FindOnline(id));
    CEntityAlive* who = npc ? smart_cast<CEntityAlive*>(FindOnline(other)) : nullptr;
    if (!who)
        return -1;
    const ALife::ERelationType relation = npc->lua_game_object()->GetRelationType(who->lua_game_object());
    return relation == ALife::eRelationTypeDummy ? -1 : static_cast<int>(relation);
}

int GWP_CALL ApiNpcWounded(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "npc_wounded"))
        return 0;
    // A stalker only: wounded() logs a script error for anything else
    const CAI_Stalker* stalker = smart_cast<const CAI_Stalker*>(FindOnline(id));
    return stalker && stalker->wounded() ? 1 : 0;
}

GwpObjectId GWP_CALL ApiNpcBestDangerDependent(GwpObjectId id)
{
    CScriptGameObject* npc = FindNpc(id, "npc_best_danger_dependent");
    // GetBestDanger drops a danger whose objects no longer resolve in the level registry, so the pointer is live
    const CDangerObject* danger = npc ? npc->GetBestDanger() : nullptr;
    const IGameObject* dependent = danger ? danger->dependent_object() : nullptr;
    const CGameObject* object = dependent ? FindOnline(dependent->ID()) : nullptr;
    return object && object == dependent ? object->ID() : GWP_INVALID_OBJECT_ID;
}

// npc.health / npc.psy_health: -1 for anything but a creature, as the Lua properties answer (with a script error)
float GWP_CALL ApiCreatureHealth(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "creature_health"))
        return -1.f;
    const CEntityAlive* alive = smart_cast<const CEntityAlive*>(FindOnline(id));
    return alive ? alive->conditions().GetHealth() : -1.f;
}

float GWP_CALL ApiCreaturePsyHealth(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "creature_psy_health"))
        return -1.f;
    const CEntityAlive* alive = smart_cast<const CEntityAlive*>(FindOnline(id));
    return alive ? alive->conditions().GetPsyHealth() : -1.f;
}

uint32_t GWP_CALL ApiItemState(GwpObjectId id)
{
    if (!CheckNpcCall("inventory", "item_state"))
        return GWP_ITEM_STATE_NONE;
    // GetState of Lua: the state of a weapon or another hud item, GWP_ITEM_STATE_NONE (its 65535) for anything else
    CGameObject* object = FindOnline(id);
    return object ? object->lua_game_object()->GetState() : GWP_ITEM_STATE_NONE;
}

uint32_t GWP_CALL ApiItemAnimationSlot(GwpObjectId id)
{
    if (!CheckNpcCall("inventory", "item_animation_slot"))
        return GWP_ANIMATION_SLOT_NONE;
    // A hud item only: animation_slot logs a script error for anything else
    CHudItem* item = smart_cast<CHudItem*>(FindOnline(id)); // animation_slot is not const
    return item ? static_cast<uint32_t>(item->animation_slot()) : GWP_ANIMATION_SLOT_NONE;
}

const char* GWP_CALL ApiObjectVisual(GwpObjectId id)
{
    if (!CheckNpcCall("objects", "object_visual"))
        return nullptr;
    const CGameObject* object = FindOnline(id);
    return object ? object->cNameVisual().c_str() : nullptr;
}

int GWP_CALL ApiObjectBonePosition(GwpObjectId id, const char* bone, float out_xyz[3])
{
    if (!CheckNpcCall("objects", "object_bone_position") || !out_xyz)
        return 0;
    CGameObject* object = FindOnline(id);
    IKinematics* kinematics = object ? smart_cast<IKinematics*>(object->Visual()) : nullptr;
    if (!kinematics)
        return 0;
    // bone_position of Lua: no name is the root bone; it does not check the skeleton or the bone id, both are here
    const u16 bone_id = bone && bone[0] ? kinematics->LL_BoneID(bone) : kinematics->LL_GetBoneRoot();
    if (bone_id == BI_NONE || bone_id >= kinematics->LL_BoneCount())
        return 0;
    Fmatrix matrix;
    matrix.mul_43(object->XFORM(), kinematics->LL_GetBoneInstance(bone_id).mTransform);
    out_xyz[0] = matrix.c.x;
    out_xyz[1] = matrix.c.y;
    out_xyz[2] = matrix.c.z;
    return 1;
}

GwpObjectId GWP_CALL ApiObjectParent(GwpObjectId id)
{
    if (!CheckNpcCall("objects", "object_parent"))
        return GWP_INVALID_OBJECT_ID;
    const CGameObject* object = FindOnline(id);
    const CGameObject* parent = object ? smart_cast<const CGameObject*>(object->H_Parent()) : nullptr;
    return parent && !parent->getDestroy() ? parent->ID() : GWP_INVALID_OBJECT_ID;
}

uint32_t GWP_CALL ApiObjectDeathTime(GwpObjectId id)
{
    if (!CheckNpcCall("objects", "object_death_time"))
        return 0;
    // death_time of Lua: Device.dwTimeGlobal at the death (level_time_ms), 0 while alive; a script error and 0
    // for anything but an entity
    const CEntity* entity = smart_cast<const CEntity*>(FindOnline(id));
    return entity ? entity->GetLevelDeathTime() : 0;
}

// ---------------------------------------------------------------------------------------------
// Plugin API (group alife)
// ---------------------------------------------------------------------------------------------

CSE_Abstract* FindServerObject(GwpObjectId id, pcstr function)
{
    if (!CheckNpcCall("alife", function) || id == GWP_INVALID_OBJECT_ID || !ai().get_alife())
        return nullptr;
    return ai().alife().objects().object(id, true); // true: no fatal error for a missing id
}

GwpObjectId GWP_CALL ApiAlifeObjectSquad(GwpObjectId id)
{
    const auto* monster = smart_cast<CSE_ALifeMonsterAbstract*>(FindServerObject(id, "alife_object_squad"));
    return monster && monster->m_group_id != ALife::_OBJECT_ID(-1) ? monster->m_group_id : GWP_INVALID_OBJECT_ID;
}

GwpObjectId GWP_CALL ApiAlifeSquadCommander(GwpObjectId squad)
{
    auto* group = smart_cast<CSE_ALifeOnlineOfflineGroup*>(FindServerObject(squad, "alife_squad_commander"));
    const ALife::_OBJECT_ID commander = group ? group->commander_id() : ALife::_OBJECT_ID(-1); // -1: no members
    return commander != ALife::_OBJECT_ID(-1) ? commander : GWP_INVALID_OBJECT_ID;
}

// ---------------------------------------------------------------------------------------------
// Plugin API (group alife): the squad fields of the simulation. The squads of the mod are script classes
// (sim_squad_scripted), their state lives as Lua fields of the server object: Lua stays the only writer, these read
// the live values on demand, as fresh as the dot in Lua and without any synchronization.
// ---------------------------------------------------------------------------------------------

// The Lua instance of a script server object (sim_squad_scripted, se_smart_terrain, ...): luabind keeps it in the
// wrapper the script class factory created, the same reference the engine's own virtual dispatch reads (the
// dynamic_cast to the wrapper base is the way of luabind itself, luabind/back_reference.hpp). Pushes it onto the
// Lua stack and returns the state; pushes nothing and returns nullptr for an object of a pure C++ class (no Lua
// fields to read).
lua_State* PushScriptSelf(CSE_Abstract* object)
{
    luabind::wrap_base* base = object ? dynamic_cast<luabind::wrap_base*>(object) : nullptr;
    if (!base)
        return nullptr;
    const luabind::weak_ref& self = luabind::detail::wrap_access::ref(*base);
    lua_State* L = self.state();
    if (!L)
        return nullptr;
    self.get(L); // exactly one value: the table of the instance
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1); // the wrapper of a class the script state lost: no Lua side to read
        return nullptr;
    }
    return L;
}

// A numeric field of the Lua instance, read as the dot in Lua reads it (the class metatables are in the chain).
// False when there is no instance or the field is not a number (nil included): the caller answers its own "no".
bool ScriptSelfNumber(CSE_Abstract* object, pcstr field, double& out)
{
    lua_State* L = object ? PushScriptSelf(object) : nullptr;
    if (!L)
        return false;
    const int top = lua_gettop(L);
    lua_pushstring(L, field);
    lua_gettable(L, -2);
    const bool result = lua_isnumber(L, -1) != 0;
    if (result)
        out = lua_tonumber(L, -1);
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return result;
}

// A field of the Lua instance with the truthiness of Lua (nil and false are the falses, everything else is true).
bool ScriptSelfTruthy(CSE_Abstract* object, pcstr field)
{
    lua_State* L = object ? PushScriptSelf(object) : nullptr;
    if (!L)
        return false;
    const int top = lua_gettop(L);
    lua_pushstring(L, field);
    lua_gettable(L, -2);
    const bool result = lua_toboolean(L, -1) != 0;
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return result;
}

// squad.<field> read as an object id: 0 is the actor and valid; GWP_INVALID_OBJECT_ID for nil and anything else
GwpObjectId ApiSquadFieldId(GwpObjectId squad, pcstr function, pcstr field)
{
    double id = 0.;
    if (!ScriptSelfNumber(FindServerObject(squad, function), field, id))
        return GWP_INVALID_OBJECT_ID;
    return id >= 0. && id < static_cast<double>(GWP_INVALID_OBJECT_ID) ? static_cast<GwpObjectId>(id)
                                                                       : GWP_INVALID_OBJECT_ID;
}

GwpObjectId GWP_CALL ApiAlifeSquadAssignedTarget(GwpObjectId squad)
{
    return ApiSquadFieldId(squad, "alife_squad_assigned_target", "assigned_target_id");
}

GwpObjectId GWP_CALL ApiAlifeSquadCurrentTarget(GwpObjectId squad)
{
    return ApiSquadFieldId(squad, "alife_squad_current_target", "current_target_id");
}

GwpObjectId GWP_CALL ApiAlifeSquadSmart(GwpObjectId squad)
{
    return ApiSquadFieldId(squad, "alife_squad_smart", "smart_id");
}

int32_t GWP_CALL ApiAlifeSquadCurrentAction(GwpObjectId squad)
{
    double value = 0.;
    return ScriptSelfNumber(FindServerObject(squad, "alife_squad_current_action"), "current_action", value)
        ? static_cast<int32_t>(value)
        : INT32_MIN; // nil (and anything not a number): the "no action" the plugin reads as nil
}

GwpObjectId GWP_CALL ApiAlifeSquadScriptTarget(GwpObjectId squad)
{
    CSE_Abstract* object = FindServerObject(squad, "alife_squad_script_target");
    lua_State* L = object ? PushScriptSelf(object) : nullptr;
    if (!L)
        return GWP_INVALID_OBJECT_ID;
    const int top = lua_gettop(L);
    GwpObjectId result = GWP_INVALID_OBJECT_ID; // the nil the method answers
    lua_pushstring(L, "get_script_target");
    lua_gettable(L, -2);
    if (lua_isfunction(L, -1))
    {
        lua_pushvalue(L, -2); // the instance as the self argument
        // The Lua call itself, every time: the method draws from the shared math.random of the save, the number of
        // calls is the parity that keeps the stream of the Lua mode
        if (lua_pcall(L, 1, 1, 0) != 0)
        {
            const pcstr message = lua_isstring(L, -1) ? lua_tostring(L, -1) : "error without a message";
            Msg("! [alife] alife_squad_script_target: get_script_target: %s", message);
        }
        else if (lua_isnumber(L, -1))
        {
            const double id = lua_tonumber(L, -1);
            if (id >= 0. && id < static_cast<double>(GWP_INVALID_OBJECT_ID))
                result = static_cast<GwpObjectId>(id); // 0 is the actor and valid
        }
    }
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return result;
}

int GWP_CALL ApiAlifeSquadAlwaysArrived(GwpObjectId squad)
{
    return ScriptSelfTruthy(FindServerObject(squad, "alife_squad_always_arrived"), "always_arrived") ? 1 : 0;
}

int GWP_CALL ApiAlifeSquadIsMonster(GwpObjectId squad)
{
    CSE_Abstract* object = FindServerObject(squad, "alife_squad_is_monster");
    lua_State* L = object ? PushScriptSelf(object) : nullptr;
    if (!L)
        return 0;
    const int top = lua_gettop(L);
    int result = 0;
    lua_pushstring(L, "player_id");
    lua_gettable(L, -2);
    if (lua_isstring(L, -1))
    {
        lua_getglobal(L, "is_squad_monster"); // the table _g.script fills at start
        if (lua_istable(L, -1))
        {
            lua_pushvalue(L, -2); // the player id, as the key
            lua_gettable(L, -2);
            result = lua_toboolean(L, -1); // Lua truthiness of the value the table holds
        }
    }
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return result;
}

int GWP_CALL ApiAlifeSquadRegistered(GwpObjectId squad)
{
    // squad.registered_in_simultaion (the spelling of the scripts): true while the squad counts in the simulation
    // (init_squad of sim_squad_scripted, sim_squad, sim_brain write it; remove_squad clears it). Not a squad: 0,
    // even for a script object that happens to have such a field
    CSE_Abstract* object = FindServerObject(squad, "alife_squad_registered");
    if (!smart_cast<CSE_ALifeOnlineOfflineGroup*>(object))
        return 0;
    return ScriptSelfTruthy(object, "registered_in_simultaion") ? 1 : 0;
}

uint32_t GWP_CALL ApiAlifeSquadMembers(GwpObjectId squad, GwpObjectId* out, uint32_t max)
{
    const auto* group = smart_cast<const CSE_ALifeOnlineOfflineGroup*>(FindServerObject(squad, "alife_squad_members"));
    if (!group)
        return 0;
    const auto& members = group->squad_members();
    uint32_t written = 0;
    for (const auto& member : members)
    {
        if (!out || written >= max)
            break;
        out[written++] = member.first;
    }
    return static_cast<uint32_t>(members.size());
}

uint32_t GWP_CALL ApiAlifeSquadNpcCount(GwpObjectId squad)
{
    auto* group = smart_cast<CSE_ALifeOnlineOfflineGroup*>(FindServerObject(squad, "alife_squad_npc_count"));
    return group ? static_cast<uint32_t>(group->npc_count()) : 0;
}

// alife_squads_state: the fields of the accessors above for many squads in one pass (the level counters of gw_eoc,
// plans/lua_to_cpp/52-gw-eoc-e44-squads-state.md). Per id one lookup in the object registry, one cast and, for the
// Lua fields, one PushScriptSelf, instead of one lookup (and cast) per accessor. Every field is read exactly as its
// accessor reads it: level_id - ApiAlifeObjectLevelId, npc_count - ApiAlifeSquadNpcCount, current_action -
// ScriptSelfNumber of ApiAlifeSquadCurrentAction, registered - ScriptSelfTruthy of ApiAlifeSquadRegistered.
constexpr uint32_t kSquadStateFields =
    GWP_SQUAD_STATE_LEVEL | GWP_SQUAD_STATE_NPC_COUNT | GWP_SQUAD_STATE_ACTION | GWP_SQUAD_STATE_REGISTERED;

GwpResult GWP_CALL ApiAlifeSquadsState(
    const GwpObjectId* ids, uint32_t count, GwpSquadState* out, uint32_t stride, uint32_t fields)
{
    if (!CheckNpcCall("alife", "alife_squads_state"))
        return GWP_ERROR_NOT_MAIN_THREAD;
    if (fields & ~kSquadStateFields)
        return GWP_ERROR_NOT_SUPPORTED; // a field of a later version
    if (count == 0)
        return GWP_OK;
    if (!ids || !out)
        return GWP_ERROR_INVALID_ARGUMENT;
    // out[0].size is the sizeof(GwpSquadState) of the plugin: an older (shorter) struct gets only its own bytes
    const uint32_t size = out->size;
    if (size < offsetof(GwpSquadState, found) + sizeof(out->found) || stride < size)
        return GWP_ERROR_INVALID_ARGUMENT;
    if (!ai().get_alife()) // the condition of FindServerObject: the accessors answer "none" without ALife
        return GWP_ERROR_INVALID_STATE;
    const size_t filled = std::min<size_t>(size, sizeof(GwpSquadState));
    const CGameGraph* graph = ai().get_game_graph();
    const bool lua_fields = (fields & (GWP_SQUAD_STATE_ACTION | GWP_SQUAD_STATE_REGISTERED)) != 0;
    auto* item = reinterpret_cast<u8*>(out);
    for (uint32_t i = 0; i < count; ++i, item += stride)
    {
        GwpSquadState state{};
        state.size = static_cast<uint32_t>(filled);
        state.level_id = -1;
        state.current_action = INT32_MIN; // nil
        const GwpObjectId id = ids[i];
        // true: no fatal error for a missing id
        CSE_Abstract* object = id != GWP_INVALID_OBJECT_ID ? ai().alife().objects().object(id, true) : nullptr;
        auto* group = smart_cast<CSE_ALifeOnlineOfflineGroup*>(object);
        if (group)
        {
            state.found = 1;
            // Lua errors on a bad vertex: answered as "no level", as alife_object_level_id does
            if ((fields & GWP_SQUAD_STATE_LEVEL) && graph && group->m_tGraphID < graph->header().vertex_count())
                state.level_id = static_cast<int32_t>(graph->vertex(group->m_tGraphID)->level_id());
            if (fields & GWP_SQUAD_STATE_NPC_COUNT)
                state.npc_count = static_cast<uint32_t>(group->npc_count());
            lua_State* L = lua_fields ? PushScriptSelf(object) : nullptr;
            if (L)
            {
                const int top = lua_gettop(L);
                if (fields & GWP_SQUAD_STATE_ACTION)
                {
                    lua_pushstring(L, "current_action");
                    lua_gettable(L, -2); // the dot of Lua: the class metatables are in the chain
                    if (lua_isnumber(L, -1)) // anything not a number (nil included) is the nil of the accessor
                        state.current_action = static_cast<int32_t>(lua_tonumber(L, -1));
                    lua_settop(L, top);
                }
                if (fields & GWP_SQUAD_STATE_REGISTERED)
                {
                    lua_pushstring(L, "registered_in_simultaion"); // the spelling of the scripts
                    lua_gettable(L, -2);
                    state.registered = lua_toboolean(L, -1) ? 1 : 0;
                    lua_settop(L, top);
                }
                lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
            }
        }
        std::memcpy(item, &state, filled);
    }
    return GWP_OK;
}

GwpObjectId GWP_CALL ApiAlifeObjectSmart(GwpObjectId id)
{
    const auto* monster = smart_cast<const CSE_ALifeMonsterAbstract*>(FindServerObject(id, "alife_object_smart"));
    // u16(-1) is MAX_COUNT_ID_SIZE of the scripts: no smart terrain
    return monster && monster->m_smart_terrain_id != ALife::_OBJECT_ID(-1) ? monster->m_smart_terrain_id
                                                                           : GWP_INVALID_OBJECT_ID;
}

int GWP_CALL ApiAlifeObjectPosition(GwpObjectId id, float out_xyz[3])
{
    if (out_xyz)
        out_xyz[0] = out_xyz[1] = out_xyz[2] = 0.f;
    CSE_Abstract* object = FindServerObject(id, "alife_object_position");
    if (!object || !out_xyz)
        return 0;
    const Fvector& position = object->Position();
    out_xyz[0] = position.x;
    out_xyz[1] = position.y;
    out_xyz[2] = position.z;
    return 1;
}

uint32_t GWP_CALL ApiAlifeObjectGameVertex(GwpObjectId id)
{
    const auto* alife = smart_cast<const CSE_ALifeObject*>(FindServerObject(id, "alife_object_game_vertex"));
    // m_tGraphID is a u16: its "no vertex" is 0xFFFF, the API promises 0xFFFFFFFF for both "no object" and
    // "no AI location"
    if (!alife || alife->m_tGraphID == GameGraph::_GRAPH_ID(-1))
        return 0xFFFFFFFFu;
    return static_cast<uint32_t>(alife->m_tGraphID);
}

uint32_t GWP_CALL ApiAlifeObjectLevelVertex(GwpObjectId id)
{
    const auto* alife = smart_cast<const CSE_ALifeObject*>(FindServerObject(id, "alife_object_level_vertex"));
    return alife ? alife->m_tNodeID : 0xFFFFFFFFu;
}

int32_t GWP_CALL ApiAlifeObjectLevelId(GwpObjectId id)
{
    const auto* alife = smart_cast<const CSE_ALifeObject*>(FindServerObject(id, "alife_object_level_id"));
    const CGameGraph* graph = ai().get_game_graph();
    if (!alife || !graph || alife->m_tGraphID >= graph->header().vertex_count())
        return -1; // Lua errors on a bad vertex: answered as "no level" without the error
    return static_cast<int32_t>(graph->vertex(alife->m_tGraphID)->level_id());
}

uint32_t GWP_CALL ApiAlifeObjectClassId(GwpObjectId id, char* out, uint32_t cap)
{
    // The class id as text, the form of object_class_id (up to 8 characters, the padding spaces cut): the stable
    // class identity, the same bytes the saves hold ("SMRTTRRN" - the script smart terrain, "ON_OFF_S" - a squad,
    // "S_ACTOR" - the actor). The script class names of class_registrator.script are private to the object
    // factory; the class id names the same classes one to one.
    if (out && cap)
        out[0] = '\0';
    CSE_Abstract* object = FindServerObject(id, "alife_object_class_id");
    return object ? api::CopyClassIdText(object->m_tClassID, out, cap) : 0;
}

float GWP_CALL ApiAlifeSmartArriveDist(GwpObjectId smart)
{
    double value = 0.;
    return ScriptSelfNumber(FindServerObject(smart, "alife_smart_arrive_dist"), "arrive_dist", value)
        ? static_cast<float>(value)
        : -1.f; // -1.f: no such object or field (a smart of the mod always has one: its class reads it from ltx)
}

// smart.<field> of a smart terrain (the server object, online or not): pushes the Lua instance and the value of the
// field, returns the state and the top captured AFTER the self push (the caller ends with lua_settop(L, top - 1),
// as the other readers). nullptr with nothing pushed for no such object, an object that is not a smart zone, or a
// smart zone of a pure C++ class (no Lua fields).
lua_State* PushSmartScriptField(GwpObjectId smart, pcstr function, pcstr field, int& top)
{
    CSE_Abstract* object = FindServerObject(smart, function);
    if (!object || !object->cast_smart_zone())
        return nullptr;
    lua_State* L = PushScriptSelf(object);
    if (!L)
        return nullptr;
    top = lua_gettop(L);
    lua_pushstring(L, field);
    lua_gettable(L, -2);
    return L;
}

uint32_t GWP_CALL ApiAlifeSmartOwner(GwpObjectId smart, char* out, uint32_t cap)
{
    if (out && cap)
        out[0] = '\0';
    int top = 0;
    lua_State* L = PushSmartScriptField(smart, "alife_smart_owner", "owning_faction", top);
    if (!L)
        return 0;
    uint32_t length = 0;
    // lua_type, not lua_isstring: a number is no faction name (and lua_tolstring would turn it into a string in place)
    if (lua_type(L, -1) == LUA_TSTRING)
    {
        size_t size = 0;
        const char* text = lua_tolstring(L, -1, &size); // "none" for a smart without an owner (reset_owner)
        length = static_cast<uint32_t>(size);
        if (out && cap)
        {
            const uint32_t copied = length < cap - 1 ? length : cap - 1;
            if (copied)
                std::memcpy(out, text, copied);
            out[copied] = '\0';
        }
    }
    // nil (before the first update of the smart) and anything else: 0, out holds ""
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return length;
}

uint32_t GWP_CALL ApiAlifeSmartTargets(GwpObjectId smart, GwpObjectId* out, uint32_t max)
{
    int top = 0;
    lua_State* L = PushSmartScriptField(smart, "alife_smart_targets", "target_smarts", top);
    if (!L)
        return 0;
    // Main thread only (CheckNpcCall in FindServerObject): one buffer reused by every call
    static xr_vector<GwpObjectId> ids;
    ids.clear();
    if (lua_istable(L, -1))
    {
        lua_pushnil(L); // the first key of lua_next
        while (lua_next(L, -2) != 0)
        {
            // key at -2, value at -1. lua_type, not lua_isnumber: a string key must stay a string for lua_next
            if (lua_toboolean(L, -1) && lua_type(L, -2) == LUA_TNUMBER)
            {
                const double key = lua_tonumber(L, -2);
                if (key >= 0. && key < static_cast<double>(GWP_INVALID_OBJECT_ID) && key == std::floor(key))
                    ids.push_back(static_cast<GwpObjectId>(key));
            }
            lua_pop(L, 1); // the value; the key stays for the next lua_next
        }
    }
    // pairs() of Lua has no order: ascending ids make the answer the same on every call
    std::sort(ids.begin(), ids.end());
    const uint32_t count = static_cast<uint32_t>(ids.size());
    if (out)
    {
        const uint32_t written = count < max ? count : max;
        for (uint32_t i = 0; i < written; ++i)
            out[i] = ids[i];
    }
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return count;
}

int GWP_CALL ApiAlifeSmartGlobalPosition(GwpObjectId smart, float out_xyz[3])
{
    int top = 0;
    lua_State* L = PushSmartScriptField(smart, "alife_smart_global_position", "global_position", top);
    if (!L)
        return 0;
    int result = 0;
    if (out_xyz && lua_type(L, -1) == LUA_TUSERDATA)
    {
        // vector():set(...) of sim_smart.get_smart_global_position: an Fvector instance of luabind
        const luabind::object value(luabind::from_stack(L, -1));
        if (const auto* vector =
                luabind::object_cast_nothrow<const Fvector*>(value, static_cast<const Fvector*>(nullptr)))
        {
            out_xyz[0] = vector->x;
            out_xyz[1] = vector->y;
            out_xyz[2] = vector->z;
            result = 1;
        }
    }
    // nil before the first update of the smart (and anything that is not a vector): 0, out_xyz untouched
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return result;
}

// ---------------------------------------------------------------------------------------------
// Plugin API (group alife): alife_field_get / alife_field_set - a whitelist of Lua fields of squads and smart terrains
// (GWP_FIELD_*, plans/lua_to_cpp/31-gw-eoc-e36-spawn-api.md, 4.2). Read and written in place on the Lua instance of
// the server object (PushScriptSelf), as the dot of Lua does; a write is a pure assignment, no Lua function of the mod
// runs.
// ---------------------------------------------------------------------------------------------

enum class EAlifeFieldClass : u8
{
    Squad, // CSE_ALifeOnlineOfflineGroup (sim_squad_scripted, "ON_OFF_S")
    Smart, // CSE_ALifeSmartZone (se_smart_terrain, "SMRTTRRN")
};

enum class EAlifeFieldType : u8
{
    String, // GWP_T_STRING
    Time,   // a CTime (xrTime) of Lua, GWP_T_INT game ms
    Number, // GWP_T_NUMBER
    Id,     // an object id, GWP_T_SERVER_OBJECT
    Action, // current_action: GWP_T_INT 0 or 1
    Bool,   // GWP_T_BOOL
    IdSet,  // {[id] = true}: GWP_T_ARRAY of GWP_T_SERVER_OBJECT
};

struct AlifeFieldSpec
{
    pcstr name; // the Lua field; nullptr: no field has this id
    EAlifeFieldClass object_class;
    EAlifeFieldType type;
    bool writable;
};

// Indexed by GWP_FIELD_*. An id is never reused: a new field goes to the end. Writable are only the fields whose
// assignment is the whole change in Lua too (the owner of a smart, the smart of a squad, the registration in the
// simulation go through Lua functions with their bookkeeping: read-only here).
constexpr AlifeFieldSpec kAlifeFields[] = {
    { nullptr, EAlifeFieldClass::Squad, EAlifeFieldType::Number, false }, // 0: no field
    { "scripted_target", EAlifeFieldClass::Squad, EAlifeFieldType::String, true }, // GWP_FIELD_SQUAD_SCRIPTED_TARGET
    { "arrive_time", EAlifeFieldClass::Squad, EAlifeFieldType::Time, true }, // GWP_FIELD_SQUAD_ARRIVE_TIME
    { "wait_time", EAlifeFieldClass::Squad, EAlifeFieldType::Number, true }, // GWP_FIELD_SQUAD_WAIT_TIME
    { "assigned_target_id", EAlifeFieldClass::Squad, EAlifeFieldType::Id, true }, // GWP_FIELD_SQUAD_ASSIGNED_TARGET
    { "combat_target_id", EAlifeFieldClass::Squad, EAlifeFieldType::Id, true }, // GWP_FIELD_SQUAD_COMBAT_TARGET
    { "current_action", EAlifeFieldClass::Squad, EAlifeFieldType::Action, true }, // GWP_FIELD_SQUAD_CURRENT_ACTION
    { "target_smarts", EAlifeFieldClass::Smart, EAlifeFieldType::IdSet, true }, // GWP_FIELD_SMART_TARGETS
    { "max_population", EAlifeFieldClass::Smart, EAlifeFieldType::Number, false }, // GWP_FIELD_SMART_MAX_POPULATION
    { "current_target_id", EAlifeFieldClass::Squad, EAlifeFieldType::Id, true }, // GWP_FIELD_SQUAD_CURRENT_TARGET
    { "latest_target_id", EAlifeFieldClass::Squad, EAlifeFieldType::Id, true }, // GWP_FIELD_SQUAD_LATEST_TARGET
    { "stay_time", EAlifeFieldClass::Squad, EAlifeFieldType::Time, true }, // GWP_FIELD_SQUAD_STAY_TIME
    { "idle_time", EAlifeFieldClass::Squad, EAlifeFieldType::Number, false }, // GWP_FIELD_SQUAD_IDLE_TIME
    { "__lock", EAlifeFieldClass::Squad, EAlifeFieldType::Bool, true }, // GWP_FIELD_SQUAD_LOCKED
    { "registered_in_simultaion", EAlifeFieldClass::Squad, EAlifeFieldType::Bool, false }, // GWP_FIELD_SQUAD_REGISTERED
    { "smart_id", EAlifeFieldClass::Squad, EAlifeFieldType::Id, false }, // GWP_FIELD_SQUAD_SMART
    { "disabled", EAlifeFieldClass::Squad, EAlifeFieldType::Bool, false }, // GWP_FIELD_SQUAD_DISABLED
    { "owning_faction", EAlifeFieldClass::Smart, EAlifeFieldType::String, false }, // GWP_FIELD_SMART_OWNER
    { "disabled", EAlifeFieldClass::Smart, EAlifeFieldType::Bool, false }, // GWP_FIELD_SMART_DISABLED
    { "rush_to_target", EAlifeFieldClass::Squad, EAlifeFieldType::Bool, true }, // GWP_FIELD_SQUAD_RUSH_TO_TARGET
    { "protect", EAlifeFieldClass::Squad, EAlifeFieldType::Bool, true }, // GWP_FIELD_SQUAD_PROTECT
    { "dist_to_actor", EAlifeFieldClass::Squad, EAlifeFieldType::Number, true }, // GWP_FIELD_SQUAD_DIST_TO_ACTOR
    // GWP_FIELD_SQUAD_META_COMBAT_SMART
    { "meta_combat_smart_id", EAlifeFieldClass::Squad, EAlifeFieldType::Id, true },
};
constexpr u32 kAlifeFieldCount = static_cast<u32>(sizeof(kAlifeFields) / sizeof(kAlifeFields[0]));
static_assert(kAlifeFieldCount == GWP_FIELD_SQUAD_META_COMBAT_SMART + 1,
    "every GWP_FIELD_* has its line in kAlifeFields");
static_assert(GWP_FIELD_SQUAD_SCRIPTED_TARGET == 1 && GWP_FIELD_SMART_TARGETS == 7 && GWP_FIELD_SQUAD_LOCKED == 13 &&
        GWP_FIELD_SQUAD_RUSH_TO_TARGET == 19,
    "kAlifeFields is indexed by the GWP_FIELD_* ids");

// The most items a GWP_T_ARRAY of the API carries (gwp_api.h, "Arrays")
constexpr u32 kAlifeFieldMaxItems = 4096;
// The longest string a plugin passes (gwp_api.h: a single string is at most 1 MiB)
constexpr u32 kAlifeFieldMaxText = 1048576;

const AlifeFieldSpec* AlifeFieldFind(uint32_t field)
{
    return field < kAlifeFieldCount && kAlifeFields[field].name ? &kAlifeFields[field] : nullptr;
}

bool AlifeFieldHasGame() { return ai().get_alife() && ai().alife().initialized(); }

// The object of a field: GWP_OK and the object, NOT_FOUND (no such id in ALife) or INVALID_ARGUMENT (another class)
GwpResult AlifeFieldObject(GwpObjectId id, const AlifeFieldSpec& spec, CSE_Abstract*& object)
{
    object = nullptr;
    if (id == GWP_INVALID_OBJECT_ID)
        return GWP_ERROR_NOT_FOUND;
    CSE_Abstract* found = ai().alife().objects().object(id, true); // true: no fatal error for a missing id
    if (!found)
        return GWP_ERROR_NOT_FOUND;
    const bool of_class = spec.object_class == EAlifeFieldClass::Squad ?
        smart_cast<CSE_ALifeOnlineOfflineGroup*>(found) != nullptr :
        found->cast_smart_zone() != nullptr;
    if (!of_class)
        return GWP_ERROR_INVALID_ARGUMENT;
    object = found;
    return GWP_OK;
}

// Storage of the answers of alife_field_get that point to memory: valid until the next call (main thread only)
xr_string& AlifeFieldTextBuffer()
{
    static xr_string text;
    return text;
}

xr_vector<GwpValue>& AlifeFieldItemBuffer()
{
    static xr_vector<GwpValue> items;
    return items;
}

// An object id stored in Lua as a number: 0 (the actor) .. 65534, integral
bool AlifeFieldLuaId(lua_State* L, int index, GwpObjectId& out)
{
    if (lua_type(L, index) != LUA_TNUMBER) // lua_type: a string must not be converted in place
        return false;
    const double id = lua_tonumber(L, index);
    if (!(id >= 0. && id < static_cast<double>(GWP_INVALID_OBJECT_ID)) || id != std::floor(id))
        return false;
    out = static_cast<GwpObjectId>(id);
    return true;
}

// The Lua value at the top of the stack as the type of the field. false: a value of another type (nil is not one,
// it is GWP_T_NIL). Leaves the stack as it is.
bool AlifeFieldRead(lua_State* L, const AlifeFieldSpec& spec, GwpValue& out)
{
    out = {};
    out.type = GWP_T_NIL;
    const int type = lua_type(L, -1);
    if (type == LUA_TNIL)
        return true;
    switch (spec.type)
    {
    case EAlifeFieldType::String:
    {
        if (type != LUA_TSTRING)
            return false;
        size_t size = 0;
        const char* text = lua_tolstring(L, -1, &size);
        xr_string& buffer = AlifeFieldTextBuffer();
        buffer.assign(text, size); // the Lua string may go with the next write of the field: a copy of the engine
        out.type = GWP_T_STRING;
        out.u.s.ptr = buffer.c_str();
        out.u.s.len = static_cast<uint32_t>(size);
        return true;
    }
    case EAlifeFieldType::Time:
    {
        if (type != LUA_TUSERDATA)
            return false;
        const luabind::object value(luabind::from_stack(L, -1));
        const auto* game_time =
            luabind::object_cast_nothrow<const xrTime*>(value, static_cast<const xrTime*>(nullptr));
        if (!game_time)
            return false;
        // xrTime keeps its game ms private: split into the date and back (generate_time and split_time are exact
        // inverses, the debug build of date_time.cpp checks it) - the value of game_time_ms for the same moment
        xrTime copy(*game_time);
        u32 years = 0, months = 0, days = 0, hours = 0, minutes = 0, seconds = 0, milliseconds = 0;
        copy.get(years, months, days, hours, minutes, seconds, milliseconds);
        out.type = GWP_T_INT;
        out.u.i = static_cast<int64_t>(generate_time(years, months, days, hours, minutes, seconds, milliseconds));
        return true;
    }
    case EAlifeFieldType::Number:
        if (type != LUA_TNUMBER)
            return false;
        out.type = GWP_T_NUMBER;
        out.u.n = lua_tonumber(L, -1);
        return true;
    case EAlifeFieldType::Id:
    {
        GwpObjectId id = GWP_INVALID_OBJECT_ID;
        if (!AlifeFieldLuaId(L, -1, id))
            return false;
        out.type = GWP_T_SERVER_OBJECT;
        out.u.id = id;
        return true;
    }
    case EAlifeFieldType::Action:
    {
        if (type != LUA_TNUMBER)
            return false;
        const double action = lua_tonumber(L, -1);
        if (action != std::floor(action) || std::fabs(action) > 2147483647.)
            return false;
        out.type = GWP_T_INT;
        out.u.i = static_cast<int64_t>(action);
        return true;
    }
    case EAlifeFieldType::Bool:
        if (type != LUA_TBOOLEAN)
            return false;
        out.type = GWP_T_BOOL;
        out.u.b = lua_toboolean(L, -1) ? 1 : 0;
        return true;
    case EAlifeFieldType::IdSet:
    {
        if (type != LUA_TTABLE)
            return false;
        // As alife_smart_targets: the keys that are object ids with a value true for Lua, in ascending order
        static xr_vector<GwpObjectId> ids;
        ids.clear();
        lua_pushnil(L); // the first key of lua_next
        while (lua_next(L, -2) != 0)
        {
            GwpObjectId id = GWP_INVALID_OBJECT_ID;
            if (lua_toboolean(L, -1) && AlifeFieldLuaId(L, -2, id))
                ids.push_back(id);
            lua_pop(L, 1); // the value; the key stays for the next lua_next
        }
        std::sort(ids.begin(), ids.end());
        if (ids.size() > kAlifeFieldMaxItems)
            ids.resize(kAlifeFieldMaxItems);
        xr_vector<GwpValue>& items = AlifeFieldItemBuffer();
        items.clear();
        for (const GwpObjectId id : ids)
        {
            GwpValue item{};
            item.type = GWP_T_SERVER_OBJECT;
            item.u.id = id;
            items.push_back(item);
        }
        out.type = GWP_T_ARRAY;
        out.u.a.items = items.empty() ? nullptr : items.data();
        out.u.a.count = static_cast<uint32_t>(items.size());
        return true;
    }
    }
    return false;
}

GwpResult GWP_CALL ApiAlifeFieldGet(GwpObjectId id, uint32_t field, GwpValue* out)
{
    if (out)
    {
        *out = {};
        out->type = GWP_T_NIL;
    }
    if (!CheckNpcCall("alife", "alife_field_get"))
        return GWP_ERROR_NOT_MAIN_THREAD;
    if (!out)
        return GWP_ERROR_INVALID_ARGUMENT;
    if (!AlifeFieldHasGame())
        return GWP_ERROR_INVALID_STATE;
    const AlifeFieldSpec* spec = AlifeFieldFind(field);
    if (!spec)
        return GWP_ERROR_NOT_SUPPORTED; // a field id of a later version
    CSE_Abstract* object = nullptr;
    const GwpResult found = AlifeFieldObject(id, *spec, object);
    if (found != GWP_OK)
        return found;
    lua_State* L = PushScriptSelf(object);
    if (!L)
        return GWP_ERROR_INVALID_ARGUMENT; // a pure C++ class: no Lua fields
    const int top = lua_gettop(L);
    lua_pushstring(L, spec->name);
    lua_gettable(L, -2); // the dot of Lua: the class metatables are in the chain
    GwpValue value{};
    if (!AlifeFieldRead(L, *spec, value))
    {
        static bool logged[kAlifeFieldCount] = {};
        if (!logged[field])
        {
            logged[field] = true;
            Msg("! [alife] alife_field_get: field %u (%s) of object %u holds a Lua %s, answered as nil (logged once)",
                field, spec->name, static_cast<u32>(id), lua_typename(L, lua_type(L, -1)));
        }
        value = {};
        value.type = GWP_T_NIL;
    }
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    *out = value;
    return GWP_OK;
}

// An id argument of a write: an object in ALife
bool AlifeFieldIdValue(const GwpValue& value, GwpObjectId& out)
{
    if (value.type != GWP_T_SERVER_OBJECT && value.type != GWP_T_OBJECT)
        return false;
    out = value.u.id;
    return out != GWP_INVALID_OBJECT_ID && ai().alife().objects().object(out, true) != nullptr;
}

// *value against the field: nullptr when it fits, else why it does not (the code is GWP_ERROR_INVALID_ARGUMENT)
pcstr AlifeFieldCheckValue(const AlifeFieldSpec& spec, const GwpValue& value)
{
    if (value.reserved != 0)
        return "a non-zero reserved field of the value";
    if (value.type == GWP_T_NIL)
        return nullptr;
    switch (spec.type)
    {
    case EAlifeFieldType::String:
        if (value.type != GWP_T_STRING)
            return "the field takes GWP_T_STRING";
        if (!value.u.s.ptr && value.u.s.len)
            return "a string without a pointer";
        return value.u.s.len > kAlifeFieldMaxText ? "a string over 1 MiB" : nullptr;
    case EAlifeFieldType::Time:
        return value.type == GWP_T_INT && value.u.i >= 0 ? nullptr : "the field takes GWP_T_INT game ms >= 0";
    case EAlifeFieldType::Number:
        if (value.type == GWP_T_INT)
            return nullptr;
        return value.type == GWP_T_NUMBER && std::isfinite(value.u.n) ? nullptr :
                                                                          "the field takes a finite GWP_T_NUMBER";
    case EAlifeFieldType::Id:
    {
        GwpObjectId id = GWP_INVALID_OBJECT_ID;
        return AlifeFieldIdValue(value, id) ? nullptr : "the field takes the id of an object in ALife";
    }
    case EAlifeFieldType::Action:
        return value.type == GWP_T_INT && (value.u.i == 0 || value.u.i == 1) ? nullptr :
                                                                              "the field takes GWP_T_INT 0 or 1";
    case EAlifeFieldType::Bool: return value.type == GWP_T_BOOL ? nullptr : "the field takes GWP_T_BOOL";
    case EAlifeFieldType::IdSet:
    {
        if (value.type != GWP_T_ARRAY)
            return "the field takes GWP_T_ARRAY";
        if (value.u.a.count > kAlifeFieldMaxItems)
            return "an array over 4096 items";
        if (value.u.a.count && !value.u.a.items)
            return "an array without items";
        for (uint32_t i = 0; i < value.u.a.count; ++i)
        {
            const GwpValue& item = value.u.a.items[i];
            GwpObjectId id = GWP_INVALID_OBJECT_ID;
            if (item.reserved != 0 || !AlifeFieldIdValue(item, id) ||
                !ai().alife().objects().object(id, true)->cast_smart_zone())
                return "an item that is not the id of a smart terrain in ALife";
        }
        return nullptr;
    }
    }
    return "an unknown field type";
}

// (self, key, value) -> self[key] = value, the dot of Lua (under lua_pcall: a metamethod may raise an error)
int AlifeFieldAssignLua(lua_State* L)
{
    lua_settable(L, 1);
    return 0;
}

// Pushes the Lua form of a checked *value (AlifeFieldCheckValue). May throw for a CTime (luabind).
void AlifeFieldPushValue(lua_State* L, const AlifeFieldSpec& spec, const GwpValue& value)
{
    if (value.type == GWP_T_NIL)
    {
        lua_pushnil(L);
        return;
    }
    switch (spec.type)
    {
    case EAlifeFieldType::String:
        if (!value.u.s.ptr) // ptr NULL and len 0: nil in Lua (gwp_api.h, GwpValue)
            lua_pushnil(L);
        else
            lua_pushlstring(L, value.u.s.ptr, value.u.s.len);
        return;
    case EAlifeFieldType::Time:
    {
        // A new CTime, as game.get_game_time() gives one: the scripts keep and compare these objects
        const luabind::object game_time(L, xrTime(static_cast<ALife::_TIME_ID>(value.u.i)));
        game_time.push(L);
        return;
    }
    case EAlifeFieldType::Number:
        lua_pushnumber(L, value.type == GWP_T_INT ? static_cast<lua_Number>(value.u.i) : value.u.n);
        return;
    case EAlifeFieldType::Id: lua_pushnumber(L, static_cast<lua_Number>(value.u.id)); return;
    case EAlifeFieldType::Action: lua_pushnumber(L, static_cast<lua_Number>(value.u.i)); return;
    case EAlifeFieldType::Bool: lua_pushboolean(L, value.u.b ? 1 : 0); return;
    case EAlifeFieldType::IdSet: break; // filled in place by AlifeFieldWriteSet
    }
    lua_pushnil(L);
}

// target_smarts: the table the field holds gets exactly the keys of *value ({[id] = true}); other Lua code may keep
// a reference to it, so it is changed in place (a plain table: raw access). Without a table a new one is assigned.
// The self of the instance is at self_index. GWP_OK or GWP_ERROR_CRASHED (the assignment of a new table failed).
GwpResult AlifeFieldWriteSet(lua_State* L, int self_index, const AlifeFieldSpec& spec, const GwpValue& value,
    xr_string& error)
{
    lua_pushstring(L, spec.name);
    lua_gettable(L, self_index);
    const bool existing = lua_istable(L, -1);
    if (!existing)
    {
        lua_pop(L, 1);
        lua_newtable(L);
    }
    const int table = lua_gettop(L);
    // Clearing an existing key during lua_next is allowed (assigning nil to a field that exists)
    lua_pushnil(L);
    while (lua_next(L, table) != 0)
    {
        lua_pop(L, 1); // the value
        lua_pushvalue(L, -1); // the key again: one for rawset, one for the next lua_next
        lua_pushnil(L);
        lua_rawset(L, table);
    }
    const uint32_t count = value.type == GWP_T_ARRAY ? value.u.a.count : 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        lua_pushnumber(L, static_cast<lua_Number>(value.u.a.items[i].u.id));
        lua_pushboolean(L, 1);
        lua_rawset(L, table);
    }
    if (existing)
        return GWP_OK;
    lua_pushcfunction(L, &AlifeFieldAssignLua);
    lua_pushvalue(L, self_index);
    lua_pushstring(L, spec.name);
    lua_pushvalue(L, table);
    if (lua_pcall(L, 3, 0, 0) == 0)
        return GWP_OK;
    error = lua_isstring(L, -1) ? lua_tostring(L, -1) : "error without a message";
    return GWP_ERROR_CRASHED;
}

GwpResult GWP_CALL ApiAlifeFieldSet(const GwpPlugin* self, GwpObjectId id, uint32_t field, const GwpValue* value)
{
    constexpr pcstr function = "alife_field_set";
    if (!api::CheckPluginMutation(self, "alife", function))
        return api::PluginCallRefused(self);
    if (!value)
        return api::PluginRefusal(self, function, GWP_ERROR_INVALID_ARGUMENT, "no value");
    // The write gate of the ALife functions (AlifeExtWriteGate): a game, not inside a registry event or a save
    if (!AlifeFieldHasGame())
        return GWP_ERROR_INVALID_STATE;
    if (alife_ext::InRegistryEvent())
    {
        Msg("! [plugin:%s] %s: refused inside server_object_on_register / _on_unregister", PluginAddonId(self),
            function);
        return GWP_ERROR_INVALID_STATE;
    }
    if (binders::IsSaving())
    {
        Msg("! [plugin:%s] %s: refused inside binder on_save while the game is being saved", PluginAddonId(self),
            function);
        return GWP_ERROR_INVALID_STATE;
    }
    const AlifeFieldSpec* spec = AlifeFieldFind(field);
    if (!spec)
        return api::PluginRefusal(self, function, GWP_ERROR_NOT_SUPPORTED, "an unknown field id");
    if (!spec->writable)
        return api::PluginRefusal(self, function, GWP_ERROR_ACCESS_DENIED, "a read-only field");
    CSE_Abstract* object = nullptr;
    const GwpResult found = AlifeFieldObject(id, *spec, object);
    if (found != GWP_OK)
        return api::PluginRefusal(self, function, found, "no such object, or an object of another class");
    if (const pcstr why = AlifeFieldCheckValue(*spec, *value))
        return api::PluginRefusal(self, function, GWP_ERROR_INVALID_ARGUMENT, why);
    lua_State* L = PushScriptSelf(object);
    if (!L)
        return api::PluginRefusal(self, function, GWP_ERROR_INVALID_ARGUMENT, "a pure C++ class: no Lua fields");
    const int top = lua_gettop(L);
    GwpResult result = GWP_OK;
    xr_string error;
    try
    {
        if (spec->type == EAlifeFieldType::IdSet)
            result = AlifeFieldWriteSet(L, top, *spec, *value, error);
        else
        {
            lua_pushcfunction(L, &AlifeFieldAssignLua);
            lua_pushvalue(L, top); // the self
            lua_pushstring(L, spec->name);
            AlifeFieldPushValue(L, *spec, *value);
            if (lua_pcall(L, 3, 0, 0) != 0)
            {
                error = lua_isstring(L, -1) ? lua_tostring(L, -1) : "error without a message";
                result = GWP_ERROR_CRASHED;
            }
        }
    }
    catch (const std::exception& e)
    {
        error = e.what();
        result = GWP_ERROR_CRASHED;
    }
    catch (...)
    {
        error = "an exception without a message";
        result = GWP_ERROR_CRASHED;
    }
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    if (result != GWP_OK)
        Msg("! [plugin:%s] %s: field %u (%s) of object %u: %s", PluginAddonId(self), function, field, spec->name,
            static_cast<u32>(id), error.c_str());
    return result;
}

// ---------------------------------------------------------------------------------------------
// Plugin API (group script)
// ---------------------------------------------------------------------------------------------

constexpr u32 kMaxScriptDepth = 16;
constexpr u32 kMaxErrorsPerFunction = 5;
u32 g_script_depth = 0;
// The last result of script_call per plugin (a deep copy: strings, bytes, the items of arrays): what *result points
// into lives until the next script_call of the same plugin (gwp_api.h), when its slot is assigned again. One slot
// per plugin: a plugin passing its result on (event_emit, a handler) is not broken by a script_call of another one.
// Keyed by the handle, which belongs to the addon record (the same for every load of the plugin): the map holds at
// most one entry per addon, so the slots are not dropped on unload.
xr_unordered_map<const GwpPlugin*, events::OwnedValue>* g_script_results = nullptr;
xr_unordered_map<xr_string, u32>* g_script_errors = nullptr;

// A Lua function called by name: its registry ref in the current Lua state and the counters of script_call_list.
// The counters outlive a restart of the Lua state (new game, load): only the ref is dropped then.
struct ScriptFunction
{
    int ref = LUA_NOREF; // LUA_NOREF: not resolved in this Lua state yet (or not found last time)
    u64 calls = 0;
    u64 errors = 0;
    u64 ticks = 0; // CPU::QPC ticks inside the Lua call, nested script_call of it included
};
// A plugin passes a borrowed name. Keep owning keys in the map, but avoid
// allocating a temporary xr_string on every call to an already known function.
struct ScriptNameHash
{
    using is_transparent = void;
    size_t operator()(std::string_view name) const noexcept { return std::hash<std::string_view>{}(name); }
};

using ScriptFunctions = xr_unordered_map<xr_string, ScriptFunction, ScriptNameHash, std::equal_to<>>;
ScriptFunctions* g_script_functions = nullptr;
u32 g_script_stats_since_ms = 0; // Device.dwTimeGlobal of the last reset of the counters

void ResetScriptCache()
{
    if (g_script_functions)
    {
        for (auto& [name, function] : *g_script_functions)
            function.ref = LUA_NOREF; // the refs die with the old state; the counters stay
    }
    if (g_script_errors)
        g_script_errors->clear();
}

// The entry of the function by name (created on the first call, a missing function included: its failed calls
// are counted too). The pointer stays valid: an unordered map does not move its elements on a rehash.
ScriptFunction& FunctionEntry(pcstr name)
{
    if (!g_script_functions)
        g_script_functions = xr_new<ScriptFunctions>();
#if defined(__cpp_lib_generic_unordered_lookup)
    const auto it = g_script_functions->find(std::string_view(name));
    if (it != g_script_functions->end())
        return it->second;
#endif
    return (*g_script_functions)[name];
}

// The function by name, cached in the registry of the main state; pushes it and returns true, or pushes nothing
// and returns false. The refs are dropped for every new Lua state (CNpcScriptCache below): a restarted state may
// get the address of the old one, so the pointer alone does not tell them apart.
bool PushFunction(lua_State* L, pcstr name, ScriptFunction& entry)
{
    if (entry.ref != LUA_NOREF)
    {
        lua_rawgeti(L, LUA_REGISTRYINDEX, entry.ref);
        return true;
    }
    luabind::object function;
    // function_object loads the script of the namespace when needed, the same path as the engine's own calls.
    // A miss is not remembered: a function declared later (on_game_start) is found by the next call
    if (!GEnv.ScriptEngine->function_object(name, function, LUA_TFUNCTION))
        return false;
    function.push(L);
    lua_pushvalue(L, -1);
    entry.ref = luaL_ref(L, LUA_REGISTRYINDEX);
    return true;
}

void LogScriptError(const GwpPlugin* self, pcstr function, pcstr message)
{
    if (!g_script_errors)
        g_script_errors = xr_new<xr_unordered_map<xr_string, u32>>();
    u32& count = (*g_script_errors)[function];
    if (++count > kMaxErrorsPerFunction)
        return;
    Msg("! [plugin:%s] script_call '%s': %s%s", PluginAddonId(self), function, message,
        count == kMaxErrorsPerFunction ? " (further errors of this function are not logged)" : "");
}

GwpResult GWP_CALL ApiScriptCall(
    const GwpPlugin* self, const char* function, uint32_t argc, const GwpValue* argv, GwpValue* result)
{
    if (result)
        *result = events::Nil();
    if (!CheckNpcCall("script", "script_call"))
        return GWP_ERROR_NOT_MAIN_THREAD;
    // The name goes into 256-byte buffers of the script engine (parse_script_namespace), checked by VERIFY only
    if (!self || !function || !function[0] || xr_strlen(function) >= 256)
        return GWP_ERROR_INVALID_ARGUMENT;
    // argv NULL with argc > 0, reserved != 0, a type of a later version, an array over its limits
    if (events::CheckValues(argv, argc) != GWP_OK)
    {
        LogScriptError(self, function, "an invalid argument value");
        return GWP_ERROR_INVALID_ARGUMENT;
    }
    if (argc > 64)
    {
        LogScriptError(self, function, "too many arguments (at most 64)");
        return GWP_ERROR_INVALID_ARGUMENT;
    }
    if (!GEnv.ScriptEngine || !GEnv.ScriptEngine->lua())
        return GWP_ERROR_INVALID_STATE;
    if (g_script_depth >= kMaxScriptDepth)
    {
        LogScriptError(self, function, "calls nested too deep");
        return GWP_ERROR_INVALID_STATE;
    }

    // The coroutine of a Lua emit when a handler of it calls us, the main state otherwise (the registry is shared).
    // The thread of the plugins.call that led here, else the coroutine of a Lua emit, else the main state (the
    // registry is shared by all of them)
    lua_State* L = CallingLuaThread();
    if (!L)
        L = events::ActiveLuaThread();
    if (!L)
        L = GEnv.ScriptEngine->lua();
    // + 4: the function and the result (PushLuaValue checks the stack itself while it fills an array)
    if (!lua_checkstack(L, static_cast<int>(argc) + 4))
    {
        LogScriptError(self, function, "the Lua stack cannot grow");
        return GWP_ERROR;
    }
    const int top = lua_gettop(L);
    ScriptFunction& entry = FunctionEntry(function);
    ++entry.calls;
    if (!PushFunction(L, function, entry))
    {
        ++entry.errors;
        LogScriptError(self, function, "no such function");
        return GWP_ERROR_NOT_FOUND;
    }
    // GWP_T_OBJECT becomes the game object, an array a new table, bytes a Lua string, as for event arguments
    for (uint32_t i = 0; i < argc; ++i)
        events::PushLuaValue(L, argv[i]);
    ++g_script_depth;
    ZoneScopedN("plugin/script_call"); // Tracy: the Lua function a plugin calls, text = its name
    ZoneTextF("%s", function);
    const u64 start = CPU::QPC();
    // P18 (plans/optimization_mt/13-lua-spikes.md): a call over npc_perf_lua_spike_us goes to the log by its name
    gw::lua_spike::Probe spike(L, gw::lua_spike::ECategory::ScriptCall);
    const int status = lua_pcall(L, static_cast<int>(argc), 1, 0);
    entry.ticks += CPU::QPC() - start;
    --g_script_depth;
    if (spike.Finish())
    {
        const auto arg_id = [argv, argc](u32 index) {
            return argv && index < argc && argv[index].type == GWP_T_OBJECT ? static_cast<u32>(argv[index].u.id) :
                                                                              gw::lua_spike::kNoId;
        };
        spike.Report(function, arg_id(0), arg_id(1));
    }
    if (status != 0)
    {
        ++entry.errors;
        const pcstr message = lua_isstring(L, -1) ? lua_tostring(L, -1) : "error without a message";
        LogScriptError(self, function, message);
        lua_settop(L, top);
        return GWP_ERROR_CRASHED; // the Lua function raised an error (logged with its message)
    }
    if (result)
    {
        // A table with the keys 1..n becomes an array (its items in the call-local arena), any other table
        // GWP_T_LUA_REF. The Lua data goes away with the stack slot: a deep copy is kept until the next call of
        // this plugin (the map is node-based: a slot stays at its address when other plugins add theirs).
        events::ValueArena arena;
        const GwpValue value = events::LuaToValue(L, -1, &arena);
        if (!g_script_results)
            g_script_results = xr_new<xr_unordered_map<const GwpPlugin*, events::OwnedValue>>();
        events::OwnedValue& slot = (*g_script_results)[self];
        slot.Assign(value);
        *result = slot.view();
    }
    lua_settop(L, top);
    return GWP_OK;
}

// The talk calls of the Lua meet scripts (xr_meet), one engine method each: CScriptGameObject::EnableTalk /
// DisableTalk / StopTalk / IsTalkEnabled / SetTipText. The Lua methods skip an object that is not an inventory owner
// silently; the changes here refuse it with GWP_ERROR_INVALID_ARGUMENT and name the plugin in the log.

// The online inventory owner a talk change goes to (a stalker, the actor, a trader), or the code of the refusal
GwpResult FindTalkCharacter(const GwpPlugin* self, GwpObjectId id, pcstr function, CInventoryOwner*& owner)
{
    owner = nullptr;
    if (!api::CheckPluginMutation(self, "npc", function))
        return api::PluginCallRefused(self);
    owner = api::FindOnline<CInventoryOwner>(id);
    if (owner)
        return GWP_OK;
    const GwpResult code = api::MissingObjectCode(id);
    string128 why;
    xr_sprintf(why, "object %u is %s", static_cast<u32>(id),
        code == GWP_ERROR_INVALID_ARGUMENT ? "not a character (an inventory owner)" : "not online");
    return api::PluginRefusal(self, function, code, why);
}

GwpResult GWP_CALL ApiCharacterEnableTalk(const GwpPlugin* self, GwpObjectId id)
{
    CInventoryOwner* owner = nullptr;
    const GwpResult result = FindTalkCharacter(self, id, "character_enable_talk", owner);
    if (owner)
        owner->EnableTalk();
    return result;
}

GwpResult GWP_CALL ApiCharacterDisableTalk(const GwpPlugin* self, GwpObjectId id)
{
    CInventoryOwner* owner = nullptr;
    const GwpResult result = FindTalkCharacter(self, id, "character_disable_talk", owner);
    if (owner)
        owner->DisableTalk();
    return result;
}

GwpResult GWP_CALL ApiCharacterStopTalk(const GwpPlugin* self, GwpObjectId id)
{
    CInventoryOwner* owner = nullptr;
    const GwpResult result = FindTalkCharacter(self, id, "character_stop_talk", owner);
    if (owner)
        owner->StopTalk();
    return result;
}

int GWP_CALL ApiCharacterIsTalkEnabled(GwpObjectId id)
{
    if (!CheckNpcCall("npc", "character_is_talk_enabled"))
        return 0;
    CInventoryOwner* owner = smart_cast<CInventoryOwner*>(FindOnline(id)); // IsTalkEnabled is not const
    return owner && owner->IsTalkEnabled() ? 1 : 0;
}

GwpResult GWP_CALL ApiObjectSetTipText(const GwpPlugin* self, GwpObjectId id, const char* text)
{
    if (!api::CheckPluginMutation(self, "npc", "object_set_tip_text"))
        return api::PluginCallRefused(self);
    CGameObject* object = api::FindOnlineObject(id);
    if (!object)
    {
        string128 why;
        xr_sprintf(why, "object %u is not online", static_cast<u32>(id));
        return api::PluginRefusal(self, "object_set_tip_text", api::MissingObjectCode(id), why);
    }
    object->set_tip_text(text ? text : "");
    return GWP_OK;
}
} // namespace

// squad:get_squad_community() of sim_squad_scripted without the Lua call, for squad_community of
// addon_api_alife_ext.cpp (here for PushScriptSelf). Not in the anonymous namespace: the other file calls it.
// The method is squad_community_by_behaviour[self.player_id] (the global table of _g.script, sim_brain adds
// "trader"), read the same way: the dot of Lua on both, metatables included, the value live on every call
// (set_squad_community changes player_id). `squad` is a squad the caller checked. The text when the value is a string
// (the only answer the Lua path took), copied into out zero-terminated and cut to cap - 1, its length returned; 0 and
// "" otherwise. For a nil value the method logged a line through printf: the global printf is called with the same
// arguments, so the log stays as it was.
uint32_t ReadScriptSquadCommunity(CSE_Abstract* squad, char* out, uint32_t cap)
{
    if (out && cap)
        out[0] = '\0';
    lua_State* L = squad ? PushScriptSelf(squad) : nullptr;
    if (!L)
        return 0;
    const int top = lua_gettop(L);
    uint32_t length = 0;
    lua_pushstring(L, "player_id");
    lua_gettable(L, -2); // top + 1: self.player_id
    lua_getglobal(L, "squad_community_by_behaviour"); // top + 2
    if (lua_istable(L, -1))
    {
        lua_pushvalue(L, -2); // player_id as the key (t[nil] reads nil, as in Lua)
        lua_gettable(L, -2); // top + 3: the community
        // lua_type, not lua_isstring: the Lua path took a string only (a number is no community)
        if (lua_type(L, -1) == LUA_TSTRING)
        {
            const char* text = lua_tostring(L, -1);
            length = xr_strlen(text); // up to the first zero, as the copy of the Lua path
            if (out && cap)
            {
                const uint32_t copied = length < cap - 1 ? length : cap - 1;
                if (copied)
                    std::memcpy(out, text, copied);
                out[copied] = '\0';
            }
        }
        else if (lua_isnil(L, -1))
        {
            lua_getglobal(L, "printf"); // top + 4
            if (lua_isfunction(L, -1))
            {
                lua_pushstring(L, "squad community is 'nil' for player_id [%s]");
                lua_pushvalue(L, top + 1); // player_id, printf makes it text with tostring
                if (lua_pcall(L, 2, 0, 0) != 0)
                {
                    const pcstr message = lua_isstring(L, -1) ? lua_tostring(L, -1) : "error without a message";
                    Msg("! [squads] squad_community: printf: %s", message);
                }
            }
        }
    }
    else
        Msg("! [squads] squad_community: the global squad_community_by_behaviour is not a table");
    lua_settop(L, top - 1); // top was captured AFTER the self push of PushScriptSelf: pop the self too
    return length;
}

// Registered through the script export list: called for every new Lua state, before any script is loaded.
// Not in the anonymous namespace: the export node must have a normal, always-emitted definition.
struct CNpcScriptCache
{
    DECLARE_SCRIPT_REGISTER_FUNCTION();
};

void CNpcScriptCache::script_register(lua_State* /*L*/) { ResetScriptCache(); }

void FillNpcApi(GwpEngineApi& api)
{
    api.npc_best_enemy = &ApiNpcBestEnemy;
    api.npc_current_enemy = &ApiNpcCurrentEnemy;
    api.npc_best_danger = &ApiNpcBestDanger;
    api.npc_memory_time = &ApiNpcMemoryTime;
    api.npc_memory_position = &ApiNpcMemoryPosition;
    api.character_community = &ApiCharacterCommunity;
    api.inventory_active_item = &ApiInventoryActiveItem;
    api.npc_feel_touch = &ApiNpcFeelTouch;
    api.object_visual = &ApiObjectVisual;
    api.alife_object_squad = &ApiAlifeObjectSquad;
    api.alife_squad_commander = &ApiAlifeSquadCommander;
    api.alife_squad_assigned_target = &ApiAlifeSquadAssignedTarget;
    api.alife_squad_current_target = &ApiAlifeSquadCurrentTarget;
    api.alife_squad_smart = &ApiAlifeSquadSmart;
    api.alife_squad_current_action = &ApiAlifeSquadCurrentAction;
    api.alife_squad_script_target = &ApiAlifeSquadScriptTarget;
    api.alife_squad_always_arrived = &ApiAlifeSquadAlwaysArrived;
    api.alife_squad_is_monster = &ApiAlifeSquadIsMonster;
    api.alife_squad_registered = &ApiAlifeSquadRegistered;
    api.alife_squad_npc_count = &ApiAlifeSquadNpcCount;
    api.alife_squad_members = &ApiAlifeSquadMembers;
    api.alife_object_smart = &ApiAlifeObjectSmart;
    api.alife_object_position = &ApiAlifeObjectPosition;
    api.alife_object_game_vertex = &ApiAlifeObjectGameVertex;
    api.alife_object_level_vertex = &ApiAlifeObjectLevelVertex;
    api.alife_object_level_id = &ApiAlifeObjectLevelId;
    api.alife_object_class_id = &ApiAlifeObjectClassId;
    api.alife_smart_arrive_dist = &ApiAlifeSmartArriveDist;
    api.alife_smart_owner = &ApiAlifeSmartOwner;
    api.alife_smart_targets = &ApiAlifeSmartTargets;
    api.alife_smart_global_position = &ApiAlifeSmartGlobalPosition;
    api.alife_field_get = &ApiAlifeFieldGet;
    api.alife_field_set = &ApiAlifeFieldSet;
    api.alife_squads_state = &ApiAlifeSquadsState;
    api.npc_critically_wounded = &ApiNpcCriticallyWounded;
    api.npc_in_smart_cover = &ApiNpcInSmartCover;
    api.character_is_talking = &ApiCharacterIsTalking;
    api.npc_see = &ApiNpcSee;
    api.npc_main_action = &ApiNpcMainAction;
    api.npc_memory_visible_objects = &ApiNpcMemoryVisibleObjects;
    api.creature_relation = &ApiCreatureRelation;
    api.npc_wounded = &ApiNpcWounded;
    api.npc_best_danger_dependent = &ApiNpcBestDangerDependent;
    api.creature_health = &ApiCreatureHealth;
    api.creature_psy_health = &ApiCreaturePsyHealth;
    api.object_bone_position = &ApiObjectBonePosition;
    api.object_parent = &ApiObjectParent;
    api.object_death_time = &ApiObjectDeathTime;
    api.item_state = &ApiItemState;
    api.item_animation_slot = &ApiItemAnimationSlot;
    api.script_call = &ApiScriptCall;
    api.character_enable_talk = &ApiCharacterEnableTalk;
    api.character_disable_talk = &ApiCharacterDisableTalk;
    api.character_stop_talk = &ApiCharacterStopTalk;
    api.character_is_talk_enabled = &ApiCharacterIsTalkEnabled;
    api.object_set_tip_text = &ApiObjectSetTipText;
}

void PrintScriptCallList(bool reset)
{
    const u32 now = Device.dwTimeGlobal;
    const float seconds = std::max(0.001f, (now - g_script_stats_since_ms) / 1000.f);
    xr_vector<std::pair<const xr_string*, const ScriptFunction*>> rows;
    if (g_script_functions)
    {
        for (const auto& [name, function] : *g_script_functions)
        {
            if (function.calls)
                rows.emplace_back(&name, &function);
        }
    }
    // The most expensive first: total time, then the number of calls
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return a.second->ticks != b.second->ticks ? a.second->ticks > b.second->ticks : a.second->calls > b.second->calls;
    });
    Msg("- [script] script_call, plugin -> Lua: %u function(s) over %.1f s", static_cast<u32>(rows.size()), seconds);
    Msg("-   %10s %9s %7s %10s %8s  %s", "calls", "calls/s", "errors", "total_ms", "avg_us", "function");
    const double ms_per_tick = 1000.0 / static_cast<double>(CPU::qpc_freq);
    for (const auto& [name, function] : rows)
    {
        const double total_ms = function->ticks * ms_per_tick;
        Msg("-   %10llu %9.1f %7llu %10.2f %8.2f  %s", static_cast<unsigned long long>(function->calls),
            function->calls / seconds, static_cast<unsigned long long>(function->errors), total_ms,
            total_ms * 1000.0 / static_cast<double>(function->calls), name->c_str());
    }
    if (!reset)
        return;
    if (g_script_functions)
    {
        for (auto& [name, function] : *g_script_functions)
            function.calls = function.errors = function.ticks = 0;
    }
    g_script_stats_since_ms = now;
}

void ShutdownNpcApi()
{
    xr_delete(g_script_results);
    xr_delete(g_script_functions); // the refs die with the Lua state
    xr_delete(g_script_errors);
    g_script_stats_since_ms = 0;
}
} // namespace gw::addons
