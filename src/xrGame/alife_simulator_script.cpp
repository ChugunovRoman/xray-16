////////////////////////////////////////////////////////////////////////////
//  Module      : alife_simulator_script.cpp
//  Created     : 25.12.2002
//  Modified    : 13.05.2004
//  Author      : Dmitriy Iassenev
//  Description : ALife Simulator script export
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

#include "ai_monster_space.h"
#include "script_game_object.h"
#include "alife_simulator.h"
#include "ai_space.h"
#include "alife_object_registry.h"
#include "alife_story_registry.h"
#include "xrScriptEngine/script_engine.hpp"
#include "xrServer_Objects_ALife_Monsters.h"
#include "xrServerEntities/xrServer_Objects_Alife_Smartcovers.h"
#include "restriction_space.h"
#include "alife_graph_registry.h"
#include "alife_spawn_registry.h"
#include "alife_registry_container.h"
#include "xrServer.h"
#include "Level.h"
#include "xrCore/clsid.h"
#include "xrAICore/Navigation/game_graph.h"
#include "xrAICore/Navigation/game_level_cross_table.h"
#include "xrAICore/Navigation/level_graph.h"

#include "xrNetServer/NET_Messages.h"
#include "ai/zone_tactics/temporary_cover.h"
#include "addon_api_alife_ext.h"
#include "xrEngine/IGame_Level.h"
#include "xrEngine/xr_object_list.h"

typedef xr_vector<std::pair<shared_str, int>> STORY_PAIRS;
typedef STORY_PAIRS SPAWN_STORY_PAIRS;
LPCSTR _INVALID_STORY_ID = "INVALID_STORY_ID";
LPCSTR _INVALID_SPAWN_STORY_ID = "INVALID_SPAWN_STORY_ID";
STORY_PAIRS story_ids;
SPAWN_STORY_PAIRS spawn_story_ids;

CALifeSimulator* alife() { return (const_cast<CALifeSimulator*>(ai().get_alife())); }

// The Lua wrapper cache (alife_simulator.h; CALifeSimulator is never a luabind::wrap_base): the wrapper made on the first pass and kept until the simulator dies.
namespace luabind
{
template <>
bool get_back_reference<CALifeSimulator*>(lua_State* L, CALifeSimulator* const& x)
{
    using namespace xray::script_wrapper_cache;
    if (Push(L, x->m_lua_wrapper))
        return true;
    luabind::detail::make_pointer_instance(L, x);
    Store(L, x->m_lua_wrapper);
    return true;
}
} // namespace luabind

// Plugin API: inside server_object_on_register / _on_unregister the engine may be walking the ALife registry (the
// on_register loop of a load): a spawn or a release from a Lua handler of these events is refused with an error.
static bool alife_registry_locked(pcstr what)
{
    if (!gw::addons::alife_ext::InRegistryEvent())
        return false;
    GEnv.ScriptEngine->script_log(LuaMessageType::Error,
        "! alife():%s refused inside server_object_on_register / server_object_on_unregister", what);
    return true;
}

bool valid_object_id(const CALifeSimulator* self, ALife::_OBJECT_ID object_id)
{
    VERIFY(self);
    return (object_id != 0xffff);
}

CSE_ALifeDynamicObject* alife_object(const CALifeSimulator* self, ALife::_OBJECT_ID object_id)
{
    VERIFY(self);
    if (!valid_object_id(self, object_id))
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error,"! alife():object(id): invalid id[%u] specified", object_id);
        return nullptr;
    }
    return (self->objects().object(object_id, true));
}

CSE_ALifeDynamicObject* alife_object(const CALifeSimulator* self, pcstr name)
{
    VERIFY(self);

    for (CALifeObjectRegistry::OBJECT_REGISTRY::const_iterator it = self->objects().objects().begin();
         it != self->objects().objects().end(); ++it)
    {
        CSE_ALifeDynamicObject* obj = it->second;
        if (obj->name_replace() && xr_strcmp(obj->name_replace(), name) == 0)
            return (it->second);
    }

    return nullptr;
}

CSE_ALifeDynamicObject* alife_object(const CALifeSimulator* self, ALife::_OBJECT_ID id, bool no_assert)
{
    VERIFY(self);
    return (self->objects().object(id, no_assert));
}

CSE_ALifeDynamicObject* alife_story_object(const CALifeSimulator* self, ALife::_STORY_ID id)
{
    return (self->story_objects().object(id, true));
}

template <typename _id_type>
void generate_story_ids(STORY_PAIRS& result, _id_type INVALID_ID, LPCSTR section_name, LPCSTR INVALID_ID_STRING,
    LPCSTR invalid_id_description, LPCSTR invalid_id_redefinition, LPCSTR duplicated_id_description)
{
    result.clear();

    const CInifile* Ini = pGameIni;

    LPCSTR N, V;
    u32 k = 0;
    R_ASSERT(Ini->section_exist(section_name));

    result.reserve(Ini->line_count(section_name) + 1);
    while (Ini->r_line(section_name, k, &N, &V))
    {
        const shared_str& temp = Ini->r_string_wb(section_name, N);

        R_ASSERT3(!strchr(temp.c_str(), ' '), invalid_id_description, temp.c_str());
        R_ASSERT2(xr_strcmp(temp.c_str(), INVALID_ID_STRING), invalid_id_redefinition);

        for (const auto& story : result)
            R_ASSERT3(story.first != temp, duplicated_id_description, temp.c_str());

        result.emplace_back(temp.c_str(), atoi(N));
        ++k;
    }

    result.emplace_back(INVALID_ID_STRING, INVALID_ID);
}

void kill_entity0(CALifeSimulator* alife, CSE_ALifeMonsterAbstract* monster, const GameGraph::_GRAPH_ID& game_vertex_id)
{
    alife->kill_entity(monster, game_vertex_id, 0);
}

void kill_entity1(CALifeSimulator* alife, CSE_ALifeMonsterAbstract* monster)
{
    alife->kill_entity(monster, monster->m_tGraphID, 0);
}

void add_in_restriction(CALifeSimulator* alife, CSE_ALifeMonsterAbstract* monster, ALife::_OBJECT_ID id)
{
    alife->add_restriction(monster->ID, id, RestrictionSpace::eRestrictorTypeIn);
}

void add_out_restriction(CALifeSimulator* alife, CSE_ALifeMonsterAbstract* monster, ALife::_OBJECT_ID id)
{
    alife->add_restriction(monster->ID, id, RestrictionSpace::eRestrictorTypeOut);
}

void remove_in_restriction(CALifeSimulator* alife, CSE_ALifeMonsterAbstract* monster, ALife::_OBJECT_ID id)
{
    alife->remove_restriction(monster->ID, id, RestrictionSpace::eRestrictorTypeIn);
}

void remove_out_restriction(CALifeSimulator* alife, CSE_ALifeMonsterAbstract* monster, ALife::_OBJECT_ID id)
{
    alife->remove_restriction(monster->ID, id, RestrictionSpace::eRestrictorTypeOut);
}

u32 get_level_id(CALifeSimulator* self) { return (self->graph().level().level_id()); }
CSE_ALifeDynamicObject* CALifeSimulator__create(CALifeSimulator* self, ALife::_SPAWN_ID spawn_id)
{
    if (alife_registry_locked("create"))
        return nullptr;
    const CALifeSpawnRegistry::SPAWN_GRAPH::CVertex* vertex = ai().alife().spawns().spawns().vertex(spawn_id);
    THROW2(vertex, "Invalid spawn id!");

    CSE_ALifeDynamicObject* spawn = smart_cast<CSE_ALifeDynamicObject*>(&vertex->data()->object());
    THROW(spawn);

    CSE_ALifeDynamicObject* object;
    self->create(object, spawn, spawn_id);

    return (object);
}

CSE_Abstract* CALifeSimulator__spawn_item(CALifeSimulator* self, LPCSTR section, const Fvector& position,
    u32 level_vertex_id, GameGraph::_GRAPH_ID game_vertex_id)
{
    if (alife_registry_locked("create"))
        return nullptr;
    THROW(self);
    return (self->spawn_item(section, position, level_vertex_id, game_vertex_id, ALife::_OBJECT_ID(-1)));
}

// Layout smart names must be stable before Lua on_before_register publishes the object in SIMBOARD.
// This is an additive Lua export; the existing create overloads and serialized object format stay unchanged.
CSE_Abstract* CALifeSimulator__create_smart(CALifeSimulator* self, pcstr section, const Fvector& position,
    u32 level_vertex_id, u32 game_vertex, pcstr name)
{
    // Reject oversized Lua values before narrowing to the graph's 16-bit vertex type.
    if (!ai().get_game_graph() || !ai().game_graph().valid_vertex_id(game_vertex))
        return nullptr;
    const auto game_vertex_id = static_cast<GameGraph::_GRAPH_ID>(game_vertex);
    if (alife_registry_locked("create_smart") || !section || !name || !name[0] || xr_strlen(name) > 240 ||
        !pSettings->section_exist(section) || !pSettings->line_exist(section, "class") ||
        pSettings->r_clsid(section, "class") != xray::make_clsid("SMRTTRRN") ||
        !_valid(position) || level_vertex_id == u32(-1) ||
        !self->server().HasEnoughIDs(1))
        return nullptr;
    // The local graph may still be unavailable during initial ALife registration.
    if (ai().get_level_graph() && ai().get_cross_table() &&
        ai().level_graph().level_id() == ai().game_graph().vertex(game_vertex_id)->level_id() &&
        (!ai().level_graph().valid_vertex_id(level_vertex_id) ||
            level_vertex_id >= ai().cross_table().header().level_vertex_count() ||
            ai().cross_table().vertex(level_vertex_id).game_vertex_id() != game_vertex_id))
        return nullptr;
    for (pcstr c = name; *c; ++c)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_'))
            return nullptr;
    if (alife_object(self, name))
        return nullptr; // Never adopt or rename an unrelated object with the same name.

    return self->spawn_item(section, position, level_vertex_id, game_vertex_id,
        ALife::_OBJECT_ID(-1), true, name);
}

// Build the server object before on_before_register publishes it. The script class supplies
// the very same loophole table that STATE_Write and the online smart cover both read.
static CSE_Abstract* create_temporary_smart_cover(CALifeSimulator* self, pcstr section, u32 vertex,
    pcstr profile, float yaw)
{
    if (alife_registry_locked("create_temporary_smart_cover") || !g_pGameLevel || !self->graph().actor() ||
        !section || !*section || xr_strlen(section) > 200 ||
        !profile || !*profile || xr_strlen(profile) > 128 || !_valid(yaw) ||
        !pSettings->section_exist(section) || !pSettings->line_exist(section, "class") ||
        pSettings->r_clsid(section, "class") != xray::make_clsid("SMRT_C_S") ||
        !pSettings->read_if_exists<bool>(section, "temporary", false) ||
        pSettings->read_if_exists<bool>(section, "is_combat_cover", true) ||
        !pSettings->line_exist(section, "enter_min_enemy_distance") ||
        !pSettings->line_exist(section, "exit_min_enemy_distance") ||
        !ai().get_game_graph() || !ai().get_level_graph() || !ai().get_cross_table() ||
        !ai().level_graph().valid_vertex_id(vertex) || vertex >= ai().cross_table().header().level_vertex_count() ||
        !self->server().HasEnoughIDs(2))
        return nullptr;

    const auto game = ai().cross_table().vertex(vertex).game_vertex_id();
    const auto level = ai().level_graph().level_id();
    if (!ai().game_graph().valid_vertex_id(game) || ai().game_graph().vertex(game)->level_id() != level)
        return nullptr;

    for (pcstr c = profile; *c; ++c)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_'))
            return nullptr;

    luabind::object descriptions, occupied;
    if (!GEnv.ScriptEngine->function_object("smart_covers.descriptions", descriptions, LUA_TTABLE) ||
        !GEnv.ScriptEngine->function_object("se_smart_cover.registered_smartcovers_by_lv_id", occupied, LUA_TTABLE))
        return nullptr;
    const luabind::object slots = occupied[u32(level)];
    if (luabind::type(slots) == LUA_TTABLE && luabind::type(slots[vertex]) != LUA_TNIL)
        return nullptr;

    // A trusted smart-cover description must already exist, just like a level-authored one.
    const luabind::object definition = descriptions[profile];
    if (luabind::type(definition) != LUA_TTABLE || luabind::type(definition["transitions"]) != LUA_TTABLE ||
        luabind::type(definition["loopholes"]) != LUA_TTABLE)
        return nullptr;
    const luabind::object holes = definition["loopholes"];
    xr_vector<shared_str> names;
    for (luabind::iterator i(holes), end; i != end; ++i)
    {
        const luabind::object hole = *i;
        if (luabind::type(hole) != LUA_TTABLE || luabind::type(hole["id"]) != LUA_TSTRING)
            return nullptr;
        const pcstr name = luabind::object_cast<pcstr>(hole["id"]);
        if (!name || !*name || xr_strlen(name) > 128 || names.size() >= 255)
            return nullptr;
        names.emplace_back(name);
    }
    if (names.empty())
        return nullptr;

    const Fvector position = ai().level_graph().vertex_position(vertex);
    CSE_Abstract* item = self->spawn_item(section, position, vertex, game, u16(-1), false);
    auto* cover = smart_cast<CSE_SmartCover*>(item);
    if (!cover || !cover->m_available_loopholes.is_valid() || luabind::type(cover->m_available_loopholes) != LUA_TTABLE)
    {
        if (item)
        {
            self->server().FreeID(item->ID, 0);
            F_entity_Destroy(item);
        }
        return nullptr;
    }
    cover->m_description = profile;
    cover->o_Angle.set(0.f, angle_normalize_signed(yaw), 0.f);
    CShapeData::shape_def shape{};
    shape.type = CShapeData::cfSphere;
    shape.data.sphere.P.set(0.f, 1.f, 0.f);
    shape.data.sphere.R = .5f;
    cover->shapes.push_back(shape);
    for (const auto& name : names)
        cover->m_available_loopholes[name.c_str()] = true;
    self->register_object(cover, true);
    // The full ALife switch pass may take longer than a combat order. Queue this
    // local non-combat object now. Its client is still created asynchronously.
    if (!cover->m_bOnline)
        self->switch_online(cover);
    return item;
}

CSE_Abstract* CALifeSimulator__spawn_item2(CALifeSimulator* self, LPCSTR section, const Fvector& position,
    u32 level_vertex_id, GameGraph::_GRAPH_ID game_vertex_id, ALife::_OBJECT_ID id_parent)
{
    if (alife_registry_locked("create"))
        return nullptr;
    if (id_parent == ALife::_OBJECT_ID(-1))
        return (self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent));

    CSE_ALifeDynamicObject* object = ai().alife().objects().object(id_parent, true);
    if (!object)
    {
        Msg("! invalid parent id [%d] specified", id_parent);
        return (0);
    }

    if (!object->m_bOnline)
        return (self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent));

    NET_Packet packet;
    packet.w_begin(M_SPAWN);
    packet.w_stringZ(section);

    CSE_Abstract* item = self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent, false);
    item->Spawn_Write(packet, FALSE);
    self->server().FreeID(item->ID, 0);
    F_entity_Destroy(item);

    ClientID clientID;
    clientID.set(0xffff);

    u16 dummy;
    packet.r_begin(dummy);
    VERIFY(dummy == M_SPAWN);
    return (self->server().Process_spawn(packet, clientID));
}

//Alundaio: Allows to call alife():register(se_obj) manually afterward so that packet editing can be done safely when spawning object with a parent
CSE_Abstract* CALifeSimulator__spawn_item3(CALifeSimulator* self, pcstr section, const Fvector& position,
                                           u32 level_vertex_id, GameGraph::_GRAPH_ID game_vertex_id,
                                           ALife::_OBJECT_ID id_parent, bool reg = true)
{
    if (alife_registry_locked("create"))
        return nullptr;
    if (reg)
        return CALifeSimulator__spawn_item2(self, section, position, level_vertex_id, game_vertex_id, id_parent);

    if (id_parent == ALife::_OBJECT_ID(-1))
        return (self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent));

    const auto object = ai().alife().objects().object(id_parent, true);
    if (!object)
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "! invalid parent id [%u] specified", id_parent);
        return nullptr;
    }

    if (!object->m_bOnline)
        return (self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent));

    CSE_Abstract* item = self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent, false);

    return item;
}

CSE_Abstract* CALifeSimulator__spawn_ammo(CALifeSimulator* self, LPCSTR section, const Fvector& position,
    u32 level_vertex_id, GameGraph::_GRAPH_ID game_vertex_id, ALife::_OBJECT_ID id_parent, int ammo_to_spawn)
{
    if (alife_registry_locked("create_ammo"))
        return nullptr;
    //	if (id_parent == ALife::_OBJECT_ID(-1))
    //		return (self->spawn_item(section,position,level_vertex_id,game_vertex_id,id_parent));
    CSE_ALifeDynamicObject* object = 0;
    if (id_parent != ALife::_OBJECT_ID(-1))
    {
        object = ai().alife().objects().object(id_parent, true);
        if (!object)
        {
            GEnv.ScriptEngine->script_log(LuaMessageType::Error, "! invalid parent id [%u] specified", id_parent);
            return (0);
        }
    }

    if (!object || !object->m_bOnline)
    {
        CSE_Abstract* item = self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent);

        CSE_ALifeItemAmmo* ammo = smart_cast<CSE_ALifeItemAmmo*>(item);
        THROW(ammo);
        THROW(ammo->m_boxSize >= ammo_to_spawn);
        ammo->a_elapsed = (u16)ammo_to_spawn;

        return (item);
    }

    NET_Packet packet;
    packet.w_begin(M_SPAWN);
    packet.w_stringZ(section);

    CSE_Abstract* item = self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent, false);

    CSE_ALifeItemAmmo* ammo = smart_cast<CSE_ALifeItemAmmo*>(item);
    THROW(ammo);
    THROW(ammo->m_boxSize >= ammo_to_spawn);
    ammo->a_elapsed = (u16)ammo_to_spawn;

    item->Spawn_Write(packet, FALSE);
    self->server().FreeID(item->ID, 0);
    F_entity_Destroy(item);

    ClientID clientID;
    clientID.set(0xffff);

    u16 dummy;
    packet.r_begin(dummy);
    VERIFY(dummy == M_SPAWN);
    return (self->server().Process_spawn(packet, clientID));
}

ALife::_SPAWN_ID CALifeSimulator__spawn_id(CALifeSimulator* self, ALife::_SPAWN_STORY_ID spawn_story_id)
{
    return (((const CALifeSimulator*)self)->spawns().spawn_id(spawn_story_id));
}

void CALifeSimulator__release(CALifeSimulator* self, CSE_Abstract* object, bool)
{
    if (alife_registry_locked("release"))
        return;
    VERIFY(self);
    //	self->release						(object,true);

    THROW(object);
    if (!object)
        return;

    CSE_ALifeObject* alife_object = smart_cast<CSE_ALifeObject*>(object);
    THROW(alife_object);
    if (!alife_object->m_bOnline)
    {
        self->release(object, true);
        return;
    }

    // awful hack, for stohe only
    // P17: relcase report (perf_metrics) - destroyed by a Lua release
    Level().Objects.destroy_origin_note(object->ID, CObjectList::destroy_origin_lua);
    NET_Packet packet;
    packet.w_begin(M_EVENT);
    packet.w_u32(Level().timeServer());
    packet.w_u16(GE_DESTROY);
    packet.w_u16(object->ID);
    Level().Send(packet, net_flags(TRUE, TRUE));
}

namespace zone_tactics
{
// Only the simulator thread touches this registry. Never hold an iterator
// over a spawn or release: both can re-enter through registration events.
static xr_map<u32, TemporaryCover> temporary;

void reset_temporary_covers()
{
    temporary.clear();
}

void forget_temporary_cover(const CSE_Abstract* object)
{
    for (auto it = temporary.begin(); it != temporary.end(); ++it)
    {
        if (it->second.identity != object)
            continue;
        unpin_position(it->second.seat, it->first);
        temporary.erase(it);
        return;
    }
}

static CSE_Abstract* create_reserved_smart_cover(CALifeSimulator* sim, pcstr section, u32 seat, pcstr profile,
    float yaw, u32 owner, u32 token)
{
    if (!sim || !pin_position(seat, owner, token))
        return nullptr;
    auto* se = create_temporary_smart_cover(sim, section, seat, profile, yaw);
    if (!se)
    {
        unpin_position(seat, token);
        return nullptr;
    }
    temporary.emplace(token, TemporaryCover{se, seat, owner, se->ID});
    return se;
}

static CSE_ALifeDynamicObject* managed_object(CALifeSimulator* sim, const TemporaryCover& c)
{
    auto* se = sim == ai().get_alife() ? ai().alife().objects().object(u16(c.id), true) : nullptr;
    return se && static_cast<CSE_Abstract*>(se) == c.identity ? se : nullptr;
}

static bool combat_cover_active(CALifeSimulator* sim, u32 token, u32 id)
{
    const auto it = temporary.find(token);
    return sim && it != temporary.end() && it->second.id == id && managed_object(sim, it->second);
}

static bool enter_combat_cover(CALifeSimulator* sim, u32 token, CScriptGameObject* npc,
    CScriptGameObject* obj, const Fvector& aim, const luabind::functor<void>& selector)
{
    const auto it = temporary.find(token);
    if (!sim || !npc || !obj || !selector || !_valid(aim) || it == temporary.end() ||
        it->second.owner != npc->ID() || it->second.id != obj->ID() || it->second.releasing ||
        !managed_object(sim, it->second) || !npc->IsStalker() || !npc->Alive() || npc->in_smart_cover())
        return false;
    const shared_str name = obj->cName();
    pcstr dest = npc->get_dest_smart_cover_name();
    if (!name.size() || (dest && *dest) || !npc->suitable_smart_cover(obj) ||
        !npc->in_loophole_fov(name.c_str(), "fire", aim) || !npc->in_loophole_range(name.c_str(), "fire", aim))
        return false;
    const bool previous = npc->use_smart_covers_only();
    npc->use_smart_covers_only(true);
    npc->set_movement_type(MonsterSpace::eMovementTypeRun);
    npc->set_dest_smart_cover(name.c_str());
    dest = npc->get_dest_smart_cover_name();
    if (!dest || xr_strcmp(dest, name.c_str()))
    {
        npc->use_smart_covers_only(previous);
        return false;
    }
    npc->set_dest_loophole("fire");
    npc->set_smart_cover_target(aim);
    npc->set_smart_cover_target_selector(selector);
    return true;
}

// True only once the object is gone. An online GE_DESTROY is asynchronous.
static bool retire_combat_cover(CALifeSimulator* sim, u32 token, CScriptGameObject* npc, bool force)
{
    const auto it = temporary.find(token);
    if (it == temporary.end())
        return true;
    if (!sim || alife_registry_locked("retire_combat_cover"))
        return false;
    auto& c = it->second;
    auto* se = managed_object(sim, c);
    if (!se)
    {
        unpin_position(c.seat, token);
        temporary.erase(it);
        return true;
    }
    if (c.releasing)
        return false;
    if (!force && npc && npc->ID() == c.owner && npc->Alive() && npc->IsStalker() && npc->in_smart_cover())
    {
        if (!c.waiting)
        {
            c.waiting = true;
            c.exitStart = Device.dwTimeGlobal;
        }
        if (Device.dwTimeGlobal - c.exitStart < 8000)
            return false;
    }
    c.releasing = true;
    CALifeSimulator__release(sim, se, true);
    return temporary.find(token) == temporary.end();
}
} // namespace zone_tactics

LPCSTR get_level_name(const CALifeSimulator* self, int level_id)
{
    if (level_id < 0 || level_id > 255) // GameGraph::_LEVEL_ID is u8
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "! get_level_name: invalid level id (out of range): [%d]", level_id);
        GEnv.ScriptEngine->print_stack();
        return "";
    }
    const GameGraph::_LEVEL_ID lid = static_cast<GameGraph::_LEVEL_ID>(level_id);
    const auto& header = ai().game_graph().header();
    if (!header.level_exist(lid))
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "! get_level_name: invalid level id: [%d]", level_id);
        GEnv.ScriptEngine->print_stack();
        return "";
    }
    return header.level(lid).name().c_str();
}

CSE_ALifeCreatureActor* get_actor(const CALifeSimulator* self)
{
    THROW(self);
    return (self->graph().actor());
}

KNOWN_INFO_VECTOR* registry(const CALifeSimulator* self, const ALife::_OBJECT_ID& id)
{
    THROW(self);
    return (self->registry(info_portions).object(id, true));
}

bool has_info(const CALifeSimulator* self, const ALife::_OBJECT_ID& id, LPCSTR info_id)
{
    const KNOWN_INFO_VECTOR* known_info = registry(self, id);
    if (!known_info)
        return (false);

    if (std::find_if(known_info->begin(), known_info->end(), CFindByIDPred(info_id)) == known_info->end())
        return (false);

    return (true);
}

bool dont_has_info(const CALifeSimulator* self, const ALife::_OBJECT_ID& id, LPCSTR info_id)
{
    THROW(self);
    // absurdly, but only because of scriptwriters needs
    return (!has_info(self, id, info_id));
}

//Alundaio: teleport object
void teleport_object(CALifeSimulator* alife, ALife::_OBJECT_ID id, GameGraph::_GRAPH_ID game_vertex_id, u32 level_vertex_id, const Fvector& position)
{
    alife->teleport_object(id, game_vertex_id, level_vertex_id, position);
}

void IterateInfo(const CALifeSimulator* alife, const ALife::_OBJECT_ID& id, const luabind::functor<void>& functor)
{
    const auto known_info = registry(alife, id);
    if (!known_info)
        return;

    for (const auto& it : *known_info)
        functor(id, it.info_id);
}

CSE_Abstract* reprocess_spawn(CALifeSimulator* self, CSE_Abstract* object)
{
    if (alife_registry_locked("register"))
        return nullptr;
    NET_Packet packet;
    packet.w_begin(M_SPAWN);
    packet.w_stringZ(object->s_name);

    object->Spawn_Write(packet, FALSE);
    self->server().FreeID(object->ID, 0);
    F_entity_Destroy(object);

    ClientID clientID;
    clientID.set(0xffff);

    u16 dummy;
    packet.r_begin(dummy);

    return self->server().Process_spawn(packet, clientID);
}

CSE_Abstract* try_to_clone_object(CALifeSimulator* self, CSE_Abstract* object, pcstr section, const Fvector& position,
                                  u32 level_vertex_id, GameGraph::_GRAPH_ID game_vertex_id, ALife::_OBJECT_ID id_parent,
                                  bool bRegister = true)
{
    if (alife_registry_locked("clone_weapon"))
        return nullptr;
    CSE_ALifeItemWeaponMagazined* wpnmag = smart_cast<CSE_ALifeItemWeaponMagazined*>(object);
    if (!wpnmag)
        return nullptr;

    CSE_Abstract* absClone = self->spawn_item(section, position, level_vertex_id, game_vertex_id, id_parent, false);
    if (!absClone)
        return nullptr;

    CSE_ALifeItemWeaponMagazined * clone = smart_cast<CSE_ALifeItemWeaponMagazined*>(absClone);
    if (!clone)
        return nullptr;

    clone->wpn_flags = wpnmag->wpn_flags;
    clone->m_addon_flags = wpnmag->m_addon_flags;
    clone->m_fCondition = wpnmag->m_fCondition;
    clone->ammo_type = wpnmag->ammo_type;
    clone->m_upgrades = wpnmag->m_upgrades;
    clone->a_elapsed = wpnmag->a_elapsed;
    clone->a_current = wpnmag->a_current;
    clone->a_elapsed_grenades = wpnmag->a_elapsed_grenades;

    return bRegister ? reprocess_spawn(self, absClone) : absClone;
}
CSE_Abstract* try_to_clone_object(CALifeSimulator* self, CSE_Abstract* object, pcstr section, const Fvector& position,
    u32 level_vertex_id, GameGraph::_GRAPH_ID game_vertex_id, ALife::_OBJECT_ID id_parent)
{
    return try_to_clone_object(self, object, section, position, level_vertex_id, game_vertex_id, id_parent, true);
}

void set_objects_per_update(CALifeSimulator* self, u32 count)
{
    self->objects_per_update(count);
}

void set_process_time(CALifeSimulator* self, int micro)
{
    self->set_process_time(micro);
}

xr_vector<u16>& get_children(const CALifeSimulator* self, CSE_Abstract* object)
{
    VERIFY(self);
    return object->children;
}
//-Alundaio

// GW (plans/optimization_mt/32-frame-spikes.md, Q1): the direct children of a server object by its id, as plain
// numbers - no userdata per object, unlike get_children(se_obj) + alife():object(id).
//   alife():object_children(id[, ids[, sections]]) -> ids | nil
// nil when there is no object with this id. Otherwise `ids` (a new table when it is not a table) gets the ids of the
// registered objects in the children list of the object whose parent_id is this id, ascending, and its old tail
// past them is cleared, so #ids is their count and the same table can be passed again and again. `sections` (a
// table) gets the section of each child at the same index, cleared the same way.
// The children list is the inventory the ALife keeps and saves (CALifeObjectRegistry::save walks it), so it holds
// the same objects a scan of all ids for parent_id == id finds.
namespace
{
// one buffer for all the calls: Lua runs on the main thread only
xr_vector<std::pair<ALife::_OBJECT_ID, pcstr>> g_alife_object_children_buffer;

// Clears [from, ...) of the array at the absolute stack index `table_index` (up to its first nil).
void alife_object_children_clear_tail(lua_State* L, int table_index, int from)
{
    for (int i = from;; ++i)
    {
        lua_rawgeti(L, table_index, i);
        const bool empty = lua_isnil(L, -1);
        lua_pop(L, 1);
        if (empty)
            break;
        lua_pushnil(L);
        lua_rawseti(L, table_index, i);
    }
}

luabind::object alife_object_children_impl(const CALifeSimulator* self, lua_State* L, ALife::_OBJECT_ID id,
    const luabind::object* ids, const luabind::object* sections)
{
    const int top = lua_gettop(L);
    const CSE_ALifeDynamicObject* parent = id != ALife::_OBJECT_ID(-1) ? self->objects().object(id, true) : nullptr;
    if (!parent)
        lua_pushnil(L);
    else
    {
        auto& found = g_alife_object_children_buffer;
        found.clear();
        for (const ALife::_OBJECT_ID child_id : parent->children)
        {
            const CSE_ALifeDynamicObject* child = self->objects().object(child_id, true);
            if (child && child->ID_Parent == id)
                found.emplace_back(child_id, child->name());
        }
        std::sort(found.begin(), found.end(),
            [](const std::pair<ALife::_OBJECT_ID, pcstr>& a, const std::pair<ALife::_OBJECT_ID, pcstr>& b)
            { return a.first < b.first; });

        if (ids && luabind::type(*ids) == LUA_TTABLE)
            ids->push(L);
        else
            lua_createtable(L, static_cast<int>(found.size()), 0);
        const int ids_index = lua_gettop(L);

        int sections_index = 0;
        if (sections && luabind::type(*sections) == LUA_TTABLE)
        {
            sections->push(L);
            sections_index = lua_gettop(L);
        }

        const int count = static_cast<int>(found.size());
        for (int i = 0; i < count; ++i)
        {
            lua_pushinteger(L, found[i].first);
            lua_rawseti(L, ids_index, i + 1);
            if (sections_index)
            {
                lua_pushstring(L, found[i].second);
                lua_rawseti(L, sections_index, i + 1);
            }
        }
        alife_object_children_clear_tail(L, ids_index, count + 1);
        if (sections_index)
            alife_object_children_clear_tail(L, sections_index, count + 1);

        lua_settop(L, ids_index);
    }

    luabind::object result(luabind::from_stack(L, -1));
    lua_settop(L, top);
    return result;
}

luabind::object alife_object_children(const CALifeSimulator* self, lua_State* L, ALife::_OBJECT_ID id)
{
    return alife_object_children_impl(self, L, id, nullptr, nullptr);
}

luabind::object alife_object_children_to(
    const CALifeSimulator* self, lua_State* L, ALife::_OBJECT_ID id, const luabind::object& ids)
{
    return alife_object_children_impl(self, L, id, &ids, nullptr);
}

luabind::object alife_object_children_to2(const CALifeSimulator* self, lua_State* L, ALife::_OBJECT_ID id,
    const luabind::object& ids, const luabind::object& sections)
{
    return alife_object_children_impl(self, L, id, &ids, &sections);
}
} // namespace

void iterate_objects(const CALifeSimulator* self, luabind::functor<bool> functor)
{
    THROW(self);
    for (const auto& it : self->objects().objects())
    {
        CSE_ALifeDynamicObject* obj = it.second;
        if (functor(obj))
            return;
    }
}

void set_start_position_from_smart(pcstr smartName)
{
    string64 tmp;
    xr_sprintf(tmp, "%s", smartName);
    g_start_position_smart = tmp;
}
void set_start_position(Fvector& pos)
{
    g_start_position = pos;
}
void set_start_game_vertex_id(u16 id)
{
    g_start_game_vertex_id = id;
}
void set_start_game_level_id(u32 id)
{
    g_start_level_vertex_id = id;
}

// Private fast path for xr_combat_ignore. Read both squad sections and IDs from the
// live registry in one Lua call. Leave the ignore table and all enemy decisions in Lua.
static int enemy_squads(lua_State* L)
{
    const CALifeSimulator* sim = ai().get_alife();
    if (!sim)
        return 0;

    const CSE_ALifeDynamicObject* squads[2]{};
    for (int i = 0; i < 2; ++i)
    {
        const lua_Integer id = luaL_checkinteger(L, i + 1);
        if (!id) // actor
            continue;
        if (id < 0 || id >= ALife::_OBJECT_ID(-1))
            return 0;

        auto* object = alife_object(sim, static_cast<ALife::_OBJECT_ID>(id));
        if (!object)
            continue;
        const auto* monster = smart_cast<CSE_ALifeMonsterAbstract*>(object);
        if (!monster)
            return 0; // let Lua handle objects with custom fields
        if (monster->m_group_id != ALife::_OBJECT_ID(-1))
            squads[i] = alife_object(sim, monster->m_group_id);
    }

    lua_pushboolean(L, true);
    for (const auto* squad : squads)
    {
        if (squad)
        {
            lua_pushstring(L, squad->name());
            lua_pushinteger(L, squad->ID);
        }
        else
        {
            lua_pushnil(L);
            lua_pushnil(L);
        }
    }
    return 5;
}

void CALifeSimulator::script_register(lua_State* luaState)
{
    lua_getglobal(luaState, "_gw_internal");
    if (!lua_istable(luaState, -1))
    {
        lua_pop(luaState, 1);
        lua_newtable(luaState);
        lua_pushvalue(luaState, -1);
        lua_setglobal(luaState, "_gw_internal");
    }
#if defined(XR_ARCHITECTURE_X64)
    extern bool use_enemy_conditions();
    if (use_enemy_conditions())
    {
        extern int enemy_conditions(lua_State*);
        extern int enemy_conditions_check(lua_State*);
        lua_pushcfunction(luaState, enemy_conditions);
        lua_setfield(luaState, -2, "enemy_conditions");
        lua_pushcfunction(luaState, enemy_conditions_check);
        lua_setfield(luaState, -2, "enemy_conditions_check");
    }
#endif
    lua_pushcfunction(luaState, enemy_squads);
    lua_setfield(luaState, -2, "enemy_squads");
    lua_pop(luaState, 1);

    using namespace luabind;
    using namespace luabind::policy;

    module(luaState)
    [
        class_<CALifeSimulator>("alife_simulator")
            .def("valid_object_id", &valid_object_id)
            .def("level_id", &get_level_id)
            .def("level_name", &get_level_name)
            .def("object",
                (CSE_ALifeDynamicObject * (*)(const CALifeSimulator*, ALife::_OBJECT_ID))(alife_object))
            .def("object", (CSE_ALifeDynamicObject * (*)(const CALifeSimulator*, ALife::_OBJECT_ID, bool))(
                               alife_object))
            .def("object", (CSE_ALifeDynamicObject *(*) (const CALifeSimulator*, pcstr))(alife_object))
            .def("story_object", (CSE_ALifeDynamicObject * (*)(const CALifeSimulator*, ALife::_STORY_ID))(
                                     alife_story_object))
            .def("set_switch_online",
                (void (CALifeSimulator::*)(ALife::_OBJECT_ID, bool))(&CALifeSimulator::set_switch_online))
            .def("set_switch_offline",
                (void (CALifeSimulator::*)(ALife::_OBJECT_ID, bool))(&CALifeSimulator::set_switch_offline))
            .def("set_interactive",
                (void (CALifeSimulator::*)(ALife::_OBJECT_ID, bool))(&CALifeSimulator::set_interactive))
            .def("kill_entity", &CALifeSimulator::kill_entity)

            .def("kill_entity", &kill_entity0)
            .def("kill_entity", &kill_entity1)
            .def("add_in_restriction", &add_in_restriction)
            .def("add_out_restriction", &add_out_restriction)
            .def("remove_in_restriction", &remove_in_restriction)
            .def("remove_out_restriction", &remove_out_restriction)
            .def("remove_all_restrictions", &CALifeSimulator::remove_all_restrictions)
            .def("create_smart", &CALifeSimulator__create_smart)
            .def("create_reserved_smart_cover", &zone_tactics::create_reserved_smart_cover)
            .def("combat_cover_active", &zone_tactics::combat_cover_active)
            .def("enter_combat_cover", &zone_tactics::enter_combat_cover)
            .def("retire_combat_cover", &zone_tactics::retire_combat_cover)
            .def("create_temporary_smart_cover", &create_temporary_smart_cover)
            .def("create", &CALifeSimulator__create)
            .def("create", &CALifeSimulator__spawn_item2)
            .def("create", &CALifeSimulator__spawn_item)
            .def("get_available_count", +[](CALifeSimulator* self) -> u32
            {
                return self->server().GetAvailableCountId();
            })
            .def("has_enough_ids", +[](CALifeSimulator* self, u16 count) -> bool
            {
                return (bool)self->server().HasEnoughIDs(count);
            })
            .def("get_free_ids", +[](CALifeSimulator* self) -> u16
            {
                return self->server().GetFreeIDs();
            })
            .def("create", &CALifeSimulator__spawn_item3)
            .def("create_ammo", &CALifeSimulator__spawn_ammo)
            .def("release", &CALifeSimulator__release)
            .def("spawn_id", &CALifeSimulator__spawn_id)
            .def("actor", &get_actor)
            .def("has_info", &has_info)
            .def("dont_has_info", &dont_has_info)
            .def("switch_distance", (float (CALifeSimulator::*)())(&CALifeSimulator::switch_distance))
            .def("switch_distance", (void (CALifeSimulator::*)(float))
               (&CALifeSimulator::set_switch_distance))
            .def("set_switch_distance", (void (CALifeSimulator::*)(float))
               (&CALifeSimulator::set_switch_distance)) //Alundaio: renamed to set_switch_distance from switch_distance
            //Alundaio: extend alife simulator exports
            .def("teleport_object", &CALifeSimulator::teleport_object)
            .def("iterate_objects", &iterate_objects)
            .def("iterate_info", &IterateInfo)
            .def("clone_weapon", (CSE_Abstract* (*)(CALifeSimulator*, CSE_Abstract*, pcstr, const Fvector&, u32,
                GameGraph::_GRAPH_ID, ALife::_OBJECT_ID))&try_to_clone_object)
            .def("clone_weapon", (CSE_Abstract* (*)(CALifeSimulator*, CSE_Abstract*, pcstr, const Fvector&, u32,
                GameGraph::_GRAPH_ID, ALife::_OBJECT_ID, bool))&try_to_clone_object)
            .def("register", &reprocess_spawn)
            .def("set_objects_per_update", &set_objects_per_update)
            .def("set_process_time", &CALifeSimulator::set_process_time)
            .def("get_children", &get_children, return_stl_iterator())
            // GW (32-frame-spikes.md, Q1): the ids of the direct children without userdata, see object_children above
            .def("object_children", &alife_object_children)
            .def("object_children", &alife_object_children_to)
            .def("object_children", &alife_object_children_to2),
            //Alundaio: END

        def("alife", &alife),
        def("set_start_position_from_smart", &set_start_position_from_smart),
        def("set_start_position", &set_start_position),
        def("set_start_game_vertex_id", &set_start_game_vertex_id),
        def("set_start_game_level_id", &set_start_game_level_id)
    ];

    class CALifeSimulatorExporter1
    {
    };

    {
        if (story_ids.empty())
            generate_story_ids(story_ids, INVALID_STORY_ID, "story_ids", "INVALID_STORY_ID",
                "Invalid story id description (contains spaces)!", "INVALID_STORY_ID redifinition!",
                "Duplicated story id description!");

        luabind::class_<CALifeSimulatorExporter1> instance("story_ids");

        STORY_PAIRS::const_iterator I = story_ids.begin();
        STORY_PAIRS::const_iterator E = story_ids.end();
        for (; I != E; ++I)
            instance.enum_("_story_ids")[luabind::value((*I).first.c_str(), (*I).second)];

        luabind::module(luaState)[instance];
    }

    class CALifeSimulatorExporter2
    {
    };

    {
        if (spawn_story_ids.empty())
            generate_story_ids(spawn_story_ids, INVALID_SPAWN_STORY_ID, "spawn_story_ids", "INVALID_SPAWN_STORY_ID",
                "Invalid spawn story id description (contains spaces)!", "INVALID_SPAWN_STORY_ID redifinition!",
                "Duplicated spawn story id description!");

        luabind::class_<CALifeSimulatorExporter2> instance("spawn_story_ids");

        SPAWN_STORY_PAIRS::const_iterator I = spawn_story_ids.begin();
        SPAWN_STORY_PAIRS::const_iterator E = spawn_story_ids.end();
        for (; I != E; ++I)
            instance.enum_("_spawn_story_ids")[luabind::value((*I).first.c_str(), (*I).second)];

        luabind::module(luaState)[instance];
    }
}

#if 0 // def DEBUG
struct dummy {
    int count;
    lua_State* state;
    int ref;
};

void CALifeSimulator::validate			()
{
	typedef CALifeSpawnRegistry::SPAWN_GRAPH::const_vertex_iterator	const_vertex_iterator;
	const_vertex_iterator		I = spawns().spawns().vertices().begin();
	const_vertex_iterator		E = spawns().spawns().vertices().end();
	for ( ; I != E; ++I) {
		luabind::wrap_base		*base = smart_cast<luabind::wrap_base*>(&(*I).second->data()->object());
		if (!base)
			continue;

		if (!base->m_self.m_impl)
			continue;

		dummy					*_dummy = (dummy*)((void*)base->m_self.m_impl);
		lua_State				**_state = &_dummy->state;
		VERIFY2					(
			base->m_self.state(),
			make_string(
				"0x%08x name[%s] name_replace[%s]",
				*(int*)&_state,
				(*I).second->data()->object().name(),
				(*I).second->data()->object().name_replace()
			)
		);
	}
}
#endif // DEBUG
