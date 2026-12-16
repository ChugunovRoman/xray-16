#include "StdAfx.h"

#include "spawn_smart_terrain_map_data_source.h"

#include <atomic>
#include <memory>
#include <thread>

#include "Common/object_loader.h"
#include "xrAICore/Navigation/game_graph.h"
#include "xrCore/BackgroundIo.h"
#include "xrCore/xr_ini.h" // pSettingsFE - the icon of a faction
#include "xrCore/Threading/ThreadUtil.h"
#include "xrEngine/Engine.h"
#include "xrServerEntities/xrMessages.h"

namespace
{
template <typename T>
struct XrDelete
{
    void operator()(T* value) const { xr_delete(value); }
};

constexpr pcstr SMART_TERRAIN_MAP_READY_EVENT = "SMART_TERRAIN_MAP:ready";
constexpr pcstr SMART_PROPS_FILE = "misc\\simulation_objects_props.ltx";
constexpr pcstr SMART_PROPS_CUSTOM_FILE = "misc\\simulation_objects_props_custom.ltx";
constexpr pcstr SMART_DEFAULT_SPAWN_FILE = "misc\\simulations\\default.ltx";
constexpr pcstr SMART_DEFAULT_CUSTOM_SPAWN_FILE = "misc\\simulations\\default_custom.ltx";
constexpr pcstr SMART_OPTIONS_FILE = "axr_options.ltx"; // the options are global - never of a pack

// plans/addons_api_support/10-location-packs.md, P6: the files of the location pack the faction editor works on lie in
// the gamedata of that pack (it is not the active one - its layers are not mounted). Without a root - the game data of
// the run, as everything else reads it. pack_only - the custom file of the pack (the editor reads and writes it inside
// the pack, as the base pack keeps its own); false - the file of the pack, and the base one when the pack ships none
void resolve_config_path(string_path& out, pcstr gamedata_root, pcstr rel, bool pack_only)
{
    if (gamedata_root && gamedata_root[0])
    {
        strconcat(sizeof out, out, gamedata_root, "configs", DELIMITER, rel);
        // FSType::Any - the files of a pack are not in the FS index (the pack is not mounted): the check goes to the disk
        if (pack_only || FS.exist(out, FSType::Any))
            return;
    }
    FS.update_path(out, "$game_config$", rel);
}

bool resolve_spawn_path(string_path& out, pcstr gamedata_root, pcstr spawn_name)
{
    if (gamedata_root && gamedata_root[0])
    {
        strconcat(sizeof out, out, gamedata_root, "spawns", DELIMITER, spawn_name, ".spawn");
        // FSType::Any - the files of a pack are not in the FS index (the pack is not mounted): the check goes to the disk
        return FS.exist(out, FSType::Any);
    }
    return FS.exist(out, "$game_spawn$", spawn_name, ".spawn");
}

void resolve_graph_path(string_path& out, pcstr gamedata_root)
{
    if (gamedata_root && gamedata_root[0])
        strconcat(sizeof out, out, gamedata_root, GRAPH_NAME);
    else
        FS.update_path(out, "$game_data$", GRAPH_NAME);
}

class CScopedGameGraph final
{
public:
    ~CScopedGameGraph()
    {
        xr_delete(m_graph);

        if (!m_reader)
            return;

        if (m_reader_from_spawn)
            m_reader->close();
        else
            FS.r_close(m_reader);
    }

    const CGameGraph* Load(IReader& spawn_file, pcstr gamedata_root = nullptr)
    {
        IReader* embedded_chunk = spawn_file.open_chunk(4);
        if (embedded_chunk)
        {
            m_reader = embedded_chunk;
            m_reader_from_spawn = true;
            m_graph = xr_new<CGameGraph>(*embedded_chunk);
            return m_graph;
        }

        string_path graph_file_name;
        resolve_graph_path(graph_file_name, gamedata_root);
        // FSType::Any - the files of a pack are not in the FS index (the pack is not mounted): the check goes to the disk
        if (!FS.exist(graph_file_name, FSType::Any))
            return nullptr;

        m_reader = FS.r_open(graph_file_name);
        if (!m_reader)
            return nullptr;

        m_reader_from_spawn = false;
        m_graph = xr_new<CGameGraph>(*m_reader);
        return m_graph;
    }

private:
    CGameGraph* m_graph{};
    IReader* m_reader{};
    bool m_reader_from_spawn = false;
};

bool resolve_level_name(GameGraph::_GRAPH_ID graph_id, shared_str& out_level_name, const CGameGraph* graph)
{
    if (!graph)
        return false;

    if (graph_id == GameGraph::_GRAPH_ID(-1))
        return false;

    if (!graph->valid_vertex_id(graph_id))
        return false;

    const CGameGraph::CGameVertex* game_vertex = graph->vertex(graph_id);
    if (!game_vertex)
        return false;

    const GameGraph::_LEVEL_ID level_id = game_vertex->level_id();
    if (!graph->header().level_exist(level_id))
        return false;

    out_level_name = graph->header().level(level_id).name().c_str();
    return true;
}

bool is_smart_terrain_section(pcstr section_name)
{
    if (!section_name || !section_name[0] || !pSettings->section_exist(section_name))
        return false;

    if (!pSettings->line_exist(section_name, "class"))
        return false;

    return xr_stricmp(pSettings->r_string(section_name, "class"), "SMRTTRRN") == 0;
}

xr_string trim_copy(pcstr value)
{
    if (!value)
        return {};

    xr_string result = value;
    const auto begin = result.find_first_not_of(" \t\r\n");
    if (begin == xr_string::npos)
        return {};

    const auto end = result.find_last_not_of(" \t\r\n");
    return result.substr(begin, end - begin + 1);
}

shared_str translate_smart_name(pcstr smart_name)
{
    if (!smart_name || !xr_strlen(smart_name))
        return nullptr;

    return StringTable().translate(smart_name).c_str();
}

pcstr detect_smart_type(const CInifile* ini, const CInifile* custom_ini, pcstr section_name)
{
    if (!section_name)
        return nullptr;

    static constexpr pcstr smartTypes[] = {"resource", "base", "camp", "point", "lair", "territory"};

    if (custom_ini && custom_ini->section_exist(section_name))
    {
        for (pcstr smartType : smartTypes)
        {
            if (custom_ini->line_exist(section_name, smartType) && custom_ini->r_bool(section_name, smartType))
                return smartType;
        }
    }

    if (ini && ini->section_exist(section_name))
    {
        for (pcstr smartType : smartTypes)
        {
            if (ini->line_exist(section_name, smartType) && ini->r_bool(section_name, smartType))
                return smartType;
        }
    }

    return nullptr;
}

shared_str extract_default_owner_faction(const CInifile& ini, pcstr section_name)
{
    if (!section_name || !ini.section_exist(section_name))
        return nullptr;

    const u32 lineCount = ini.line_count(section_name);
    for (u32 idx = 0; idx < lineCount; ++idx)
    {
        pcstr lineName = nullptr;
        pcstr lineValue = nullptr;
        if (!ini.r_line(section_name, idx, &lineName, &lineValue) || !lineValue)
            continue;

        pcstr comma = strchr(lineValue, ',');
        if (!comma)
            continue;

        const xr_string faction = trim_copy(comma + 1);
        if (!faction.empty())
            return faction.c_str();
    }

    return nullptr;
}

// The icon of a faction is the "icon" line of its section in the faction editor config (configs\faction_editor_config.ltx),
// exactly what ui_mm_faction_editor.GetIcon reads and writes in Lua. A space in the path is stored as '$'
// (common.encode_icon_path) - the engine needs the real on-disk name. No line - the old guess (the faction name only).
shared_str resolve_owner_icon_texture(pcstr owner_faction)
{
    if (pSettingsFE && pSettingsFE->section_exist(owner_faction) && pSettingsFE->line_exist(owner_faction, "icon"))
    {
        pcstr value = pSettingsFE->r_string(owner_faction, "icon");
        xr_string icon = value ? value : "";
        for (char& c : icon)
        {
            if (c == '$')
                c = ' ';
        }
        if (!icon.empty())
            return icon.c_str();
    }

    xr_string icon = "ui\\icons\\patches\\";
    icon += owner_faction;
    return icon.c_str();
}

shared_str resolve_icon_texture(const CInifile* options_ini, pcstr owner_faction, pcstr smart_type)
{
    if (owner_faction && xr_strlen(owner_faction))
        return resolve_owner_icon_texture(owner_faction);

    const pcstr typeName = smart_type && xr_strlen(smart_type) ? smart_type : "territory";
    const int style = options_ini ? options_ini->read_if_exists<int>("mm_options", "pda_smart_icons_color", 0) : 0;

    xr_string icon = "ui\\icons\\empty_smarts\\";
    icon += std::to_string(style);
    icon += "\\";
    icon += typeName;
    return icon.c_str();
}

u32 resolve_icon_color(const CInifile* options_ini, pcstr owner_faction, pcstr smart_type)
{
    if (owner_faction && xr_strlen(owner_faction))
        return color_rgba(255, 255, 255, 255);

    if (!options_ini)
        return color_rgba(255, 255, 255, 255);

    const pcstr typeName = smart_type && xr_strlen(smart_type) ? smart_type : "territory";
    xr_string enableKey = "enable_pda_smart_";
    enableKey += typeName;
    enableKey += "_enabled_color";
    if (!options_ini->read_if_exists<bool>("mm_options", enableKey.c_str(), false))
        return color_rgba(255, 255, 255, 255);

    xr_string colorKey = "pda_smart_";
    colorKey += typeName;

    xr_string keyR = colorKey + "_color_r";
    xr_string keyG = colorKey + "_color_g";
    xr_string keyB = colorKey + "_color_b";

    const int r = options_ini->read_if_exists<int>("mm_options", keyR.c_str(), 255);
    const int g = options_ini->read_if_exists<int>("mm_options", keyG.c_str(), 255);
    const int b = options_ini->read_if_exists<int>("mm_options", keyB.c_str(), 255);
    return color_rgba(255, r, g, b);
}

shared_str build_hint_text(const SMapPointDesc& point)
{
    xr_string hint;

    const pcstr displayName = point.display_name.c_str();
    const pcstr smartName = point.smart_name.c_str();
    const pcstr levelName = point.level_name.c_str();

    if (displayName && xr_strlen(displayName))
        hint = displayName;
    else if (smartName && xr_strlen(smartName))
        hint = smartName;
    else
        hint = "smart_terrain";

    if (smartName && xr_strlen(smartName) && (!displayName || xr_strcmp(displayName, smartName) != 0))
    {
        hint += "\n";
        hint += smartName;
    }

    if (levelName && xr_strlen(levelName))
    {
        hint += "\n";
        hint += levelName;
    }

    return hint.c_str();
}

bool line_key_is_leader_squad(pcstr key)
{
    if (!key || !key[0])
        return false;

    static constexpr pcstr suffix = "_sim_squad_leader";
    const size_t key_len = xr_strlen(key);
    const size_t suffix_len = xr_strlen(suffix);
    if (key_len < suffix_len)
        return false;

    return xr_strcmp(key + key_len - suffix_len, suffix) == 0;
}

bool section_has_leader_squad(const CInifile& ini, pcstr section_name)
{
    if (!section_name || !ini.section_exist(section_name))
        return false;

    const u32 lineCount = ini.line_count(section_name);
    for (u32 idx = 0; idx < lineCount; ++idx)
    {
        pcstr lineName = nullptr;
        pcstr lineValue = nullptr;
        if (!ini.r_line(section_name, idx, &lineName, &lineValue))
            continue;

        if (line_key_is_leader_squad(lineName))
            return true;
    }

    return false;
}

void apply_leader_squad_flag(SMapPointDesc& point, const CInifile* defaultCustomSpawnIni, const CInifile* defaultSpawnIni)
{
    const bool hasCustomSection =
        defaultCustomSpawnIni && defaultCustomSpawnIni->section_exist(point.smart_name.c_str());

    bool hasLeader = false;
    if (hasCustomSection && defaultCustomSpawnIni)
        hasLeader = section_has_leader_squad(*defaultCustomSpawnIni, point.smart_name.c_str());
    else if (defaultSpawnIni && defaultSpawnIni->section_exist(point.smart_name.c_str()))
        hasLeader = section_has_leader_squad(*defaultSpawnIni, point.smart_name.c_str());

    if (hasLeader)
        point.flags |= eMapPointHasLeader;
    else
        point.flags &= ~eMapPointHasLeader;
}

void apply_simulation_owner_overrides(
    SMapPointDesc& point, const CInifile* defaultCustomSpawnIni, const CInifile* defaultSpawnIni, const CInifile* optionsIni)
{
    const bool hasCustomSection =
        defaultCustomSpawnIni && defaultCustomSpawnIni->section_exist(point.smart_name.c_str());
    if (hasCustomSection)
        point.owner_faction = extract_default_owner_faction(*defaultCustomSpawnIni, point.smart_name.c_str());
    // If smart exists in default_custom.ltx but has no lines, this is an explicit clear override.
    // In that case we must not fallback to default.ltx owner.
    if ((!point.owner_faction.c_str() || !point.owner_faction.c_str()[0]) && !hasCustomSection && defaultSpawnIni)
        point.owner_faction = extract_default_owner_faction(*defaultSpawnIni, point.smart_name.c_str());
    point.icon_texture = resolve_icon_texture(optionsIni, point.owner_faction.c_str(), point.smart_type.c_str());
    point.icon_color = resolve_icon_color(optionsIni, point.owner_faction.c_str(), point.smart_type.c_str());
    point.hint_text = build_hint_text(point);
    apply_leader_squad_flag(point, defaultCustomSpawnIni, defaultSpawnIni);
}

void load_simulation_override_inis(
    std::unique_ptr<CInifile, XrDelete<CInifile>>& defaultSpawnIni,
    std::unique_ptr<CInifile, XrDelete<CInifile>>& defaultCustomSpawnIni,
    std::unique_ptr<CInifile, XrDelete<CInifile>>& optionsIni,
    pcstr gamedata_root = nullptr)
{
    string_path default_spawn_file_name;
    string_path default_custom_spawn_file_name;
    string_path smart_options_file_name;
    resolve_config_path(default_spawn_file_name, gamedata_root, SMART_DEFAULT_SPAWN_FILE, false);
    resolve_config_path(default_custom_spawn_file_name, gamedata_root, SMART_DEFAULT_CUSTOM_SPAWN_FILE, true);
    FS.update_path(smart_options_file_name, "$game_config$", SMART_OPTIONS_FILE);

    defaultSpawnIni.reset();
    defaultCustomSpawnIni.reset();
    optionsIni.reset();

    // FSType::Any: the files of a pack are not in the FS index (the pack is not mounted, see resolve_config_path)
    if (FS.exist(default_spawn_file_name, FSType::Any))
        defaultSpawnIni.reset(xr_new<CInifile>(default_spawn_file_name, true, true, false));
    if (FS.exist(default_custom_spawn_file_name, FSType::Any))
        defaultCustomSpawnIni.reset(xr_new<CInifile>(default_custom_spawn_file_name, true, true, false));
    if (FS.exist(smart_options_file_name, FSType::Any))
        optionsIni.reset(xr_new<CInifile>(smart_options_file_name, true, true, false));
}

bool read_spawn_packet(IReader& packet_chunk, NET_Packet& out_packet)
{
    const u16 packet_size = packet_chunk.r_u16();
    if (!packet_size || packet_size >= NET_PacketSizeLimit)
        return false;

    out_packet.B.count = packet_size;
    packet_chunk.r(out_packet.B.data, out_packet.B.count);
    out_packet.r_pos = 0;
    return true;
}

bool parse_spawn_packet_metadata(
    NET_Packet& packet, shared_str& out_section_name, shared_str& out_smart_name, Fvector& out_position,
    GameGraph::_GRAPH_ID& out_graph_id)
{
    u16 packet_id = u16(-1);
    packet.r_begin(packet_id);
    if (packet_id != M_SPAWN)
        return false;

    xr_string section_name;
    packet.r_stringZ(section_name);
    out_section_name = section_name.c_str();

    xr_string smart_name;
    packet.r_stringZ(smart_name);
    out_smart_name = smart_name.c_str();

    u8 temp_u8 = 0;
    packet.r_u8(temp_u8); // temp_gt
    packet.r_u8(temp_u8); // s_RP
    packet.r_vec3(out_position);

    Fvector temp_vec3;
    packet.r_vec3(temp_vec3); // angle

    u16 temp_u16 = 0;
    packet.r_u16(temp_u16); // RespawnTime
    packet.r_u16(temp_u16); // ID
    packet.r_u16(temp_u16); // ID_Parent
    packet.r_u16(temp_u16); // ID_Phantom

    u16 spawn_flags = 0;
    packet.r_u16(spawn_flags);

    u16 version = 0;
    if (spawn_flags & M_SPAWN_VERSION)
        packet.r_u16(version);

    if (!version)
        return false;

    if (version > 120)
        packet.r_u16(temp_u16); // game type

    if (version > 69)
        packet.r_u16(temp_u16); // script version

    if (version > 70)
    {
        const u16 client_data_size = version > 93 ? packet.r_u16() : packet.r_u8();
        packet.r_advance(client_data_size);
    }

    if (version > 79)
        packet.r_u16(temp_u16); // spawn id

    if (version < 112)
    {
        if (version > 82)
            packet.r_float(); // spawn probability

        if (version > 83)
        {
            u32 temp_u32 = 0;
            packet.r_u32(temp_u32); // spawn flags
            xr_string temp_string;
            packet.r_stringZ(temp_string); // spawn control
            packet.r_u32(temp_u32); // max spawn count
            packet.r_u32(temp_u32); // spawn count
        }

        if (version > 84)
        {
            u64 temp_u64 = 0;
            packet.r_u64(temp_u64); // min spawn interval
            packet.r_u64(temp_u64); // max spawn interval
        }
    }

    packet.r_u16(temp_u16); // state block size

    if (version >= 1)
    {
        if (version > 24)
        {
            if (version < 83)
                packet.r_float();
        }
        else
            packet.r_u8(temp_u8);

        if (version < 83)
        {
            u32 temp_u32 = 0;
            packet.r_u32(temp_u32);
        }

        if (version < 4)
            packet.r_u16(temp_u16);

        packet.r_u16(out_graph_id);
        packet.r_float(); // distance
        return true;
    }

    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// plans/optimization_mt/50z3-startup-slow-disk-io.md: the walk below maps the spawn file and touches nearly all of it
// (~100 MB): on a slow disk that is page faults of 32-64 KB in between the reads of everybody else. There the file is
// read ahead first, sequentially in big reads, in the slot of the single background I/O queue (xray::io): kWarmSlot
// bytes per take of the slot, so the other readers get it in between; then the walk finds the pages in the OS cache.
// A load nobody waits for yet (the menu settled) reads as a Warm client - after the foreground reads of the menu; a
// load a map waits for (urgent) as a Model one - only after the read in progress.
constexpr size_t kWarmRead = 1024 * 1024;
constexpr u64 kWarmSlot = 4ull * 1024 * 1024;

// false = no such file / stopped. stop and urgent are the cache's.
bool warm_spawn_file(pcstr path, const std::atomic<bool>& stop, const std::atomic<bool>& urgent, u64& bytes)
{
    bytes = 0;
#if defined(XR_PLATFORM_WINDOWS)
    wchar_t wpath[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, static_cast<int>(sizeof(wpath) / sizeof(wpath[0]))))
        return false;
    const HANDLE file = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
#else
    xr_string os_path = path;
    for (char& c : os_path)
    {
        if (c == '\\')
            c = '/';
    }
    FILE* file = fopen(os_path.c_str(), "rb");
    if (!file)
        return false;
#endif
    xr_vector<u8> buf(kWarmRead);
    const auto halted = [&stop] { return stop.load(std::memory_order_relaxed); };
    bool ok = true;
    for (bool eof = false; !eof;)
    {
        xray::io::BackgroundIoScope io;
        const bool taken = urgent.load(std::memory_order_relaxed) ?
            io.enter(xray::io::BackgroundIoClient::Model, halted) :
            io.enter(xray::io::BackgroundIoClient::Warm,
                [&] { return halted() || urgent.load(std::memory_order_relaxed); });
        if (!taken)
        {
            if (halted())
            {
                ok = false;
                break;
            }
            continue; // became urgent while waiting: take the slot as a Model client
        }
        for (u64 slot_bytes = 0; slot_bytes < kWarmSlot;)
        {
#if defined(XR_PLATFORM_WINDOWS)
            DWORD n = 0;
            if (!ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr))
                n = 0;
#else
            const size_t n = fread(buf.data(), 1, buf.size(), file);
#endif
            if (n == 0 || halted())
            {
                eof = true;
                break;
            }
            slot_bytes += n;
            bytes += n;
        }
    }
#if defined(XR_PLATFORM_WINDOWS)
    CloseHandle(file);
#else
    fclose(file);
#endif
    return ok && !halted();
}

struct SSharedSmartTerrainSnapshot
{
    shared_str spawn_name;
    shared_str focus_level;
    xr_vector<SMapPointDesc> points;
};

bool load_spawn_smart_terrain_points(
    pcstr spawn_name, xr_vector<SMapPointDesc>& out_points, shared_str& out_focus_level, pcstr gamedata_root = nullptr)
{
    out_points.clear();
    out_focus_level = nullptr;

    if (!spawn_name || !xr_strlen(spawn_name))
        return false;

    string_path spawn_file_name;
    if (!resolve_spawn_path(spawn_file_name, gamedata_root, spawn_name))
        return false;

    IReader* spawn_file = FS.r_open(spawn_file_name);
    if (!spawn_file)
        return false;

    string_path smart_props_file_name;
    string_path smart_props_custom_file_name;
    string_path default_spawn_file_name;
    string_path default_custom_spawn_file_name;
    string_path smart_options_file_name;
    resolve_config_path(smart_props_file_name, gamedata_root, SMART_PROPS_FILE, false);
    resolve_config_path(smart_props_custom_file_name, gamedata_root, SMART_PROPS_CUSTOM_FILE, true);
    resolve_config_path(default_spawn_file_name, gamedata_root, SMART_DEFAULT_SPAWN_FILE, false);
    resolve_config_path(default_custom_spawn_file_name, gamedata_root, SMART_DEFAULT_CUSTOM_SPAWN_FILE, true);
    FS.update_path(smart_options_file_name, "$game_config$", SMART_OPTIONS_FILE);

    // FSType::Any: the files of a pack are not in the FS index (the pack is not mounted, see resolve_config_path)
    std::unique_ptr<CInifile, XrDelete<CInifile>> smartPropsIni;
    std::unique_ptr<CInifile, XrDelete<CInifile>> smartPropsCustomIni;
    std::unique_ptr<CInifile, XrDelete<CInifile>> defaultSpawnIni;
    std::unique_ptr<CInifile, XrDelete<CInifile>> defaultCustomSpawnIni;
    std::unique_ptr<CInifile, XrDelete<CInifile>> optionsIni;
    if (FS.exist(smart_props_file_name, FSType::Any))
        smartPropsIni.reset(xr_new<CInifile>(smart_props_file_name, true, true, false));
    if (FS.exist(smart_props_custom_file_name, FSType::Any))
        smartPropsCustomIni.reset(xr_new<CInifile>(smart_props_custom_file_name, true, true, false));
    if (FS.exist(default_spawn_file_name, FSType::Any))
        defaultSpawnIni.reset(xr_new<CInifile>(default_spawn_file_name, true, true, false));
    if (FS.exist(default_custom_spawn_file_name, FSType::Any))
        defaultCustomSpawnIni.reset(xr_new<CInifile>(default_custom_spawn_file_name, true, true, false));
    if (FS.exist(smart_options_file_name, FSType::Any))
        optionsIni.reset(xr_new<CInifile>(smart_options_file_name, true, true, false));

    bool parsed = false;
    {
        CScopedGameGraph graph_holder;
        const CGameGraph* graph = graph_holder.Load(*spawn_file, gamedata_root);
        if (graph)
        {
            IReader* spawn_graph_chunk = spawn_file->open_chunk(1);
            if (spawn_graph_chunk)
            {
                IReader* vertices_chunk = spawn_graph_chunk->open_chunk(1);
                if (!vertices_chunk)
                {
                    spawn_graph_chunk->close();
                    FS.r_close(spawn_file);
                    return false;
                }

                u32 chunk_id = 0;
                for (IReader* vertex_chunk = vertices_chunk->open_chunk_iterator(chunk_id); vertex_chunk;
                     vertex_chunk = vertices_chunk->open_chunk_iterator(chunk_id, vertex_chunk))
                {
                    u16 vertex_id = u16(-1);
                    if (IReader* vertex_id_chunk = vertex_chunk->open_chunk(0))
                    {
                        load_data(vertex_id, *vertex_id_chunk);
                        vertex_id_chunk->close();
                    }

                    IReader* wrapper_chunk = vertex_chunk->open_chunk(1);
                    if (!wrapper_chunk)
                        continue;

                    IReader* spawn_packet_chunk = wrapper_chunk->open_chunk(0);
                    if (!spawn_packet_chunk)
                    {
                        wrapper_chunk->close();
                        continue;
                    }

                    NET_Packet packet;
                    shared_str section_name;
                    shared_str smart_name;
                    Fvector position;
                    GameGraph::_GRAPH_ID graph_id = GameGraph::_GRAPH_ID(-1);

                    const bool packet_ok = read_spawn_packet(*spawn_packet_chunk, packet) &&
                        parse_spawn_packet_metadata(packet, section_name, smart_name, position, graph_id) &&
                        is_smart_terrain_section(section_name.c_str());

                    spawn_packet_chunk->close();
                    wrapper_chunk->close();

                    if (!packet_ok)
                        continue;

                    SMapPointDesc point;
                    if (!resolve_level_name(graph_id, point.level_name, graph))
                        continue;

                    point.position = position;
                    point.spot_type = "smart_terrain";
                    point.logical_id = static_cast<u32>(vertex_id);
                    point.flags = 0;
                    point.section_name = section_name;
                    point.smart_name = smart_name;
                    point.display_name = translate_smart_name(point.smart_name.c_str());
                    point.smart_type = detect_smart_type(smartPropsIni.get(), smartPropsCustomIni.get(), point.smart_name.c_str());
                    apply_simulation_owner_overrides(
                        point, defaultCustomSpawnIni.get(), defaultSpawnIni.get(), optionsIni.get());

                    out_points.push_back(point);
                }

                vertices_chunk->close();
                spawn_graph_chunk->close();
                parsed = true;
            }
        }
    }

    FS.r_close(spawn_file);

    if (!out_points.empty())
        out_focus_level = out_points.front().level_name;

    return parsed;
}

class CSharedSmartTerrainMapCache final
{
public:
    // "" - the data of the run (the shared loading of the game); a gamedata root - the data of the location pack the
    // faction editor works on (10-location-packs.md, P6): one store per root, the game's one is never touched
    static CSharedSmartTerrainMapCache& Instance(pcstr gamedata_root = "")
    {
        static xr_map<xr_string, std::unique_ptr<CSharedSmartTerrainMapCache>> instances;
        const xr_string key = gamedata_root ? gamedata_root : "";
        auto it = instances.find(key);
        if (it == instances.end())
        {
            std::unique_ptr<CSharedSmartTerrainMapCache> made(new CSharedSmartTerrainMapCache());
            made->m_gamedata_root = key.c_str();
            it = instances.emplace(key, std::move(made)).first;
        }
        return *it->second;
    }

    // The load at once (the map of the editor asks for the data of a pack), main thread: no worker and no event
    void LoadSync(pcstr spawn_name)
    {
        if (!spawn_name || !xr_strlen(spawn_name))
            return;
        if (m_worker.joinable())
            m_worker.join();
        delete m_pending_snapshot.exchange(nullptr, std::memory_order_acq_rel);
        std::unique_ptr<SSharedSmartTerrainSnapshot> snapshot(new SSharedSmartTerrainSnapshot());
        snapshot->spawn_name = spawn_name;
        load_spawn_smart_terrain_points(spawn_name, snapshot->points, snapshot->focus_level, m_gamedata_root.c_str());
        m_published = std::move(snapshot);
        ++m_revision;
        m_loading.store(false, std::memory_order_release);
    }

    void StartLoading(pcstr spawn_name)
    {
        if (!spawn_name || !xr_strlen(spawn_name))
            return;

        if (m_worker.joinable() && !m_loading.load(std::memory_order_acquire))
            m_worker.join();

        if (m_loading.load(std::memory_order_acquire))
        {
            if (xr_strcmp(m_requested_spawn_name.c_str(), spawn_name) == 0)
                return;

            return;
        }

        if (m_published && xr_strcmp(m_published->spawn_name.c_str(), spawn_name) == 0)
            return;

        if (SSharedSmartTerrainSnapshot* pending = m_pending_snapshot.load(std::memory_order_acquire))
        {
            if (xr_strcmp(pending->spawn_name.c_str(), spawn_name) == 0)
                return;
        }

        m_requested_spawn_name = spawn_name;
        delete m_pending_snapshot.exchange(nullptr, std::memory_order_acq_rel);

        xr_string requested_spawn_name = spawn_name;
        m_loading.store(true, std::memory_order_release);
        m_stop.store(false, std::memory_order_relaxed);

        m_worker = Threading::RunThread("smart_terrain_map", [this, requested_spawn_name]()
        {
            // new, not xr_new: the snapshot is freed with delete / std::unique_ptr (the CRT heap of xrGame); xr_new
            // takes the memory from xrCore (mimalloc), and delete of it corrupts the heap (c0000374 on a pack switch)
            auto* snapshot = new SSharedSmartTerrainSnapshot();
            snapshot->spawn_name = requested_spawn_name.c_str();

            // 50z3-startup-slow-disk-io.md: a slow disk - the file is read ahead in the background I/O slot first
            if (xray::io::BackgroundIoSingle())
            {
                string_path spawn_file_name;
                if (FS.exist(spawn_file_name, "$game_spawn$", requested_spawn_name.c_str(), ".spawn"))
                {
                    const u64 t0 = CPU::QPC();
                    u64 bytes = 0;
                    const bool read = warm_spawn_file(spawn_file_name, m_stop, m_urgent, bytes);
                    Msg("* [startup] slow disk: smart terrain map - %s.spawn read ahead, %u MB in %.1f s%s%s",
                        requested_spawn_name.c_str(), static_cast<u32>(bytes >> 20),
                        double(CPU::QPC() - t0) / double(CPU::qpc_freq),
                        m_urgent.load(std::memory_order_relaxed) ? " (a map waited for it)" : "",
                        read ? "" : " (stopped)");
                }
            }

            load_spawn_smart_terrain_points(
                requested_spawn_name.c_str(), snapshot->points, snapshot->focus_level, m_gamedata_root.c_str());

            delete m_pending_snapshot.exchange(snapshot, std::memory_order_acq_rel);
            m_loading.store(false, std::memory_order_release);
            Engine.Event.Defer(SMART_TERRAIN_MAP_READY_EVENT);
        });
    }

    void PublishPending()
    {
        std::unique_ptr<SSharedSmartTerrainSnapshot> pending(
            m_pending_snapshot.exchange(nullptr, std::memory_order_acq_rel));
        if (!pending)
            return;

        m_published = std::move(pending);
        ++m_revision;
    }

    // 50z3-startup-slow-disk-io.md: on a slow disk only remembered - StartDeferred starts it (main)
    void DeferLoading(pcstr spawn_name)
    {
        if (!spawn_name || !xr_strlen(spawn_name))
            return;
        if (!xray::io::BackgroundIoSingle())
        {
            StartLoading(spawn_name);
            return;
        }
        m_deferred_spawn_name = spawn_name;
        m_deferred = true;
    }

    // The menu has settled (urgent = false) or a map / a script wants the data now (urgent = true). Main
    void StartDeferred(bool urgent)
    {
        if (urgent)
            m_urgent.store(true, std::memory_order_relaxed); // a reading in progress takes the slot first from now on
        if (!m_deferred)
            return;
        m_deferred = false;
        Msg("* [startup] slow disk: smart terrain map - the loading starts (%s)",
            urgent ? "a map wants it" : "the main menu settled");
        StartLoading(m_deferred_spawn_name.c_str());
    }

    void UpdateDeferred()
    {
        if (m_deferred && xray::io::BackgroundIoMenuSettled())
            StartDeferred(false);
    }

    void Shutdown()
    {
        m_deferred = false;
        m_stop.store(true, std::memory_order_relaxed); // 50z3: a read ahead waiting for the slot leaves
        if (m_worker.joinable())
            m_worker.join();

        delete m_pending_snapshot.exchange(nullptr, std::memory_order_acq_rel);
        m_loading.store(false, std::memory_order_release);
    }

    // plans/addons_api_support/10-location-packs.md: another location pack is active - the same spawn name, another
    // all.spawn. Main, not inside a deferred event of the engine (the worker ends with Engine.Event.Defer)
    void Forget()
    {
        Shutdown();
        if (m_published)
        {
            m_published.reset();
            ++m_revision; // the maps showing it ask again
        }
        m_urgent.store(false, std::memory_order_relaxed);
    }

    void Enumerate(pcstr spawn_name, xr_vector<SMapPointDesc>& out) const
    {
        out.clear();
        if (!m_published || xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0)
            return;

        out = m_published->points;
    }

    bool GetFocusLevel(pcstr spawn_name, shared_str& out_level) const
    {
        if (!m_published || xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0 ||
            !m_published->focus_level.size())
        {
            return false;
        }

        out_level = m_published->focus_level;
        return true;
    }

    pcstr FindLevelNameBySmartName(pcstr spawn_name, pcstr smart_name) const
    {
        if (!smart_name || !smart_name[0] || !m_published ||
            xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0)
        {
            return "";
        }

        for (const auto& point : m_published->points)
        {
            if (xr_strcmp(point.smart_name.c_str(), smart_name) == 0)
                return point.level_name.size() ? point.level_name.c_str() : "";
        }

        return "";
    }

    u32 GetRevision(pcstr spawn_name) const
    {
        if (!m_published || xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0)
            return 0;

        return m_revision;
    }

    bool UpdatePublishedPoint(pcstr spawn_name, u32 logical_id, pcstr owner_faction, pcstr icon_texture)
    {
        if (!m_published || xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0)
            return false;

        std::unique_ptr<CInifile, XrDelete<CInifile>> defaultSpawnIni;
        std::unique_ptr<CInifile, XrDelete<CInifile>> defaultCustomSpawnIni;
        std::unique_ptr<CInifile, XrDelete<CInifile>> optionsIni;
        load_simulation_override_inis(defaultSpawnIni, defaultCustomSpawnIni, optionsIni, m_gamedata_root.c_str());

        for (auto& point : m_published->points)
        {
            if (point.logical_id != logical_id)
                continue;

            point.owner_faction = owner_faction ? owner_faction : "";
            if (icon_texture && icon_texture[0])
                point.icon_texture = icon_texture;
            else
                point.icon_texture =
                    resolve_icon_texture(optionsIni.get(), point.owner_faction.c_str(), point.smart_type.c_str());
            point.icon_color =
                resolve_icon_color(optionsIni.get(), point.owner_faction.c_str(), point.smart_type.c_str());
            point.hint_text = build_hint_text(point);
            apply_leader_squad_flag(point, defaultCustomSpawnIni.get(), defaultSpawnIni.get());
            return true;
        }

        return false;
    }

    bool UpdatePublishedPointSmartType(pcstr spawn_name, u32 logical_id, pcstr new_type)
    {
        if (!m_published || xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0)
            return false;

        for (auto& point : m_published->points)
        {
            if (point.logical_id != logical_id)
                continue;

            point.smart_type = (new_type && new_type[0]) ? new_type : "";
            ++m_revision;
            return true;
        }

        return false;
    }

    bool UpdatePublishedPointHintText(pcstr spawn_name, u32 logical_id, pcstr hint_text)
    {
        if (!m_published || xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0)
            return false;

        for (auto& point : m_published->points)
        {
            if (point.logical_id != logical_id)
                continue;

            point.hint_text = (hint_text && hint_text[0]) ? hint_text : "";
            return true;
        }

        return false;
    }

    void RefreshPublishedFromSimulationLtx(pcstr spawn_name)
    {
        if (!m_published || xr_strcmp(m_published->spawn_name.c_str(), spawn_name) != 0)
            return;

        std::unique_ptr<CInifile, XrDelete<CInifile>> defaultSpawnIni;
        std::unique_ptr<CInifile, XrDelete<CInifile>> defaultCustomSpawnIni;
        std::unique_ptr<CInifile, XrDelete<CInifile>> optionsIni;
        load_simulation_override_inis(defaultSpawnIni, defaultCustomSpawnIni, optionsIni, m_gamedata_root.c_str());

        for (auto& point : m_published->points)
        {
            apply_simulation_owner_overrides(
                point, defaultCustomSpawnIni.get(), defaultSpawnIni.get(), optionsIni.get());
        }
    }

    ~CSharedSmartTerrainMapCache()
    {
        Shutdown(); // a worker still running must not kill the process at exit (std::thread)
    }

private:
    CSharedSmartTerrainMapCache() = default;

private:
    shared_str m_requested_spawn_name;
    shared_str m_gamedata_root; // "" - the game data of the run; a root - the pack of the faction editor (P6)
    std::thread m_worker;
    std::atomic<SSharedSmartTerrainSnapshot*> m_pending_snapshot{};
    std::unique_ptr<SSharedSmartTerrainSnapshot> m_published;
    std::atomic<bool> m_loading{ false };
    u32 m_revision = 0;
    // 50z3-startup-slow-disk-io.md
    std::atomic<bool> m_stop{ false }; // the worker's read ahead leaves (Shutdown)
    std::atomic<bool> m_urgent{ false }; // a map / a script waits for the data: the read ahead takes the slot first
    bool m_deferred = false; // main: a slow disk, the loading waits for the menu to settle or a request
    shared_str m_deferred_spawn_name;
};

// The store of the map data: "" - the shared one of the run, a gamedata root - the pack the faction editor works on
CSharedSmartTerrainMapCache& store_for(pcstr gamedata_root)
{
    return CSharedSmartTerrainMapCache::Instance(gamedata_root && gamedata_root[0] ? gamedata_root : "");
}
} // namespace

CSpawnSmartTerrainMapDataSource::CSpawnSmartTerrainMapDataSource(pcstr spawn_name)
    : m_spawn_name(spawn_name)
{
}

void CSpawnSmartTerrainMapDataSource::StartSharedLoading(pcstr spawn_name)
{
    CSharedSmartTerrainMapCache::Instance().StartLoading(spawn_name);
}

void CSpawnSmartTerrainMapDataSource::StartSharedLoadingWhenIdle(pcstr spawn_name)
{
    CSharedSmartTerrainMapCache::Instance().DeferLoading(spawn_name);
}

void CSpawnSmartTerrainMapDataSource::UpdateSharedLoading()
{
    CSharedSmartTerrainMapCache::Instance().UpdateDeferred();
}

void CSpawnSmartTerrainMapDataSource::RequestData()
{
    if (m_gamedata_root.size()) // the pack of the editor: its data loads at once (SetGamedataRoot / Reload)
    {
        CSharedSmartTerrainMapCache& store = store_for(m_gamedata_root.c_str());
        if (!store.GetRevision(m_spawn_name.c_str()))
            store.LoadSync(m_spawn_name.c_str());
        return;
    }
    CSharedSmartTerrainMapCache::Instance().StartDeferred(true);
}

void CSpawnSmartTerrainMapDataSource::PublishSharedDataIfReady()
{
    CSharedSmartTerrainMapCache::Instance().PublishPending();
}

void CSpawnSmartTerrainMapDataSource::ShutdownSharedLoading()
{
    CSharedSmartTerrainMapCache::Instance().Shutdown();
}

void CSpawnSmartTerrainMapDataSource::ForgetSharedLoading()
{
    CSharedSmartTerrainMapCache::Instance().Forget();
}

pcstr CSpawnSmartTerrainMapDataSource::GetSharedSmartLevelName(pcstr smart_name, pcstr spawn_name)
{
    CSharedSmartTerrainMapCache& cache = CSharedSmartTerrainMapCache::Instance();
    cache.StartDeferred(true); // 50z3-startup-slow-disk-io.md: a script wants it (the faction select)
    cache.PublishPending();
    return cache.FindLevelNameBySmartName(spawn_name, smart_name);
}

u32 CSpawnSmartTerrainMapDataSource::GetSharedRevision(pcstr spawn_name)
{
    CSharedSmartTerrainMapCache& cache = CSharedSmartTerrainMapCache::Instance();
    cache.PublishPending();
    return cache.GetRevision(spawn_name);
}

void CSpawnSmartTerrainMapDataSource::SetSpawnName(pcstr spawn_name)
{
    m_spawn_name = spawn_name;
}

// plans/addons_api_support/10-location-packs.md, P6: the map of the faction editor is built on the files of the pack
// chosen in it - its all.spawn and its simulation configs, whatever pack is active now. "" - the game data of the run
void CSpawnSmartTerrainMapDataSource::SetGamedataRoot(pcstr gamedata_root)
{
    ClearExternalSmarts();
    m_gamedata_root = gamedata_root ? gamedata_root : "";
    if (m_gamedata_root.size())
    {
        // The data of the pack at once. A rebuild of the editor window keeps the data loaded before: Reload() keeps
        // the simulation overlay of it fresh (LoadSync re-reads the whole all.spawn - 100+ MB)
        Msg("[fe_map] spawn source root [%s]", m_gamedata_root.c_str());
        CSharedSmartTerrainMapCache& store = store_for(m_gamedata_root.c_str());
        if (!store.GetRevision(m_spawn_name.c_str()))
        {
            Msg("[fe_map] spawn source load [%s]", m_spawn_name.c_str());
            store.LoadSync(m_spawn_name.c_str());
            Msg("[fe_map] spawn source loaded");
        }
    }
}

void CSpawnSmartTerrainMapDataSource::Reload()
{
    CSharedSmartTerrainMapCache& store = store_for(m_gamedata_root.c_str());
    if (m_gamedata_root.size() && !store.GetRevision(m_spawn_name.c_str()))
        store.LoadSync(m_spawn_name.c_str()); // the first open of the editor on the pack
    else
        store.RefreshPublishedFromSimulationLtx(m_spawn_name.c_str());
}

bool CSpawnSmartTerrainMapDataSource::UpdatePointVisual(u32 logical_id, pcstr owner_faction, pcstr icon_texture)
{
    if (ExternalSmart(logical_id))
    {
        auto& point = m_external[logical_id - externalBase];
        std::unique_ptr<CInifile, XrDelete<CInifile>> defaultIni, customIni, optionsIni;
        load_simulation_override_inis(defaultIni, customIni, optionsIni, m_gamedata_root.c_str());
        point.owner_faction = owner_faction ? owner_faction : "";
        point.icon_texture = icon_texture && icon_texture[0] ? shared_str(icon_texture) :
            resolve_icon_texture(optionsIni.get(), point.owner_faction.c_str(), point.smart_type.c_str());
        point.icon_color = resolve_icon_color(optionsIni.get(), point.owner_faction.c_str(), point.smart_type.c_str());
        apply_leader_squad_flag(point, customIni.get(), defaultIni.get());
        return true;
    }
    return store_for(m_gamedata_root.c_str()).UpdatePublishedPoint(
        m_spawn_name.c_str(), logical_id, owner_faction, icon_texture);
}

void CSpawnSmartTerrainMapDataSource::EnumeratePoints(xr_vector<SMapPointDesc>& out) const
{
    store_for(m_gamedata_root.c_str()).Enumerate(m_spawn_name.c_str(), out);
    out.insert(out.end(), m_external.begin(), m_external.end());
}

u32 CSpawnSmartTerrainMapDataSource::GetDataRevision() const
{
    return store_for(m_gamedata_root.c_str()).GetRevision(m_spawn_name.c_str()) + m_externalRevision;
}

bool CSpawnSmartTerrainMapDataSource::GetFocusLevel(shared_str& outLevel) const
{
    return store_for(m_gamedata_root.c_str()).GetFocusLevel(m_spawn_name.c_str(), outLevel);
}

bool CSpawnSmartTerrainMapDataSource::SetSmartType(u32 logical_id, pcstr type)
{
    if (ExternalSmart(logical_id))
    {
        auto& point = m_external[logical_id - externalBase];
        point.smart_type = type ? type : "territory";
        if (!point.owner_faction.size())
            ApplyExternalIcon(point);
        ++m_externalRevision;
        return true;
    }
    return store_for(m_gamedata_root.c_str()).UpdatePublishedPointSmartType(
        m_spawn_name.c_str(), logical_id, type);
}

bool CSpawnSmartTerrainMapDataSource::SetPointHintText(u32 logical_id, pcstr hint_text)
{
    if (ExternalSmart(logical_id))
    {
        auto& point = m_external[logical_id - externalBase];
        point.hint_text = hint_text ? hint_text : "";
        return true;
    }
    return store_for(m_gamedata_root.c_str()).UpdatePublishedPointHintText(
        m_spawn_name.c_str(), logical_id, hint_text);
}

void CSpawnSmartTerrainMapDataSource::ClearExternalSmarts()
{
    m_external.clear();
    m_emptyIcons.clear();
    ++m_externalRevision;
}

const SMapPointDesc* CSpawnSmartTerrainMapDataSource::ExternalSmart(u32 logical_id) const
{
    const u32 index = logical_id - externalBase;
    return index < m_external.size() ? &m_external[index] : nullptr;
}

void CSpawnSmartTerrainMapDataSource::ApplyExternalIcon(SMapPointDesc& point)
{
    if (point.owner_faction.size())
    {
        point.icon_texture = resolve_icon_texture(nullptr, point.owner_faction.c_str(), point.smart_type.c_str());
        return;
    }
    // Read the current style once per empty point type in a batch, just as for all.spawn points.
    auto it = m_emptyIcons.find(point.smart_type);
    if (it == m_emptyIcons.end())
    {
        string_path path;
        FS.update_path(path, "$game_config$", SMART_OPTIONS_FILE);
        std::unique_ptr<CInifile, XrDelete<CInifile>> options;
        if (FS.exist(path, FSType::Any))
            options.reset(xr_new<CInifile>(path, true, true, false));
        const auto texture = resolve_icon_texture(options.get(), "", point.smart_type.c_str());
        const auto color = resolve_icon_color(options.get(), "", point.smart_type.c_str());
        it = m_emptyIcons.emplace(point.smart_type, std::make_pair(texture, color)).first;
    }
    point.icon_texture = it->second.first;
    point.icon_color = it->second.second;
}

u32 CSpawnSmartTerrainMapDataSource::AddExternalSmart(pcstr name, pcstr level, const Fvector& position,
    pcstr type, pcstr owner, pcstr title)
{
    if (!name || !name[0] || !level || !level[0] || !_valid(position))
        return u32(-1);
    if (*store_for(m_gamedata_root.c_str()).FindLevelNameBySmartName(m_spawn_name.c_str(), name))
        return u32(-1);
    for (const auto& point : m_external)
        if (point.smart_name == name)
            return u32(-1);
    SMapPointDesc point;
    point.logical_id = externalBase + static_cast<u32>(m_external.size());
    point.smart_name = name;
    point.section_name = "gw_layout_smart";
    point.level_name = level;
    point.position = position;
    point.spot_type = "smart_terrain";
    point.smart_type = type && type[0] ? type : "territory";
    point.owner_faction = owner ? owner : "";
    point.display_name = title && title[0] ? title : name;
    ApplyExternalIcon(point);
    point.hint_text = build_hint_text(point);
    m_external.push_back(point);
    ++m_externalRevision;
    return point.logical_id;
}
