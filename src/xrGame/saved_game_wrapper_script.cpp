////////////////////////////////////////////////////////////////////////////
//	Module 		: saved_game_wrapper_script.cpp
//	Created 	: 21.02.2006
//  Modified 	: 21.02.2006
//	Author		: Dmitriy Iassenev
//	Description : saved game wrapper class script export
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"

#include "saved_game_wrapper.h"
#include "ai_space.h"
#include "xr_time.h"
#include "addon_event_bus.h"
#include "level_pack.h"
#include "addon_slots.h"
#include "addon_content.h"
#include "addon_merge.h"
#include "addon_lua_entry.h"
#include "addon_host.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "xrCore/ContentPatches.h"
#include "xrCore/Compression/lzo_compressor.h"
#include "date_time.h"
#include "xrNetServer/NET_Messages.h"
#include "xrAICore/Navigation/game_graph.h"

namespace
{
// Metadata is read without creating server entities or invoking assert-based save deserializers.
struct DossierReader
{
    const u8* data{};
    size_t size{}, pos{};
    template <class T> bool read(T& out)
    {
        if (pos > size || sizeof(T) > size - pos) return false;
        memcpy(&out, data + pos, sizeof(T)); pos += sizeof(T); return true;
    }
    bool skip(size_t n) { if (pos > size || n > size - pos) return false; pos += n; return true; }
    bool string(xr_string& out, size_t limit)
    {
        if (pos > size) return false;
        const auto* end = static_cast<const u8*>(memchr(data + pos, 0, size - pos));
        if (!end || size_t(end - data - pos) > limit) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), size_t(end - data - pos));
        pos = size_t(end - data) + 1; return true;
    }
};

// Only bounded header/vertex reads are needed, even for an older save without the data bus.
xr_string dossier_graph_level(DossierReader graph, u16 graph_id)
{
    u8 version{}, level_count{}; u16 vertex_count{};
    if (!graph.read(version) || !graph.read(vertex_count) || graph_id >= vertex_count
        || !graph.skip(2 * sizeof(u32) + sizeof(xrGUID)) || !graph.read(level_count)) return {};
    xr_map<u8, xr_string> levels;
    for (u32 i = 0; i < level_count; ++i)
    {
        xr_string name, section; u8 id{};
        if (!graph.string(name, 255) || !graph.skip(sizeof(Fvector)) || !graph.read(id)
            || !graph.string(section, 255) || !graph.skip(sizeof(xrGUID))) return {};
        levels[id] = std::move(name);
    }
    if (size_t(vertex_count) > (graph.size - graph.pos) / sizeof(GameGraph::CGameVertex)) return {};
    // Serialized CGameVertex: two vectors followed by the packed level/node id.
    if (!graph.skip(size_t(graph_id) * sizeof(GameGraph::CGameVertex) + 2 * sizeof(Fvector))) return {};
    u8 id{};
    if (!graph.read(id)) return {};
    const auto found = levels.find(id);
    return found == levels.end() ? xr_string{} : found->second;
}

xr_string dossier_spawn_level(DossierReader spawn, u16 graph_id)
{
    xr_string spawn_name;
    while (spawn.pos < spawn.size)
    {
        u32 id{}, size{};
        if (!spawn.read(id) || !spawn.read(size) || size > spawn.size - spawn.pos || (id & 0x80000000u)) return {};
        DossierReader chunk{spawn.data + spawn.pos, size};
        if (id == 0 && (!chunk.string(spawn_name, 255) || !chunk.skip(sizeof(xrGUID)))) return {};
        spawn.pos += size;
    }
    if (spawn_name.empty() || strchr(spawn_name.c_str(), '/') || strchr(spawn_name.c_str(), '\\')
        || strchr(spawn_name.c_str(), ':') || spawn_name == "." || spawn_name == "..") return {};
    string_path filename;
    if (!FS.exist(filename, "$game_spawn$", spawn_name.c_str(), ".spawn")) return {};
    IReader* file = FS.r_open(filename);
    if (!file) return {};
    xr_string level;
    DossierReader chunks{static_cast<const u8*>(file->pointer()), size_t(file->length())};
    bool graph_found = false;
    while (chunks.pos < chunks.size)
    {
        u32 id{}, size{};
        if (!chunks.read(id) || !chunks.read(size) || size > chunks.size - chunks.pos || (id & 0x80000000u)) break;
        if (id == 4)
        {
            graph_found = true;
            level = dossier_graph_level({chunks.data + chunks.pos, size}, graph_id);
            break;
        }
        chunks.pos += size;
    }
    FS.r_close(file);
    if (!graph_found)
    {
        FS.update_path(filename, "$game_data$", GRAPH_NAME);
        if (IReader* graph = FS.r_open(filename))
        {
            level = dossier_graph_level({static_cast<const u8*>(graph->pointer()), size_t(graph->length())}, graph_id);
            FS.r_close(graph);
        }
    }
    return level;
}

luabind::object saved_game_dossier_info(lua_State* L, pcstr name)
{
    luabind::object result = luabind::newtable(L);
    result["valid"] = false;
    if (!name || !name[0] || xr_strlen(name) > 255 || strchr(name, '/') || strchr(name, '\\') || strchr(name, ':')) return result;
    string_path file;
    if (!FS.exist(CSavedGameWrapper::saved_game_full_name(name, file, SAVE_EXTENSION)))
        if (!FS.exist(CSavedGameWrapper::saved_game_full_name(name, file, SAVE_EXTENSION_LEGACY))) return result;
    IReader* stream = FS.r_open(file);
    if (!stream) return result;
    if (stream->length() < 12 || !CSavedGameWrapper::valid_saved_game(*stream)) { FS.r_close(stream); return result; }
    const u32 source_size = stream->r_u32();
    constexpr u32 max_metadata_stream = 256u * 1024u * 1024u;
    if (!source_size || source_size > max_metadata_stream || stream->elapsed() <= 0) { FS.r_close(stream); return result; }
    xr_vector<u8> bytes(source_size);
    u32 decoded_size = source_size;
    const int decoded = lzo_decompress_dict(stream->pointer(), u32(stream->elapsed()), bytes.data(), decoded_size, nullptr, nullptr, 0);
    FS.r_close(stream);
    if (decoded != 0 || decoded_size != source_size) return result;
    // Validate every top-level boundary before the engine's checked data-bus reader sees it.
    DossierReader chunks{bytes.data(), bytes.size()};
    DossierReader objects{}, time{}, spawn{};
    while (chunks.pos < chunks.size)
    {
        u32 id{}, size{};
        if (!chunks.read(id) || !chunks.read(size) || size > chunks.size - chunks.pos || (id & 0x80000000u)) return result;
        DossierReader part{chunks.data + chunks.pos, size};
        if (id == OBJECT_CHUNK_DATA) { if (objects.data) return result; objects = part; }
        if (id == GAME_TIME_CHUNK_DATA) { if (time.data) return result; time = part; }
        if (id == SPAWN_CHUNK_DATA) { if (spawn.data) return result; spawn = part; }
        chunks.pos += size;
    }
    u64 game_time{};
    u32 count{};
    u16 spawn_size{}, update_size{}, message{};
    if (!objects.data || !time.read(game_time) || !time.skip(2 * sizeof(float)) || !objects.read(count) || !count
        || !objects.read(spawn_size) || spawn_size > objects.size - objects.pos) return result;
    DossierReader actor_spawn{objects.data + objects.pos, spawn_size};
    objects.pos += spawn_size;
    if (!objects.read(update_size) || update_size > objects.size - objects.pos) return result;
    DossierReader actor_update{objects.data + objects.pos, update_size};
    objects.pos += update_size;
    // A truncated later object must disable loading too, not only a corrupt actor packet.
    if (count > objects.size / (2 * sizeof(u16))) return result;
    for (u32 i = 1; i < count; ++i)
    {
        for (u32 packet = 0; packet < 2; ++packet)
        {
            u16 size{}, type{};
            if (!objects.read(size) || size < sizeof(u16) || size > objects.size - objects.pos) return result;
            DossierReader header{objects.data + objects.pos, size};
            if (!header.read(type) || type != (packet ? M_UPDATE : M_SPAWN)) return result;
            objects.pos += size;
        }
    }
    xr_string section, actor_name;
    u16 actor_id{}, parent_id{}, phantom{}, flags{}, version{}, state_size{};
    if (!actor_spawn.read(message) || message != M_SPAWN || !actor_spawn.string(section, 255)
        || !actor_spawn.string(actor_name, 255) || !actor_spawn.skip(2 + 2 * sizeof(Fvector) + sizeof(u16))
        || !actor_spawn.read(actor_id) || actor_id != 0 || !actor_spawn.read(parent_id) || parent_id != u16(-1)
        || !actor_spawn.read(phantom) || !actor_spawn.read(flags) || !(flags & M_SPAWN_VERSION)
        || !actor_spawn.read(version) || version < 83) return result;
    if (!pSettings->section_exist(section.c_str()) || !pSettings->line_exist(section.c_str(), "class")) return result;
    const pcstr cls = pSettings->r_string(section.c_str(), "class");
    if (xr_strcmp(cls, "S_ACTOR") && xr_strcmp(cls, "O_ACTOR")) return result;
    if (version > 120 && !actor_spawn.skip(sizeof(u16))) return result;
    if (!actor_spawn.skip(sizeof(u16))) return result; // script version (>69)
    u16 client_size{};
    if (version > 93) { if (!actor_spawn.read(client_size)) return result; }
    else { u8 client_byte_count{}; if (!actor_spawn.read(client_byte_count)) return result; client_size = client_byte_count; }
    if (!actor_spawn.skip(client_size) || !actor_spawn.skip(sizeof(u16))) return result;
    if (version < 112)
    {
        if (version > 82 && !actor_spawn.skip(sizeof(float))) return result;
        if (version > 83)
        {
            xr_string unused;
            if (!actor_spawn.skip(sizeof(u32)) || !actor_spawn.string(unused, spawn_size)
                || !actor_spawn.skip(2 * sizeof(u32) + sizeof(u64))) return result;
        }
        if (version > 84 && !actor_spawn.skip(2 * sizeof(u64))) return result;
    }
    u16 graph_id{};
    if (!actor_spawn.read(state_size) || state_size <= sizeof(u16) || state_size - sizeof(u16) > actor_spawn.size - actor_spawn.pos
        || !actor_spawn.read(graph_id)) return result;
    // CSE_ALifeCreatureAbstract::UPDATE_Write starts with health; inherited UPDATE_Write adds no bytes.
    float health{};
    if (!actor_update.read(message) || message != M_UPDATE || !actor_update.read(health) || !_valid(health)) return result;
    gw::addons::data::SaveValues data;
    IReader reader(bytes.data(), bytes.size());
    gw::addons::data::ReadSaveValues(reader, data);
    xr_string level, pack;
    auto string_value = [&](pcstr key, xr_string& out)
    {
        auto it = data.find(key);
        return it != data.end() && gw::SaveValueString(&it->second.view(), out);
    };
    string_value(gw::kSaveLevelNameKey, level);
    string_value(gw::kSaveLevelPackKey, pack);
    if (level.empty() && ai().get_alife() && (pack.empty() || pack == gw::ActiveLevelPack().id))
    {
        const CGameGraph& graph = ai().game_graph();
        if (graph_id < graph.header().vertex_count())
        {
            const auto level_id = graph.vertex(graph_id)->level_id();
            if (graph.header().level_exist(level_id)) level = graph.header().level(level_id).name().c_str();
        }
    }
    if (level.empty() && (pack.empty() || pack == gw::ActiveLevelPack().id))
        level = dossier_spawn_level(spawn, graph_id);
    u32 year{}, month{}, day{}, hour{}, minute{}, second{}, ms{};
    split_time(game_time, year, month, day, hour, minute, second, ms);
    if (!year || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59) return result;
    result["valid"] = true;
    result["level"] = level.c_str();
    // Expose the pack and faction metadata without instantiating saved server entities.
    if (!pack.empty())
        result["level_pack"] = pack.c_str();
    for (pcstr field : {"actor_faction", "actor_faction_name", "sector", "enemy_faction_name"})
    {
        xr_string value;
        if (string_value((xr_string("gw/game/") + field).c_str(), value))
            result[field] = value.c_str();
    }
    result["health"] = clampr(health, 0.f, 1.f);
    result["year"] = year; result["month"] = month; result["day"] = day;
    result["hour"] = hour; result["minute"] = minute;
    return result;
}
} // namespace

namespace gw_save
{
void recover_all();
bool commit_sidecar(pcstr stem);
}

void CSavedGameWrapper::script_register(lua_State* luaState)
{
    gw_save::recover_all();
    using namespace luabind;

    module(luaState)
    [
        def("saved_game_dossier_info", &saved_game_dossier_info),
        class_<CSavedGameWrapper>("CSavedGameWrapper")
            .def(constructor<pcstr>())
            .def("game_time", +[](const CSavedGameWrapper* self)
            {
                return (xrTime(self->game_time()));
            })
            .def("level_id", &CSavedGameWrapper::level_id)
            .def("level_name", &CSavedGameWrapper::level_name)
            .def("actor_health", &CSavedGameWrapper::actor_health)
            // data(key): a persistent value of the data bus in the save (gw_game_state: "gw/game/<name>") -
            // string, number or boolean; nil when the save has no such key (or no data at all, or it is invalid)
            .def("data", +[](const CSavedGameWrapper* self, lua_State* L, pcstr key) -> luabind::object
            {
                // a valid object for nil too: luabind::object() (no state) cannot be pushed back to Lua
                if (const GwpValue* value = self->data(key))
                    gw::addons::events::PushLuaValue(L, *value);
                else
                    lua_pushnil(L);
                luabind::object result(luabind::from_stack(L, -1));
                lua_pop(L, 1);
                return result;
            }),

        // is_level_pack_installed(id): the load dialog marks and refuses saves of a pack that is not installed
        def("is_level_pack_installed", &gw::IsLevelPackInstalled),

        def("valid_saved_game", (bool (*)(pcstr))(&CSavedGameWrapper::valid_saved_game))
    ];

    // Location packs (plans/addons_api_support/10-location-packs.md)
    module(luaState, "level_pack")
    [
        // list(): { {id, version, save_compat, name, description, preview, icon, builtin, active, gamedata}, ... } -
        // the built-in pack first; name / description are string table ids; icon - the texture of the baked
        // catalog\icon.webp of the pack (addon_icons\<id>, InitTexture takes it whatever pack is active); gamedata -
        // the physical folder of the pack (UTF-8, the trailing delimiter): the faction editor reads and writes the
        // files of a pack by it (10-location-packs.md, P6 - the population of a location pack)
        def("list", +[](lua_State* L) -> luabind::object
        {
            luabind::object result = luabind::newtable(L);
            const gw::LevelPackInfo& active = gw::ActiveLevelPack();
            string_path base_gamedata;
            FS.update_path(base_gamedata, "$game_data$", ""); // the gamedata of the built-in pack
            int index = 0;
            for (const gw::LevelPackInfo& pack : gw::LevelPacks())
            {
                luabind::object item = luabind::newtable(L);
                item["id"] = pack.id.c_str();
                item["version"] = pack.version.c_str();
                item["save_compat"] = pack.save_compat;
                item["name"] = pack.name.c_str();
                item["description"] = pack.description.c_str();
                item["preview"] = pack.preview.c_str();
                item["icon"] = pack.icon.c_str(); // the baked catalog\icon.webp, "" - no icon
                item["builtin"] = pack.builtin();
                item["active"] = &pack == &active;
                const xr_string gamedata =
                    pack.builtin() ? xr_string(base_gamedata) : xr_string(pack.dir) + "gamedata" + DELIMITER;
                item["gamedata"] = gamedata.c_str();
                result[++index] = item;
            }
            return result;
        }),
        def("active", +[]() -> pcstr { return gw::ActiveLevelPack().id.c_str(); }),
        // switch(id, action): at the next frame of the main menu; then ui_main_menu.on_level_pack_applied(id, action,
        // ok) in the new Lua state. false - an unknown pack or a game is on
        def("switch", &gw::RequestLevelPackSwitch),
        def("switch_pending", &gw::LevelPackSwitchPending),
        // check_save(save): true - load it now; false - not now (another pack: the switch and the load follow; a pack
        // not installed or incompatible: ui_load_dialog.on_level_pack_missing / on_level_pack_incompatible)
        def("check_save", &gw::CanLoadSaveLevelPack)
    ];

    // The objects of the save the engine skipped at its load (09-content-addons-vfs.md section 8, C8: the section of a
    // switched off addon, and the objects inside them). The Lua side: alife_storage_manager.script, the event
    // on_save_objects_skipped
    module(luaState, "alife_save")
    [
        def("commit_sidecar", &gw_save::commit_sidecar),
        // skipped_objects(): { [id] = section } of the last loaded save; {} when nothing was skipped or there is no
        // ALife. Means something only during that load: after it the ids are free for new objects
        def("skipped_objects", +[](lua_State* L) -> luabind::object
        {
            luabind::object result = luabind::newtable(L);
            const CALifeSimulator* alife = ai().get_alife();
            if (!alife)
                return result;
            const xr_vector<ALife::_OBJECT_ID>& ids = alife->objects().skipped_on_load();
            const xr_vector<shared_str>& sections = alife->objects().skipped_sections_on_load();
            for (size_t i = 0; i < ids.size(); ++i)
            {
                const pcstr section = i < sections.size() ? sections[i].c_str() : nullptr;
                result[u32(ids[i])] = section ? section : "";
            }
            return result;
        })
    ];

    // Slots (plans/addons_api_support/13-extension-model.md, section 4). The Lua facade is gw_slots.script.
    module(luaState, "addon_slots")
    [
        // list(): { [slot] = {id, name, owner, save_bound, restart, live, active, chosen, deferred, providers = { {id,
        // name, description, preview, entry, panel, version, builtin, active, live_ok}, ... }}, ... } - name /
        // description are string table ids; chosen - the provider of the next start (it differs from active for a slot
        // taking effect after a restart); live - the slot switches during a game too (apply = live), live_ok - the
        // provider takes part in it (its set is UI only); deferred - the provider chosen during a game that waits for
        // the main menu, "" - none (plans/ui_appearance_options/plan.md); preview of core - the key preview of slots.ltx
        def("list", +[](lua_State* L) -> luabind::object
        {
            luabind::object result = luabind::newtable(L);
            for (const gw::slots::SlotInfo& slot : gw::slots::Slots())
            {
                luabind::object item = luabind::newtable(L);
                item["id"] = slot.id.c_str();
                item["name"] = slot.name.c_str();
                item["owner"] = slot.owner.c_str();
                item["save_bound"] = slot.save_bound;
                item["restart"] = slot.restart;
                item["live"] = slot.live;
                item["active"] = slot.active_provider().id.c_str();
                item["chosen"] = gw::slots::NextStartProvider(slot).c_str();
                item["deferred"] = gw::slots::Deferred(slot.id.c_str());
                luabind::object providers = luabind::newtable(L);
                int index = 0;
                for (const gw::slots::ProviderInfo& provider : slot.providers)
                {
                    luabind::object entry = luabind::newtable(L);
                    entry["id"] = provider.id.c_str();
                    entry["owner"] = provider.builtin ? gw::slots::kCoreProvider : provider.owner().c_str();
                    entry["name"] = provider.name.c_str();
                    entry["description"] = provider.description.c_str();
                    entry["preview"] = provider.preview.c_str();
                    entry["entry"] = provider.entry.c_str();
                    entry["panel"] = provider.panel.c_str();
                    entry["version"] = provider.version.c_str();
                    entry["builtin"] = provider.builtin;
                    entry["active"] = &provider == &slot.active_provider();
                    entry["live_ok"] = provider.live_ok;
                    providers[++index] = entry;
                }
                item["providers"] = providers;
                result[slot.id.c_str()] = item;
            }
            return result;
        }),
        // active(slot): the id of its active provider; "" for an unknown slot
        def("active", +[](pcstr slot) -> pcstr
        {
            const gw::slots::SlotInfo* info = gw::slots::FindSlot(slot);
            return info ? info->active_provider().id.c_str() : "";
        }),
        // select(slot, provider, action): in the main menu - at its next frame (a slot taking effect after a restart:
        // only the choice), then gw_slots.on_slots_applied(action, ok) in the new Lua state; during a game - a live
        // slot at the next frame (gw_slots.on_slots_live_applied(slot, provider, action, ok), the same Lua state), any
        // other one when the game is left for the main menu (deferred). false - an unknown slot or provider, a provider
        // that cannot work, a slot bound to the save during a game
        def("select", &gw::slots::RequestSelect),
        def("pending", &gw::slots::ApplyPending),
        // deferred(slot): the provider chosen during a game that waits for the main menu, "" - none
        def("deferred", &gw::slots::Deferred),
        // conflicts(): { {file, winner, winner_layer, winner_addon, resolved_by, note, addons = {...}, layers = {...}},
        // ... } - the files several addons give (console addon_conflicts, file_conflicts of addons_report.json):
        //  - winner, winner_layer - the layer that serves the file ("base" - none of them; "none" - no file now);
        //  - winner_addon - the addon of that layer ("base", "none" as they are; "merged" - the layer addons_merged of
        //    the merged files; "" - another layer of no addon);
        //  - resolved_by - what decided it: "order", "load_after", "pair", "player", "slot", "pack", "merge" (the
        //    merged file of the addons serves it, addon_merge.h) (ContentConflict);
        //  - note - a rule about the file that does not hold, and why; "" - none;
        //  - addons, layers - bottom up, in parallel: addons[i] gives the layer layers[i]
        def("conflicts", +[](lua_State* L) -> luabind::object
        {
            luabind::object result = luabind::newtable(L);
            int index = 0;
            for (const gw::addons::ContentConflict& conflict : gw::addons::ContentConflicts())
            {
                luabind::object item = luabind::newtable(L);
                item["file"] = conflict.name.c_str();
                item["winner"] = conflict.winner.c_str();
                item["winner_layer"] = conflict.winner.c_str();
                // The addon of the winner layer, as addons_report.json gives it
                const size_t at = size_t(std::find(conflict.layers.begin(), conflict.layers.end(), conflict.winner) -
                    conflict.layers.begin());
                pcstr winner_addon = "";
                if (at < conflict.layers.size() && at < conflict.owners.size())
                    winner_addon = conflict.owners[at].c_str();
                else if (conflict.winner == "base" || conflict.winner == "none")
                    winner_addon = conflict.winner.c_str();
                else if (conflict.winner == gw::addons::kMergedLayerId)
                    winner_addon = "merged";
                item["winner_addon"] = winner_addon;
                item["resolved_by"] = conflict.resolved_by.c_str();
                item["note"] = conflict.note.c_str();
                luabind::object owners = luabind::newtable(L);
                luabind::object layers = luabind::newtable(L);
                for (size_t i = 0; i < conflict.owners.size() && i < conflict.layers.size(); ++i)
                {
                    owners[int(i + 1)] = conflict.owners[i].c_str();
                    layers[int(i + 1)] = conflict.layers[i].c_str();
                }
                item["addons"] = owners;
                item["layers"] = layers;
                result[++index] = item;
            }
            return result;
        }),
        // merges(): { {file, kind, status, note, cached, served, atoms_merged, adjacent, unresolved, error, addons =
        // {...}, changed = {...}, rules_applied = {...}, conflicts = { {atom, winner, resolved_by, base_line, stale,
        // addons = {...}, lost = {...}}, ...}, patches = { {id, status, note, resolved, targets = {...},
        // stale_targets = {...}}, ...}}, ...} - the files several addons replace, merged at the last build of the
        // content (addon_merge.h, console addon_merges, merges of addons_report.json):
        //  - status: "merged", "merged_lines", "single", "unchanged", "fallback", "skipped" (note says why);
        //  - served: the merged file serves the name now (the layer addons_merged);
        //  - addons: the sides bottom up, changed: those that changed the base;
        //  - conflicts: one atom two addons changed differently - the winner's atom is taken as a whole; resolved_by
        //    "player" (atom: rule), "patch" (a compatibility patch; stale - a stale one), else the order of the stack;
        //  - patches: the compatibility patches of these addons: "applied", "stale" (patch_stale), "skipped";
        //  - rules_applied: the atoms the atom: rules of the player decided;
        //  - ancestors = {[id] = "base" | "delta:<tag>" | "current_base_guessed" | "stale_delta"} - the ancestor of each
        //    side (S9), rebase_conflicts = { {atom, addon, reason, note, winner, resolved_by}, ...} - the atoms of a
        //    delta the base changed too; resolved_by "rebase" (unresolved, the addon wins) | "player" (an atom: rule
        //    decided it)
        def("merges", +[](lua_State* L) -> luabind::object
        {
            const auto list = [L](const xr_vector<xr_string>& values) {
                luabind::object table = luabind::newtable(L);
                for (size_t i = 0; i < values.size(); ++i)
                    table[int(i + 1)] = values[i].c_str();
                return table;
            };
            luabind::object result = luabind::newtable(L);
            int index = 0;
            for (const gw::addons::ContentMergeFile& merge : gw::addons::ContentMerges())
            {
                luabind::object item = luabind::newtable(L);
                item["file"] = merge.file.c_str();
                item["kind"] = merge.kind.c_str();
                item["status"] = merge.status.c_str();
                item["note"] = merge.note.c_str();
                item["cached"] = merge.cached;
                item["served"] = merge.served;
                item["atoms_merged"] = merge.atoms_merged;
                item["adjacent"] = merge.adjacent;
                item["unresolved"] = merge.unresolved;
                item["error"] = merge.error.c_str();
                item["addons"] = list(merge.addons);
                item["changed"] = list(merge.changed);
                luabind::object conflicts = luabind::newtable(L);
                int conflict_index = 0;
                for (const gw::addons::ContentMergeFile::Conflict& c : merge.conflicts)
                {
                    luabind::object entry = luabind::newtable(L);
                    entry["atom"] = c.atom.c_str();
                    entry["winner"] = c.winner.c_str();
                    entry["resolved_by"] = c.resolved_by.c_str();
                    entry["base_line"] = c.base_line;
                    entry["stale"] = c.stale;
                    entry["addons"] = list(c.addons);
                    entry["lost"] = list(c.lost);
                    conflicts[++conflict_index] = entry;
                }
                item["conflicts"] = conflicts;
                luabind::object patches = luabind::newtable(L);
                int patch_index = 0;
                for (const gw::addons::ContentMergeFile::Patch& patch : merge.patches)
                {
                    luabind::object entry = luabind::newtable(L);
                    entry["id"] = patch.id.c_str();
                    entry["status"] = patch.status.c_str();
                    entry["note"] = patch.note.c_str();
                    entry["resolved"] = patch.resolved;
                    entry["targets"] = list(patch.targets);
                    entry["stale_targets"] = list(patch.stale_targets);
                    patches[++patch_index] = entry;
                }
                item["patches"] = patches;
                item["rules_applied"] = list(merge.rules_applied);
                luabind::object ancestors = luabind::newtable(L);
                for (size_t i = 0; i < merge.addons.size() && i < merge.ancestors.size(); ++i)
                    ancestors[merge.addons[i].c_str()] = merge.ancestors[i].c_str();
                item["ancestors"] = ancestors;
                luabind::object rebase = luabind::newtable(L);
                int rebase_index = 0;
                for (const gw::addons::ContentMergeFile::RebaseConflict& c : merge.rebase_conflicts)
                {
                    luabind::object entry = luabind::newtable(L);
                    entry["atom"] = c.atom.c_str();
                    entry["addon"] = c.addon.c_str();
                    entry["reason"] = c.reason.c_str();
                    entry["note"] = c.note.c_str();
                    entry["winner"] = c.winner.c_str();
                    entry["resolved_by"] = c.resolved_by.c_str();
                    rebase[++rebase_index] = entry;
                }
                item["rebase_conflicts"] = rebase;
                result[++index] = item;
            }
            return result;
        }),
        // merge_summary(): {files, merged, fallback, unresolved, patch_stale, rebased, stale_delta, guessed,
        // guessed_addons, algo, game, strict, blocked} - the summary of
        // merges() (merge_summary of addons_report.json): unresolved - the conflicts of atoms the order of the stack or
        // a stale compatibility patch decided and the fallbacks; strict - -addon_strict; blocked - strict and
        // unresolved: no level starts (gw::CanStartLevel)
        def("merge_summary", +[](lua_State* L) -> luabind::object
        {
            gw::addons::PushContentMergeSummary(L);
            luabind::object summary(luabind::from_stack(L, -1));
            lua_pop(L, 1);
            return summary;
        })
    ];

    // The Lua parts of the addons, [lua] entry (addon_lua_entry.h). The Lua facade is gw_addons_entry.script.
    module(luaState, "addon_lua")
    [
        // list(): { {id, version, type, path, entry}, ... } - the addons whose Lua part is active now, in the order
        // of the addons (the engine calls their on_load in this order at the start of each Lua state); path - the
        // addon folder (UTF-8, the trailing separator)
        def("list", +[](lua_State* L) -> luabind::object
        {
            luabind::object result = luabind::newtable(L);
            int index = 0;
            for (const gw::addons::LuaEntryInfo& info : gw::addons::ActiveLuaEntries())
            {
                luabind::object item = luabind::newtable(L);
                item["id"] = info.id.c_str();
                item["version"] = info.version.c_str();
                item["type"] = info.type.c_str();
                item["path"] = info.path.c_str();
                item["entry"] = info.entry.c_str();
                result[++index] = item;
            }
            return result;
        }),
        // entries(): { [<module, low case>] = <addon id> } - the [lua] entry of every addon that has one, active or
        // not (failed, a provider not chosen, no content). axr_main.on_game_start skips the module of an addon whose
        // Lua part did not load in this state: the file may lie in the common content of the addon all the same
        def("entries", +[](lua_State* L) -> luabind::object
        {
            luabind::object result = luabind::newtable(L);
            for (const gw::addons::AddonInfo& addon : gw::addons::ListAddons())
            {
                if (addon.lua_entry.empty())
                    continue;
                string256 module;
                xr_strcpy(module, addon.lua_entry.c_str());
                xr_strlwr(module);
                result[module] = addon.id.c_str();
            }
            return result;
        }),
        // module_owner(module): the addon whose module scripts\<module>.script is - its layer serves the file and the
        // file replaces no script of the base or of a lower addon (gw::addons::AddonScriptModuleOwner); "" - none.
        // ui_mm_appearance / gw_slots check [slot.<slot>] panel / entry with it
        def("module_owner", +[](pcstr module) -> pcstr
        {
            // luabind copies the string into Lua on return; the main thread only
            static xr_string owner;
            owner = gw::addons::AddonScriptModuleOwner(module);
            return owner.c_str();
        }),
        // file_owner(alias, name): the addon whose layer serves the file <alias>\<name> of the index
        // ("$game_meshes$", "dynamics\box\box_wood_01.ogf") - content_patches::FileOwner: the id of the addon, the
        // layer id for a layer without an addon, "base" for the base; "" - no such file. The level layout editor
        // (gwd_level_editor) finds the addons of the decor models with it
        def("file_owner", +[](pcstr alias, pcstr name) -> pcstr
        {
            // luabind copies the string into Lua on return; the main thread only
            static xr_string owner;
            owner.clear();
            string_path full;
            // path_exist first: exist() with an unknown alias asserts (update_path crashes on a missing alias)
            if (alias && name && name[0] && FS.path_exist(alias) && FS.exist(full, alias, name))
                xray::content_patches::FileOwner(full, owner);
            return owner.c_str();
        }),
        // section_owner(section): the addon whose DLTX patch of system.ltx declared [section] (the last one of the
        // patches that declared or deleted it: content_patches::AtomOwners); "base" - the tree of system.ltx has it
        // (no patch declared it); "" - no such section in system_ini(), or the owners are not known (the cache of the patches
        // was dropped by a mount of a layer). The level layout editor finds the addons of
        // the decor sections with it
        def("section_owner", +[](pcstr section) -> pcstr
        {
            static xr_string owner;
            owner.clear();
            if (!section || !section[0] || !pSettings->section_exist(section))
                return owner.c_str();
            string256 lower;
            xr_strcpy(lower, section);
            xr_strlwr(lower);
            xr_vector<xr_string> owners;
            const xr_string atom = xr_string("[") + lower + "]";
            xray::content_patches::AtomOwners(xray::content_patches::AtomKind::Ltx, "system.ltx", atom.c_str(), owners);
            if (owners.empty())
            {
                // no atom of system.ltx at all while patches lie there: the cache was dropped (a layer mounted after
                // system.ltx was read) - the owner is unknown, not the base
                if (!xray::content_patches::AnyAtoms(xray::content_patches::AtomKind::Ltx, "system.ltx") &&
                    xray::content_patches::AnyModFiles("ltx"))
                    return owner.c_str();
                owner = xray::content_patches::kBaseOwner;
            }
            else
                owner = owners.back();
            return owner.c_str();
        }),
        // plans/addon_api_ideas/spec.md P06 (Lua addons.list / addons.api_version, gw_addon_info.script):
        // addons(): { {id, version, type, state, reason, dir, lua_entry, plugin, plugin_state, depends, load_after,
        // game_version}, ... } - every discovered addon (content, Lua, plugin; working or not) in the order of the
        // addons, as addon_list and addons_report.json show it; state: discovered, active, failed, skipped, disabled;
        // depends / load_after - arrays of ids
        def("addons", +[](lua_State* L) -> luabind::object
        {
            const auto to_array = [L](const xr_vector<xr_string>& ids)
            {
                luabind::object array = luabind::newtable(L);
                int i = 0;
                for (const xr_string& id : ids)
                    array[++i] = id.c_str();
                return array;
            };
            luabind::object result = luabind::newtable(L);
            int index = 0;
            for (const gw::addons::AddonInfo& addon : gw::addons::ListAddons())
            {
                luabind::object item = luabind::newtable(L);
                item["id"] = addon.id.c_str();
                item["version"] = addon.version.c_str();
                item["type"] = addon.type.c_str();
                item["state"] = addon.state.c_str();
                item["reason"] = addon.reason.c_str();
                item["dir"] = addon.dir.c_str();
                item["lua_entry"] = addon.lua_entry.c_str();
                item["plugin"] = addon.plugin.c_str();
                item["plugin_state"] = addon.plugin_state.c_str();
                item["game_version"] = addon.game_version.c_str();
                item["depends"] = to_array(addon.depends);
                item["load_after"] = to_array(addon.load_after);
                result[++index] = item;
            }
            return result;
        }),
        // api_version(): the version of the Addons API (= Plugin API) of the engine, "MAJOR.MINOR.PATCH"
        def("api_version", +[]() -> pcstr
        {
            static string32 version;
            xr_sprintf(version, "%u.%u.%u", GWP_API_VERSION_MAJOR, GWP_API_VERSION_MINOR, GWP_API_VERSION_PATCH);
            return version;
        })
    ];
}
