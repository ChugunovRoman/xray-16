////////////////////////////////////////////////////////////////////////////
//	Module 		: UIActorMenu_script.cpp
//	Created 	: 18.04.2008
//	Author		: Evgeniy Sokolov
//	Description : UI ActorMenu script implementation
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "UIActorMenu.h"
#include "UIPdaWnd.h"
#include "UIMapWnd.h"
#include "xrUICore/Static/UIStatic.h"
#include "Actor.h"
#include "inventory_item.h"
#include "UICellItem.h"
#include "ai_space.h"
#include "UIGameCustom.h"
#include "xrUICore/Windows/UIWindow.h"
#include "UICellItemFactory.h"
#include "UIDragDropListEx.h"
#include "UIDragDropReferenceList.h"
#include "UICellCustomItems.h"
#include "xrScriptEngine/script_engine.hpp"
#include "xrUICore/TabControl/UITabControl.h"
#include "xrGame/ui/UIMainIngameWnd.h"
#include "eatable_item.h"
#include "InventoryBox.h"
#include "UIPdaWnd.h"
#include "UIActorMenu.h"
#include "UIMainIngameWnd.h"
#include "UIZoneMap.h"
#include "UIMotionIcon.h"
#include "UIHudStatesWnd.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"

// Single modal repair request, scoped to the current actor menu selection.
namespace
{
    u16 pendingRepairId = u16(-1);
    float pendingCondition = 0.f;
}

void CUIActorMenu::TryRepairItem(CUIWindow* w, void* d)
{
    PIItem item = get_upgrade_item();
    if (!item)
    {
        return;
    }
    if (item->GetCondition() > 0.99f)
    {
        return;
    }
    LPCSTR item_name = item->m_section_id.c_str();

    CEatableItem* EItm = smart_cast<CEatableItem*>(item);
    if (EItm)
    {
        bool allow_repair = !!READ_IF_EXISTS(pSettings, r_bool, item_name, "allow_repair", false);
        if (!allow_repair)
            return;
    }

    LPCSTR partner = m_pPartnerInvOwner->CharacterInfo().Profile().c_str();

    luabind::functor<bool> funct;
    R_ASSERT2(GEnv.ScriptEngine->functor("inventory_upgrades.can_repair_item", funct),
        make_string("Failed to get functor <inventory_upgrades.can_repair_item>, item = %s", item_name));
    bool can_repair = funct(item_name, item->GetCondition(), partner);

    luabind::functor<LPCSTR> funct2;
    R_ASSERT2(GEnv.ScriptEngine->functor("inventory_upgrades.question_repair_item", funct2),
        make_string("Failed to get functor <inventory_upgrades.question_repair_item>, item = %s", item_name));
    LPCSTR question = funct2(item_name, item->GetCondition(), can_repair, partner);

    if (can_repair)
    {
        pendingRepairId = item->cast_game_object()->ID();
        pendingCondition = item->GetCondition();
        m_repair_mode = true;
        CallMessageBoxYesNo(question);
    }
    else
        CallMessageBoxOK(question);
}

void CUIActorMenu::RepairEffect_CurItem()
{
    PIItem item = get_upgrade_item();
    const u16 id = pendingRepairId;
    pendingRepairId = u16(-1);
    if (!item || !m_pPartnerInvOwner || item->cast_game_object()->ID() != id ||
        item->GetCondition() != pendingCondition || item->GetCondition() >= 0.99f)
        return;
    LPCSTR item_name = item->m_section_id.c_str();
    luabind::functor<bool> allow;
    if (!GEnv.ScriptEngine->functor("inventory_upgrades.can_repair_item", allow) ||
        !allow(item_name, item->GetCondition(), m_pPartnerInvOwner->CharacterInfo().Profile().c_str()))
        return;
    luabind::functor<void> funct;
    if (!GEnv.ScriptEngine->functor("inventory_upgrades.effect_repair_item", funct))
        return;
    funct(item_name, item->GetCondition());

    item->SetCondition(1.0f);
    SeparateUpgradeItem();
    if (CurrentIItem() == item)
        SetupUpgradeItem();
    CUICellItem* itm = CurrentItem();
    if (itm)
        itm->UpdateConditionProgressBar();
}

bool CUIActorMenu::CanUpgradeItem(PIItem item)
{
    VERIFY(item && m_pPartnerInvOwner);
    LPCSTR item_name = item->m_section_id.c_str();
    LPCSTR partner = m_pPartnerInvOwner->CharacterInfo().Profile().c_str();

    luabind::functor<bool> funct;
    R_ASSERT2(GEnv.ScriptEngine->functor("inventory_upgrades.can_upgrade_item", funct),
        make_string("Failed to get functor <inventory_upgrades.can_upgrade_item>, item = %s, mechanic = %s", item_name,
            partner));

    return funct(item_name, partner);
}

void CUIActorMenu::CurModeToScript()
{
    int mode = (int)m_currMenuMode;
    luabind::functor<void> funct;
    if (GEnv.ScriptEngine->functor("actor_menu.actor_menu_mode", funct))
        funct(mode);
}

#include "script_enum_dummy.h"

void CUIActorMenu::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<enum_dummy<EDDListType>>("EDDListType")
            .enum_("EDDListType")
            [
                value("iActorBag", int(EDDListType::iActorBag)),
                value("iActorBelt", int(EDDListType::iActorBelt)),
                value("iActorSlot", int(EDDListType::iActorSlot)),
                value("iActorTrade", int(EDDListType::iActorTrade)),
                value("iDeadBodyBag", int(EDDListType::iDeadBodyBag)),
                value("iInvalid", int(EDDListType::iInvalid)),
                value("iPartnerTrade", int(EDDListType::iPartnerTrade)),
                value("iPartnerTradeBag", int(EDDListType::iPartnerTradeBag)),
                value("iQuickSlot", int(EDDListType::iQuickSlot)),
                value("iTrashSlot", int(EDDListType::iTrashSlot))
            ],

        class_<CUIActorMenu, CUIDialogWnd>("CUIActorMenu")
            .def(constructor<>())
            .def("get_drag_item", &CUIActorMenu::GetCurrentItemAsGameObject)
            .def("highlight_section_in_slot", &CUIActorMenu::HighlightSectionInSlot)
            .def("highlight_for_each_in_slot", &CUIActorMenu::HighlightForEachInSlot)
            .def("refresh_current_cell_item", &CUIActorMenu::RefreshCurrentItemCell)
            // gwd_inventory_sorting / gwd_loot_tools: refill the bags of the current mode a few frames later (after
            // the moves of Lua); the items pass actor_menu_inventory.CUIActorMenu_ArrangeItems again
            .def("reload_lists", &CUIActorMenu::RequestReloadLists)
            .def("CallMessageBoxYesNo", &CUIActorMenu::CallMessageBoxYesNo)
            .def("CallMessageBoxOK", &CUIActorMenu::CallMessageBoxOK)
            .def("IsShown", &CUIActorMenu::IsShown)
            .def("ShowDialog", &CUIActorMenu::ShowDialog)
            .def("HideDialog", &CUIActorMenu::HideDialog)
            .def("ToSlot", &CUIActorMenu::ToSlotScript)
            .def("ToBelt", &CUIActorMenu::ToBeltScript)
            .def("SetMenuMode", &CUIActorMenu::SetMenuMode)
            .def("GetMenuMode", &CUIActorMenu::GetMenuMode)
            .def("GetPartner", +[](CUIActorMenu* self) -> CScriptGameObject* {
              // a stale partner of an earlier trade / search must not reach the script (pure virtual call on it)
              CInventoryOwner* io = self->GetValidPartner();
              if (io)
              {
                  CGameObject* GO = smart_cast<CGameObject*>(io);
                  return GO->lua_game_object();
              }

              return nullptr;
            })
            .def("GetInvBox", +[](CUIActorMenu* self)  -> CScriptGameObject* {
              CInventoryBox* inv_box = self->GetValidInvBox();
              if (inv_box)
              {
                  CGameObject* GO = smart_cast<CGameObject*>(inv_box);
                  return GO->lua_game_object();
              }

              return nullptr;
            })
            .def("SetPartner", +[](CUIActorMenu* self, CScriptGameObject* GO) {
              CInventoryOwner* io = GO->object().cast_inventory_owner();
              if (io)
                  self->SetPartner(io);
            })
            .def("SetInvBox", +[](CUIActorMenu* self, CScriptGameObject* GO) {
              CInventoryBox* inv_box = smart_cast<CInventoryBox*>(&GO->object());
              if (inv_box)
                  self->SetInvBox(inv_box);
            })
            .def("SetActor", +[](CUIActorMenu* self) {
              self->SetActor(Actor()->cast_inventory_owner());
            }),

        class_<CUIPdaWnd, CUIDialogWnd>("CUIPdaWnd")
            .def(constructor<>())
            .def("IsShown", &CUIPdaWnd::IsShown)
            .def("ShowDialog", &CUIPdaWnd::ShowDialog)
            .def("HideDialog", &CUIPdaWnd::HideDialog)
            .def("SetActiveSubdialog", +[](CUIPdaWnd* self, pcstr section) { self->SetActiveSubdialog(section); })
            .def("SetActiveDialog", &CUIPdaWnd::SetActiveDialog)
            .def("GetActiveDialog", &CUIPdaWnd::GetActiveDialog)
            .def("GetActiveSection", &CUIPdaWnd::GetActiveSection)
            .def("GetTabControl", &CUIPdaWnd::GetTabControl)
            // The block of the map buttons (btn_nav_parent of pda_map.xml), nil without the map or the block: the shell of
            // the special modes (gw_meat_pda.script) moves it, its frame covers the PDA bezel the block stands on
            .def("GetMapNavWnd", +[](CUIPdaWnd* self) -> CUIWindow*
            {
                return self->pUIMapWnd ? self->pUIMapWnd->GetNavParent() : nullptr;
            })
    ];

    module(luaState, "ActorMenu")
    [
        // Without a game (main menu) there is no game UI: nil / mmUndefined instead of a null dereference
        def("get_pda_menu", +[]() -> CUIPdaWnd* { return CurrentGameUI() ? &CurrentGameUI()->GetPdaMenu() : nullptr; }),
        def("get_actor_menu", +[]() -> CUIActorMenu* { return CurrentGameUI() ? &CurrentGameUI()->GetActorMenu() : nullptr; }),
        def("get_menu_mode", +[]() { return CurrentGameUI() ? CurrentGameUI()->GetActorMenu().GetMenuMode() : mmUndefined; }),
        def("get_maingame", +[]() -> CUIMainIngameWnd* { return CurrentGameUI() ? CurrentGameUI()->UIMainIngameWnd : nullptr; }),
        // plans/addon_companion_extended/npc_equipment.md: the mode "equipment of the partner" of the exchange window.
        // set_partner_equipment(id) - for the next opening of the window with that live stalker (npc:use(db.actor) right
        // after; the request lives 3 s and is dropped when the window closes); id < 0 drops the request.
        // is_partner_equipment() - the window is open in this mode now
        def("set_partner_equipment", +[](int id)
        {
            if (CurrentGameUI())
                CurrentGameUI()->GetActorMenu().SetPartnerEquipmentRequest(id >= 0 && id < 0xffff ? u16(id) : u16(-1));
        }),
        def("is_partner_equipment", +[]() { return CurrentGameUI() && CurrentGameUI()->GetActorMenu().IsPartnerEquipmentMode(); })
    ];
}
