////////////////////////////////////////////////////////////////////////////
//  Module      : xrServer_Objects_ALife.h
//  Created     : 19.09.2002
//  Modified    : 04.06.2003
//  Author      : Oles Shyshkovtsov, Alexander Maksimchuk, Victor Reutskiy and Dmitriy Iassenev
//  Description : Server objects monsters for ALife simulator
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "xrServer_Objects_ALife_Items.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "Common/object_broker.h"
#include "alife_human_brain.h"

#ifndef AI_COMPILER
#include "ai_space.h"
#include "character_info.h"
#include "specific_character.h"
#include "xrGame/ui/UIInventoryUtilities.h"
#endif

#ifdef XRGAME_EXPORTS
#include "alife_time_manager.h"
#include "ef_storage.h"
#include "xrAICore/Navigation/game_graph.h"
#include "ai_space.h"
#include "alife_group_registry.h"
#include "alife_simulator.h"
#include "alife_registry_container.h"
#include "ef_primary.h"
#include "alife_online_offline_group_brain.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "date_time.h"
#include "CustomMonster.h"
#include "movement_manager.h"
#include "location_manager.h"
#endif

void setup_location_types_section(GameGraph::TERRAIN_VECTOR& m_vertex_types, CInifile const* ini, LPCSTR section)
{
    VERIFY3(ini->section_exist(section), "cannot open section", section);
    GameGraph::STerrainPlace terrain_mask;
    terrain_mask.tMask.resize(GameGraph::LOCATION_TYPE_COUNT);

    CInifile::Sect& sect = ini->r_section(section);
    auto I = sect.Data.cbegin();
    auto E = sect.Data.cend();
    for (; I != E; ++I)
    {
        pcstr S = I->first.c_str();
        string16 I2;
        u32 N = _GetItemCount(S);

        if (N != GameGraph::LOCATION_TYPE_COUNT)
            continue;

        for (u32 j = 0; j < GameGraph::LOCATION_TYPE_COUNT; ++j)
            terrain_mask.tMask[j] = GameGraph::_LOCATION_ID(atoi(_GetItem(S, j, I2)));

        m_vertex_types.push_back(terrain_mask);
    }

    if (!m_vertex_types.empty())
        return;

    for (u32 j = 0; j < GameGraph::LOCATION_TYPE_COUNT; ++j)
        terrain_mask.tMask[j] = 255;

    m_vertex_types.push_back(terrain_mask);
}

void setup_location_types_line(GameGraph::TERRAIN_VECTOR& m_vertex_types, LPCSTR string)
{
    string16 I;
    GameGraph::STerrainPlace terrain_mask;
    terrain_mask.tMask.resize(GameGraph::LOCATION_TYPE_COUNT);

    u32 N = _GetItemCount(string) / GameGraph::LOCATION_TYPE_COUNT * GameGraph::LOCATION_TYPE_COUNT;

    if (!N)
    {
        for (u32 j = 0; j < GameGraph::LOCATION_TYPE_COUNT; ++j)
            terrain_mask.tMask[j] = 255;
        m_vertex_types.push_back(terrain_mask);
        return;
    }

    m_vertex_types.reserve(32);

    for (u32 i = 0; i < N;)
    {
        for (u32 j = 0; j < GameGraph::LOCATION_TYPE_COUNT; ++j, ++i)
            terrain_mask.tMask[j] = GameGraph::_LOCATION_ID(atoi(_GetItem(string, i, I)));
        m_vertex_types.push_back(terrain_mask);
    }
}

void setup_location_types(GameGraph::TERRAIN_VECTOR& m_vertex_types, CInifile const* ini, LPCSTR string)
{
    m_vertex_types.clear();
    if (ini->section_exist(string) && ini->line_count(string))
        setup_location_types_section(m_vertex_types, ini, string);
    else
        setup_location_types_line(m_vertex_types, string);
}

//////////////////////////////////////////////////////////////////////////

//возможное отклонение от значения репутации
//заданого в профиле и для конкретного персонажа
#define REPUTATION_DELTA 10
#define RANK_DELTA 10

//////////////////////////////////////////////////////////////////////////

using namespace ALife;
using namespace InventoryUtilities;

////////////////////////////////////////////////////////////////////////////
// CSE_ALifeTraderAbstract
////////////////////////////////////////////////////////////////////////////
CSE_ALifeTraderAbstract::CSE_ALifeTraderAbstract(LPCSTR caSection)
{
    //  m_fCumulativeItemMass       = 0.f;
    //  m_iCumulativeItemVolume     = 0;
    m_dwMoney = 0;
    if (pSettings->line_exist(caSection, "money"))
        m_dwMoney = pSettings->r_u32(caSection, "money");
    m_fMaxItemMass = pSettings->r_float(caSection, "max_item_mass");

    m_sCharacterProfile = READ_IF_EXISTS(pSettings, r_string, caSection, "character_profile", "default");
    m_SpecificCharacter = nullptr;

#ifdef XRGAME_EXPORTS
    m_community_index = NO_COMMUNITY_INDEX;
    m_rank = NO_RANK;
    m_reputation = NO_REPUTATION;
#endif
    m_deadbody_can_take = true;
    m_deadbody_closed = false;

    m_trader_flags.zero();
    m_trader_flags.set(eTraderFlagInfiniteAmmo, false);
}

CSE_Abstract* CSE_ALifeTraderAbstract::init()
{
    string4096 S;
    // xr_sprintf                        (S,"%s\r\n[game_info]\r\nname_id = default\r\n",!*base()->m_ini_string ? "" :
    // *base()->m_ini_string);
    xr_sprintf(S, "%s\r\n[game_info]\r\n", !base()->m_ini_string.c_str() ? "" : base()->m_ini_string.c_str());
    base()->m_ini_string = S;

    return (base());
}

CSE_ALifeTraderAbstract::~CSE_ALifeTraderAbstract() {}
void CSE_ALifeTraderAbstract::STATE_Write(NET_Packet& tNetPacket)
{
    tNetPacket.w_u32(m_dwMoney);

#ifdef XRGAME_EXPORTS
    tNetPacket.w_stringZ(m_SpecificCharacter);
#else
    shared_str s;
    tNetPacket.w_stringZ(s);
#endif
    tNetPacket.w_u32(m_trader_flags.get());
    //  tNetPacket.w_s32            (m_iCharacterProfile);
    tNetPacket.w_stringZ(m_sCharacterProfile);

#ifdef XRGAME_EXPORTS
    tNetPacket.w_s32(m_community_index);
    tNetPacket.w_s32(m_rank);
    tNetPacket.w_s32(m_reputation);
#else
    tNetPacket.w_s32(NO_COMMUNITY_INDEX);
    tNetPacket.w_s32(NO_RANK);
    tNetPacket.w_s32(NO_REPUTATION);
#endif
    save_data(m_character_name, tNetPacket);

    tNetPacket.w_u8((m_deadbody_can_take) ? 1 : 0);
    tNetPacket.w_u8((m_deadbody_closed) ? 1 : 0);
}

void CSE_ALifeTraderAbstract::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    u16 m_wVersion = base()->m_wVersion;
    if (m_wVersion > 19)
    {
        if (m_wVersion < 108)
        {
            R_ASSERT(!tNetPacket.r_u32());
        }

        if (m_wVersion < 36)
        {
            xr_vector<u16> temp;
            load_data(temp, tNetPacket);
        }

        if (m_wVersion > 62)
            tNetPacket.r_u32(m_dwMoney);

        if ((m_wVersion > 75) && (m_wVersion < 98))
        {
            int tmp;
            tNetPacket.r_s32(tmp);
#ifndef AI_COMPILER
            if (tmp != -1)
                m_SpecificCharacter = CSpecificCharacter::IndexToId(tmp);
            else
                m_SpecificCharacter = nullptr;

#else
            m_SpecificCharacter = NULL;
#endif
        }
        else if (m_wVersion >= 98)
        {
            tNetPacket.r_stringZ(m_SpecificCharacter);
        }

        if (m_wVersion > 77)
            m_trader_flags.assign(tNetPacket.r_u32());

        if ((m_wVersion > 81) && (m_wVersion < 96))
        {
            int tmp;
            tNetPacket.r_s32(tmp);
#ifndef AI_COMPILER
            m_sCharacterProfile = CCharacterInfo::IndexToId(tmp);
#else
            m_sCharacterProfile = "default";
#endif
            VERIFY(xr_strlen(m_sCharacterProfile));
        }
        else if (m_wVersion > 95)
            tNetPacket.r_stringZ(m_sCharacterProfile);

        if (m_wVersion > 85)
            tNetPacket.r_s32(m_community_index);
        if (m_wVersion > 86)
        {
            tNetPacket.r_s32(m_rank);
            tNetPacket.r_s32(m_reputation);
        }

        if (m_wVersion > 104)
        {
            load_data(m_character_name, tNetPacket);
        }
    }

#ifdef XRGAME_EXPORTS
    specific_character();
#endif

    if (m_wVersion > 124)
    {
        u8 temp;
        tNetPacket.r_u8(temp);
        m_deadbody_can_take = (temp == 1);
        tNetPacket.r_u8(temp);
        m_deadbody_closed = (temp == 1);
    }
}

void CSE_ALifeTraderAbstract::OnChangeProfile(PropValue* sender)
{
    m_SpecificCharacter = nullptr;
#ifndef AI_COMPILER
    specific_character();
#endif
    base()->set_editor_flag(IServerEntity::flVisualChange);
}

#ifndef AI_COMPILER

#ifdef XRGAME_EXPORTS

#include "game_base_space.h"
#include "Level.h"
#include "npc_cpp_profile.h"
#include "xrCore/Threading/Lock.hpp"
#include "xrCore/Threading/ScopeLock.hpp"
#include <atomic>

// 53-create-squad-engine.md: the index of the specific characters for a selection by a template profile
// (specific_character() below). The full scan looked at every profile (~5.5k in GW) twice per stalker (on_register and
// spawn_supplies). The index keeps, in the order of the ids, the profiles without no_random: all of them (a template
// without a class) and, per class, those that have it. It holds only what the XML of a profile fixes and nothing changes
// later (no_random, class); team_default, rank, reputation and the registry of the taken ids are checked live, as
// before, on the same shared data of the profile. The first selection builds it with the same loads, in the same order,
// as the scan made them (load_shared draws ::Random), so the candidates, their order and the one Random draw of the pick
// are those of the full scan (proof and model test: the plan).
// Always on since 2026-10-25 (its emergency switch gw_spec_char_index and the full scan removed after the runs 3-4;
// this file is compiled only in xrGame). The build itself: the loads of all profiles go
// through CXML_IdToIndex::GetById (a hash since plan 57 E1, was a linear search) and ITEM_DATA::node (was
// NavigateToNode from the first sibling) - the same profiles, the same order, the same Random draws.

namespace gw_spec_char_index
{
struct Candidate
{
    shared_str id;
    const SSpecificCharacterData* data; // the shared data of the profile: lives until clean_game_globals
};
using Candidates = xr_vector<Candidate>;

struct Index
{
    Candidates all; // every profile without no_random, for a template without a class
    xr_map<shared_str, Candidates> by_class; // a profile once per distinct class it has
};

Index g_gw_spec_char_index_data;
const Candidates g_gw_spec_char_index_none; // a class no profile has: no candidates, as the scan found none
std::atomic<bool> g_gw_spec_char_index_ready{false};
Lock g_gw_spec_char_index_lock;
} // namespace gw_spec_char_index

// clean_game_globals (xrgame_dll_detach.cpp), before CSpecificCharacter::DeleteSharedData frees the data it points to
void gw_reset_specific_character_index()
{
    ScopeLock lock(&gw_spec_char_index::g_gw_spec_char_index_lock);
    gw_spec_char_index::g_gw_spec_char_index_ready.store(false, std::memory_order_release);
    gw_spec_char_index::g_gw_spec_char_index_data = gw_spec_char_index::Index{};
}

// 53-create-squad-engine.md section 9: registry(specific_characters) keeps the ids that are taken, and the
// selection by a template leaves them out of its candidates. It leaked: spawn_supplies drops the character of
// on_register and selects again, and nothing ever took an id out when its holder left ALife, so after a long play every
// candidate of a class was taken and only team_default ones were left. Now the int of an entry (it was always 1) is the
// number of the objects that hold the id, and an object remembers the id it counted (m_gw_spec_char_counted, not saved):
// - set_specific_character drops that id and takes the new one. It runs after the Random draw of the selection, so the
//   second selection of spawn_supplies still sees the character of on_register as taken - its candidates, its draw and
//   the character of the NPC are those of before; only then the first one is freed;
// - CALifeSimulatorBase::unregister_object (release: a death removed by the squad or the bodies cleanup, a removed
//   squad member, any release) drops it;
// - a load rebuilds the registry from the objects (gw_rebuild_specific_character_registry): the entries leaked in the
//   saves go away. The save format is the same: a map of an id to an int.
// The presence of an id - all the selection looks at - is that of before, less the leaked ids. Always on (its emergency
// switch gw_spec_char_release removed after run 5 of plan 57: 0 leaked entries after an autosave).

namespace gw_spec_char_registry
{
// one more holder of the id
void take(CSpecificCharacterRegistry& registry, const shared_str& id)
{
    if (int* count = registry.object(id, true))
    {
        ++*count;
        return;
    }
    int count = 1;
    registry.add(id, count, true);
}

// one holder less: the entry goes with its last holder
void drop(CSpecificCharacterRegistry& registry, const shared_str& id)
{
    if (!id.size())
        return;
    int* count = registry.object(id, true);
    if (!count)
        return;
    if (--*count <= 0)
        registry.remove(id, true);
}
} // namespace gw_spec_char_registry

void CSE_ALifeTraderAbstract::gw_release_specific_character()
{
    if (m_gw_spec_char_counted.size() && ai().get_alife())
        gw_spec_char_registry::drop(ai().alife().registry(specific_characters), m_gw_spec_char_counted);
    m_gw_spec_char_counted = nullptr;
}

// CALifeStorageManager::load, right after the registries are read: the registry is made again from the objects of the
// save, every one of them registered (the dead bodies too, until they are released), so it holds the ids that are really
// in use, each with the number of its holders
void gw_rebuild_specific_character_registry(CALifeObjectRegistry& objects, CSpecificCharacterRegistry& registry)
{
    xr_map<shared_str, int> holders;
    u32 holder_objects = 0;
    for (const auto& it : objects.objects())
    {
        CSE_ALifeTraderAbstract* trader = it.second->cast_trader_abstract();
        if (!trader)
            continue;
        trader->m_gw_spec_char_counted = trader->m_SpecificCharacter;
        if (!trader->m_SpecificCharacter.size())
            continue;
        ++holders[trader->m_SpecificCharacter];
        ++holder_objects;
    }

    const u32 saved = static_cast<u32>(registry.objects().size());
    xr_vector<shared_str> leaked;
    for (const auto& entry : registry.objects())
    {
        if (holders.find(entry.first) == holders.end())
            leaked.push_back(entry.first);
    }
    for (const shared_str& id : leaked)
        registry.remove(id, true);

    u32 added = 0;
    for (auto& holder : holders)
    {
        if (int* count = registry.object(holder.first, true))
            *count = holder.second;
        else
        {
            registry.add(holder.first, holder.second, true);
            ++added;
        }
    }

    Msg("* spec_char registry: %u used, %u leaked entries dropped (%u in the save, %u not in it added, %u holders)",
        static_cast<u32>(holders.size()), static_cast<u32>(leaked.size()), saved, added, holder_objects);
}

#endif

shared_str CSE_ALifeTraderAbstract::specific_character()
{
#ifdef XRGAME_EXPORTS
#pragma todo("Dima to Yura, MadMax : Remove that hacks, please!")
    if (g_pGameLevel && Level().game && (GameID() != eGameIDSingle))
        return m_SpecificCharacter;
#endif

    if (m_SpecificCharacter.size())
        return m_SpecificCharacter;

    CCharacterInfo char_info;
    char_info.Load(character_profile());

    //профиль задан индексом
    if (char_info.data()->m_CharacterId.size())
    {
        set_specific_character(char_info.data()->m_CharacterId);
        return m_SpecificCharacter;
    }
    //профиль задан шаблоном
    //
    //проверяем все информации о персонаже, запоминаем подходящие,
    //а потом делаем случайный выбор
    else
    {
        m_CheckedCharacters.clear();
        m_DefaultCharacters.clear();

#ifdef XRGAME_EXPORTS
        // 53-create-squad-engine.md: spec_char/select (+ /scanned, /indexed) - only with -npc_cpp_profile
        const bool profile = npc_cpp_profile::enabled();
        const u64 select_start = profile ? CPU::QPC() : 0;

        const gw_spec_char_index::Candidates* candidates = nullptr;
        {
            namespace sci = gw_spec_char_index;
            if (!sci::g_gw_spec_char_index_ready.load(std::memory_order_acquire))
            {
                ScopeLock lock(&sci::g_gw_spec_char_index_lock);
                if (!sci::g_gw_spec_char_index_ready.load(std::memory_order_relaxed))
                {
                    const u64 build_start = profile ? CPU::QPC() : 0;
                    sci::Index& index = sci::g_gw_spec_char_index_data;
                    index = sci::Index{};
                    // the loads of the old full scan, in its order: a profile not loaded yet is loaded here, as the
                    // scan would load it (load_shared may draw ::Random), the loaded ones are only looked up
                    for (int i = 0; i <= CSpecificCharacter::GetMaxIndex(); i++)
                    {
                        CSpecificCharacter spec_char;
                        shared_str id = CSpecificCharacter::IndexToId(i);
                        spec_char.Load(id);
                        const SSpecificCharacterData* data = spec_char.data();

                        if (data->m_bNoRandom)
                            continue;

                        index.all.push_back({id, data});
                        // the scan matches a class once per profile (break at the first): a class repeated in the
                        // profile (load_shared reads the first <class> for each one) goes in once
                        for (std::size_t j = 0; j < data->m_Classes.size(); j++)
                        {
                            bool repeated = false;
                            for (std::size_t k = 0; k < j; k++)
                            {
                                if (data->m_Classes[k] == data->m_Classes[j])
                                {
                                    repeated = true;
                                    break;
                                }
                            }
                            if (!repeated)
                                index.by_class[data->m_Classes[j]].push_back({id, data});
                        }
                    }
                    sci::g_gw_spec_char_index_ready.store(true, std::memory_order_release);
                    if (profile)
                        npc_cpp_profile::add(ENpcCppProfileStage::SpecCharIndexBuild, CPU::QPC() - build_start);
                    Msg("* [spec_char] index built: %d profiles, %u for random selection, %u classes",
                        CSpecificCharacter::GetMaxIndex() + 1, static_cast<u32>(index.all.size()),
                        static_cast<u32>(index.by_class.size()));
                }
            }

            const sci::Index& index = sci::g_gw_spec_char_index_data;
            if (!char_info.data()->m_Class.size())
                candidates = &index.all;
            else
            {
                const auto found = index.by_class.find(char_info.data()->m_Class);
                candidates = found != index.by_class.end() ? &found->second : &sci::g_gw_spec_char_index_none;
            }
        }

        {
            // the body of the old full scan (over all profiles; removed with gw_spec_char_index on 2026-10-25 - this
            // file is compiled only in xrGame, XRGAME_EXPORTS) for its profiles that pass no_random and the class, in
            // the same order
            for (const gw_spec_char_index::Candidate& candidate : *candidates)
            {
                const SSpecificCharacterData* data = candidate.data;
                //запомнить пподходящий персонаж с флажком m_bDefaultForCommunity
                if (data->m_bDefaultForCommunity)
                    m_DefaultCharacters.push_back(candidate.id);

                if (char_info.data()->m_Rank == NO_RANK ||
                    _abs(data->m_Rank - char_info.data()->m_Rank) < RANK_DELTA)
                {
                    if (char_info.data()->m_Reputation == NO_REPUTATION ||
                        _abs(data->m_Reputation - char_info.data()->m_Reputation) < REPUTATION_DELTA)
                    {
                        int* count = NULL;
                        if (ai().get_alife())
                            count = ai().alife().registry(specific_characters).object(candidate.id, true);
                        //если индекс еще не был использован
                        if (NULL == count)
                            m_CheckedCharacters.push_back(candidate.id);
                    }
                }
            }
        }
#endif
        R_ASSERT3(
            !m_DefaultCharacters.empty(), "no default specific character set for class", char_info.data()->m_Class.c_str());

#ifdef XRGAME_EXPORTS
        if (m_CheckedCharacters.empty())
            char_info.m_SpecificCharacterId = m_DefaultCharacters[Random.randI(m_DefaultCharacters.size())];
        else
            char_info.m_SpecificCharacterId = m_CheckedCharacters[Random.randI(m_CheckedCharacters.size())];

        if (profile)
        {
            npc_cpp_profile::add(ENpcCppProfileStage::SpecCharSelect, CPU::QPC() - select_start);
            npc_cpp_profile::count(ENpcCppProfileStage::SpecCharSelectScanned, candidates->size());
            npc_cpp_profile::count(ENpcCppProfileStage::SpecCharSelectIndexed);
        }
#else
        char_info.m_SpecificCharacterId = m_DefaultCharacters[Random.randI(m_DefaultCharacters.size())];
#endif

        set_specific_character(char_info.m_SpecificCharacterId);
        return m_SpecificCharacter;
    }
}

void CSE_ALifeTraderAbstract::set_specific_character(shared_str new_spec_char)
{
    R_ASSERT(new_spec_char.size());
#ifdef XRGAME_EXPORTS
    // 53-create-squad-engine.md: spec_char/set (only with -npc_cpp_profile)
    NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::SpecCharSet);
#endif

#ifdef XRGAME_EXPORTS
    // 53-create-squad-engine.md section 9: the id this object counted is freed - after the selection,
    // which calls this after its Random draw (in spawn_supplies: the character of on_register)
    gw_release_specific_character();
#endif
    m_SpecificCharacter = new_spec_char;

#ifdef XRGAME_EXPORTS
    if (ai().get_alife())
    {
        // one more holder of the id; the selection looks only at its presence, as before
        gw_spec_char_registry::take(ai().alife().registry(specific_characters), m_SpecificCharacter);
        m_gw_spec_char_counted = m_SpecificCharacter;
    }
#endif

    CSpecificCharacter selected_char;
    selected_char.Load(m_SpecificCharacter);
    if (selected_char.Visual())
    {
        CSE_Visual* visual = smart_cast<CSE_Visual*>(base());
        VERIFY(visual);
        if (xr_strlen(selected_char.Visual()) > 0)
            visual->set_visual(selected_char.Visual());
    }

#ifdef XRGAME_EXPORTS

    if (NO_COMMUNITY_INDEX == m_community_index)
    {
        m_community_index = selected_char.Community().index();
        CSE_ALifeCreatureAbstract* creature = smart_cast<CSE_ALifeCreatureAbstract*>(base());
        if (creature)
            creature->s_team = selected_char.Community().team();
    }

    //----
    CSE_ALifeMonsterAbstract* monster = smart_cast<CSE_ALifeMonsterAbstract*>(base());
    if (monster && selected_char.terrain_sect().size())
    {
        setup_location_types_section(monster->m_tpaTerrain, pSettings, selected_char.terrain_sect().c_str());
    }
    //----
    if (NO_RANK == m_rank)
        m_rank = selected_char.Rank();

    if (NO_REPUTATION == m_reputation)
        m_reputation = selected_char.Reputation();

    m_icon_name = selected_char.IconName();

    m_character_name = StringTable().translate(selected_char.Name()).c_str();

    LPCSTR gen_name = "GENERATE_NAME_";
    if (strstr(m_character_name.c_str(), gen_name))
    {
        // select name and lastname
        xr_string subset = m_character_name.c_str() + xr_strlen(gen_name);

        // faction-level default alias (if any) overrides the per-character subset for the
        // whole faction; resolved once and reused by both the custom and the standard path
        xr_string active_subset = subset;
        if (pSettingsFE)
        {
            LPCSTR team0 = CHARACTER_COMMUNITY::IndexToId(selected_char.Community().index()).c_str();
            if (team0 && xr_strlen(team0) && pSettingsFE->section_exist(team0) &&
                pSettingsFE->line_exist(team0, "default_name_alias"))
            {
                LPCSTR def_alias = pSettingsFE->r_string(team0, "default_name_alias");
                if (def_alias && xr_strlen(def_alias) > 0)
                    active_subset = def_alias;
            }
        }

        // custom per-(faction, alias) name pool from the faction editor config (literal cp1251
        // strings, no StringTable); falls back to the standard stalker_names_<alias> pools below
        bool custom_done = false;
        if (pSettingsFE)
        {
            LPCSTR team = CHARACTER_COMMUNITY::IndexToId(selected_char.Community().index()).c_str();
            if (team && xr_strlen(team))
            {
                string_path fe_sec;
                strconcat(sizeof(fe_sec), fe_sec, team, "_names_", active_subset.c_str());
                if (pSettingsFE->section_exist(fe_sec) && pSettingsFE->line_exist(fe_sec, "name_cnt") &&
                    pSettingsFE->line_exist(fe_sec, "last_name_cnt"))
                {
                    u32 fe_name_cnt = pSettingsFE->r_u32(fe_sec, "name_cnt");
                    u32 fe_last_name_cnt = pSettingsFE->r_u32(fe_sec, "last_name_cnt");
                    if (fe_name_cnt > 0 && fe_last_name_cnt > 0)
                    {
                        string16 fe_idx;
                        string128 fe_key;
                        strconcat(sizeof(fe_key), fe_key, "name_", xr_itoa(::Random.randI(fe_name_cnt), fe_idx, 10));
                        m_character_name = pSettingsFE->r_string(fe_sec, fe_key);
                        m_character_name += " ";
                        strconcat(sizeof(fe_key), fe_key, "lname_", xr_itoa(::Random.randI(fe_last_name_cnt), fe_idx, 10));
                        m_character_name += pSettingsFE->r_string(fe_sec, fe_key);
                        custom_done = true;
                    }
                }
            }
        }

        if (!custom_done)
        {
            // honor the faction default alias only when a matching standard pool exists,
            // otherwise keep the character's own subset (no fatal lookup on a missing section)
            const xr_string& std_subset =
                (active_subset != subset && pSettings->section_exist(("stalker_names_" + active_subset).c_str()))
                ? active_subset
                : subset;

            string_path t1;
            strconcat(sizeof(t1), t1, "stalker_names_", std_subset.c_str());
            u32 name_cnt = pSettings->r_u32(t1, "name_cnt");
            u32 last_name_cnt = pSettings->r_u32(t1, "last_name_cnt");

            string512 S;
            xr_string n = "name_";
            n += std_subset;
            n += "_";
            n += xr_itoa(::Random.randI(name_cnt), S, 10);
            m_character_name = StringTable().translate(n.c_str()).c_str();
            m_character_name += " ";

            n = "lname_";
            n += std_subset;
            n += "_";
            n += xr_itoa(::Random.randI(last_name_cnt), S, 10);
            m_character_name += StringTable().translate(n.c_str()).c_str();
        }
    }
    u32 min_m = selected_char.MoneyDef().min_money;
    u32 max_m = selected_char.MoneyDef().max_money;
    if (min_m != 0 && max_m != 0)
    {
        m_dwMoney = min_m;
        if (min_m != max_m)
            m_dwMoney += ::Random.randI(max_m - min_m);
    }
#else
    //в редакторе специфический профиль оставляем не заполненым
    m_SpecificCharacter = nullptr;
#endif
}

void CSE_ALifeTraderAbstract::set_character_profile(shared_str new_profile) { m_sCharacterProfile = new_profile; }
shared_str CSE_ALifeTraderAbstract::character_profile() { return m_sCharacterProfile; }

void CSE_ALifeTraderAbstract::reroll_fe_visual()
{
    if (!m_SpecificCharacter.size() || !pSettingsFE)
        return;

    CSpecificCharacter selected_char;
    selected_char.Load(m_SpecificCharacter);

    if (selected_char.data()->m_not_replace_visual)
        return;

    CSE_Visual* visual = smart_cast<CSE_Visual*>(base());
    if (!visual)
        return;

    LPCSTR team = CHARACTER_COMMUNITY::IndexToId(selected_char.Community().index()).c_str();
    if (!team || !xr_strlen(team))
        return;

    bool visual_overridden = false;
    if (selected_char.data()->m_is_leader && pSettingsFE->section_exist(team) && pSettingsFE->line_exist(team, "visual_leader"))
    {
        LPCSTR visuals = pSettingsFE->r_string(team, "visual_leader");
        if (visuals && xr_strlen(visuals) > 0)
        {
            string128 visual_item;
            _GetItem(visuals, ::Random.randI(0, _GetItemCount(visuals)), visual_item);
            visual->set_visual(visual_item);
            visual_overridden = true;
        }
    }

    if (visual_overridden)
        return;

    xr_vector<shared_str> rankVisuals;
    if (TryReadFactionRankVisuals(pSettingsFE, team, GetRankAsTextId(selected_char.Rank()), rankVisuals))
    {
        visual->set_visual(rankVisuals[::Random.randI(0, static_cast<int>(rankVisuals.size()))].c_str());
    }
}
#endif

#ifdef XRGAME_EXPORTS

//для работы с relation system
u16 CSE_ALifeTraderAbstract::object_id() const { return base()->ID; }
CHARACTER_COMMUNITY_INDEX CSE_ALifeTraderAbstract::Community() const { return m_community_index; }
LPCSTR CSE_ALifeTraderAbstract::CommunityName() const { return CHARACTER_COMMUNITY::IndexToId(m_community_index).c_str(); }
void CSE_ALifeTraderAbstract::SetCommunityName(LPCSTR comm)
{
    m_community_index = CHARACTER_COMMUNITY::IdToIndex(comm, NO_COMMUNITY_INDEX);
}
CHARACTER_RANK_VALUE CSE_ALifeTraderAbstract::Rank()
{
    specific_character();
    return m_rank;
}

void CSE_ALifeTraderAbstract::SetRank(CHARACTER_RANK_VALUE val)
{
    specific_character();
    m_rank = val;
}

CHARACTER_REPUTATION_VALUE CSE_ALifeTraderAbstract::Reputation()
{
    specific_character();
    return m_reputation;
}

#endif

void CSE_ALifeTraderAbstract::UPDATE_Write(NET_Packet& tNetPacket){};

void CSE_ALifeTraderAbstract::UPDATE_Read(NET_Packet& tNetPacket){};

////////////////////////////////////////////////////////////////////////////
// CSE_ALifeTrader
////////////////////////////////////////////////////////////////////////////

CSE_ALifeTrader::CSE_ALifeTrader(LPCSTR caSection)
    : CSE_ALifeDynamicObjectVisual(caSection), CSE_ALifeTraderAbstract(caSection)
{
    if (pSettings->section_exist(caSection) && pSettings->line_exist(caSection, "visual"))
        set_visual(pSettings->r_string(caSection, "visual"));
}

CSE_ALifeTrader::~CSE_ALifeTrader() {}
#ifdef DEBUG
bool CSE_ALifeTrader::match_configuration() const /* noexcept */ { return (!strstr(Core.Params, "-designer")); }
#endif

CSE_Abstract* CSE_ALifeTrader::init()
{
    inherited1::init();
    inherited2::init();
    return (base());
}

CSE_Abstract* CSE_ALifeTrader::base() { return (inherited1::base()); }
const CSE_Abstract* CSE_ALifeTrader::base() const { return (inherited1::base()); }
void CSE_ALifeTrader::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    inherited2::STATE_Write(tNetPacket);
}

void CSE_ALifeTrader::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);
    inherited2::STATE_Read(tNetPacket, size);
    if ((m_wVersion > 35) && (m_wVersion < 118))
        tNetPacket.r_u32();

    if ((m_wVersion > 29) && (m_wVersion < 118))
    {
        u32 l_dwCount = tNetPacket.r_u32();
        shared_str temp;
        for (int i = 0; i < (int)l_dwCount; ++i)
        {
            tNetPacket.r_stringZ(temp);
            tNetPacket.r_u32();
            for (int i2 = 0, n = tNetPacket.r_u32(); i2 < n; ++i2)
            {
                tNetPacket.r_stringZ(temp);
                tNetPacket.r_u32();
                tNetPacket.r_u32();
            }
        }
    }

    if ((m_wVersion > 30) && (m_wVersion < 118))
    {
        u32 count = tNetPacket.r_u32();
        shared_str temp;
        for (u32 i = 0; i < count; ++i)
        {
            tNetPacket.r_stringZ(temp);
            tNetPacket.r_u32();
            tNetPacket.r_float();
            tNetPacket.r_float();
        }
    }
}

void CSE_ALifeTrader::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Write(tNetPacket);
    inherited2::UPDATE_Write(tNetPacket);
};

void CSE_ALifeTrader::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Read(tNetPacket);
    inherited2::UPDATE_Read(tNetPacket);
};

bool CSE_ALifeTrader::interactive() const /* noexcept */ { return false; }
#ifndef MASTER_GOLD
void CSE_ALifeTrader::FillProps(LPCSTR _pref, PropItemVec& items)
{
    inherited1::FillProps(_pref, items);
    inherited2::FillProps(_pref, items);
}
#endif // #ifndef MASTER_GOLD

////////////////////////////////////////////////////////////////////////////
// CSE_ALifeCustomZone
////////////////////////////////////////////////////////////////////////////
CSE_ALifeCustomZone::CSE_ALifeCustomZone(LPCSTR caSection) : CSE_ALifeSpaceRestrictor(caSection)
{
    m_owner_id = u32(-1);
    m_maxPower = pSettings->read_if_exists<float>(caSection, "min_start_power", 1.0f);
    if (pSettings->line_exist(caSection, "hit_type"))
        m_tHitType = ALife::g_tfString2HitType(pSettings->r_string(caSection, "hit_type"));
    else
        m_tHitType = ALife::eHitTypeMax;
    m_enabled_time = 0;
    m_disabled_time = 0;
    m_start_time_shift = 0;
}

CSE_ALifeCustomZone::~CSE_ALifeCustomZone() {}
void CSE_ALifeCustomZone::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited::STATE_Read(tNetPacket, size);

    tNetPacket.r_float(m_maxPower);

    if (m_wVersion < 113)
    {
        tNetPacket.r_float();
        tNetPacket.r_u32();
    }

    if ((m_wVersion > 66) && (m_wVersion < 118))
    {
        tNetPacket.r_u32();
    }

    if (m_wVersion > 102)
        tNetPacket.r_u32(m_owner_id);

    if (m_wVersion > 105)
    {
        tNetPacket.r_u32(m_enabled_time);
        tNetPacket.r_u32(m_disabled_time);
    }
    if (m_wVersion > 106)
    {
        tNetPacket.r_u32(m_start_time_shift);
    }
}

void CSE_ALifeCustomZone::STATE_Write(NET_Packet& tNetPacket)
{
    inherited::STATE_Write(tNetPacket);
    tNetPacket.w_float(m_maxPower);
    tNetPacket.w_u32(m_owner_id);
    tNetPacket.w_u32(m_enabled_time);
    tNetPacket.w_u32(m_disabled_time);
    tNetPacket.w_u32(m_start_time_shift);
}

void CSE_ALifeCustomZone::UPDATE_Read(NET_Packet& tNetPacket) { inherited::UPDATE_Read(tNetPacket); }
void CSE_ALifeCustomZone::UPDATE_Write(NET_Packet& tNetPacket) { inherited::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeCustomZone::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited::FillProps(pref, items);
    PHelper().CreateU32(
        items, PrepareKey(pref, s_name.c_str(), "on/off mode" DELIMITER "Shift time (sec)"), &m_start_time_shift, 0, 100000);
    PHelper().CreateU32(
        items, PrepareKey(pref, s_name.c_str(), "on/off mode" DELIMITER "Enabled time (sec)"), &m_enabled_time, 0, 100000);
    PHelper().CreateU32(
        items, PrepareKey(pref, s_name.c_str(), "on/off mode" DELIMITER "Disabled time (sec)"), &m_disabled_time, 0, 100000);
}
#endif // #ifndef MASTER_GOLD

////////////////////////////////////////////////////////////////////////////
// CSE_ALifeAnomalousZone
////////////////////////////////////////////////////////////////////////////
CSE_ALifeAnomalousZone::CSE_ALifeAnomalousZone(LPCSTR caSection) : CSE_ALifeCustomZone(caSection)
{
    m_offline_interactive_radius = 30.f;
    m_artefact_spawn_count = 32;
    m_spawn_flags.set(flSpawnDestroyOnSpawn, true);
}

CSE_Abstract* CSE_ALifeAnomalousZone::init()
{
    inherited::init();
    return (base());
}

CSE_Abstract* CSE_ALifeAnomalousZone::base() { return (inherited::base()); }
const CSE_Abstract* CSE_ALifeAnomalousZone::base() const { return (inherited::base()); }
CSE_ALifeAnomalousZone::~CSE_ALifeAnomalousZone() {}
u32 CSE_ALifeAnomalousZone::ef_anomaly_type() const { return (pSettings->r_u32(name(), "ef_anomaly_type")); }
u32 CSE_ALifeAnomalousZone::ef_weapon_type() const { return (pSettings->r_u32(name(), "ef_weapon_type")); }
u32 CSE_ALifeAnomalousZone::ef_creature_type() const { return (inherited::ef_weapon_type()); }
void CSE_ALifeAnomalousZone::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited::STATE_Read(tNetPacket, size);

    if (m_wVersion > 21)
    {
        tNetPacket.r_float(m_offline_interactive_radius);
        if (m_wVersion < 113)
        {
            tNetPacket.r_float();

            shared_str temp;
            for (u16 i = 0, n = tNetPacket.r_u16(); i < n; ++i)
            {
                tNetPacket.r_stringZ(temp);

                if (m_wVersion > 26)
                    tNetPacket.r_float();
                else
                    tNetPacket.r_u32();
            }
        }
    }

    if (m_wVersion > 25)
    {
        tNetPacket.r_u16(m_artefact_spawn_count);
        tNetPacket.r_u32(m_artefact_position_offset);
    }

    if ((m_wVersion < 67) && (m_wVersion > 27))
    {
        tNetPacket.r_u32();
    }

    if ((m_wVersion > 38) && (m_wVersion < 113))
        tNetPacket.r_float();

    if ((m_wVersion > 78) && (m_wVersion < 113))
    {
        tNetPacket.r_float();
        tNetPacket.r_float();
        tNetPacket.r_float();
    }
    if ((m_wVersion == 102))
    { // fuck
        u32 dummy;
        tNetPacket.r_u32(dummy);
    }
}

void CSE_ALifeAnomalousZone::STATE_Write(NET_Packet& tNetPacket)
{
    inherited::STATE_Write(tNetPacket);
    tNetPacket.w_float(m_offline_interactive_radius);
    tNetPacket.w_u16(m_artefact_spawn_count);
    tNetPacket.w_u32(m_artefact_position_offset);
}

void CSE_ALifeAnomalousZone::UPDATE_Read(NET_Packet& tNetPacket) { inherited::UPDATE_Read(tNetPacket); }
void CSE_ALifeAnomalousZone::UPDATE_Write(NET_Packet& tNetPacket) { inherited::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeAnomalousZone::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited::FillProps(pref, items);
    PHelper().CreateFloat(
        items, PrepareKey(pref, s_name.c_str(), "offline interactive radius"), &m_offline_interactive_radius, 0.f, 100.f);
    PHelper().CreateU16(
        items, PrepareKey(pref, s_name.c_str(), "ALife" DELIMITER "Artefact spawn places count"), &m_artefact_spawn_count, 32, 256);
    PHelper().CreateFlag32(items, PrepareKey(pref, s_name.c_str(), "ALife" DELIMITER "Visible for AI"), &m_flags, flVisibleForAI);
}
#endif // #ifndef MASTER_GOLD

//////////////////////////////////////////////////////////////////////////
// SE_ALifeTorridZone
//////////////////////////////////////////////////////////////////////////
CSE_ALifeTorridZone::CSE_ALifeTorridZone(LPCSTR caSection) : CSE_ALifeCustomZone(caSection), CSE_Motion() {}
CSE_ALifeTorridZone::~CSE_ALifeTorridZone() {}
CSE_Motion* CSE_ALifeTorridZone::motion() { return (this); }
void CSE_ALifeTorridZone::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);
    CSE_Motion::motion_read(tNetPacket);
    set_editor_flag(flMotionChange);
}

void CSE_ALifeTorridZone::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    CSE_Motion::motion_write(tNetPacket);
}

void CSE_ALifeTorridZone::UPDATE_Read(NET_Packet& tNetPacket) { inherited1::UPDATE_Read(tNetPacket); }
void CSE_ALifeTorridZone::UPDATE_Write(NET_Packet& tNetPacket) { inherited1::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeTorridZone::FillProps(LPCSTR pref, PropItemVec& values)
{
    inherited1::FillProps(pref, values);
    inherited2::FillProps(pref, values);
}
#endif // #ifndef MASTER_GOLD

//////////////////////////////////////////////////////////////////////////
// CSE_ALifeZoneVisual
//////////////////////////////////////////////////////////////////////////
CSE_ALifeZoneVisual::CSE_ALifeZoneVisual(LPCSTR caSection) : CSE_ALifeAnomalousZone(caSection), CSE_Visual(caSection)
{
    if (pSettings->line_exist(caSection, "visual"))
        set_visual(pSettings->r_string(caSection, "visual"));
    //  if(pSettings->line_exist(caSection,"blast_animation"))
    //      attack_animation=pSettings->r_string(caSection,"blast_animation");
}

CSE_ALifeZoneVisual::~CSE_ALifeZoneVisual() {}
CSE_Visual* CSE_ALifeZoneVisual::visual() { return static_cast<CSE_Visual*>(this); }
void CSE_ALifeZoneVisual::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);
    visual_read(tNetPacket, m_wVersion);
    tNetPacket.r_stringZ(startup_animation);
    tNetPacket.r_stringZ(attack_animation);
}

void CSE_ALifeZoneVisual::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    visual_write(tNetPacket);
    tNetPacket.w_stringZ(startup_animation);
    tNetPacket.w_stringZ(attack_animation);
}

void CSE_ALifeZoneVisual::UPDATE_Read(NET_Packet& tNetPacket) { inherited1::UPDATE_Read(tNetPacket); }
void CSE_ALifeZoneVisual::UPDATE_Write(NET_Packet& tNetPacket) { inherited1::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeZoneVisual::FillProps(LPCSTR pref, PropItemVec& values)
{
    inherited1::FillProps(pref, values);
    inherited2::FillProps(pref, values);
    IServerEntity* abstract = smart_cast<IServerEntity*>(this);
    VERIFY(abstract);
    PHelper().CreateChoose(values, PrepareKey(pref, abstract->name(), "Attack animation"), &attack_animation,
        smSkeletonAnims, nullptr, (void*)visual_name.c_str());
}
#endif // #ifndef MASTER_GOLD
//-------------------------------------------------------------------------
////////////////////////////////////////////////////////////////////////////
// CSE_ALifeCreatureAbstract
////////////////////////////////////////////////////////////////////////////
CSE_ALifeCreatureAbstract::CSE_ALifeCreatureAbstract(LPCSTR caSection) : CSE_ALifeDynamicObjectVisual(caSection)
{
    timestamp = 0;
    flags = 0;
    s_team = s_squad = s_group = 0;
    o_model = 0.f;
    o_torso.pitch = 0.f;
    o_torso.yaw = 0.f;
    o_torso.roll = 0.f;
    fHealth = 1;
    m_bDeathIsProcessed = false;
    m_fAccuracy = 25.f;
    m_fIntelligence = 25.f;
    m_fMorale = 100.f;
    m_ef_creature_type = pSettings->r_u32(caSection, "ef_creature_type");
    m_ef_weapon_type = READ_IF_EXISTS(pSettings, r_u32, caSection, "ef_weapon_type", u32(-1));
    m_ef_detector_type = READ_IF_EXISTS(pSettings, r_u32, caSection, "ef_detector_type", u32(-1));
    m_killer_id = ALife::_OBJECT_ID(-1);
    m_game_death_time = 0;
}

CSE_ALifeCreatureAbstract::~CSE_ALifeCreatureAbstract() {}
#ifdef DEBUG
bool CSE_ALifeCreatureAbstract::match_configuration() const /* noexcept */ { return !strstr(Core.Params, "-designer"); }
#endif

u32 CSE_ALifeCreatureAbstract::ef_creature_type() const { return (m_ef_creature_type); }
u32 CSE_ALifeCreatureAbstract::ef_weapon_type() const
{
    VERIFY(m_ef_weapon_type != u32(-1));
    return (m_ef_weapon_type);
}

u32 CSE_ALifeCreatureAbstract::ef_detector_type() const
{
    VERIFY(m_ef_detector_type != u32(-1));
    return (m_ef_detector_type);
}

#ifdef XRGAME_EXPORTS
void CSE_ALifeCreatureAbstract::on_death(CSE_Abstract* killer)
{
    //VERIFY(!m_game_death_time);
    m_game_death_time = ai().get_alife() ? alife().time_manager().game_time() : Level().GetGameTime();
    fHealth = -1.f;
}
#endif // XRGAME_EXPORTS

void CSE_ALifeCreatureAbstract::STATE_Write(NET_Packet& tNetPacket)
{
    inherited::STATE_Write(tNetPacket);
    tNetPacket.w_u8(s_team);
    tNetPacket.w_u8(s_squad);
    tNetPacket.w_u8(s_group);
    tNetPacket.w_float(fHealth);
    save_data(m_dynamic_out_restrictions, tNetPacket);
    save_data(m_dynamic_in_restrictions, tNetPacket);
    tNetPacket.w_u16(get_killer_id());
    //R_ASSERT(!(get_health() > 0.0f && get_killer_id() != u16(-1)));
    tNetPacket.w_u64(m_game_death_time);
}

void CSE_ALifeCreatureAbstract::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited::STATE_Read(tNetPacket, size);
    tNetPacket.r_u8(s_team);
    tNetPacket.r_u8(s_squad);
    tNetPacket.r_u8(s_group);
    if (m_wVersion > 18)
        tNetPacket.r_float(fHealth);

    if (m_wVersion < 115)
        fHealth /= 100.0f;

    if (m_wVersion < 32)
        visual_read(tNetPacket, m_wVersion);
    o_model = o_torso.yaw;

    if (m_wVersion > 87)
    {
        load_data(m_dynamic_out_restrictions, tNetPacket);
        load_data(m_dynamic_in_restrictions, tNetPacket);
    }
    if (m_wVersion > 94)
        set_killer_id(tNetPacket.r_u16());

    o_torso.pitch = o_Angle.x;
    o_torso.yaw = o_Angle.y;

    if (m_wVersion > 115)
        tNetPacket.r_u64(m_game_death_time);
}

void CSE_ALifeCreatureAbstract::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited::UPDATE_Write(tNetPacket);

    tNetPacket.w_float(fHealth);

    tNetPacket.w_u32(timestamp);
    tNetPacket.w_u8(flags);
    tNetPacket.w_vec3(o_Position);
    tNetPacket.w_float /*w_angle8*/ (o_model);
    tNetPacket.w_float /*w_angle8*/ (o_torso.yaw);
    tNetPacket.w_float /*w_angle8*/ (o_torso.pitch);
    tNetPacket.w_float /*w_angle8*/ (o_torso.roll);
    tNetPacket.w_u8(s_team);
    tNetPacket.w_u8(s_squad);
    tNetPacket.w_u8(s_group);
};

void CSE_ALifeCreatureAbstract::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited::UPDATE_Read(tNetPacket);

    tNetPacket.r_float(fHealth);

    tNetPacket.r_u32(timestamp);
    tNetPacket.r_u8(flags);
    tNetPacket.r_vec3(o_Position);
    tNetPacket.r_float /*r_angle8*/ (o_model);
    tNetPacket.r_float /*r_angle8*/ (o_torso.yaw);
    tNetPacket.r_float /*r_angle8*/ (o_torso.pitch);
    tNetPacket.r_float /*r_angle8*/ (o_torso.roll);

    tNetPacket.r_u8(s_team);
    tNetPacket.r_u8(s_squad);
    tNetPacket.r_u8(s_group);
};

u8 CSE_ALifeCreatureAbstract::g_team() { return s_team; }
u8 CSE_ALifeCreatureAbstract::g_squad() { return s_squad; }
u8 CSE_ALifeCreatureAbstract::g_group() { return s_group; }
#ifndef MASTER_GOLD
void CSE_ALifeCreatureAbstract::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited::FillProps(pref, items);
    PHelper().CreateU8(items, PrepareKey(pref, s_name.c_str(), "Team"), &s_team, 0, 64, 1);
    PHelper().CreateU8(items, PrepareKey(pref, s_name.c_str(), "Squad"), &s_squad, 0, 64, 1);
    PHelper().CreateU8(items, PrepareKey(pref, s_name.c_str(), "Group"), &s_group, 0, 64, 1);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Health"), &fHealth, 0, 2, 5);
}
#endif // #ifndef MASTER_GOLD

bool CSE_ALifeCreatureAbstract::used_ai_locations() const /* noexcept */ { return true; }
bool CSE_ALifeCreatureAbstract::can_switch_online() const /* noexcept */ { return inherited::can_switch_online(); }
bool CSE_ALifeCreatureAbstract::can_switch_offline() const /* noexcept */
{
    return (inherited::can_switch_offline() && (get_health() > 0.f));
}

void CSE_ALifeCreatureAbstract::set_health(float const health_value)
{
    VERIFY(!((get_killer_id() != u16(-1)) && (health_value > 0.f)));
    fHealth = health_value;
}

void CSE_ALifeCreatureAbstract::set_killer_id(ALife::_OBJECT_ID const killer_id) { m_killer_id = killer_id; }
////////////////////////////////////////////////////////////////////////////
// CSE_ALifeMonsterAbstract
////////////////////////////////////////////////////////////////////////////
CSE_ALifeMonsterAbstract::CSE_ALifeMonsterAbstract(LPCSTR caSection)
    : CSE_ALifeCreatureAbstract(caSection), CSE_ALifeSchedulable(caSection)
{
    m_group_id = 0xffff;

    m_tNextGraphID = m_tGraphID;
    m_tPrevGraphID = m_tGraphID;
    m_fCurSpeed = 0.0f;
    m_fDistanceFromPoint = 0.0f;
    m_fDistanceToPoint = 0.0f;
    m_fGoingSpeed = pSettings->r_float(caSection, "going_speed");
    m_fCurrentLevelGoingSpeed =
        READ_IF_EXISTS(pSettings, r_float, caSection, "current_level_going_speed", m_fGoingSpeed);

    setup_location_types(m_tpaTerrain, pSettings, pSettings->r_string(caSection, "terrain"));

    m_fMaxHealthValue = pSettings->r_float(caSection, "MaxHealthValue");
    if (pSettings->line_exist(caSection, "hit_power"))
    {
        m_fHitPower = pSettings->r_float(caSection, "hit_power");
        m_tHitType = ALife::g_tfString2HitType(pSettings->r_string(caSection, "hit_type"));
    }
    else
    {
        m_fHitPower = 0;
        m_tHitType = ALife::eHitTypeMax;
    }

    {
        string64 S;
        m_fpImmunityFactors.resize(ALife::eHitTypeMax);
        svector<float, ALife::eHitTypeMax>::iterator B = m_fpImmunityFactors.begin(), I = B;
        svector<float, ALife::eHitTypeMax>::iterator E = m_fpImmunityFactors.end();

        LPCSTR imm_section = caSection;
        if (pSettings->line_exist(caSection, "immunities_sect"))
            imm_section = pSettings->r_string(caSection, "immunities_sect");
        for (; I != E; ++I)
        {
            xr_strcpy(S, ALife::g_cafHitType2String(ALife::EHitType(I - B)));
            xr_strcat(S, "_immunity");
            *I = READ_IF_EXISTS(pSettings, r_float, imm_section, S, 1.f);
        }
    }

    if (pSettings->line_exist(caSection, "retreat_threshold"))
        m_fRetreatThreshold = pSettings->r_float(caSection, "retreat_threshold");
    else
        m_fRetreatThreshold = 0.2f;

    m_fEyeRange = pSettings->r_float(caSection, "eye_range");

    m_tpBestDetector = this;

    m_brain = nullptr;
    m_smart_terrain_id = 0xffff;
    m_task_reached = false;

    m_rank = (pSettings->line_exist(caSection, "rank")) ? pSettings->r_s32(caSection, "rank") : 0;

#ifdef XRGAME_EXPORTS
    m_stay_after_death_time_interval =
        generate_time(1, 1, 1, pSettings->r_u32("monsters_common", "stay_after_death_time_interval"), 0, 0);
#endif // XRGAME_EXPORTS
}

CSE_ALifeMonsterAbstract::~CSE_ALifeMonsterAbstract() { xr_delete(m_brain); }
CALifeMonsterBrain* CSE_ALifeMonsterAbstract::create_brain() { return (xr_new<CALifeMonsterBrain>(this)); }
CSE_Abstract* CSE_ALifeMonsterAbstract::init()
{
    inherited1::init();
    inherited2::init();

    if (spawn_ini().section_exist("alife") && spawn_ini().line_exist("alife", "terrain"))
        setup_location_types(m_tpaTerrain, &spawn_ini(), spawn_ini().r_string("alife", "terrain"));

    m_brain = create_brain();

    return (base());
}

CSE_Abstract* CSE_ALifeMonsterAbstract::base() { return (inherited1::base()); }
u32 CSE_ALifeMonsterAbstract::ef_creature_type() const { return (inherited1::ef_creature_type()); }
u32 CSE_ALifeMonsterAbstract::ef_weapon_type() const { return (inherited1::ef_weapon_type()); }
u32 CSE_ALifeMonsterAbstract::ef_detector_type() const { return (inherited1::ef_detector_type()); }
const CSE_Abstract* CSE_ALifeMonsterAbstract::base() const { return (inherited1::base()); }
void CSE_ALifeMonsterAbstract::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    tNetPacket.w_stringZ(m_out_space_restrictors);
    tNetPacket.w_stringZ(m_in_space_restrictors);
    tNetPacket.w_u16(m_smart_terrain_id);

    if (tNetPacket.inistream)
        tNetPacket.w_u16((m_task_reached) ? 1 : 0);
    else
        tNetPacket.w(&m_task_reached, sizeof(m_task_reached));
}

void CSE_ALifeMonsterAbstract::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);
    if (m_wVersion > 72)
    {
        tNetPacket.r_stringZ(m_out_space_restrictors);
        if (m_wVersion > 73)
            tNetPacket.r_stringZ(m_in_space_restrictors);
    }

    if (m_wVersion > 111)
        tNetPacket.r_u16(m_smart_terrain_id);

    if (m_wVersion > 113)
    {
        if (tNetPacket.inistream)
        {
            u16 tmp;
            tNetPacket.r_u16(tmp);
            m_task_reached = (tmp != 0);
        }
        else
            tNetPacket.r(&m_task_reached, sizeof(m_task_reached));
    }
}

void CSE_ALifeMonsterAbstract::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Write(tNetPacket);

    tNetPacket.w_u16(m_tNextGraphID);
    tNetPacket.w_u16(m_tPrevGraphID);
    tNetPacket.w_float(m_fDistanceFromPoint);
    tNetPacket.w_float(m_fDistanceToPoint);
};

void CSE_ALifeMonsterAbstract::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Read(tNetPacket);

    tNetPacket.r_u16(m_tNextGraphID);
    tNetPacket.r_u16(m_tPrevGraphID);
    tNetPacket.r_float(m_fDistanceFromPoint);
    tNetPacket.r_float(m_fDistanceToPoint);
};

#ifndef MASTER_GOLD
void CSE_ALifeMonsterAbstract::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited1::FillProps(pref, items);

    PHelper().CreateFlag32(items, PrepareKey(pref, s_name.c_str(), "ALife" DELIMITER "No move in offline"), &m_flags, flOfflineNoMove);
    PHelper().CreateFlag32(items, PrepareKey(pref, s_name.c_str(), "Use smart terrain tasks"), &m_flags, flUseSmartTerrains);

    if (pSettings->line_exist(s_name, "SpaceRestrictionSection"))
    {
        LPCSTR gcs = pSettings->r_string(s_name, "SpaceRestrictionSection");
        PHelper().CreateChoose(items, PrepareKey(pref, s_name.c_str(), "out space restrictions"), &m_out_space_restrictors,
            smSpawnItem, nullptr, (void*)gcs, 16);
        PHelper().CreateChoose(items, PrepareKey(pref, s_name.c_str(), "in space restrictions"), &m_in_space_restrictors,
            smSpawnItem, nullptr, (void*)gcs, 16);
    }
}
#endif // #ifndef MASTER_GOLD

bool CSE_ALifeMonsterAbstract::need_update(CSE_ALifeDynamicObject* object)
{
    return (CSE_ALifeSchedulable::need_update(object) && (get_health() > EPS_L));
}
#ifdef XRGAME_EXPORTS
void CSE_ALifeMonsterAbstract::kill()
{
    if (m_group_id != 0xffff)
    {
        // See CALifeGroupRegistry::object(id, no_assert): the reference-returning overload
        // dereferences end() in release builds when the squad is already gone.
        if (CSE_ALifeOnlineOfflineGroup* group = ai().alife().groups().object(m_group_id, true))
            group->unregister_member(ID);
        else
        {
            Msg("! [GW] kill: object [%s] id=%u refers to squad %u which no longer exists, membership cleared",
                name_replace(), u32(ID), u32(m_group_id));
            m_group_id = 0xffff;
        }
    }
    set_health(0.f);
}
bool CSE_ALifeMonsterAbstract::has_detector()
{
    OBJECT_IT I = this->children.begin();
    OBJECT_IT E = this->children.end();
    for (; I != E; ++I)
    {
        CSE_ALifeItemDetector* detector = smart_cast<CSE_ALifeItemDetector*>(ai().alife().objects().object(*I));
        if (detector)
            return true;
    };
    return false;
}

#endif // #ifdef XRGAME_EXPORTS

////////////////////////////////////////////////////////////////////////////
// CSE_ALifeCreatureActor
////////////////////////////////////////////////////////////////////////////

CSE_ALifeCreatureActor::CSE_ALifeCreatureActor(LPCSTR caSection)
    : CSE_ALifeCreatureAbstract(caSection), CSE_ALifeTraderAbstract(caSection), CSE_PHSkeleton(caSection)
{
    if (pSettings->section_exist(caSection) && pSettings->line_exist(caSection, "visual"))
        set_visual(pSettings->r_string(caSection, "visual"));
    m_u16NumItems = 0;
    //  fArmor                      = 0.f;
    fRadiation = 0.f;
    accel.set(0.f, 0.f, 0.f);
    velocity.set(0.f, 0.f, 0.f);
    m_holderID = u16(-1);
    mstate = 0;
}

CSE_ALifeCreatureActor::~CSE_ALifeCreatureActor() {}
#ifdef DEBUG
bool CSE_ALifeCreatureActor::match_configuration() const /* noexcept */ { return true; }
#endif

CSE_Abstract* CSE_ALifeCreatureActor::init()
{
    inherited1::init();
    inherited2::init();
    return (inherited1::base());
}

CSE_Abstract* CSE_ALifeCreatureActor::base() { return (inherited1::base()); }
const CSE_Abstract* CSE_ALifeCreatureActor::base() const { return (inherited1::base()); }
void CSE_ALifeCreatureActor::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    if (m_wVersion < 21)
    {
        CSE_ALifeDynamicObject::STATE_Read(tNetPacket, size);
        tNetPacket.r_u8(s_team);
        tNetPacket.r_u8(s_squad);
        tNetPacket.r_u8(s_group);
        if (m_wVersion > 18)
            set_health(tNetPacket.r_float());
        if (m_wVersion >= 3)
            visual_read(tNetPacket, m_wVersion);
    }
    else
    {
        inherited1::STATE_Read(tNetPacket, size);
        inherited2::STATE_Read(tNetPacket, size);
        if (m_wVersion < 32)
            visual_read(tNetPacket, m_wVersion);
    }
    if (m_wVersion > 91)
    {
        inherited3::STATE_Read(tNetPacket, size);
    }
    if (m_wVersion > 88)
    {
        m_holderID = tNetPacket.r_u16();
    }
};

void CSE_ALifeCreatureActor::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    inherited2::STATE_Write(tNetPacket);
    inherited3::STATE_Write(tNetPacket);
    tNetPacket.w_u16(m_holderID);
};

void CSE_ALifeCreatureActor::load(NET_Packet& tNetPacket)
{
    inherited1::load(tNetPacket);
    inherited3::load(tNetPacket);
    m_holderID = tNetPacket.r_u16();
}

BOOL CSE_ALifeCreatureActor::Net_Relevant()
{
    return TRUE; // this is a big question ;)
}

void CSE_ALifeCreatureActor::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Read(tNetPacket);
    inherited2::UPDATE_Read(tNetPacket);
    tNetPacket.r_u16(mstate);
    tNetPacket.r_sdir(accel);
    tNetPacket.r_sdir(velocity);
    tNetPacket.r_float(fRadiation);
    tNetPacket.r_u8(weapon);
    ////////////////////////////////////////////////////
    tNetPacket.r_u16(m_u16NumItems);

    if (!m_u16NumItems)
        return;

    if (m_u16NumItems == 1)
    {
        tNetPacket.r_u8(*((u8*)&(m_AliveState.enabled)));

        tNetPacket.r_vec3(m_AliveState.angular_vel);
        tNetPacket.r_vec3(m_AliveState.linear_vel);

        tNetPacket.r_vec3(m_AliveState.force);
        tNetPacket.r_vec3(m_AliveState.torque);

        tNetPacket.r_vec3(m_AliveState.position);

        tNetPacket.r_float(m_AliveState.quaternion.x);
        tNetPacket.r_float(m_AliveState.quaternion.y);
        tNetPacket.r_float(m_AliveState.quaternion.z);
        tNetPacket.r_float(m_AliveState.quaternion.w);

        return;
    }
    ////////////// Import dead body ////////////////////
    Msg("A mi ni hera tut ne chitaem (m_u16NumItems == %d)", m_u16NumItems);
    {
        m_BoneDataSize = tNetPacket.r_u8();
        u32 BodyDataSize = 24 + m_BoneDataSize * m_u16NumItems;
        tNetPacket.r(m_DeadBodyData, BodyDataSize);
    }
};
void CSE_ALifeCreatureActor::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Write(tNetPacket);
    inherited2::UPDATE_Write(tNetPacket);
    tNetPacket.w_u16(mstate);
    tNetPacket.w_sdir(accel);
    tNetPacket.w_sdir(velocity);
    tNetPacket.w_float(fRadiation);
    tNetPacket.w_u8(weapon);
    ////////////////////////////////////////////////////
    tNetPacket.w_u16(m_u16NumItems);
    if (!m_u16NumItems)
        return;

    if (m_u16NumItems == 1)
    {
        tNetPacket.w_u8(m_AliveState.enabled);

        tNetPacket.w_vec3(m_AliveState.angular_vel);
        tNetPacket.w_vec3(m_AliveState.linear_vel);

        tNetPacket.w_vec3(m_AliveState.force);
        tNetPacket.w_vec3(m_AliveState.torque);

        tNetPacket.w_vec3(m_AliveState.position);

        tNetPacket.w_float(m_AliveState.quaternion.x);
        tNetPacket.w_float(m_AliveState.quaternion.y);
        tNetPacket.w_float(m_AliveState.quaternion.z);
        tNetPacket.w_float(m_AliveState.quaternion.w);

        return;
    }
    ////////////// Export dead body ////////////////////
    {
        tNetPacket.w_u8(m_BoneDataSize);
        u32 BodyDataSize = 24 + m_BoneDataSize * m_u16NumItems;
        tNetPacket.w(m_DeadBodyData, BodyDataSize);
    }
}

#ifndef MASTER_GOLD
void CSE_ALifeCreatureActor::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited1::FillProps(pref, items);
    inherited2::FillProps(pref, items);
}
#endif // #ifndef MASTER_GOLD

#ifdef XRGAME_EXPORTS
void CSE_ALifeCreatureActor::spawn_supplies()
{
    inherited1::spawn_supplies();
    inherited2::spawn_supplies();
}
#endif

////////////////////////////////////////////////////////////////////////////
// CSE_ALifeCreatureCrow
////////////////////////////////////////////////////////////////////////////
CSE_ALifeCreatureCrow::CSE_ALifeCreatureCrow(LPCSTR caSection) : CSE_ALifeCreatureAbstract(caSection)
{
    if (pSettings->section_exist(caSection) && pSettings->line_exist(caSection, "visual"))
        set_visual(pSettings->r_string(caSection, "visual"));
    m_flags.set(flUseSwitches, false);
    m_flags.set(flSwitchOffline, false);
}

CSE_ALifeCreatureCrow::~CSE_ALifeCreatureCrow() {}
void CSE_ALifeCreatureCrow::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    if (m_wVersion > 20)
    {
        inherited::STATE_Read(tNetPacket, size);
        if (m_wVersion < 32)
            visual_read(tNetPacket, m_wVersion);
    }
}

void CSE_ALifeCreatureCrow::STATE_Write(NET_Packet& tNetPacket) { inherited::STATE_Write(tNetPacket); }
void CSE_ALifeCreatureCrow::UPDATE_Read(NET_Packet& tNetPacket) { inherited::UPDATE_Read(tNetPacket); }
void CSE_ALifeCreatureCrow::UPDATE_Write(NET_Packet& tNetPacket) { inherited::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeCreatureCrow::FillProps(LPCSTR pref, PropItemVec& values) { inherited::FillProps(pref, values); }
#endif

bool CSE_ALifeCreatureCrow::used_ai_locations() const /* noexcept */ { return false; }
////////////////////////////////////////////////////////////////////////////
// CSE_ALifeCreaturePhantom
////////////////////////////////////////////////////////////////////////////
CSE_ALifeCreaturePhantom::CSE_ALifeCreaturePhantom(LPCSTR caSection) : CSE_ALifeCreatureAbstract(caSection)
{
    if (pSettings->section_exist(caSection) && pSettings->line_exist(caSection, "visual"))
        set_visual(pSettings->r_string(caSection, "visual"));
    m_flags.set(flUseSwitches, false);
    m_flags.set(flSwitchOffline, false);
}

CSE_ALifeCreaturePhantom::~CSE_ALifeCreaturePhantom() {}
void CSE_ALifeCreaturePhantom::STATE_Read(NET_Packet& tNetPacket, u16 size) { inherited::STATE_Read(tNetPacket, size); }
void CSE_ALifeCreaturePhantom::STATE_Write(NET_Packet& tNetPacket) { inherited::STATE_Write(tNetPacket); }
void CSE_ALifeCreaturePhantom::UPDATE_Read(NET_Packet& tNetPacket) { inherited::UPDATE_Read(tNetPacket); }
void CSE_ALifeCreaturePhantom::UPDATE_Write(NET_Packet& tNetPacket) { inherited::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeCreaturePhantom::FillProps(LPCSTR pref, PropItemVec& values) { inherited::FillProps(pref, values); }
#endif

bool CSE_ALifeCreaturePhantom::used_ai_locations() const /* noexcept */ { return false; }
////////////////////////////////////////////////////////////////////////////
// CSE_ALifeMonsterRat
////////////////////////////////////////////////////////////////////////////
CSE_ALifeMonsterRat::CSE_ALifeMonsterRat(LPCSTR caSection)
    : CSE_ALifeMonsterAbstract(caSection), CSE_ALifeInventoryItem(caSection)
{
    if (pSettings->section_exist(caSection) && pSettings->line_exist(caSection, "visual"))
        set_visual(pSettings->r_string(caSection, "visual"));
    // personal charactersitics
    fEyeFov = 120;
    fEyeRange = 10;
    set_health(5); // fHealth                       = 5;
    fMinSpeed = .5;
    fMaxSpeed = 1.5;
    fAttackSpeed = 4.0;
    fMaxPursuitRadius = 100;
    fMaxHomeRadius = 10;
    // morale
    fMoraleSuccessAttackQuant = 20;
    fMoraleDeathQuant = -10;
    fMoraleFearQuant = -20;
    fMoraleRestoreQuant = 10;
    u16MoraleRestoreTimeInterval = 3000;
    fMoraleMinValue = 0;
    fMoraleMaxValue = 100;
    fMoraleNormalValue = 66;
    // attack
    fHitPower = 10.0;
    u16HitInterval = 1500;
    fAttackDistance = 0.7f;
    fAttackAngle = 45;
    fAttackSuccessProbability = 0.5f;
}

CSE_ALifeMonsterRat::~CSE_ALifeMonsterRat() {}
void CSE_ALifeMonsterRat::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);
    tNetPacket.r_float(fEyeFov);
    tNetPacket.r_float(fEyeRange);
    if (m_wVersion <= 5)
        set_health(tNetPacket.r_float());

    tNetPacket.r_float(fMinSpeed);
    tNetPacket.r_float(fMaxSpeed);
    tNetPacket.r_float(fAttackSpeed);
    tNetPacket.r_float(fMaxPursuitRadius);
    tNetPacket.r_float(fMaxHomeRadius);
    // morale
    tNetPacket.r_float(fMoraleSuccessAttackQuant);
    tNetPacket.r_float(fMoraleDeathQuant);
    tNetPacket.r_float(fMoraleFearQuant);
    tNetPacket.r_float(fMoraleRestoreQuant);
    tNetPacket.r_u16(u16MoraleRestoreTimeInterval);
    tNetPacket.r_float(fMoraleMinValue);
    tNetPacket.r_float(fMoraleMaxValue);
    tNetPacket.r_float(fMoraleNormalValue);
    // attack
    tNetPacket.r_float(fHitPower);
    tNetPacket.r_u16(u16HitInterval);
    tNetPacket.r_float(fAttackDistance);
    tNetPacket.r_float(fAttackAngle);
    tNetPacket.r_float(fAttackSuccessProbability);
    inherited2::STATE_Read(tNetPacket, size);
}

void CSE_ALifeMonsterRat::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    tNetPacket.w_float(fEyeFov);
    tNetPacket.w_float(fEyeRange);
    tNetPacket.w_float(fMinSpeed);
    tNetPacket.w_float(fMaxSpeed);
    tNetPacket.w_float(fAttackSpeed);
    tNetPacket.w_float(fMaxPursuitRadius);
    tNetPacket.w_float(fMaxHomeRadius);
    // morale
    tNetPacket.w_float(fMoraleSuccessAttackQuant);
    tNetPacket.w_float(fMoraleDeathQuant);
    tNetPacket.w_float(fMoraleFearQuant);
    tNetPacket.w_float(fMoraleRestoreQuant);
    tNetPacket.w_u16(u16MoraleRestoreTimeInterval);
    tNetPacket.w_float(fMoraleMinValue);
    tNetPacket.w_float(fMoraleMaxValue);
    tNetPacket.w_float(fMoraleNormalValue);
    // attack
    tNetPacket.w_float(fHitPower);
    tNetPacket.w_u16(u16HitInterval);
    tNetPacket.w_float(fAttackDistance);
    tNetPacket.w_float(fAttackAngle);
    tNetPacket.w_float(fAttackSuccessProbability);
    inherited2::STATE_Write(tNetPacket);
}

void CSE_ALifeMonsterRat::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Read(tNetPacket);
    inherited2::UPDATE_Read(tNetPacket);
}

void CSE_ALifeMonsterRat::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Write(tNetPacket);
    inherited2::UPDATE_Write(tNetPacket);
}

CSE_Abstract* CSE_ALifeMonsterRat::init()
{
    inherited1::init();
    inherited2::init();
    return (base());
}

CSE_Abstract* CSE_ALifeMonsterRat::base() { return (inherited1::base()); }
const CSE_Abstract* CSE_ALifeMonsterRat::base() const { return (inherited1::base()); }
#ifndef MASTER_GOLD
void CSE_ALifeMonsterRat::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited1::FillProps(pref, items);
    inherited2::FillProps(pref, items);
    // personal characteristics
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Field of view"), &fEyeFov, 0, 170, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Eye range"), &fEyeRange, 0, 300, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Minimum speed"), &fMinSpeed, 0, 10, 0.1f);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Maximum speed"), &fMaxSpeed, 0, 10, 0.1f);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Attack speed"), &fAttackSpeed, 0, 10, 0.1f);
    PHelper().CreateFloat(
        items, PrepareKey(pref, s_name.c_str(), "Personal", "Pursuit distance"), &fMaxPursuitRadius, 0, 300, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Home distance"), &fMaxHomeRadius, 0, 300, 10);
    // morale
    PHelper().CreateFloat(
        items, PrepareKey(pref, s_name.c_str(), "Morale", "Success attack quant"), &fMoraleSuccessAttackQuant, -100, 100, 5);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Morale", "Death quant"), &fMoraleDeathQuant, -100, 100, 5);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Morale", "Fear quant"), &fMoraleFearQuant, -100, 100, 5);
    PHelper().CreateFloat(
        items, PrepareKey(pref, s_name.c_str(), "Morale", "Restore quant"), &fMoraleRestoreQuant, -100, 100, 5);
    PHelper().CreateU16(items, PrepareKey(pref, s_name.c_str(), "Morale", "Restore time interval"),
        &u16MoraleRestoreTimeInterval, 0, 65535, 500);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Morale", "Minimum value"), &fMoraleMinValue, -100, 100, 5);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Morale", "Maximum value"), &fMoraleMaxValue, -100, 100, 5);
    PHelper().CreateFloat(
        items, PrepareKey(pref, s_name.c_str(), "Morale", "Normal value"), &fMoraleNormalValue, -100, 100, 5);
    // attack
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Attack", "Hit power"), &fHitPower, 0, 200, 5);
    PHelper().CreateU16(items, PrepareKey(pref, s_name.c_str(), "Attack", "Hit interval"), &u16HitInterval, 0, 65535, 500);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Attack", "Distance"), &fAttackDistance, 0, 300, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Attack", "Maximum angle"), &fAttackAngle, 0, 180, 10);
    PHelper().CreateFloat(
        items, PrepareKey(pref, s_name.c_str(), "Attack", "Success probability"), &fAttackSuccessProbability, 0, 100, 1);
}
#endif // #ifndef MASTER_GOLD

bool CSE_ALifeMonsterRat::bfUseful() { return (!smart_cast<CSE_ALifeGroupAbstract*>(this) && (get_health() <= EPS_L)); }
////////////////////////////////////////////////////////////////////////////
// CSE_ALifeMonsterZombie
////////////////////////////////////////////////////////////////////////////
CSE_ALifeMonsterZombie::CSE_ALifeMonsterZombie(LPCSTR caSection) : CSE_ALifeMonsterAbstract(caSection)
{
    if (pSettings->section_exist(caSection) && pSettings->line_exist(caSection, "visual"))
        set_visual(pSettings->r_string(caSection, "visual"));
    // personal charactersitics
    fEyeFov = 120;
    fEyeRange = 30;
    set_health(200); // fHealth                       = 200;
    fMinSpeed = 1.5;
    fMaxSpeed = 1.75;
    fAttackSpeed = 2.0;
    fMaxPursuitRadius = 100;
    fMaxHomeRadius = 30;
    // attack
    fHitPower = 20.0;
    u16HitInterval = 1000;
    fAttackDistance = 1.0f;
    fAttackAngle = 15;
}

CSE_ALifeMonsterZombie::~CSE_ALifeMonsterZombie() {}
void CSE_ALifeMonsterZombie::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    // inherited properties
    inherited::STATE_Read(tNetPacket, size);
    // personal characteristics
    tNetPacket.r_float(fEyeFov);
    tNetPacket.r_float(fEyeRange);
    if (m_wVersion <= 5)
        set_health(tNetPacket.r_float());

    tNetPacket.r_float(fMinSpeed);
    tNetPacket.r_float(fMaxSpeed);
    tNetPacket.r_float(fAttackSpeed);
    tNetPacket.r_float(fMaxPursuitRadius);
    tNetPacket.r_float(fMaxHomeRadius);
    // attack
    tNetPacket.r_float(fHitPower);
    tNetPacket.r_u16(u16HitInterval);
    tNetPacket.r_float(fAttackDistance);
    tNetPacket.r_float(fAttackAngle);
}

void CSE_ALifeMonsterZombie::STATE_Write(NET_Packet& tNetPacket)
{
    // inherited properties
    inherited::STATE_Write(tNetPacket);
    // personal characteristics
    tNetPacket.w_float(fEyeFov);
    tNetPacket.w_float(fEyeRange);
    tNetPacket.w_float(fMinSpeed);
    tNetPacket.w_float(fMaxSpeed);
    tNetPacket.w_float(fAttackSpeed);
    tNetPacket.w_float(fMaxPursuitRadius);
    tNetPacket.w_float(fMaxHomeRadius);
    // attack
    tNetPacket.w_float(fHitPower);
    tNetPacket.w_u16(u16HitInterval);
    tNetPacket.w_float(fAttackDistance);
    tNetPacket.w_float(fAttackAngle);
}

void CSE_ALifeMonsterZombie::UPDATE_Read(NET_Packet& tNetPacket) { inherited::UPDATE_Read(tNetPacket); }
void CSE_ALifeMonsterZombie::UPDATE_Write(NET_Packet& tNetPacket) { inherited::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeMonsterZombie::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited::FillProps(pref, items);
    // personal characteristics
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Field of view"), &fEyeFov, 0, 170, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Eye range"), &fEyeRange, 0, 300, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Minimum speed"), &fMinSpeed, 0, 10, 0.1f);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Maximum speed"), &fMaxSpeed, 0, 10, 0.1f);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Attack speed"), &fAttackSpeed, 0, 10, 0.1f);
    PHelper().CreateFloat(
        items, PrepareKey(pref, s_name.c_str(), "Personal", "Pursuit distance"), &fMaxPursuitRadius, 0, 300, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Personal", "Home distance"), &fMaxHomeRadius, 0, 300, 10);
    // attack
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Attack", "Hit power"), &fHitPower, 0, 200, 5);
    PHelper().CreateU16(items, PrepareKey(pref, s_name.c_str(), "Attack", "Hit interval"), &u16HitInterval, 0, 65535, 500);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Attack", "Distance"), &fAttackDistance, 0, 300, 10);
    PHelper().CreateFloat(items, PrepareKey(pref, s_name.c_str(), "Attack", "Maximum angle"), &fAttackAngle, 0, 100, 1);
}
#endif // #ifndef MASTER_GOLD

//////////////////////////////////////////////////////////////////////////
// CSE_ALifeMonsterBase
//////////////////////////////////////////////////////////////////////////
CSE_ALifeMonsterBase::CSE_ALifeMonsterBase(LPCSTR caSection)
    : CSE_ALifeMonsterAbstract(caSection), CSE_PHSkeleton(caSection)
{
    set_visual(pSettings->r_string(caSection, "visual"));
    m_spec_object_id = 0xffff;
}

CSE_ALifeMonsterBase::~CSE_ALifeMonsterBase() {}
void CSE_ALifeMonsterBase::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);
    if (m_wVersion >= 68)
        inherited2::STATE_Read(tNetPacket, size);

    if (m_wVersion >= 109)
        tNetPacket.r_u16(m_spec_object_id);
}

void CSE_ALifeMonsterBase::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    inherited2::STATE_Write(tNetPacket);

    tNetPacket.w_u16(m_spec_object_id);
}

void CSE_ALifeMonsterBase::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Read(tNetPacket);
    inherited2::UPDATE_Read(tNetPacket);
}

void CSE_ALifeMonsterBase::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Write(tNetPacket);
    inherited2::UPDATE_Write(tNetPacket);
}

void CSE_ALifeMonsterBase::load(NET_Packet& tNetPacket)
{
    inherited1::load(tNetPacket);
    inherited2::load(tNetPacket);
}

#ifndef MASTER_GOLD
void CSE_ALifeMonsterBase::FillProps(LPCSTR pref, PropItemVec& values)
{
    inherited1::FillProps(pref, values);
    inherited2::FillProps(pref, values);
}
#endif // #ifndef MASTER_GOLD

//////////////////////////////////////////////////////////////////////////
// CSE_ALifePsyDogPhantom
//////////////////////////////////////////////////////////////////////////
CSE_ALifePsyDogPhantom::CSE_ALifePsyDogPhantom(LPCSTR caSection) : CSE_ALifeMonsterBase(caSection) {}
CSE_ALifePsyDogPhantom::~CSE_ALifePsyDogPhantom() {}
void CSE_ALifePsyDogPhantom::STATE_Read(NET_Packet& tNetPacket, u16 size) { inherited::STATE_Read(tNetPacket, size); }
void CSE_ALifePsyDogPhantom::STATE_Write(NET_Packet& tNetPacket) { inherited::STATE_Write(tNetPacket); }
void CSE_ALifePsyDogPhantom::UPDATE_Read(NET_Packet& tNetPacket) { inherited::UPDATE_Read(tNetPacket); }
void CSE_ALifePsyDogPhantom::UPDATE_Write(NET_Packet& tNetPacket) { inherited::UPDATE_Write(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifePsyDogPhantom::FillProps(LPCSTR pref, PropItemVec& values) { inherited::FillProps(pref, values); }
#endif

//////////////////////////////////////////////////////////////////////////
// CSE_ALifeHumanAbstract
//////////////////////////////////////////////////////////////////////////
CSE_ALifeHumanAbstract::CSE_ALifeHumanAbstract(LPCSTR caSection)
    : CSE_ALifeTraderAbstract(caSection), CSE_ALifeMonsterAbstract(caSection)
{
}

CSE_ALifeHumanAbstract::~CSE_ALifeHumanAbstract() {}
CALifeMonsterBrain* CSE_ALifeHumanAbstract::create_brain()
{
    m_brain = xr_new<CALifeHumanBrain>(this);
    return (m_brain);
}

CSE_Abstract* CSE_ALifeHumanAbstract::init()
{
    inherited1::init();
    inherited2::init();

    return (base());
}

CSE_Abstract* CSE_ALifeHumanAbstract::base() { return (inherited2::base()); }
const CSE_Abstract* CSE_ALifeHumanAbstract::base() const { return (inherited2::base()); }
void CSE_ALifeHumanAbstract::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    inherited2::STATE_Write(tNetPacket);
    brain().on_state_write(tNetPacket);
}

void CSE_ALifeHumanAbstract::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);
    inherited2::STATE_Read(tNetPacket, size);
    brain().on_state_read(tNetPacket);
    if ((m_wVersion >= 110) && (m_wVersion < 112))
        tNetPacket.r(&m_smart_terrain_id, sizeof(m_smart_terrain_id));
}

void CSE_ALifeHumanAbstract::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Write(tNetPacket);
    inherited2::UPDATE_Write(tNetPacket);
};

void CSE_ALifeHumanAbstract::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Read(tNetPacket);
    inherited2::UPDATE_Read(tNetPacket);

    if (m_wVersion < 110)
    {
        tNetPacket.r_u32();
        tNetPacket.r_u32();
        tNetPacket.r_u32();
    }
};

#ifndef MASTER_GOLD
void CSE_ALifeHumanAbstract::FillProps(LPCSTR pref, PropItemVec& items)
{
    inherited1::FillProps(pref, items);
    inherited2::FillProps(pref, items);
    PHelper().CreateFlag32(items, PrepareKey(pref, s_name.c_str(), "Group behaviour"), &m_flags, flGroupBehaviour);
}
#endif // #ifndef MASTER_GOLD

//////////////////////////////////////////////////////////////////////////
// CSE_ALifeHumanStalker
//////////////////////////////////////////////////////////////////////////
CSE_ALifeHumanStalker::CSE_ALifeHumanStalker(LPCSTR caSection)
    : CSE_ALifeHumanAbstract(caSection), CSE_PHSkeleton(caSection)
{
    m_trader_flags.set(eTraderFlagInfiniteAmmo, true);
    m_start_dialog = "";
}

CSE_ALifeHumanStalker::~CSE_ALifeHumanStalker() {}
void CSE_ALifeHumanStalker::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);
    inherited2::STATE_Write(tNetPacket);
}

void CSE_ALifeHumanStalker::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);

    if (m_wVersion > 67)
        inherited2::STATE_Read(tNetPacket, size);

    if ((m_wVersion > 90) && (m_wVersion < 111))
        tNetPacket.r_u8();
}

void CSE_ALifeHumanStalker::UPDATE_Write(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Write(tNetPacket);
    inherited2::UPDATE_Write(tNetPacket);
    tNetPacket.w_stringZ(m_start_dialog);
}

void CSE_ALifeHumanStalker::UPDATE_Read(NET_Packet& tNetPacket)
{
    inherited1::UPDATE_Read(tNetPacket);
    inherited2::UPDATE_Read(tNetPacket);
    tNetPacket.r_stringZ(m_start_dialog);
}

void CSE_ALifeHumanStalker::load(NET_Packet& tNetPacket)
{
    inherited1::load(tNetPacket);
    inherited2::load(tNetPacket);
}

#ifndef MASTER_GOLD
void CSE_ALifeHumanStalker::FillProps(LPCSTR pref, PropItemVec& values)
{
    inherited1::FillProps(pref, values);
    inherited2::FillProps(pref, values);
}
#endif // #ifndef MASTER_GOLD

//////////////////////////////////////////////////////////////////////////
// CSE_ALifeOnlineOfflineGroup
//////////////////////////////////////////////////////////////////////////

CSE_ALifeOnlineOfflineGroup::CSE_ALifeOnlineOfflineGroup(LPCSTR caSection)
    : CSE_ALifeDynamicObject(caSection), CSE_ALifeSchedulable(caSection)
{
}

CSE_Abstract* CSE_ALifeOnlineOfflineGroup::base() { return (this); }
const CSE_Abstract* CSE_ALifeOnlineOfflineGroup::base() const { return (this); }
CSE_Abstract* CSE_ALifeOnlineOfflineGroup::init()
{
    inherited1::init();
    inherited2::init();

#ifdef XRGAME_EXPORTS
    m_brain = xr_new<CALifeOnlineOfflineGroupBrain>(this);
#endif

    VERIFY(m_members.empty());
    m_flags.set(flUsedAI_Locations, false);

    return (this);
}

CSE_ALifeOnlineOfflineGroup::~CSE_ALifeOnlineOfflineGroup()
{
#ifdef XRGAME_EXPORTS
    while (!m_members.empty())
        unregister_member((*m_members.begin()).first);
    xr_delete(m_brain);
#endif
}
#ifdef XRGAME_EXPORTS
CALifeSmartTerrainTask* CSE_ALifeOnlineOfflineGroup::get_current_task()
{
    NODEFAULT;
#ifdef DEBUG
    return 0;
#endif // #ifdef DEBUG
}
#endif // #ifdef XRGAME_EXPORTS

void CSE_ALifeOnlineOfflineGroup::STATE_Write(NET_Packet& tNetPacket)
{
    inherited1::STATE_Write(tNetPacket);

#if 1
    tNetPacket.w_u32(m_members.size());

    MEMBERS::iterator I = m_members.begin();
    MEMBERS::iterator E = m_members.end();
    for (; I != E; ++I)
        save_data((*I).first, tNetPacket);
#endif
}

void CSE_ALifeOnlineOfflineGroup::STATE_Read(NET_Packet& tNetPacket, u16 size)
{
    inherited1::STATE_Read(tNetPacket, size);

#if 1
    u32 container_size = tNetPacket.r_u32();
    for (u32 i = 0; i < container_size; ++i)
    {
        MEMBERS::value_type pair;
        load_data(pair.first, tNetPacket);
        pair.second = nullptr;
        m_members.insert(pair);
    }
#endif
}

void CSE_ALifeOnlineOfflineGroup::UPDATE_Write(NET_Packet& tNetPacket) { inherited1::UPDATE_Write(tNetPacket); }
void CSE_ALifeOnlineOfflineGroup::UPDATE_Read(NET_Packet& tNetPacket) { inherited1::UPDATE_Read(tNetPacket); }
#ifndef MASTER_GOLD
void CSE_ALifeOnlineOfflineGroup::FillProps(LPCSTR pref, PropItemVec& values) { inherited1::FillProps(pref, values); }
#endif
