#include "pch_script.h"
#include "xrUICore/UITheme.h"
#include "UIWpnParams.h"
#include "UIXmlInit.h"
#include "Level.h"
#include "game_base_space.h"
#include "xrScriptEngine/script_engine.hpp"
#include "inventory_item_object.h"
#include "UIInventoryUtilities.h"
#include "Weapon.h"
#include "UIHelper.h"

namespace
{
// A weapon may name an ammo section that does not exist (an addon wrote a wrong ammo_class): the window of the item
// skips it instead of a fatal error of the ini; one line per weapon and ammo section
bool ui_ammo_section_exists(pcstr weapon_section, const shared_str& ammo_section)
{
    if (ammo_section.size() && pSettings->section_exist(ammo_section))
        return true;
    static xr_set<shared_str> warned;
    string256 key;
    xr_sprintf(key, "%s|%s", weapon_section, ammo_section.c_str());
    if (warned.insert(shared_str(key)).second)
        Msg("! [ui] weapon %s: ammo section '%s' does not exist", weapon_section, ammo_section.c_str());
    return false;
}
} // namespace

struct SLuaWpnParams
{
    luabind::functor<float> m_functorRPM;
    luabind::functor<float> m_functorAccuracy;
    luabind::functor<float> m_functorDamage;
    luabind::functor<float> m_functorDamageMP;
    luabind::functor<float> m_functorHandling;

    SLuaWpnParams();
    ~SLuaWpnParams();
};

static SLuaWpnParams* g_lua_wpn_params = nullptr;

SLuaWpnParams::SLuaWpnParams()
{
    [[maybe_unused]] bool functor_exists;
    functor_exists = GEnv.ScriptEngine->functor("ui_wpn_params.GetRPM", m_functorRPM);
    VERIFY(functor_exists);
    functor_exists = GEnv.ScriptEngine->functor("ui_wpn_params.GetDamage", m_functorDamage);
    VERIFY(functor_exists);
    functor_exists = GEnv.ScriptEngine->functor("ui_wpn_params.GetDamageMP", m_functorDamageMP);
    VERIFY(functor_exists);
    functor_exists = GEnv.ScriptEngine->functor("ui_wpn_params.GetHandling", m_functorHandling);
    VERIFY(functor_exists);
    functor_exists = GEnv.ScriptEngine->functor("ui_wpn_params.GetAccuracy", m_functorAccuracy);
    VERIFY(functor_exists);
}

SLuaWpnParams::~SLuaWpnParams() {}

// =====================================================================

CUIWpnParams::CUIWpnParams() : CUIWindow("Weapon Params")
{
    AttachChild(&m_textAccuracy);
    AttachChild(&m_textDamage);
    AttachChild(&m_textHandling);
    AttachChild(&m_textRPM);

    AttachChild(&m_progressAccuracy);
    AttachChild(&m_progressDamage);
    AttachChild(&m_progressHandling);
    AttachChild(&m_progressRPM);
}

bool CUIWpnParams::InitFromXml(CUIXml& xml_doc)
{
    if (!xml_doc.NavigateToNode("wpn_params", 0))
        return false;

    CUIXmlInit::InitWindow(xml_doc, "wpn_params", 0, this);

    m_Prop_line = UIHelper::CreateStatic(xml_doc, "wpn_params:prop_line", this, false);

    m_icon_acc = UIHelper::CreateStatic(xml_doc, "wpn_params:static_accuracy", this, false);
    m_icon_dam = UIHelper::CreateStatic(xml_doc, "wpn_params:static_damage", this, false);
    m_icon_han = UIHelper::CreateStatic(xml_doc, "wpn_params:static_handling", this, false);
    m_icon_rpm = UIHelper::CreateStatic(xml_doc, "wpn_params:static_rpm", this, false);

    CUIXmlInit::InitStatic(xml_doc, "wpn_params:cap_accuracy", 0, &m_textAccuracy);
    CUIXmlInit::InitStatic(xml_doc, "wpn_params:cap_damage", 0, &m_textDamage);
    CUIXmlInit::InitStatic(xml_doc, "wpn_params:cap_handling", 0, &m_textHandling);
    CUIXmlInit::InitStatic(xml_doc, "wpn_params:cap_rpm", 0, &m_textRPM);

    m_progressAccuracy.InitFromXml(xml_doc, "wpn_params:progress_accuracy");
    m_progressDamage.InitFromXml(xml_doc, "wpn_params:progress_damage");
    m_progressHandling.InitFromXml(xml_doc, "wpn_params:progress_handling");
    m_progressRPM.InitFromXml(xml_doc, "wpn_params:progress_rpm");

    if (IsGameTypeSingle())
    {
        m_stAmmo = UIHelper::CreateStatic(xml_doc, "wpn_params:static_ammo", this, false);
        m_textAmmoCount = UIHelper::CreateStatic(xml_doc, "wpn_params:cap_ammo_count", this, false);
        m_textAmmoCount2 = UIHelper::CreateStatic(xml_doc, "wpn_params:cap_ammo_count2", this, false);
        m_textAmmoTypes = UIHelper::CreateStatic(xml_doc, "wpn_params:cap_ammo_types", this, false);
        m_textAmmoUsedType = UIHelper::CreateStatic(xml_doc, "wpn_params:cap_ammo_used_type", this, false);
        m_stAmmoType1 = UIHelper::CreateStatic(xml_doc, "wpn_params:static_ammo_type1", this, false);
        m_stAmmoType2 = UIHelper::CreateStatic(xml_doc, "wpn_params:static_ammo_type2", this, false);
    }
    return true;
}

void CUIConditionParams::ApplyMenuTheme(pcstr context)
{
    UITheme::Bind(m_text, "actor_menu", context, "condition_caption");
    UITheme::Bind(m_progress, "actor_menu", context, "progress_state");
}

void CUIWpnParams::ApplyMenuTheme(pcstr context)
{
    UITheme::Named(m_Prop_line, "actor_menu", "prop_line", context);
    UITheme::Named(&m_textAccuracy, "actor_menu", "cap_accuracy", context);
    UITheme::Named(&m_progressAccuracy, "actor_menu", "progress_accuracy", context);
    UITheme::Named(&m_textDamage, "actor_menu", "cap_damage", context);
    UITheme::Named(&m_progressDamage, "actor_menu", "progress_damage", context);
    UITheme::Named(&m_textHandling, "actor_menu", "cap_handling", context);
    UITheme::Named(&m_progressHandling, "actor_menu", "progress_handling", context);
    UITheme::Named(&m_textRPM, "actor_menu", "cap_rpm", context);
    UITheme::Named(&m_progressRPM, "actor_menu", "progress_rpm", context);
    if (IsGameTypeSingle())
    {
        UITheme::Named(m_textAmmoCount, "actor_menu", "cap_ammo_count", context);
        UITheme::Named(m_textAmmoCount2, "actor_menu", "cap_ammo_count2", context);
        UITheme::Named(m_textAmmoTypes, "actor_menu", "cap_ammo_types", context);
        UITheme::Named(m_textAmmoUsedType, "actor_menu", "cap_ammo_used_type", context);
    }
}

void CUIWpnParams::SetInfo(CInventoryItem* slot_wpn, CInventoryItem& cur_wpn)
{
    if (!g_lua_wpn_params)
    {
        class CResetEventCb : public CEventNotifierCallbackWithCid
        {
        public:
            CResetEventCb(CID cid) : CEventNotifierCallbackWithCid(cid) {}
            void ProcessEvent() override
            {
                xr_delete(g_lua_wpn_params);
                ai().Unsubscribe(GetCid(), CAI_Space::EVENT_SCRIPT_ENGINE_RESET);
            }
        };

        g_lua_wpn_params = xr_new<SLuaWpnParams>();
        ai().template Subscribe<CResetEventCb>(CAI_Space::EVENT_SCRIPT_ENGINE_RESET);
    }

    LPCSTR cur_section = cur_wpn.object().cNameSect().c_str();
    string2048 str_upgrades;
    str_upgrades[0] = 0;
    cur_wpn.get_upgrades_str(str_upgrades);

    float cur_rpm = iFloor(g_lua_wpn_params->m_functorRPM(cur_section, str_upgrades) * 53.0f) / 53.0f;
    float cur_accur = iFloor(g_lua_wpn_params->m_functorAccuracy(cur_section, str_upgrades) * 53.0f) / 53.0f;
    float cur_hand = iFloor(g_lua_wpn_params->m_functorHandling(cur_section, str_upgrades) * 53.0f) / 53.0f;
    float cur_damage = (GameID() == eGameIDSingle) ?
        iFloor(g_lua_wpn_params->m_functorDamage(cur_section, str_upgrades) * 53.0f) / 53.0f :
        iFloor(g_lua_wpn_params->m_functorDamageMP(cur_section, str_upgrades) * 53.0f) / 53.0f;

    float slot_rpm = cur_rpm;
    float slot_accur = cur_accur;
    float slot_hand = cur_hand;
    float slot_damage = cur_damage;

    if (slot_wpn && (slot_wpn != &cur_wpn))
    {
        LPCSTR slot_section = slot_wpn->object().cNameSect().c_str();
        str_upgrades[0] = 0;
        slot_wpn->get_upgrades_str(str_upgrades);

        slot_rpm = iFloor(g_lua_wpn_params->m_functorRPM(slot_section, str_upgrades) * 53.0f) / 53.0f;
        slot_accur = iFloor(g_lua_wpn_params->m_functorAccuracy(slot_section, str_upgrades) * 53.0f) / 53.0f;
        slot_hand = iFloor(g_lua_wpn_params->m_functorHandling(slot_section, str_upgrades) * 53.0f) / 53.0f;
        slot_damage = (GameID() == eGameIDSingle) ?
            iFloor(g_lua_wpn_params->m_functorDamage(slot_section, str_upgrades) * 53.0f) / 53.0f :
            iFloor(g_lua_wpn_params->m_functorDamageMP(slot_section, str_upgrades) * 53.0f) / 53.0f;
    }

    m_progressAccuracy.SetTwoPos(cur_accur, slot_accur);
    m_progressDamage.SetTwoPos(cur_damage, slot_damage);
    m_progressHandling.SetTwoPos(cur_hand, slot_hand);
    m_progressRPM.SetTwoPos(cur_rpm, slot_rpm);

    if (IsGameTypeSingle())
    {
        CWeapon* weapon = cur_wpn.cast_weapon();
        if (!weapon)
            return;

        int ammo_count = weapon->GetAmmoMagSize();
        int ammo_count2 = ammo_count;

        if (slot_wpn)
        {
            CWeapon* slot_weapon = slot_wpn->cast_weapon();
            if (slot_weapon)
                ammo_count2 = slot_weapon->GetAmmoMagSize();
        }

        if (m_textAmmoCount2)
        {
            if (ammo_count == ammo_count2)
                m_textAmmoCount2->SetTextColor(color_rgba(170, 170, 170, 255));
            else if (ammo_count < ammo_count2)
                m_textAmmoCount2->SetTextColor(color_rgba(255, 0, 0, 255));
            else
                m_textAmmoCount2->SetTextColor(color_rgba(0, 255, 0, 255));

            string128 str;
            xr_sprintf(str, sizeof(str), "%d", ammo_count);
            m_textAmmoCount2->SetText(str);
        }

        const auto& ammo_types = weapon->m_ammoTypes;
        if (ammo_types.empty())
            return;

        // a missing ammo section: its name and icon are not shown (ui_ammo_section_exists)
        pcstr wpn_section = cur_wpn.object().cNameSect().c_str();
        const bool ammo1_ok = ui_ammo_section_exists(wpn_section, ammo_types[0]);
        const bool ammo2_ok = ammo_types.size() > 1 && ui_ammo_section_exists(wpn_section, ammo_types[1]);

        if (m_textAmmoUsedType)
        {
            string128 str;
            xr_sprintf(str, sizeof(str), "%s", ammo1_ok ? pSettings->r_string(ammo_types[0].c_str(), "inv_name_short") : "");
            m_textAmmoUsedType->SetTextST(str);
        }

        Frect tex_rect;
        tex_rect.set(0, 0, 1, 1);
        if (m_stAmmoType1 && !ammo1_ok)
            m_stAmmoType1->SetVisible(false);
        else if (m_stAmmoType1)
        {
            m_stAmmoType1->SetShader(
                InventoryUtilities::GetEquipmentIconShaderForItemSection(ammo_types[0].c_str()));
            tex_rect.x1 = 0;
            tex_rect.y1 = 0;
            tex_rect.x2 = float(pSettings->r_u32(ammo_types[0].c_str(), "inv_grid_width") * ICON_GRID_WIDTH * 1.1);
            tex_rect.y2 = float(pSettings->r_u32(ammo_types[0].c_str(), "inv_grid_height") * ICON_GRID_HEIGHT * 1.1);
            tex_rect.rb.add(tex_rect.lt);
            m_stAmmoType1->SetTextureRect(tex_rect);
            m_stAmmoType1->TextureOn();
            m_stAmmoType1->SetStretchTexture(true);
            m_textAmmoCount->SetVisible(true);
            m_stAmmo->SetVisible(true);
            m_stAmmoType1->SetVisible(true);
            m_stAmmoType1->SetWndSize(
                Fvector2().set(tex_rect.x2 * 0.7 * UI().get_current_kx(), tex_rect.y2 * 0.7));
        }

        if (m_stAmmoType2)
        {
            if (!ammo2_ok) // one ammo type (ammo2_ok is false then) or a missing section
            {
                tex_rect.set(0, 0, 1, 1);
                m_stAmmoType2->SetVisible(false);
            }
            else
            {
                m_stAmmoType2->SetShader(
                    InventoryUtilities::GetEquipmentIconShaderForItemSection(ammo_types[1].c_str()));

                tex_rect.x1 = 0;
                tex_rect.y1 = 0;
                tex_rect.x2 = float(pSettings->r_u32(ammo_types[1].c_str(), "inv_grid_width") * ICON_GRID_WIDTH * 1.1);
                tex_rect.y2 = float(pSettings->r_u32(ammo_types[1].c_str(), "inv_grid_height") * ICON_GRID_HEIGHT * 1.1);
                tex_rect.rb.add(tex_rect.lt);

                m_stAmmoType2->SetTextureRect(tex_rect);
                m_stAmmoType2->TextureOn();
                m_stAmmoType2->SetStretchTexture(true);
                m_stAmmoType2->SetVisible(true);
                m_textAmmoCount2->SetVisible(true);
                m_stAmmo->SetVisible(true);
                m_stAmmoType2->SetWndSize(
                    Fvector2().set(tex_rect.x2 * 0.7 * UI().get_current_kx(), tex_rect.y2 * 0.7));
            }
        }

        // no item to compare with (slot_wpn is nullptr) - the item itself
        auto slot_id = (slot_wpn ? slot_wpn : &cur_wpn)->BaseSlot();
        if (slot_id == KNIFE_SLOT)
        {
            m_textAmmoTypes->SetVisible(false);
            m_textAmmoUsedType->SetVisible(false);
            m_stAmmoType1->SetVisible(false);
            m_stAmmoType2->SetVisible(false);
            m_textAmmoCount->SetVisible(false);
            m_textAmmoCount2->SetVisible(false);
            m_stAmmo->SetVisible(false);
        }
    }
}

bool CUIWpnParams::Check(const shared_str& wpn_section)
{
    if (pSettings->line_exist(wpn_section, "fire_dispersion_base"))
    {
        //Alundaio: Most likely a fake weapon or melee weapon
        if (pSettings->line_exist(wpn_section, "ammo_mag_size"))
            if (pSettings->r_u32(wpn_section, "ammo_mag_size") == 0)
                return false;

		if (0 == xr_strcmp(pSettings->r_string(wpn_section,"class"), "WP_KNIFE"))
			return false;
        if (0 == xr_strcmp(wpn_section, "wpn_addon_silencer"))
            return false;
        if (0 == xr_strcmp(wpn_section, "wpn_binoc"))
            return false;
        if (0 == xr_strcmp(wpn_section, "mp_wpn_binoc"))
            return false;

        return true;
    }
    return false;
}

// -------------------------------------------------------------------------------------------------

CUIConditionParams::CUIConditionParams()
    : CUIWindow("Condition Params"), m_text("Text")
{
    AttachChild(&m_progress);
    AttachChild(&m_text);
}

bool CUIConditionParams::InitFromXml(CUIXml& xml_doc)
{
    if (xml_doc.NavigateToNode("condition_params", 0))
    {
        CUIXmlInit::InitWindow(xml_doc, "condition_params", 0, this);
        CUIXmlInit::InitStatic(xml_doc, "condition_params:caption", 0, &m_text);
        m_progress.InitFromXml(xml_doc, "condition_params:progress_state");
        return true;
    }
    // SOC
    if (xml_doc.NavigateToNode("condition_progress", 0))
    {
        CUIXmlInit::InitStatic(xml_doc, "static_condition", 0, &m_text, false);
        m_progress.InitFromXml(xml_doc, "condition_progress");
        return true;
    }
    return false;
}

void CUIConditionParams::SetInfo(CInventoryItem const* slot_item, CInventoryItem const& cur_item)
{
    float cur_value = cur_item.GetConditionToShow() * 100.0f + 1.0f - EPS;
    float slot_value = cur_value;

    if (slot_item &&
        (slot_item !=
            &cur_item) /*&& (cur_item.object().cNameSect()._get() == slot_item->object().cNameSect()._get())*/)
    {
        slot_value = slot_item->GetConditionToShow() * 100.0f + 1.0f - EPS;
    }
    m_progress.SetTwoPos(cur_value, slot_value);
}
