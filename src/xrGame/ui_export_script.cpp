#include "pch_script.h"

#include "MainMenu.h"

#include "login_manager.h"
#include "account_manager.h"
#include "profile_store.h"

#include "xrUICore/ComboBox/UIComboBox.h"

// Including CScriptXmlInit to prevent it being optimized out by the linker
#include "ScriptXMLInit.h" // don't remove!
#include "ui/UIFactionEditorMapWnd.h" // don't remove!
#include "ui/UIFactionVisualGridWnd.h" // don't remove!

#include "ui/ServerList.h"

#include "ui/UIMapList.h"
#include "ui/UIScriptWnd.h"
#include "ui/UIMapInfo.h"
#include "ui/UIMessageBoxEx.h"
#include "ui/UIThemeBridge.h"
#include "xrUICore/UITheme.h"
#include "ui/UIMMShniaga.h"
#include "ui/UISleepStatic.h"

// 50r-slow-disk-async-textures.md (plans/optimization_mt), Lua: prefetch_textures(names) -> number. names: a Lua array
// of texture names as InitTexture takes them ("ui\\ui_emblem_x", .dds optional), in the order they are wanted. On a slow
// disk (HDD, USB, network) their dds are queued for the render's "Texture async" thread, which reads them into the OS
// cache - without creating them - after the textures already on the screen, so a window opened later creates them from
// memory. Never waits. Returns the names queued: 0 on a fast disk, for textures created already, for a non-table.
static u32 ui_export_prefetch_textures(const luabind::object& names)
{
    if (!GEnv.Render || luabind::type(names) != LUA_TTABLE)
        return 0;
    xr_vector<xr_string> list;
    for (int i = 1;; ++i)
    {
        const luabind::object value = names[i];
        const int value_type = luabind::type(value);
        if (value_type == LUA_TNIL)
            break;
        if (value_type == LUA_TSTRING)
            list.emplace_back(luabind::object_cast<pcstr>(value));
    }
    if (list.empty())
        return 0;
    xr_vector<pcstr> pointers;
    pointers.reserve(list.size());
    for (const xr_string& name : list)
        pointers.push_back(name.c_str());
    return GEnv.Render->texture_prefetch_files(pointers.data(), static_cast<u32>(pointers.size()));
}

void CDialogHolder::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<CDialogHolder>("CDialogHolder")
            .def("TopInputReceiver", &CDialogHolder::TopInputReceiver)
            .def("MainInputReceiver", &CDialogHolder::TopInputReceiver)
            .def("SetTopInputReceiver", &CDialogHolder::SetMainInputReceiver)
            .def("SetMainInputReceiver", &CDialogHolder::SetMainInputReceiver)
            .def("start_stop_menu", &CDialogHolder::StartStopMenu)
            .def("AddDialogToRender", &CDialogHolder::AddDialogToRender)
            .def("RemoveDialogToRender", &CDialogHolder::RemoveDialogToRender)
    ];
}

void CUIDialogWnd::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        def("SetUIThemeStyle", &gw::native_ui::SetLocal),
        def("ClearUIThemeStyle", &UITheme::ClearLocal),
        def("SetUIThemeSelected", &UITheme::Select),
        def("TraceUITheme", &UITheme::Trace),
        class_<CUIDialogWnd, CUIWindow>("CUIDialogWnd")
            .def("ShowDialog", &CUIDialogWnd::ShowDialog)
            .def("HideDialog", &CUIDialogWnd::HideDialog)
            .def("GetHolder", &CUIDialogWnd::GetHolder)
            .def("SetHolder", &CUIDialogWnd::SetHolder)
            // Opt this dialog into input while paused. The caller manages the game pause separately.
            .def("SetWorkInPause", +[](CUIDialogWnd* self, bool allow) { self->m_bWorkInPause = allow; })
            // The actor walks while the dialog takes the input (UIDialogWnd.h, m_bAllowMovement). Call before
            // ShowDialog: StartMenu stops the actor once when the dialog is shown and StopAnyMove() is true
            .def("AllowMovement", +[](CUIDialogWnd* self, bool allow) { self->m_bAllowMovement = allow; })
            .def("IsMovementAllowed", +[](CUIDialogWnd* self) { return self->m_bAllowMovement; }),

        class_<CUIMessageBoxEx, CUIDialogWnd>("CUIMessageBoxEx")
            .def(constructor<>())
            .def("Init", &CUIMessageBoxEx::InitMessageBox)
            .def("InitMessageBox", &CUIMessageBoxEx::InitMessageBox)
            .def("SetThemeId", &CUIMessageBoxEx::SetThemeId)
            .def("TraceTheme", &CUIMessageBoxEx::TraceTheme)
            .def("SetText", &CUIMessageBoxEx::SetText)
            .def("GetHost", &CUIMessageBoxEx::GetHost)
            .def("GetPassword", &CUIMessageBoxEx::GetPassword)
    ];
}

void CMainMenu::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<CGameFont>("CGameFont")
            .enum_("EAligment")
            [
                value("alLeft", int(CGameFont::alLeft)),
                value("alRight", int(CGameFont::alRight)),
                value("alCenter", int(CGameFont::alCenter))
            ],

        class_<Patch_Dawnload_Progress>("Patch_Dawnload_Progress")
            .def("GetInProgress", &Patch_Dawnload_Progress::GetInProgress)
            .def("GetStatus", &Patch_Dawnload_Progress::GetStatus)
            .def("GetFlieName", &Patch_Dawnload_Progress::GetFlieName)
            .def("GetProgress", &Patch_Dawnload_Progress::GetProgress),

        class_<CMainMenu, CDialogHolder>("CMainMenu")
            .def("GetPatchProgress", &CMainMenu::GetPatchProgress)
            .def("CancelDownload", &CMainMenu::CancelDownload)
            .def("ValidateCDKey", &CMainMenu::ValidateCDKey)
            .def("GetGSVer", &CMainMenu::GetGSVer)
            .def("GetCDKey", &CMainMenu::GetCDKeyFromRegistry)
            .def("GetPlayerName", &CMainMenu::GetPlayerName)
            .def("GetDemoInfo", &CMainMenu::GetDemoInfo)
            .def("GetLoginMngr", &CMainMenu::GetLoginMngr)
            .def("GetAccountMngr", &CMainMenu::GetAccountMngr)
            .def("GetProfileStore", &CMainMenu::GetProfileStore),

        class_<CUIMMShniaga, CUIWindow>("CUIMMShniaga")
            .enum_("enum_page_id")
            [
                value("epi_main", CUIMMShniaga::epi_main),
                value("epi_new_game", CUIMMShniaga::epi_new_game),
                value("epi_new_network_game", CUIMMShniaga::epi_new_network_game)
            ]
            .def("SetVisibleMagnifier", &CUIMMShniaga::SetVisibleMagnifier)
            .def("SetPage", &CUIMMShniaga::SetPage)
            .def("ShowPage", &CUIMMShniaga::ShowPage)
            .def("AddButton", &CUIMMShniaga::AddButton),

        class_<SServerFilters>("SServerFilters")
            .def(constructor<>())
            .def_readwrite("empty", &SServerFilters::empty)
            .def_readwrite("full", &SServerFilters::full)
            .def_readwrite("with_pass", &SServerFilters::with_pass)
            .def_readwrite("without_pass", &SServerFilters::without_pass)
            .def_readwrite("without_ff", &SServerFilters::without_ff)
            .def_readwrite("with_battleye", &SServerFilters::with_battleye)
            .def_readwrite("listen_servers", &SServerFilters::listen_servers),

        class_<CServerList, CUIWindow>("CServerList")
            .def(constructor<>())
            .enum_("enum_connect_errcode")
            [
                value("ece_unique_nick_not_registred", int(ece_unique_nick_not_registred)),
                value("ece_unique_nick_expired", int(ece_unique_nick_expired))
            ]
            .def("SetConnectionErrCb", &CServerList::SetConnectionErrCb)
            .def("ConnectToSelected", &CServerList::ConnectToSelected)
            .def("SetFilters", &CServerList::SetFilters)
            .def("SetPlayerName", &CServerList::SetPlayerName)
            .def("RefreshList", &CServerList::RefreshGameSpyList)
            .def("RefreshQuick", &CServerList::RefreshQuick)
            .def("ShowServerInfo", &CServerList::ShowServerInfo)
            .def("NetRadioChanged", &CServerList::NetRadioChanged)
            .def("SetSortFunc", &CServerList::SetSortFunc),

        class_<CUIMapList, CUIWindow>("CUIMapList")
            .def(constructor<>())
            .def("SetWeatherSelector", &CUIMapList::SetWeatherSelector)
            .def("SetModeSelector", &CUIMapList::SetModeSelector)
            .def("OnModeChange", &CUIMapList::OnModeChange)
            .def("LoadMapList", &CUIMapList::LoadMapList)
            .def("SaveMapList", &CUIMapList::SaveMapList)
            .def("GetCommandLine", &CUIMapList::GetCommandLine)
            .def("SetServerParams", &CUIMapList::SetServerParams)
            .def("GetCurGameType", &CUIMapList::GetCurGameType)
            .def("StartDedicatedServer", &CUIMapList::StartDedicatedServer)
            .def("SetMapPic", &CUIMapList::SetMapPic)
            .def("SetMapInfo", &CUIMapList::SetMapInfo)
            .def("ClearList", &CUIMapList::ClearList)
            .def("IsEmpty", &CUIMapList::IsEmpty)
    ];

    module(luaState, "main_menu")
    [
        def("get_main_menu", &MainMenu),
        // Topmost layer of script windows (CUIScriptOverlay, MainMenu.h): over the HUD, the main menu and all their
        // dialogs, in the game and in the menu. The layer keeps a raw pointer: the script MUST keep its reference to
        // the window while the window is in the layer (a collected window would be drawn after its death). The layer
        // drops every window on the reset of the Lua state. overlay_add -> false: no main menu yet (the start of the
        // game, on_load of the addons), the window is not in the layer
        def("overlay_add", +[](CUIWindow* window)
        {
            if (!window || !MainMenu())
                return false;
            MainMenu()->Overlay().Add(window);
            return true;
        }),
        def("overlay_remove", +[](CUIWindow* window)
        {
            if (MainMenu())
                MainMenu()->Overlay().Remove(window);
        }),
        def("overlay_contains", +[](CUIWindow* window)
        {
            return MainMenu() && MainMenu()->Overlay().Contains(window);
        })
    ];

    // 50r-slow-disk-async-textures.md: prefetch_textures(names), see ui_export_prefetch_textures above
    module(luaState)
    [
        def("prefetch_textures", &ui_export_prefetch_textures)
    ];
}

void CUISleepStatic::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<CUISleepStatic, CUIStatic>("CUISleepStatic")
            .def(constructor<>())
    ];
}

DEFINE_MIXED_DELEGATE_SCRIPT(connect_error_cb, "connect_error_cb");
