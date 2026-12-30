#include "StdAfx.h"
#include "specific_character.h"
#include "xrGame/Checker.h"
#include "xrGame/ui/UIInventoryUtilities.h"

using namespace InventoryUtilities;

extern Checker g_checker;

#include "PhraseDialog.h"

bool TryReadFactionRankVisuals(CInifile const* settings, pcstr faction, pcstr rankName, xr_vector<shared_str>& outVisuals)
{
    outVisuals.clear();

    xr_string sectionName = faction;
    sectionName.append("_visuals_");
    sectionName.append(rankName);

    if (settings->section_exist(sectionName.c_str()))
    {
        const u32 lineCount = settings->line_count(sectionName.c_str());
        for (u32 lineIdx = 0; lineIdx < lineCount; ++lineIdx)
        {
            pcstr lineName = nullptr;
            pcstr lineValue = nullptr;
            if (!settings->r_line(sectionName.c_str(), lineIdx, &lineName, &lineValue))
                continue;

            pcstr rawValue = lineValue;
            if ((!rawValue || !rawValue[0]) && lineName && lineName[0])
                rawValue = lineName;
            if (!rawValue || !rawValue[0])
                continue;

            xr_string visual = rawValue;
            _Trim(visual);
            if (!visual.empty())
                outVisuals.emplace_back(visual.c_str());
        }

        if (!outVisuals.empty())
            return true;
    }

    xr_string legacySectionName = faction;
    legacySectionName.append("_");
    legacySectionName.append(rankName);

    if (settings->section_exist(legacySectionName.c_str()) && settings->line_exist(legacySectionName.c_str(), "visuals"))
    {
        LPCSTR visuals = settings->r_string(legacySectionName.c_str(), "visuals");
        if (visuals && visuals[0])
        {
            const int itemCount = _GetItemCount(visuals);
            string128 visualItem;
            for (int idx = 0; idx < itemCount; ++idx)
            {
                if (_GetItem(visuals, idx, visualItem))
                {
                    xr_string visual = visualItem;
                    _Trim(visual);
                    if (!visual.empty())
                        outVisuals.emplace_back(visual.c_str());
                }
            }
        }
    }

    return !outVisuals.empty();
}

void CSpecificCharacter::InitXmlIdToIndex()
{
    if (!id_to_index::tag_name)
        id_to_index::tag_name = "specific_character";
    if (!id_to_index::file_str)
        id_to_index::file_str = pSettings->r_string("profiles", "specific_characters_files");
}

void CSpecificCharacter::Load(shared_str id)
{
    R_ASSERT(id.size());
    m_OwnId = id;
    inherited_shared::load_shared(m_OwnId, nullptr);
}

void CSpecificCharacter::load_shared(LPCSTR)
{
#if 0
	CTimer			timer;
	timer.Start		();
#endif
    const ITEM_DATA& item_data = *id_to_index::GetById(m_OwnId);

    CUIXml* pXML = item_data._xml;

    pXML->SetLocalRoot(pXML->GetRoot());

    // NavigateToNode(id_to_index::tag_name, item_data.pos_in_file) from the root, found once in InitInternal
    // (plans/lua_to_cpp/57-gw-eoc-next-steps.md, E1: the walk over the siblings was quadratic for ~5.5k profiles)
    XML_NODE item_node = item_data.node;
    R_ASSERT3(item_node, "specific_character id=", item_data.id.c_str());

    pXML->SetLocalRoot(item_node);

    int norandom = pXML->ReadAttribInt(item_node, "no_random", 0);
    if (1 == norandom)
        data()->m_bNoRandom = true;
    else
        data()->m_bNoRandom = false;

    int team_default = pXML->ReadAttribInt(item_node, "team_default", 0);
    if (1 == team_default)
        data()->m_bDefaultForCommunity = true;
    else
        data()->m_bDefaultForCommunity = false;

    R_ASSERT3(!(data()->m_bNoRandom && data()->m_bDefaultForCommunity),
        "cannot set 'no_random' and 'team_default' flags simultaneously, profile id", shared_str(item_data.id).c_str());

    if (pXML->NavigateToNode(pXML->GetLocalRoot(), "flags", 0))
    {
        data()->m_is_leader = pXML->ReadAttribInt("flags", 0, "is_leader") == 1;
        data()->m_not_replace_visual = pXML->ReadAttribInt("flags", 0, "not_replace_visual") == 1;
        data()->m_not_replace_money = pXML->ReadAttribInt("flags", 0, "not_replace_money") == 1;
        data()->m_not_replace_reputation = pXML->ReadAttribInt("flags", 0, "not_replace_reputation") == 1;
        data()->m_not_replace_snd_config = pXML->ReadAttribInt("flags", 0, "not_replace_snd_config") == 1;
    }

    LPCSTR start_dialog = pXML->Read("start_dialog", 0, NULL);
    if (start_dialog)
    {
        data()->m_StartDialog = start_dialog;
    }
    else
        data()->m_StartDialog = nullptr;

    int dialogs_num = pXML->GetNodesNum(pXML->GetLocalRoot(), "actor_dialog");
    data()->m_ActorDialogs.clear();
    for (int i = 0; i < dialogs_num; ++i)
    {
        shared_str dialog_name = pXML->Read(pXML->GetLocalRoot(), "actor_dialog", i, "");
        data()->m_ActorDialogs.push_back(dialog_name);
    }

    data()->m_icon_name = pXML->Read("icon", 0, "ui_npc_u_barman");

    //игровое имя персонажа
    data()->m_sGameName = pXML->Read("name", 0, "");
    data()->m_sBioText = StringTable().translate(pXML->Read("bio", 0, ""));

    data()->m_fPanic_threshold = pXML->ReadFlt("panic_threshold", 0, 0.f);
    data()->m_fHitProbabilityFactor = pXML->ReadFlt("hit_probability_factor", 0, 1.f);
    data()->m_crouch_type = pXML->ReadInt("crouch_type", 0, 0);
    data()->m_upgrade_mechanic = (pXML->ReadInt("mechanic_mode", 0, 0) == 1);

    data()->m_critical_wound_weights = pXML->Read("critical_wound_weights", 0, "1");

    data()->m_sVisual = pXML->Read("visual", 0, "");

    if (strstr(Core.Params, "-fillNpcProfiles"))
    {
        if (!Dbg.profiles[data()->m_sVisual.c_str()].exist)
        {
            NpcProfile profile;
            profile.icons.push_back(data()->m_icon_name.c_str());
            profile.exist = true;
            Dbg.profiles[data()->m_sVisual.c_str()] = profile;

        }
        else
        {
            Dbg.profiles[data()->m_sVisual.c_str()].icons.push_back(data()->m_icon_name.c_str());
        }
    }

    if (strstr(Core.Params, "-checks"))
    {
        g_checker.AddToDictLog(
            Dicts::CharacterVisuals,
            make_string("Character id: %s visual: %s", item_data.id.c_str(), data()->m_sVisual.c_str()).c_str()
        );

        string_path fn;
        xr_string path = data()->m_sVisual.c_str();
        path.append(".ogf");
        _Trim(path);
        if (!FS.exist(fn, "$game_meshes$", path.c_str()))
            g_checker.AddToCheckLog(
                Checks::UnexistModels,
                make_string("Character id: %s visual: %s", item_data.id.c_str(), path.c_str()).c_str()
            );
    }

    data()->m_sSupplySpawn = pXML->Read("supplies", 0, "");

    if (!data()->m_sSupplySpawn.empty())
    {
        xr_string& str = data()->m_sSupplySpawn;
        xr_string::size_type pos = str.find("\\n");

        while (xr_string::npos != pos)
        {
            str.replace(pos, 2, "\n");
            pos = str.find("\\n", pos + 1);
        }
    }

    data()->m_sNpcConfigSect = pXML->Read("npc_config", 0, "");
    data()->m_sound_voice_prefix = pXML->Read("snd_config", 0, "");

    data()->m_terrain_sect = pXML->Read("terrain_sect", 0, "");

    data()->m_Classes.clear();
    int classes_num = pXML->GetNodesNum(pXML->GetLocalRoot(), "class");
    for (int i = 0; i < classes_num; i++)
    {
        LPCSTR char_class = pXML->Read("class", 0, "");
        if (char_class)
        {
            char* buf_str = xr_strdup(char_class);
            xr_strlwr(buf_str);
            data()->m_Classes.push_back(buf_str);
            xr_free(buf_str);
        }
    }

    LPCSTR team = pXML->Read("community", 0, NULL);
    R_ASSERT3(team != NULL, "'community' field not fulfiled for specific character", m_OwnId.c_str());

    char* buf_str = xr_strdup(team);
    xr_strlwr(buf_str);
    data()->m_Community.set(buf_str);
    xr_free(buf_str);

    if (data()->m_Community.index() == NO_COMMUNITY_INDEX)
        xrDebug::Fatal(DEBUG_INFO, "wrong 'community' '%s' in specific character %s ", team, m_OwnId.c_str());

    // No faction editor config (an empty pSettingsFE): keep the snd_config of the profile. With the config the faction
    // voice replaces it, and a faction without snd_config gets no voice prefix, as before.
    if (!data()->m_not_replace_snd_config && pSettingsFE->section_count() != 0)
    {
        if (pSettingsFE->line_exist(team, "snd_config") && pSettingsFE->r_string(team, "snd_config") != NULL && pSettingsFE->r_string(team, "snd_config") != "")
        {
            CRandom random((u32)(CPU::QPC() & u32(-1)));

            LPCSTR snds = pSettingsFE->r_string(team, "snd_config");
            string128 snd_item;
            _GetItem(snds, ::Random.randI(0, _GetItemCount(snds)), snd_item);
            data()->m_sound_voice_prefix = snd_item;
        }
        else
            data()->m_sound_voice_prefix = "";

        if (data()->m_is_leader)
        {
            if (pSettingsFE->line_exist(team, "snd_config_leader") && pSettingsFE->r_string(team, "snd_config_leader") != NULL && pSettingsFE->r_string(team, "snd_config_leader") != "")
            {
                CRandom random((u32)(CPU::QPC() & u32(-1)));

                LPCSTR snds = pSettingsFE->r_string(team, "snd_config_leader");
                string128 snd_item;
                _GetItem(snds, ::Random.randI(0, _GetItemCount(snds)), snd_item);
                data()->m_sound_voice_prefix = snd_item;
            }
            else
                data()->m_sound_voice_prefix = "";
        }
    }

    data()->m_Rank = pXML->ReadInt("rank", 0, NO_RANK);
    R_ASSERT3(data()->m_Rank != NO_RANK, "'rank' field not fulfiled for specific character", m_OwnId.c_str());
    data()->m_Reputation = pXML->ReadInt("reputation", 0, NO_REPUTATION);
    R_ASSERT3(
        data()->m_Reputation != NO_REPUTATION, "'reputation' field not fulfiled for specific character", m_OwnId.c_str());

    if (pXML->NavigateToNode(pXML->GetLocalRoot(), "money", 0))
    {
        MoneyDef().min_money = pXML->ReadAttribInt("money", 0, "min");
        MoneyDef().max_money = pXML->ReadAttribInt("money", 0, "max");
        MoneyDef().inf_money = !!pXML->ReadAttribInt("money", 0, "infinitive");
        MoneyDef().max_money = _max(MoneyDef().max_money, MoneyDef().min_money); // :)
    }
    else
    {
        MoneyDef().min_money = 0;
        MoneyDef().max_money = 0;
        MoneyDef().inf_money = false;
    }

    xr_string full_section_id = team;
    xr_string rank_name = GetRankAsTextId(data()->m_Rank);
    full_section_id.append("_");
    full_section_id.append(rank_name);
    _Trim(full_section_id);
    if (!data()->m_not_replace_visual)
    {
        bool visual_overridden = false;
        if (data()->m_is_leader && pSettingsFE->section_exist(team) && pSettingsFE->line_exist(team, "visual_leader"))
        {
            LPCSTR visuals = pSettingsFE->r_string(team, "visual_leader");
            if (visuals && visuals[0] != '\0')
            {
                string128 visual_item;
                int rand = ::Random.randI(0, _GetItemCount(visuals));
                _GetItem(visuals, rand, visual_item);
                data()->m_sVisual = visual_item;
                visual_overridden = true;
            }
        }

        xr_vector<shared_str> rankVisuals;
        if (!visual_overridden && TryReadFactionRankVisuals(pSettingsFE, team, rank_name.c_str(), rankVisuals))
        {
            const int rand = ::Random.randI(0, static_cast<int>(rankVisuals.size()));
            data()->m_sVisual = rankVisuals[rand].c_str();
        }
    }
    if (!data()->m_not_replace_money)
    {
        if (pSettingsFE->section_exist(full_section_id.c_str()) && pSettingsFE->line_exist(full_section_id.c_str(), "min_money"))
            MoneyDef().min_money = pSettingsFE->r_u32(full_section_id.c_str(), "min_money");
        if (pSettingsFE->section_exist(full_section_id.c_str()) && pSettingsFE->line_exist(full_section_id.c_str(), "max_money"))
            MoneyDef().max_money = pSettingsFE->r_u32(full_section_id.c_str(), "max_money");

        MoneyDef().max_money = _max(MoneyDef().max_money, MoneyDef().min_money);
    }
    if (!data()->m_not_replace_reputation && pSettingsFE->section_exist(full_section_id.c_str()))
    {
        const bool has_min = pSettingsFE->line_exist(full_section_id.c_str(), "min_reputation");
        const bool has_max = pSettingsFE->line_exist(full_section_id.c_str(), "max_reputation");
        if (has_min || has_max)
        {
            int rep_min = has_min ? pSettingsFE->r_s32(full_section_id.c_str(), "min_reputation")
                                  : pSettingsFE->r_s32(full_section_id.c_str(), "max_reputation");
            int rep_max = has_max ? pSettingsFE->r_s32(full_section_id.c_str(), "max_reputation") : rep_min;
            if (rep_max < rep_min) { int t = rep_min; rep_min = rep_max; rep_max = t; }
            data()->m_Reputation = (rep_min == rep_max) ? rep_min : ::Random.randI(rep_min, rep_max + 1);
        }
        else if (pSettingsFE->line_exist(full_section_id.c_str(), "reputation"))
            data()->m_Reputation = pSettingsFE->r_s32(full_section_id.c_str(), "reputation");
    }


    if (pSettingsFE->section_exist(team) && pSettingsFE->line_exist(team, "names"))
    {
        if (const char* names = pSettingsFE->r_string(team, "names"); names && *names)
            data()->m_sGameName = names;
    }

    if (data()->m_is_leader && pSettingsFE->section_exist(team) && pSettingsFE->line_exist(team, "name_leader"))
    {
        // An empty LTX override has a key but no value. Keep the profile name in that case.
        if (const char* value = pSettingsFE->r_string(team, "name_leader"); value && *value)
        {
            xr_string name(value);
            std::replace(name.begin(), name.end(), '_', ' ');
            data()->m_sGameName = name;
        }
    }

    if (pSettings->section_exist(data()->m_sVisual.c_str()))
    {
        if (pSettings->line_exist(data()->m_sVisual.c_str() , "icons"))
        {
            CRandom random((u32)(CPU::QPC() & u32(-1)));

            LPCSTR icons = pSettings->r_string(data()->m_sVisual.c_str(), "icons");
            string128 icon;
            _GetItem(icons, ::Random.randI(0, _GetItemCount(icons)), icon);
            data()->m_icon_name = icon;
        }
    }

#if 0
	Msg			("CSpecificCharacter::load_shared() takes %f milliseconds",timer.GetElapsed_sec()*1000.f);
#endif
}

LPCSTR CSpecificCharacter::Name() const { return data()->m_sGameName.c_str(); }
shared_str CSpecificCharacter::Bio() const { return data()->m_sBioText; }
const CHARACTER_COMMUNITY& CSpecificCharacter::Community() const { return data()->m_Community; }
LPCSTR CSpecificCharacter::SupplySpawn() const { return data()->m_sSupplySpawn.c_str(); }
LPCSTR CSpecificCharacter::NpcConfigSect() const { return data()->m_sNpcConfigSect.c_str(); }
LPCSTR CSpecificCharacter::sound_voice_prefix() const { return data()->m_sound_voice_prefix.c_str(); }
float CSpecificCharacter::panic_threshold() const { return data()->m_fPanic_threshold; }
float CSpecificCharacter::hit_probability_factor() const { return data()->m_fHitProbabilityFactor; }
int CSpecificCharacter::crouch_type() const { return data()->m_crouch_type; }
bool CSpecificCharacter::upgrade_mechanic() const { return data()->m_upgrade_mechanic; }
LPCSTR CSpecificCharacter::critical_wound_weights() const { return data()->m_critical_wound_weights.c_str(); }

shared_str CSpecificCharacter::terrain_sect() const { return data()->m_terrain_sect; }
CHARACTER_RANK_VALUE CSpecificCharacter::Rank() const { return data()->m_Rank; }
CHARACTER_REPUTATION_VALUE CSpecificCharacter::Reputation() const { return data()->m_Reputation; }
LPCSTR CSpecificCharacter::Visual() const { return data()->m_sVisual.c_str(); }
