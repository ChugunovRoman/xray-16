#include "StdAfx.h"
#include "UIThemeBridge.h"
#include "addon_slots.h"
#include "xrScriptEngine/script_engine.hpp"
#include "xrUICore/UITheme.h"
#include "xrUICore/Windows/UIWindow.h"
#include <cmath>
#include <cstring>

namespace gw::native_ui
{
namespace
{
struct Description
{
    pcstr id, kind, part, role;
};

void Describe(lua_State* L)
{
    static constexpr Description messageBox[] = {
        { "message_text", "native_label", "caption", "ink" },
        { "caption_text", "native_label", "caption", nullptr },
        { "background", "native_static", "bg", nullptr },
        { "picture", "native_static", "icon", nullptr },
        { "*", "native_static", "bg", nullptr },
        { "*", "native_frame_line", "frame", nullptr },
        { "button_ok", "native_button", "caption", nullptr },
        { "button_ok", "native_button", "bg", nullptr },
        { "button_yes", "native_button", "caption", nullptr },
        { "button_yes", "native_button", "bg", nullptr },
        { "button_no", "native_button", "caption", nullptr },
        { "button_no", "native_button", "bg", nullptr },
        { "button_cancel", "native_button", "caption", nullptr },
        { "button_cancel", "native_button", "bg", nullptr },
        { "button_copy", "native_button", "caption", nullptr },
        { "button_copy", "native_button", "bg", nullptr },
        { "cap_host", "native_label", "caption", nullptr },
        { "cap_password", "native_label", "caption", nullptr },
        { "cap_user_password", "native_label", "caption", nullptr },
        { "cap_login", "native_label", "caption", nullptr },
        { "edit_host", "native_edit", nullptr, nullptr },
        { "edit_password", "native_edit", nullptr, nullptr },
        { "edit_user_password", "native_edit", nullptr, nullptr },
        { "edit_login", "native_edit", nullptr, nullptr },
        { "edit_url", "native_edit", nullptr, nullptr },
    };
    lua_newtable(L);
    const auto group = [L](pcstr window, const auto& items)
    {
        lua_newtable(L);
        int index = 0;
        for (const auto& item : items)
        {
            lua_newtable(L);
            int column = 0;
            for (auto value : { item.id, item.kind, item.part, item.role })
            {
                lua_pushstring(L, value);
                lua_rawseti(L, -2, ++column);
            }
            lua_rawseti(L, -2, ++index);
        }
        lua_setfield(L, -2, window);
    };
    group("message_box", messageBox);
    static constexpr Description messagesItems[] = {
        { "bodycam_frame", "native_static", "bg", nullptr },
        { "sp_log_list", "native_scroll", nullptr, nullptr },
        { "mp_log_list", "native_scroll", nullptr, nullptr },
        { "chat_log_list", "native_scroll", nullptr, nullptr },
        { "time_static", "native_label", "caption", nullptr },
        { "caption_static", "native_label", "caption", nullptr },
        { "msg_static", "native_label", "caption", nullptr },
        { "name_static", "native_label", "caption", nullptr },
        { "log_text", "native_label", "caption", nullptr },
        { "chat_text", "native_label", "caption", nullptr },
    };
    group("messages", messagesItems);
    static constexpr Description minimapItems[] = {
        { "background", "native_static", "bg", nullptr },
        { "compass", "native_static", "bg", nullptr },
        { "static_counter", "native_static", "bg", nullptr },
        { "command_edge", "native_static", "bg", nullptr },
        { "clock_wnd", "native_label", "caption", nullptr },
        { "counter_text", "native_label", "caption", nullptr },
        { "dist_text", "native_label", "caption", nullptr },
    };
    group("minimap", minimapItems);
    static constexpr Description hudItems[] = {
        { "quick_info", "native_label", "caption", nullptr },
        { "quick_counter", "native_label", "caption", nullptr },
        { "quick_key", "native_label", "caption", nullptr },
        { "disk_io", "native_static", "bg", nullptr },
        { "icons_scroll_view", "native_scroll", nullptr, nullptr },
        { "back", "native_static", "bg", nullptr },
        { "back_v", "native_static", "bg", nullptr },
        { "back_over_arrow", "native_static", "bg", nullptr },
        { "static_health", "native_static", "bg", nullptr },
        { "static_armor", "native_static", "bg", nullptr },
        { "static_weapon", "native_static", "bg", nullptr },
        { "resist_back_rad", "native_static", "bg", nullptr },
        { "resist_back_fire", "native_static", "bg", nullptr },
        { "resist_back_acid", "native_static", "bg", nullptr },
        { "resist_back_psi", "native_static", "bg", nullptr },
        { "progress_bar_health", "native_progress", nullptr, nullptr },
        { "progress_bar_stamina", "native_progress", nullptr, nullptr },
        { "progress_bar_armor", "native_progress", nullptr, nullptr },
        { "progress", "native_progress_shape", nullptr, nullptr },
        { "static_ammo", "native_label", "caption", nullptr },
        { "static_cur_ammo", "native_label", "caption", nullptr },
        { "static_fmj_ammo", "native_label", "caption", "$game" },
        { "static_ap_ammo", "native_label", "caption", "$game" },
        { "static_third_ammo", "native_label", "caption", "$game" },
        { "static_fire_mode", "native_label", "caption", nullptr },
        { "static_grenade", "native_label", "caption", "$game" },
        { "ammo_clip", "native_label", "caption", nullptr },
        { "ammo_reserve", "native_label", "caption", nullptr },
        { "motion_background", "native_static", "bg", nullptr },
        { "power_progress", "native_progress", nullptr, nullptr },
        { "luminosity_bar", "native_progress", nullptr, nullptr },
        { "noise_bar", "native_progress", nullptr, nullptr },
        { "luminosity_shape", "native_progress_shape", nullptr, nullptr },
        { "noise_shape", "native_progress_shape", nullptr, nullptr },
    };
    group("hud", hudItems);
    static constexpr Description actor_menuItems[] = {
        { "background", "native_static", "bg", nullptr },
        { "right_background", "native_static", "bg", nullptr },
        { "left_background", "native_static", "bg", nullptr },
        { "trade_bar", "native_static", "bg", nullptr },
        { "slot_highlight", "native_static", "bg", nullptr },
        { "grid", "native_static", "bg", nullptr },
        { "cell_frame", "native_static", "bg", nullptr },
        { "upgrade_background", "native_static", "bg", nullptr },
        { "upgr_line", "native_static", "bg", nullptr },
        { "prop_line", "native_static", "bg", nullptr },
        { "actor_money_static", "native_label", "caption", nullptr },
        { "partner_money_static", "native_label", "caption", nullptr },
        { "partner_equipment_caption", "native_label", "caption", nullptr },
        { "clock_value", "native_label", "caption", nullptr },
        { "trade_caption", "native_label", "caption", nullptr },
        { "trade_price", "native_label", "caption", nullptr },
        { "trade_weight_max", "native_label", "caption", nullptr },
        { "weight_caption", "native_label", "caption", nullptr },
        { "weight", "native_label", "caption", "$game" },
        { "weight_max", "native_label", "caption", nullptr },
        { "cell_item_text", "native_label", "caption", nullptr },
        { "trade_button", "native_button", nullptr, nullptr },
        { "trade_buy_button", "native_button", nullptr, nullptr },
        { "trade_sell_button", "native_button", nullptr, nullptr },
        { "takeall_button", "native_button", nullptr, nullptr },
        { "exit_button", "native_button", nullptr, nullptr },
        { "repair_button", "native_button", nullptr, nullptr },
        { "properties_box", "native_menu", nullptr, nullptr },
        { "grid_scroll", "native_scroll", nullptr, nullptr },
        { "descr_list", "native_scroll", nullptr, nullptr },
        { "condition_progress_bar", "native_progress", nullptr, nullptr },
        { "slot_condition", "native_progress", nullptr, nullptr },
        { "background_frame", "native_frame", "frame", nullptr },
        { "upgrade_frame", "native_frame", "frame", nullptr },
        { "static_name", "native_label", "caption", nullptr },
        { "static_weight", "native_label", "caption", nullptr },
        { "static_cost", "native_label", "caption", nullptr },
        { "static_no_trade", "native_label", "caption", "$game" },
        { "description", "native_label", "caption", nullptr },
        { "info_name", "native_label", "caption", nullptr },
        { "info_cost", "native_label", "caption", nullptr },
        { "info_desc", "native_label", "caption", nullptr },
        { "info_prerequisites", "native_label", "caption", "$game" },
        { "property_text", "native_label", "caption", "$game" },
        { "cap_accuracy", "native_label", "caption", nullptr },
        { "cap_damage", "native_label", "caption", nullptr },
        { "cap_handling", "native_label", "caption", nullptr },
        { "cap_rpm", "native_label", "caption", nullptr },
        { "cap_ammo_count", "native_label", "caption", nullptr },
        { "cap_ammo_count2", "native_label", "caption", "$game" },
        { "cap_ammo_types", "native_label", "caption", nullptr },
        { "cap_ammo_used_type", "native_label", "caption", nullptr },
        { "condition_caption", "native_label", "caption", nullptr },
        { "progress_accuracy", "native_double_progress", nullptr, nullptr },
        { "progress_damage", "native_double_progress", nullptr, nullptr },
        { "progress_handling", "native_double_progress", nullptr, nullptr },
        { "progress_rpm", "native_double_progress", nullptr, nullptr },
        { "progress_state", "native_double_progress", nullptr, nullptr },
    };
    group("actor_menu", actor_menuItems);
    static constexpr Description pda_warItems[] = {
        { "background", "native_frame", "frame", nullptr },
        { "center_background", "native_frame", "frame", nullptr },
        { "center_background", "native_static", "bg", nullptr },
        { "background_line", "native_frame_line", "frame", nullptr },
        { "static_line1", "native_frame_line", "frame", nullptr },
        { "static_line2", "native_frame_line", "frame", nullptr },
        { "static_line3", "native_frame_line", "frame", nullptr },
        { "static_line4", "native_frame_line", "frame", nullptr },
        { "static_line_left", "native_frame_line", "frame", nullptr },
        { "static_line_right", "native_frame_line", "frame", nullptr },
        { "target_static", "native_label", "caption", nullptr },
        { "target_caption", "native_label", "caption", nullptr },
        { "target_decs", "native_label", "caption", nullptr },
        { "state_static", "native_label", "caption", nullptr },
        { "static_our_name", "native_label", "caption", nullptr },
        { "static_our_frac_info", "native_label", "caption", nullptr },
        { "static_our_mem_count", "native_label", "caption", nullptr },
        { "static_our_resource", "native_label", "caption", nullptr },
        { "static_enemy_name", "native_label", "caption", nullptr },
        { "static_enemy_frac_info", "native_label", "caption", nullptr },
        { "static_enemy_mem_count", "native_label", "caption", nullptr },
        { "static_enemy_resource", "native_label", "caption", nullptr },
    };
    group("pda_war", pda_warItems);
    static constexpr Description pda_statisticItems[] = {
        { "chicon_frame_window", "native_frame", "frame", nullptr },
        { "info_frame_window", "native_frame", "frame", nullptr },
        { "chicon_frame_line", "native_frame_line", "frame", nullptr },
        { "info_frame_line", "native_frame_line", "frame", nullptr },
        { "detail_list", "native_scroll", nullptr, nullptr },
        { "master_list", "native_scroll", nullptr, nullptr },
        { "text_0", "native_label", "caption", nullptr },
        { "text_1", "native_label", "caption", nullptr },
        { "text_3", "native_label", "caption", nullptr },
    };
    group("pda_statistic", pda_statisticItems);
    static constexpr Description pda_rankingItems[] = {
        { "background", "native_frame", "frame", nullptr },
        { "down_background", "native_frame", "frame", nullptr },
        { "actor_icon_over", "native_frame", "frame", nullptr },
        { "monster_background", "native_frame", "frame", nullptr },
        { "monster_over", "native_frame", "frame", nullptr },
        { "favorite_weapon_ramka", "native_frame", "frame", nullptr },
        { "favorite_weapon_over", "native_frame", "frame", nullptr },
        { "achievements_background", "native_frame", "frame", nullptr },
        { "coc_ranking_background", "native_frame", "frame", nullptr },
        { "background_line", "native_frame_line", "frame", nullptr },
        { "fraction_line1", "native_frame_line", "frame", nullptr },
        { "fraction_line2", "native_frame_line", "frame", nullptr },
        { "center_background", "native_static", "bg", nullptr },
        { "favorite_weapon_back", "native_static", "bg", nullptr },
        { "money_caption", "native_label", "caption", nullptr },
        { "money_value", "native_label", "caption", nullptr },
        { "center_caption", "native_label", "caption", nullptr },
        { "fraction_static", "native_label", "caption", nullptr },
        { "stat_caption", "native_label", "caption", nullptr },
        { "stat_info", "native_label", "caption", nullptr },
        { "fraction_list", "native_scroll", nullptr, nullptr },
        { "achievements_wnd", "native_scroll", nullptr, nullptr },
        { "coc_ranking_wnd", "native_scroll", nullptr, nullptr },
        { "coc_ranking_wnd_actor", "native_scroll", nullptr, nullptr },
        { "serial_number", "native_label", "caption", nullptr },
        { "name", "native_label", "caption", nullptr },
        { "location_static", "native_label", "caption", nullptr },
        { "location_value", "native_label", "caption", nullptr },
        { "power_static", "native_label", "caption", nullptr },
        { "power_value", "native_label", "caption", nullptr },
        { "descr", "native_label", "caption", nullptr },
    };
    group("pda_ranking", pda_rankingItems);
    static constexpr Description pda_logsItems[] = {
        { "item_rule", "native_static", "bg", nullptr },
        { "background", "native_frame", "frame", nullptr },
        { "center_background", "native_frame", "frame", nullptr },
        { "background_line", "native_frame_line", "frame", nullptr },
        { "center_background", "native_static", "bg", nullptr },
        { "center_caption", "native_label", "caption", nullptr },
        { "date_caption", "native_label", "caption", nullptr },
        { "date", "native_label", "caption", nullptr },
        { "period_caption", "native_label", "caption", nullptr },
        { "period", "native_label", "caption", nullptr },
        { "logs_list", "native_scroll", nullptr, nullptr },
        { "filter_news", "native_button", nullptr, nullptr },
        { "filter_talk", "native_button", nullptr, nullptr },
        { "btn_prev_period", "native_button", nullptr, nullptr },
        { "btn_next_period", "native_button", nullptr, nullptr },
        { "caption_static", "native_label", "caption", nullptr },
        { "date_static", "native_label", "caption", nullptr },
        { "text_static", "native_label", "caption", nullptr },
    };
    group("pda_logs", pda_logsItems);
    static constexpr Description pda_tasksItems[] = {
        { "task_rule", "native_static", "bg", nullptr },
        { "task_arrow", "native_static", "bg", nullptr },
        { "background", "native_frame", "frame", nullptr },
        { "background_line", "native_frame_line", "frame", nullptr },
        { "task_split", "native_frame_line", "frame", nullptr },
        { "top_shade", "native_static", "bg", nullptr },
        { "bottom_shade", "native_static", "bg", nullptr },
        { "keys", "native_static", "bg", nullptr },
        { "center_background", "native_static", "bg", nullptr },
        { "line_devider", "native_static", "bg", nullptr },
        { "btn_task_focus2", "native_button", nullptr, nullptr },
        { "btn_second_task", "native_button", nullptr, nullptr },
        { "btn_task_focus", "native_button", nullptr, nullptr },
        { "second_task_index", "native_label", "caption", nullptr },
        { "t_caption", "native_label", "caption", nullptr },
        { "background_frame", "native_frame", "frame", nullptr },
        { "btn_close", "native_button", nullptr, nullptr },
        { "name", "native_button", nullptr, "$game" }, // Active, read and unread task colors
        { "btn_view", "native_button", nullptr, nullptr },
        { "btn_focus", "native_button", nullptr, nullptr },
        { "expand", "native_button", nullptr, nullptr },
        { "detail_time", "native_label", "caption", nullptr },
        { "detail_text", "native_label", "caption", nullptr },
        { "task_list", "native_scroll", nullptr, nullptr },
    };
    group("pda_tasks", pda_tasksItems);
    static constexpr Description pdaItems[] = {
        { "background_rule", "native_static", "bg", nullptr },
        { "background_static", "native_static", "bg", nullptr },
        { "task_host", "native_static", "bg", nullptr },
        { "noice_static", "native_static", "bg", nullptr },
        { "caption_static", "native_label", "caption", nullptr },
        { "clock_wnd", "native_label", "caption", nullptr },
        { "mbbackground_frame_line", "native_frame_line", "frame", nullptr },
        { "timer_frame_line", "native_frame_line", "frame", nullptr },
        { "close_button", "native_button", nullptr, nullptr },
        { "tab", "native_tabs", nullptr, nullptr },
    };
    group("pda", pdaItems);
    static constexpr Description talkItems[] = {
        { "top_background", "native_static", "bg", nullptr },
        { "bottom_background", "native_static", "bg", nullptr },
        { "frame_top", "native_static", "bg", nullptr },
        { "frame_bottom", "native_static", "bg", nullptr },
        { "frame_top", "native_frame_line", "frame", nullptr },
        { "frame_bottom", "native_frame_line", "frame", nullptr },
        { "button", "native_button", nullptr, nullptr },
        { "button_upgrade", "native_button", nullptr, nullptr },
        { "button_exit", "native_button", nullptr, nullptr },
        { "question", "native_button", nullptr, nullptr },
        { "content_text", "native_label", "caption", nullptr },
        { "name_caption", "native_label", "caption", nullptr },
        { "num_text", "native_label", "caption", nullptr },
        { "answers_list", "native_scroll", nullptr, nullptr },
        { "questions_list", "native_scroll", nullptr, nullptr },
    };
    group("talk", talkItems);
    static constexpr Description hintItems[] = {
        { "frame", "native_frame", "frame", nullptr },
        { "frame_line", "native_frame_line", "frame", nullptr },
        { "description", "native_label", "caption", nullptr },
    };
    group("hint", hintItems);
    static constexpr Description faction_gridItems[] = {
        { "page", "native_label", "caption", nullptr },
        { "hover", "native_static", "bg", nullptr },
        { "selected", "native_static", "bg", nullptr },
        { "placeholder", "native_static", "bg", nullptr },
        { "outline", "native_static", "bg", nullptr },
    };
    group("faction_grid", faction_gridItems);
    static constexpr Description mapItems[] = {
        { "nav_shadow", "native_static", "bg", nullptr },
        { "map_background", "native_frame_line", "frame", nullptr },
        { "map_frame_line", "native_frame_line", "frame", nullptr },
        { "btn_nav_parent", "native_static", "bg", nullptr },
        { "btn_legend", "native_button", nullptr, nullptr },
        { "btn_up", "native_button", nullptr, nullptr },
        { "btn_zoom_more", "native_button", nullptr, nullptr },
        { "btn_left", "native_button", nullptr, nullptr },
        { "btn_actor", "native_button", nullptr, nullptr },
        { "btn_right", "native_button", nullptr, nullptr },
        { "btn_zoom_less", "native_button", nullptr, nullptr },
        { "btn_down", "native_button", nullptr, nullptr },
        { "btn_zoom_reset", "native_button", nullptr, nullptr },
        { "btn_layer_surface", "native_button", nullptr, nullptr },
        { "btn_layer_underground", "native_button", nullptr, nullptr },
        { "filter_treasures", "native_button", nullptr, nullptr },
        { "filter_quest_npcs", "native_button", nullptr, nullptr },
        { "filter_secondary_tasks", "native_button", nullptr, nullptr },
        { "filter_primary_objects", "native_button", nullptr, nullptr },
        { "filter_smarts", "native_button", nullptr, nullptr },
        { "filter_squads", "native_button", nullptr, nullptr },
        { "filter_transitions", "native_button", nullptr, nullptr },
        { "simple_text", "native_label", "caption", nullptr },
        { "t_caption", "native_label", "caption", nullptr },
        { "t_time", "native_label", "caption", nullptr },
        { "t_time_rem", "native_label", "caption", nullptr },
        { "t_hint_text", "native_label", "caption", nullptr },
        { "header_text", "native_label", "caption", nullptr },
        { "hint_frame", "native_frame", "frame", nullptr },
        { "scroll_h", "native_scroll", nullptr, nullptr },
        { "scroll_v", "native_scroll", nullptr, nullptr },
        { "properties", "native_menu", nullptr, nullptr },
        { "legend_frame", "native_frame", "frame", nullptr },
        { "legend_caption", "native_label", "caption", nullptr },
        { "legend_text", "native_label", "caption", nullptr },
        { "legend_close", "native_button", nullptr, nullptr },
        { "legend_list", "native_scroll", nullptr, nullptr },
        { "main_map_frame", "native_frame", "frame", nullptr },
        { "main_map_header", "native_frame_line", "frame", nullptr },
    };
    group("map", mapItems);
}

bool ReadString(lua_State* L, xr_string& result, bool empty = false)
{
    if (lua_type(L, -1) != LUA_TSTRING)
        return false;
    size_t length = 0;
    pcstr value = lua_tolstring(L, -1, &length);
    if ((!length && !empty) || length >= 200 || std::strlen(value) != length)
        return false;
    result.assign(value, length);
    return true;
}

bool Number(lua_State* L, u32 limit, u32& out)
{
    if (lua_type(L, -1) != LUA_TNUMBER)
        return false;
    const auto value = lua_tonumber(L, -1);
    if (!(value >= 0 && value <= limit) || std::floor(value) != value)
        return false;
    out = static_cast<u32>(value);
    return true;
}

// The Lua resolver emits dense groups of 18 masks. Read raw cells only (no
// metamethods), preserving absent/false/zero as distinct values.
bool ReadRows(lua_State* L, UITheme::Sheet& result, bool local)
{
    using namespace UITheme;
    if (!lua_istable(L, -1))
        return false;
    const size_t count = lua_objlen(L, -1);
    if (count > (local ? 18u * (128u + PartCount) : 65536u) || count % 18 != 0)
        return false;
    // lua_objlen can stop at any hole. Only a genuinely empty table clears
    // a local override. Reject sparse tails and dictionaries before mutation.
    lua_pushnil(L);
    while (lua_next(L, -2))
    {
        lua_pop(L, 1);
        u32 index;
        if (!Number(L, static_cast<u32>(count), index) || !index)
            return false;
    }
    for (size_t i = 1; i <= count; ++i)
    {
        lua_rawgeti(L, -1, static_cast<int>(i));
        if (!lua_istable(L, -1))
            return false;
        xr_string names[4];
        for (int k = 0; k < 4; ++k)
        {
            lua_rawgeti(L, -1, k + 1);
            if (!ReadString(L, names[k], k == 1))
                return false;
            lua_pop(L, 1);
        }
        if (local != (names[0] == "local"))
            return false;
        const Part part = ParsePart(names[3]);
        u32 state;
        lua_rawgeti(L, -1, 5);
        if (part == NoPart || !Number(L, 17, state))
            return false;
        lua_pop(L, 1);
        Paint paint;
        for (int k = 0; k < 4; ++k)
        {
            lua_rawgeti(L, -1, 6 + k);
            const auto field = static_cast<u8>(1u << k);
            if (lua_isboolean(L, -1) && !lua_toboolean(L, -1))
                paint.cancelled |= field;
            else if (!lua_isnil(L, -1))
            {
                u32 alpha = 255;
                if ((k == 0 && !Number(L, 0xffffff, paint.rgb)) ||
                    (k == 1 && !Number(L, 255, alpha)) ||
                    (k == 2 && !ReadString(L, paint.fontTemplate)) ||
                    (k == 3 && !ReadString(L, paint.texture)))
                    return false;
                if (k == 1)
                    paint.alpha = static_cast<u8>(alpha);
                paint.fields |= field;
            }
            lua_pop(L, 1);
        }
        auto& element = result[Key{names[0], names[1], names[2]}];
        lua_rawgeti(L, -1, 10);
        if (!lua_isnil(L, -1))
        {
            if (part != Rail || state != 0 || lua_type(L, -1) != LUA_TNUMBER)
                return false;
            const auto width = lua_tonumber(L, -1);
            if (!(width > 0 && width <= 1024))
                return false;
            element.barWidth = static_cast<float>(width);
        }
        lua_pop(L, 1);
        auto& states = element[part];
        if (!states.emplace(static_cast<u8>(state), std::move(paint)).second)
            return false;
        lua_pop(L, 1);
    }
    for (const auto& [key, element] : result)
        for (const auto& [part, states] : element.parts)
            if (!states.empty() && states.size() != 18)
                return false;
    return !local || result.size() <= 1;
}
} // namespace

bool SetLocal(CUIWindow* node, const luabind::object& rows)
{
    if (!node)
        return false;
    lua_State* L = rows.interpreter();
    const int top = lua_gettop(L);
    UITheme::Sheet values;
    rows.push(L);
    const bool valid = ReadRows(L, values, true);
    lua_settop(L, top);
    if (!valid)
    {
        UITheme::Warn("local", "invalid style group");
        return false;
    }
    if (values.empty())
    {
        UITheme::ClearLocal(*node);
        return true;
    }
    return UITheme::SetLocal(*node, std::move(values.begin()->second));
}

CUIWindow* Decoration(CUIWindow* parent, pcstr name)
{
    // XML auto children receive generated names local to their immediate parent.
    // A recursive search can pick up an unrelated icon from a nested widget.
    if (parent)
    {
        const shared_str id(name);
        for (auto* child : parent->GetChildWndList())
            if (child && child->WindowName() == id)
                return child;
    }
    return nullptr;
}

void Publish()
{
    if (GEnv.isDedicatedServer || !GEnv.UI || !GEnv.ScriptEngine)
        return;
    const auto* slot = slots::FindSlot("ui.theme");
    if (!slot || slot->providers.empty() || slot->active_provider().id == slots::kCoreProvider)
    {
        UITheme::Publish({}, "core", slots::ContentGeneration());
        return;
    }
    const auto& provider = slot->active_provider().id;
    UITheme::Sheet values;
    luabind::object resolve;
    bool ok = false;
    if (GEnv.ScriptEngine->function_object("gw_ui_native_theme.resolve", resolve, LUA_TFUNCTION))
    {
        lua_State* L = GEnv.ScriptEngine->lua();
        const int top = lua_gettop(L);
        resolve.push(L);
        Describe(L);
        if (lua_pcall(L, 1, 1, 0) == 0)
            ok = ReadRows(L, values, false);
        else if (lua_isstring(L, -1))
            Msg("! [ui.theme] %s", lua_tostring(L, -1));
        lua_settop(L, top);
    }
    if (!ok)
        values.clear();
    UITheme::Publish(std::move(values), provider.c_str(), slots::ContentGeneration());
    if (!ok)
        UITheme::Warn("group", "could not resolve styles, using XML");
}
} // namespace gw::native_ui
