#include "StdAfx.h"
#include "UIActorMenu.h"
#include "UITradeBar.h"
#include "Inventory.h"
#include "InventoryOwner.h"
#include "UIInventoryUtilities.h"
#include "UIItemInfo.h"
#include "Level.h"
#include "UICellItemFactory.h"
#include "UIDragDropListEx.h"
#include "UIDragDropReferenceList.h"
#include "UICellCustomItems.h"
#include "UIItemInfo.h"
#include "UIOutfitInfo.h"
#include "xrUICore/Windows/UIFrameLineWnd.h"
#include "xrUICore/PropertiesBox/UIPropertiesBox.h"
#include "xrUICore/ListBox/UIListBoxItem.h"
#include "UIMainIngameWnd.h"
#include "UIGameCustom.h"
#include "eatable_item_object.h"
#include "Silencer.h"
#include "Scope.h"
#include "GrenadeLauncher.h"
#include "Artefact.h"
#include "eatable_item.h"
#include "BottleItem.h"
#include "WeaponMagazined.h"
#include "medkit.h"
#include "antirad.h"
#include "CustomOutfit.h"
#include "ActorHelmet.h"
#include "xrUICore/Cursor/UICursor.h"
#include "MPPlayersBag.h"
#include "player_hud.h"
#include "CustomDetector.h"
#include "PDA.h"
#include "actor_defs.h"
#include "script_game_object_impl.h"
#include "addon_object_events.h"

#include "xrCore/Threading/ParallelFor.hpp"

void move_item_from_to(u16 from_id, u16 to_id, u16 what_id);

#if defined(XR_PLATFORM_WINDOWS)
namespace
{
// Separate function: __try must not span C++ objects that unwind (C2712). Isolates parent_id AV
// when CUICellItem::m_pData is stale (vtable/member read ~0x130) even if parent_id is noinline.
u16 ui_actor_menu_safe_parent_id(PIItem item)
{
    if (!item)
        return u16(-1);
    __try { return item->parent_id(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return u16(-1); }
}
} // namespace
#endif

void CUIActorMenu::InitInventoryMode()
{
    ApplyMenuTheme("inventory");
    ShowIfExist(m_pInventoryWnd, true);
    m_pLists[eInventoryBagList]->Show(true);
    m_pLists[eInventoryBeltList]->Show(true);
    m_pLists[eInventoryOutfitList]->Show(true);
    ShowIfExist(m_pLists[eInventoryHelmetList], true);
    ShowIfExist(m_pLists[eInventoryDetectorList], true);
    ShowIfExist(m_pLists[eInventoryBinocularList], true);
    ShowIfExist(m_pLists[eInventoryGrenadeList], true);
    ShowIfExist(m_pLists[eInventoryBoltList], true);
    ShowIfExist(m_pLists[eInventoryPdaList], true);
    ShowIfExist(m_pLists[eInventoryBackpackList], true);
    ShowIfExist(m_pLists[eInventoryKnifeList], true);
    m_pLists[eInventoryPistolList]->Show(true);
    m_pLists[eInventoryAutomaticList]->Show(true);
    ShowIfExist(m_pQuickSlot, true);
    ShowIfExist(m_pLists[eTrashList], true);
    ShowIfExist(m_clock_value, true);

    InitInventoryContents(m_pLists[eInventoryBagList]);

    VERIFY(CurrentGameUI());
    CurrentGameUI()->UIMainIngameWnd->ShowZoneMap(true);
}

void CUIActorMenu::DeInitInventoryMode()
{
    ShowIfExist(m_pInventoryWnd, false);
    ShowIfExist(m_pLists[eTrashList], false);
    ShowIfExist(m_clock_value, false);
    clear_highlight_lists();
}

void CUIActorMenu::SendEvent_ActivateSlot(u16 slot, u16 recipient)
{
    NET_Packet P;
    CGameObject::u_EventGen(P, GEG_PLAYER_ACTIVATE_SLOT, recipient);
    P.w_u16(slot);
    CGameObject::u_EventSend(P);
    clear_highlight_lists();
}

void CUIActorMenu::SendEvent_Item2Slot(PIItem pItem, u16 recipient, u16 slot_id)
{
    if (pItem->parent_id() != recipient)
        move_item_from_to(pItem->parent_id(), recipient, pItem->object_id());

    NET_Packet P;
    CGameObject::u_EventGen(P, GEG_PLAYER_ITEM2SLOT, pItem->object().H_Parent()->ID());
    P.w_u16(pItem->object().ID());
    P.w_u16(slot_id);
    CGameObject::u_EventSend(P);

    PlaySnd(eItemToSlot);
    clear_highlight_lists();
};

void CUIActorMenu::SendEvent_Item2Belt(PIItem pItem, u16 recipient)
{
    if (pItem->parent_id() != recipient)
        move_item_from_to(pItem->parent_id(), recipient, pItem->object_id());

    NET_Packet P;
    CGameObject::u_EventGen(P, GEG_PLAYER_ITEM2BELT, pItem->object().H_Parent()->ID());
    P.w_u16(pItem->object().ID());
    CGameObject::u_EventSend(P);

    PlaySnd(eItemToBelt);
    clear_highlight_lists();
};

void CUIActorMenu::SendEvent_Item2Ruck(PIItem pItem, u16 recipient)
{
    if (pItem->parent_id() != recipient)
        move_item_from_to(pItem->parent_id(), recipient, pItem->object_id());

    NET_Packet P;
    CGameObject::u_EventGen(P, GEG_PLAYER_ITEM2RUCK, pItem->object().H_Parent()->ID());
    P.w_u16(pItem->object().ID());
    CGameObject::u_EventSend(P);

    PlaySnd(eItemToRuck);
    clear_highlight_lists();
};

void CUIActorMenu::SendEvent_Item_Eat(PIItem pItem, u16 recipient)
{
    if (pItem->parent_id() != recipient)
        move_item_from_to(pItem->parent_id(), recipient, pItem->object_id());

    NET_Packet P;
    CGameObject::u_EventGen(P, GEG_PLAYER_ITEM_EAT, recipient);
    P.w_u16(pItem->object().ID());
    CGameObject::u_EventSend(P);
    clear_highlight_lists();
};

void CUIActorMenu::SendEvent_Item_Drop(PIItem pItem, u16 recipient, bool ask_addons)
{
    if (!pItem)
        return;
    // actor_on_before_item_drop (engine gaps P30): a subscriber may keep the item in the inventory
    if (ask_addons && recipient == m_pActorInvOwner->object_id() &&
        !gw::addons::objevents::ActorBeforeItemDrop(&pItem->object()))
        return;

#if defined(XR_PLATFORM_WINDOWS)
    const u16 parent = ui_actor_menu_safe_parent_id(pItem);
#else
    const u16 parent = pItem->parent_id();
#endif

    if (parent != recipient)
    {
#ifndef MASTER_GOLD
        Msg("! CUIActorMenu::SendEvent_Item_Drop: parent mismatch [%u != %u], skip", parent, recipient);
#endif
        return;
    }

    if (!IsGameTypeSingle())
        pItem->DenyTrade();
    // pItem->SetDropManual			(TRUE);
    NET_Packet P;
#if defined(XR_PLATFORM_WINDOWS)
    __try
    {
        pItem->object().u_EventGen(P, GE_OWNERSHIP_REJECT, parent);
        P.w_u16(pItem->object().ID());
        pItem->object().u_EventSend(P);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Msg("! CUIActorMenu::SendEvent_Item_Drop: exception while sending drop event");
        return;
    }
#else
    pItem->object().u_EventGen(P, GE_OWNERSHIP_REJECT, parent);
    P.w_u16(pItem->object().ID());
    pItem->object().u_EventSend(P);
#endif
    PlaySnd(eDropItem);
    clear_highlight_lists();
}

void CUIActorMenu::DropAllCurrentItem()
{
    PIItem current = CurrentIItem();
    if (current && !current->IsQuestItem())
    {
        CUICellItem* current_cell = CurrentItem();
        if (!current_cell)
        {
            SetCurrentItem(NULL);
            return;
        }
        // actor_on_before_item_drop (engine gaps P30): asked once for the stack (its first item), before its cells
        // are taken apart
        if (!gw::addons::objevents::ActorBeforeItemDrop(&current->object()))
        {
            SetCurrentItem(NULL);
            return;
        }

        u32 const cnt = current_cell->ChildsCount();
        for (u32 i = 0; i < cnt; ++i)
        {
            CUICellItem* itm = current_cell->PopChild(NULL);
            if (!itm)
                break;
            PIItem iitm = (PIItem)itm->m_pData;
            if (iitm)
                SendEvent_Item_Drop(iitm, m_pActorInvOwner->object_id(), false);
        }

        SendEvent_Item_Drop(current, m_pActorInvOwner->object_id(), false);
    }
    SetCurrentItem(NULL);
}

bool CUIActorMenu::DropAllItemsFromRuck(bool quest_force)
{
    if (!IsShown() || !m_pLists[eInventoryBagList] || m_currMenuMode != mmInventory)
    {
        return false;
    }

    u32 const ci_count = m_pLists[eInventoryBagList]->ItemsCount();
    for (u32 i = 0; i < ci_count; ++i)
    {
        CUICellItem* ci = m_pLists[eInventoryBagList]->GetItemIdx(i);
        VERIFY(ci);
        PIItem item = (PIItem)ci->m_pData;
        VERIFY(item);

        if (!quest_force && item->IsQuestItem())
        {
            continue;
        }
        // actor_on_before_item_drop (engine gaps P30): once per stack, before its cells are taken apart
        if (!gw::addons::objevents::ActorBeforeItemDrop(&item->object()))
            continue;

        u32 const cnt = ci->ChildsCount();
        for (u32 j = 0; j < cnt; ++j)
        {
            CUICellItem* child_ci = ci->PopChild(NULL);
            PIItem child_item = (PIItem)child_ci->m_pData;
            SendEvent_Item_Drop(child_item, m_pActorInvOwner->object_id(), false);
        }
        SendEvent_Item_Drop(item, m_pActorInvOwner->object_id(), false);
    }

    SetCurrentItem(NULL);
    return true;
}

bool FindItemInList(CUIDragDropListEx* lst, PIItem pItem, CUICellItem*& ci_res)
{
    u32 count = lst->ItemsCount();
    for (u32 i = 0; i < count; ++i)
    {
        CUICellItem* ci = lst->GetItemIdx(i);
        for (u32 j = 0; j < ci->ChildsCount(); ++j)
        {
            CUIInventoryCellItem* ici = smart_cast<CUIInventoryCellItem*>(ci->Child(j));
            if (ici->object() == pItem)
            {
                ci_res = ici;
                // lst->RemoveItem(ci,false);
                return true;
            }
        }

        CUIInventoryCellItem* ici = smart_cast<CUIInventoryCellItem*>(ci);
        if (ici->object() == pItem)
        {
            ci_res = ci;
            // lst->RemoveItem(ci,false);
            return true;
        }
    }
    return false;
}

bool RemoveItemFromList(CUIDragDropListEx* lst, PIItem pItem)
{ // fixme
    CUICellItem* ci = NULL;
    if (FindItemInList(lst, pItem, ci))
    {
        R_ASSERT(ci);

        CUICellItem* dying_cell = lst->RemoveItem(ci, false);
        xr_delete(dying_cell);

        return true;
    }
    else
        return false;
}

void CUIActorMenu::OnInventoryAction(PIItem pItem, u16 action_type)
{
    CUIDragDropListEx* all_lists[] =
    {
        m_pLists[eInventoryBeltList], m_pLists[eInventoryKnifeList], m_pLists[eInventoryPistolList], m_pLists[eInventoryAutomaticList],
        m_pLists[eInventoryBackpackList], m_pLists[eInventoryOutfitList], m_pLists[eInventoryHelmetList], m_pLists[eInventoryDetectorList],
        m_pLists[eInventoryBinocularList], m_pLists[eInventoryGrenadeList], m_pLists[eInventoryBoltList], m_pLists[eInventoryPdaList],
        m_pLists[eInventoryBagList], m_pLists[eTradeActorBagList], m_pLists[eTradeActorList]
    };

    switch (action_type)
    {
    case GE_TRADE_BUY:
    case GE_OWNERSHIP_TAKE:
    {
        if (m_pEquipOwner)
        {
            // npc_equipment.md: an item of the partner goes where it lies (its slot, belt, bag), an item of the actor -
            // to the bag of the actor (its slots are not shown; the window sends it to the ruck, ITEM2RUCK follows)
            CUIDragDropListEx* lst_to_add = nullptr;
            const SInvItemPlace pl = pItem->m_ItemCurrPlace;
            if (IsPartnerEquipItem(pItem))
            {
                if (pl.type == eItemPlaceSlot)
                    lst_to_add = GetSlotList(pl.slot_id);
                else if (pl.type == eItemPlaceBelt)
                    lst_to_add = GetListByType(iActorBelt);
                else
                    lst_to_add = GetListByType(iDeadBodyBag);
            }
            else if (pItem->parent_id() == m_pActorInvOwner->object_id())
                lst_to_add = GetListByType(iActorBag);

            bool b_already = false;
            for (CUIDragDropListEx* curr : all_lists)
            {
                if (!curr)
                    continue;
                CUICellItem* ci = nullptr;
                if (FindItemInList(curr, pItem, ci))
                {
                    if (lst_to_add != curr)
                        RemoveItemFromList(curr, pItem);
                    else
                        b_already = true;
                }
            }
            CUICellItem* ci = nullptr;
            if (FindItemInList(m_pLists[eSearchLootBagList], pItem, ci))
            {
                if (lst_to_add != m_pLists[eSearchLootBagList])
                    RemoveItemFromList(m_pLists[eSearchLootBagList], pItem);
                else
                    b_already = true;
            }
            if (!b_already && lst_to_add)
                lst_to_add->SetItem(create_cell_item(pItem));
            if (m_pActorInvOwner && m_pQuickSlot)
                m_pQuickSlot->ReloadReferences(m_pActorInvOwner);
            break;
        }

        bool b_already = false;

        CUIDragDropListEx* lst_to_add = nullptr;
        SInvItemPlace pl = pItem->m_ItemCurrPlace;

        if (pl.type == eItemPlaceSlot)
            lst_to_add = GetSlotList(pl.slot_id);
        else if (pl.type == eItemPlaceBelt)
            lst_to_add = GetListByType(iActorBelt);
        else /* if(pl.type==eItemPlaceRuck)*/
        {
            if (pItem->parent_id() == m_pActorInvOwner->object_id())
                lst_to_add = GetListByType(iActorBag);
            else
                lst_to_add = GetListByType(iDeadBodyBag);
        }

        for (auto& curr : all_lists)
        {
            if (!curr) // m_pLists[eInventoryHelmetList] can be nullptr
                continue;
            CUICellItem* ci = nullptr;

            if (FindItemInList(curr, pItem, ci))
            {
                if (lst_to_add != curr)
                {
                    RemoveItemFromList(curr, pItem);
                }
                else
                {
                    b_already = true;
                }
                // break;
            }
        }
        CUICellItem* ci = nullptr;
        if (GetMenuMode() == mmDeadBodySearch && FindItemInList(m_pLists[eSearchLootBagList], pItem, ci))
            break;

        if (!b_already)
        {
            if (lst_to_add)
            {
                CUICellItem* itm = create_cell_item(pItem);
                lst_to_add->SetItem(itm);
            }
        }
        if (m_pActorInvOwner && m_pQuickSlot)
            m_pQuickSlot->ReloadReferences(m_pActorInvOwner);
    }
    break;
    case GE_TRADE_SELL:
    case GE_OWNERSHIP_REJECT:
    {
        if (CUIDragDropListEx::m_drag_item)
        {
            CUIInventoryCellItem* ici = smart_cast<CUIInventoryCellItem*>(CUIDragDropListEx::m_drag_item->ParentItem());
            R_ASSERT(ici);
            if (ici->object() == pItem)
            {
                CUIDragDropListEx* _drag_owner = ici->OwnerList();
                _drag_owner->DestroyDragItem();
            }
        }

        for (auto& curr : all_lists)
        {
            if (!curr) // m_pLists[eInventoryHelmetList] can be nullptr
                continue;

            if (RemoveItemFromList(curr, pItem))
            {
#ifdef DEBUG
                Msg("all ok. item [%d] removed from list", pItem->object_id());
#endif
                break;
            }
        }
        // npc_equipment.md: the bag of the partner is not in all_lists
        if (m_pEquipOwner)
            RemoveItemFromList(m_pLists[eSearchLootBagList], pItem);

        if (m_pActorInvOwner && m_pQuickSlot)
            m_pQuickSlot->ReloadReferences(m_pActorInvOwner);
    }
    break;
    }
    UpdateItemsPlace();
}
void CUIActorMenu::AttachAddon(PIItem item_to_upgrade, PIItem addon_item)
{
    PlaySnd(eAttachAddon);
    R_ASSERT(item_to_upgrade);
    if (OnClient())
    {
        NET_Packet P;
        CGameObject::u_EventGen(P, GE_ADDON_ATTACH, item_to_upgrade->object().ID());
        P.w_u16(addon_item->object().ID());
        CGameObject::u_EventSend(P);
    };

    item_to_upgrade->Attach(addon_item, true);

    SetCurrentItem(NULL);
}

void CUIActorMenu::DetachAddon(u32 addon_id, PIItem itm)
{
    PlaySnd(eDetachAddon);
    if (OnClient())
    {
        NET_Packet P;
        if (itm == NULL)
            CGameObject::u_EventGen(P, GE_ATTACHMENT_DETACH, CurrentIItem()->object().ID());
        else
            CGameObject::u_EventGen(P, GE_ATTACHMENT_DETACH, itm->object().ID());

        P.w_u32(addon_id);
        CGameObject::u_EventSend(P);
        return;
    }
    if (itm == NULL)
        CurrentIItem()->Detach(addon_id);
    else
        itm->Detach(addon_id);
}

void CUIActorMenu::DetachAddon(LPCSTR addon_name, PIItem itm)
{
    PlaySnd(eDetachAddon);
    if (OnClient())
    {
        NET_Packet P;
        if (itm == NULL)
            CGameObject::u_EventGen(P, GE_ADDON_DETACH, CurrentIItem()->object().ID());
        else
            CGameObject::u_EventGen(P, GE_ADDON_DETACH, itm->object().ID());

        P.w_stringZ(addon_name);
        CGameObject::u_EventSend(P);
        return;
    }
    if (itm == NULL)
        CurrentIItem()->Detach(addon_name, true);
    else
        itm->Detach(addon_name, true);
}

void CUIActorMenu::InitCellForSlot(u16 slot_idx)
{
    //VERIFY(KNIFE_SLOT <= slot_idx && slot_idx <= LAST_SLOT);
    // npc_equipment.md: the slots of the partner in the equipment mode
    PIItem item = EquipOwner()->inventory().ItemFromSlot(slot_idx);
    if (!item)
        return;

    CUIDragDropListEx* curr_list = GetSlotList(slot_idx);
    if (!curr_list)
        return;
    CUICellItem* cell_item = create_cell_item(item);
    curr_list->SetItem(cell_item);
    if (m_currMenuMode == mmTrade && m_pPartnerInvOwner)
        ColorizeItem(cell_item, !CanMoveToPartner(item));

    // CCustomOutfit* outfit = smart_cast<CCustomOutfit*>(item);
    // if(outfit)
    //	outfit->ReloadBonesProtection();

    // CHelmet* helmet = smart_cast<CHelmet*>(item);
    // if(helmet)
    //	helmet->ReloadBonesProtection();
}

bool is_item_in_list(CUIDragDropListEx* pList, PIItem item); // UIActorMenuTrade.cpp

void CUIActorMenu::InitInventoryContents(CUIDragDropListEx* pBagList, bool onlyBagList /*= false*/)
{
    ClearAllLists();
    m_pMouseCapturer = NULL;
    m_UIPropertiesBox->Hide();
    SetCurrentItem(NULL);

    FillActorBag(pBagList, onlyBagList, nullptr);

    if (onlyBagList)
        return;

    InitEquipmentCells();

    if (m_pQuickSlot)
        m_pQuickSlot->ReloadReferences(m_pActorInvOwner);
}

void CUIActorMenu::FillActorBag(CUIDragDropListEx* curr_list, bool onlyBagList, CUIDragDropListEx* exclude)
{
    SetInvGridSize(curr_list);

    TIItemContainer ruck_list;
    if (onlyBagList)
        m_pActorInvOwner->inventory().AddAvailableItems(ruck_list, true);
    else
        ruck_list = m_pActorInvOwner->inventory().m_ruck;

    std::sort(ruck_list.begin(), ruck_list.end(), InventoryUtilities::GreaterRoomInRuck);
    ArrangeBagItems(ruck_list, "actor_bag");

    for (PIItem item : ruck_list)
    {
        CMPPlayersBag* bag = smart_cast<CMPPlayersBag*>(&item->object());
        if (bag)
            continue;
        if (exclude && is_item_in_list(exclude, item))
            continue;

        CUICellItem* itm = create_cell_item(item);
        curr_list->SetItem(itm);
        if (m_currMenuMode == mmTrade && m_pPartnerInvOwner)
            ColorizeItem(itm, !CanMoveToPartner(item));
    }
}

void CUIActorMenu::ArrangeBagItems(TIItemContainer& items, pcstr list_name) const
{
    if (items.empty())
        return;

    luabind::functor<luabind::object> funct;
    if (!GEnv.ScriptEngine->functor("actor_menu_inventory.CUIActorMenu_ArrangeItems", funct))
        return;

    lua_State* L = GEnv.ScriptEngine->lua();
    luabind::object ids = luabind::newtable(L);
    int index = 1;
    for (PIItem item : items)
        ids[index++] = int(item->object_id());

    const luabind::object result = funct(ids, list_name, int(m_currMenuMode));
    if (!result.is_valid() || luabind::type(result) != LUA_TTABLE)
        return; // nil: the default order, everything shown

    // the array part in its order; an unknown or a repeated id is skipped, a missing item is not shown
    TIItemContainer arranged;
    arranged.reserve(items.size());
    const int limit = int(items.size()) * 2 + 1;
    for (int i = 1; i <= limit; ++i)
    {
        const luabind::object value = result[i];
        const int type = luabind::type(value);
        if (type == LUA_TNIL)
            break;
        if (type != LUA_TNUMBER)
            continue;
        const int id = luabind::object_cast<int>(value);
        const auto found = std::find_if(items.begin(), items.end(),
            [id](PIItem item) { return item && int(item->object_id()) == id; });
        if (found == items.end())
            continue;
        arranged.push_back(*found);
        *found = nullptr;
    }
    items.swap(arranged);
}

void CUIActorMenu::RequestReloadLists()
{
    if (m_currMenuMode == mmUndefined || m_currMenuMode == mmUpgrade)
        return;
    // the net events of the moves of Lua are handled within a frame or two
    m_reload_lists_frame = Device.dwFrame + 2;
}

void CUIActorMenu::ReloadBagLists()
{
    m_pMouseCapturer = nullptr;
    m_UIPropertiesBox->Hide();
    SetCurrentItem(nullptr);

    switch (m_currMenuMode)
    {
    case mmInventory:
    {
        InitInventoryContents(m_pLists[eInventoryBagList]);
        UpdateOutfit();
        UpdateActor();
        break;
    }
    case mmTrade:
    {
        if (!EnsureTradePartnerValid())
            break;
        // the deal lists stay as they are: only the bags are refilled, the items of the deal are not repeated
        CUIDragDropListEx* actor_bag = m_pLists[eTradeActorBagList];
        actor_bag->ClearAll(true);
        FillActorBag(actor_bag, m_pLists[eSearchLootActorBagList] != m_pLists[eInventoryBagList],
            m_pLists[eTradeActorList]);
        InitPartnerInventoryContents();
        UpdatePrices();
        break;
    }
    case mmDeadBodySearch:
    {
        // The body / the box may be gone since the window opened (removed, then addons.inventory_reload or an earlier
        // RequestReloadLists): close the window, nothing is read from the freed object (the partner and the box are
        // looked up by their ids)
        const bool has_partner = m_pPartnerInvOwner || m_partnerInvOwnerNetId != u16(-1);
        if (has_partner ? !EnsureTradePartnerValid() : !EnsureInvBoxValid())
        {
            HideDialog();
            return;
        }
        CUIDragDropListEx* actor_bag = m_pLists[eSearchLootActorBagList];
        InitInventoryContents(actor_bag, actor_bag != m_pLists[eInventoryBagList]);
        if (m_pEquipOwner)
            FillPartnerEquipmentBag();
        else
            FillSearchPartnerBag();
        UpdateDeadBodyBag();
        UpdateOutfit();
        UpdateActor();
        break;
    }
    default: break;
    }
    highlight_equipped();
}

void CUIActorMenu::InitEquipmentCells()
{
    // npc_equipment.md: the slots and the belt of the partner in the equipment mode, of the actor otherwise
    CInventoryOwner* equip_owner = EquipOwner();
    CUIDragDropListEx* curr_list = nullptr;

    // Slots
    InitCellForSlot(INV_SLOT_2);
    InitCellForSlot(INV_SLOT_3);
    InitCellForSlot(OUTFIT_SLOT);
    InitCellForSlot(DETECTOR_SLOT);
    InitCellForSlot(GRENADE_SLOT);
    InitCellForSlot(HELMET_SLOT);
    InitCellForSlot(BACKPACK_SLOT);

    //Alundaio
    if (!equip_owner->inventory().SlotIsPersistent(KNIFE_SLOT))
        InitCellForSlot(KNIFE_SLOT);
    if (!equip_owner->inventory().SlotIsPersistent(BOLT_SLOT))
        InitCellForSlot(BOLT_SLOT);
    if (!equip_owner->inventory().SlotIsPersistent(BINOCULAR_SLOT))
        InitCellForSlot(BINOCULAR_SLOT);
    if (!equip_owner->inventory().SlotIsPersistent(ARTEFACT_SLOT))
        InitCellForSlot(ARTEFACT_SLOT);
    if (!equip_owner->inventory().SlotIsPersistent(PDA_SLOT))
        InitCellForSlot(PDA_SLOT);
    //if (!m_pActorInvOwner->inventory().SlotIsPersistent(TORCH_SLOT))
    //    InitCellForSlot(TORCH_SLOT); // Alundaio: TODO find out why this crash when you unequip

    //for custom slots that exist past LAST_SLOT
    for (u16 i = SLOTS_COUNT; i <= equip_owner->inventory().LastSlot(); ++i)
    {
        if (!equip_owner->inventory().SlotIsPersistent(i))
            InitCellForSlot(i);
    }
    //-Alundaio

    curr_list = m_pLists[eInventoryBeltList];
    TIItemContainer::iterator itb = equip_owner->inventory().m_belt.begin();
    TIItemContainer::iterator ite = equip_owner->inventory().m_belt.end();
    for (; itb != ite; ++itb)
    {
        CUICellItem* itm = create_cell_item(*itb);
        curr_list->SetItem(itm);
        if (m_currMenuMode == mmTrade && m_pPartnerInvOwner)
            ColorizeItem(itm, !CanMoveToPartner(*itb));
    }
}

bool CUIActorMenu::TryActiveSlot(CUICellItem* itm)
{
    PIItem iitem = (PIItem)itm->m_pData;
    u16 slot = iitem->BaseSlot();

    if (slot == GRENADE_SLOT)
    {
    }
    if (slot == DETECTOR_SLOT)
    {
    }
    return false;
}

bool CUIActorMenu::ToSlotScript(CScriptGameObject* GO, bool force_place, u16 slot_id)
{
    CInventoryItem* iitem = smart_cast<CInventoryItem*>(GO->object().dcast_GameObject());

    if (!iitem || !m_pActorInvOwner->inventory().InRuck(iitem))
        return false;

    CUIDragDropListEx* invlist = GetListByType(iActorBag);
    CUICellContainer* c = invlist->GetContainer();
    auto& child_list = c->GetChildWndList();

    for (CUIWindow* it : child_list)
    {
        CUICellItem* i = static_cast<CUICellItem*>(it);
        PIItem pitm = static_cast<PIItem>(i->m_pData);
        if (pitm == iitem)
        {
            ToSlot(i, force_place, slot_id);
            return true;
        }
    }
    return false;
}

bool CUIActorMenu::ToSlot(CUICellItem* itm, bool force_place, u16 slot_id)
{
    CUIDragDropListEx* old_owner = itm->OwnerList();
    PIItem iitem = (PIItem)itm->m_pData;

    // npc_equipment.md: in the equipment mode the slots belong to the partner
    CInventoryOwner* equip_owner = EquipOwner();
    const bool partner_equip = m_pEquipOwner != nullptr;

    bool b_own_item = (iitem->parent_id() == equip_owner->object_id());
    if (slot_id == HELMET_SLOT)
    {
        CCustomOutfit* pOutfit = equip_owner->GetOutfit();
        if (pOutfit && !pOutfit->IsHelmetAllowed())
            return false;
    }

    if (equip_owner->inventory().CanPutInSlot(iitem, slot_id))
    {
        CUIDragDropListEx* new_owner = GetSlotList(slot_id);

        //Alundaio
        if (!new_owner)
            return true;

        if (partner_equip && !PartnerEquipmentCanMove(iitem, true, "slot", slot_id))
            return false;

        /*if (slot_id == GRENADE_SLOT || !new_owner)
        {
            return true; // fake, sorry (((
        }
        else*/ if (slot_id == OUTFIT_SLOT)
        {
            CCustomOutfit* pOutfit = smart_cast<CCustomOutfit*>(iitem);
            if (pOutfit && !pOutfit->IsHelmetAllowed())
            {
                CUIDragDropListEx* helmet_list = GetSlotList(HELMET_SLOT);
                if (helmet_list && helmet_list->ItemsCount() == 1)
                {
                    CUICellItem* helmet_cell = helmet_list->GetItemIdx(0);
                    // npc_equipment.md: the helmet of the partner goes to its ruck
                    if (partner_equip)
                        ToPartnerRuck(helmet_cell, false, false, false);
                    else
                        ToBag(helmet_cell, false, false);
                }
            }
        }

        // the partner's own item does not activate the slot: its planner chooses what is in the hands
        [[maybe_unused]] const bool result = !b_own_item || equip_owner->inventory().Slot(slot_id, iitem, partner_equip);
        VERIFY(result);

        CUICellItem* i = old_owner->RemoveItem(itm, (old_owner == new_owner));

        while (i->ChildsCount())
        {
            CUICellItem* child = i->PopChild(nullptr);
            old_owner->SetItem(child);
        }

        new_owner->SetItem(i);

        if (partner_equip)
        {
            // an item of the actor moves to the partner, which puts it to the slot (CInventoryOwner::OnEquipmentEvent)
            if (!b_own_item)
                SendEvent_PartnerItem2Place(iitem, GEG_PLAYER_ITEM2SLOT, slot_id);
            else
            {
                PlaySnd(eItemToSlot);
                clear_highlight_lists();
            }
        }
        else
        {
            SendEvent_Item2Slot(iitem, m_pActorInvOwner->object_id(), slot_id);

            SendEvent_ActivateSlot(slot_id, m_pActorInvOwner->object_id());
        }

        // ColorizeItem						( itm, false );
        if (slot_id == OUTFIT_SLOT)
            MoveArtefactsToBag();

        return true;
    }
    else
    { // in case slot is busy
        if (!force_place || slot_id == NO_ACTIVE_SLOT)
            return false;

        if (equip_owner->inventory().SlotIsPersistent(slot_id) && (slot_id != DETECTOR_SLOT && slot_id != BINOCULAR_SLOT))
            return false;

        if (slot_id == KNIFE_SLOT && equip_owner->inventory().CanPutInSlot(iitem, KNIFE_SLOT))
            return ToSlot(itm, force_place, KNIFE_SLOT);

        if (slot_id == INV_SLOT_2 && equip_owner->inventory().CanPutInSlot(iitem, INV_SLOT_3) && CallOfPripyatMode)
            return ToSlot(itm, force_place, INV_SLOT_3);

        if (slot_id == INV_SLOT_3 && equip_owner->inventory().CanPutInSlot(iitem, INV_SLOT_2) && CallOfPripyatMode)
            return ToSlot(itm, force_place, INV_SLOT_2);

        CUIDragDropListEx* slot_list = GetSlotList(slot_id);
        if (!slot_list)
            return false;

        const PIItem _iitem = equip_owner->inventory().ItemFromSlot(slot_id);

        CUIDragDropListEx* invlist = GetListByType(iActorBag);
        if (invlist != slot_list)
        {
            if (slot_list->ItemsCount() != 1)
                return false;

            CUICellItem* slot_cell = slot_list->GetItemIdx(0);
            if (!(slot_cell && static_cast<PIItem>(slot_cell->m_pData) == _iitem))
                return false;

            // npc_equipment.md: what the slot of the partner held goes to the ruck of the partner (asked first: the
            // slot is not freed for an item that may not go there)
            if (partner_equip)
            {
                if (!PartnerEquipmentCanMove(iitem, true, "slot", slot_id))
                    return false;
                if (!ToPartnerRuck(slot_cell, false, false, false))
                    return false;
            }
            else if (ToBag(slot_cell, false, false) == false)
                return false;
        }
        else
        {
            //Alundaio: Since the player's inventory is being used as a slot we need to search for cell with matching m_pData
            auto container = slot_list->GetContainer();
            auto child_list = container->GetChildWndList();
            for (auto& it : child_list)
            {
                CUICellItem* i = static_cast<CUICellItem*>(it);
                const PIItem pitm = static_cast<PIItem>(i->m_pData);
                if (pitm == _iitem)
                {
                    if (ToBag(i, false, false))
                        break;

                    return false;
                }
            }

            return ToSlot(itm, false, slot_id);
        }

        bool result = ToSlot(itm, false, slot_id);
        if (!partner_equip && b_own_item && result && slot_id == DETECTOR_SLOT)
        {
            CCustomDetector* det = smart_cast<CCustomDetector*>(iitem);
            det->ToggleDetector(g_player_hud[0]->attached_item() != NULL
                ? CCustomDetector::EDetectorFastModes::eFast
                : CCustomDetector::EDetectorFastModes::eNone
            );
        }

        return result;
    }
}

bool CUIActorMenu::ToBag(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs, bool ask_addons)
{
    PIItem iitem = (PIItem)itm->m_pData;

    // npc_equipment.md: an item of the partner (its bag, slot, belt) to the bag of the actor - may it go (Lua)
    const bool from_partner = IsPartnerEquipItem(iitem);
    if (from_partner && !PartnerEquipmentCanMove(iitem, false, "ruck", 0))
        return false;

    bool b_own_item = (iitem->parent_id() == m_pActorInvOwner->object_id());

    bool b_already = m_pActorInvOwner->inventory().InRuck(iitem);

    CUIDragDropListEx* old_owner = itm->OwnerList();
    CUIDragDropListEx* new_owner = NULL;
    if (b_use_cursor_pos)
    {
        new_owner = CUIDragDropListEx::m_drag_item->BackList();
        VERIFY(GetListType(new_owner) == iActorBag);
    }
    else
        new_owner = GetListByType(iActorBag);

    if (m_pActorInvOwner->inventory().CanPutInRuck(iitem) || (b_already && (new_owner != old_owner)))
    {
        // actor_on_before_item_to_ruck (plans/addon_inventory_volume): an item comes into the ruck of the actor from
        // outside it. The top item is asked first (refused - nothing moves); a stacked one is asked right before it
        // moves (RemoveItem / PopChild swap the data of the cells, so the order of the moved items is not the order of
        // Child(k)); the stack moves up to the first refused one
        const bool ask = ask_addons && !b_already;
        pcstr source = nullptr;
        if (ask)
        {
            CInventory& inv = m_pActorInvOwner->inventory();
            source = from_partner ? "npc" :
                !b_own_item       ? (m_pInvBox ? "box" : "body") :
                inv.InBelt(iitem) ? "belt" :
                                    "slot";
            if (!gw::addons::objevents::ActorBeforeItemToRuck(&iitem->object(), source))
                return false;
        }

        [[maybe_unused]] bool result = b_already || !b_own_item || m_pActorInvOwner->inventory().Ruck(iitem);
        VERIFY(result);

        if (with_all_childs)
        {
            auto count = itm->ChildsCount();
            for (u16 k = 0; k < count; k++)
            {
                CUICellItem* inv_cell_item = itm->Child(0);

                PIItem iitem2 = (PIItem)inv_cell_item->m_pData;
                if (ask && !gw::addons::objevents::ActorBeforeItemToRuck(&iitem2->object(), source))
                    break;
                [[maybe_unused]] bool result2 = b_already || !b_own_item || m_pActorInvOwner->inventory().Ruck(iitem2);
                VERIFY(result2);

                CUICellItem* ichld = old_owner->RemoveItem(inv_cell_item, (old_owner == new_owner));

                if (b_use_cursor_pos)
                    new_owner->SetItem(ichld, old_owner->GetDragItemPosition());
                else
                    new_owner->SetItem(ichld);

                if (from_partner)
                    SendEvent_PartnerItem2Actor(iitem2);
                else if (!b_already || !b_own_item)
                    SendEvent_Item2Ruck(iitem2, m_pActorInvOwner->object_id());

                if (m_currMenuMode == mmTrade && m_pPartnerInvOwner)
                    ColorizeItem(inv_cell_item, !CanMoveToPartner(iitem2));
            }
        }

        CUICellItem* i = old_owner->RemoveItem(itm, (old_owner == new_owner));
        if (!i)
            return false;

        if (b_use_cursor_pos)
            new_owner->SetItem(i, old_owner->GetDragItemPosition());
        else
            new_owner->SetItem(i);

        if (from_partner)
            SendEvent_PartnerItem2Actor(iitem);
        else if (!b_already || !b_own_item)
            SendEvent_Item2Ruck(iitem, m_pActorInvOwner->object_id());

        if (m_currMenuMode == mmTrade && m_pPartnerInvOwner)
            ColorizeItem(itm, !CanMoveToPartner(iitem));

        return true;
    }
    return false;
}

bool CUIActorMenu::ToBeltScript(CScriptGameObject* GO, bool b_use_cursor_pos)
{
    CInventoryItem* iitem = smart_cast<CInventoryItem*>(GO->object().dcast_GameObject());

    if (!iitem || !m_pActorInvOwner->inventory().InRuck(iitem))
        return false;

    CUIDragDropListEx* invlist = GetListByType(iActorBag);
    CUICellContainer* c = invlist->GetContainer();
    auto child_list = c->GetChildWndList();

    for (CUIWindow* it : child_list)
    {
        CUICellItem* i = static_cast<CUICellItem*>(it);
        PIItem pitm = static_cast<PIItem>(i->m_pData);
        if (pitm == iitem)
        {
            ToBelt(i, b_use_cursor_pos);
            return true;
        }
    }
    return false;
}

bool CUIActorMenu::ToBelt(CUICellItem* itm, bool b_use_cursor_pos)
{
    PIItem iitem = (PIItem)itm->m_pData;
    // npc_equipment.md: in the equipment mode the belt belongs to the partner
    CInventoryOwner* equip_owner = EquipOwner();
    const bool partner_equip = m_pEquipOwner != nullptr;
    bool b_own_item = (iitem->parent_id() == equip_owner->object_id());

    if (equip_owner->inventory().CanPutInBelt(iitem))
    {
        if (partner_equip && !PartnerEquipmentCanMove(iitem, true, "belt", 0))
            return false;

        CUIDragDropListEx* old_owner = itm->OwnerList();
        CUIDragDropListEx* new_owner = NULL;
        if (b_use_cursor_pos)
        {
            new_owner = CUIDragDropListEx::m_drag_item->BackList();
            VERIFY(new_owner == m_pLists[eInventoryBeltList]);
        }
        else
            new_owner = m_pLists[eInventoryBeltList];

        [[maybe_unused]] bool result = !b_own_item || equip_owner->inventory().Belt(iitem);
        VERIFY(result);
        CUICellItem* i = old_owner->RemoveItem(itm, (old_owner == new_owner));

        if (b_use_cursor_pos)
            new_owner->SetItem(i, old_owner->GetDragItemPosition());
        else
            new_owner->SetItem(i);

        if (!b_own_item)
        {
            if (partner_equip)
                SendEvent_PartnerItem2Place(iitem, GEG_PLAYER_ITEM2BELT, 0);
            else
                SendEvent_Item2Belt(iitem, m_pActorInvOwner->object_id());
        }
        else if (partner_equip)
            PlaySnd(eItemToBelt);

        // ColorizeItem						(itm, false);
        return true;
    }
    else
    { // in case belt slot is busy
        if (!iitem->Belt() || equip_owner->inventory().BeltWidth() == 0)
            return false;

        CUIDragDropListEx* belt_list = NULL;
        if (b_use_cursor_pos)
            belt_list = CUIDragDropListEx::m_drag_item->BackList();
        else
            return false;

        Ivector2 belt_cell_pos = belt_list->PickCell(GetUICursor().GetCursorPosition());
        if (belt_cell_pos.x == -1 && belt_cell_pos.y == -1)
            return false;

        //		PIItem	_iitem						= m_pActorInvOwner->inventory().ItemFromSlot(slot_id);

        CUICellItem* slot_cell = belt_list->GetCellAt(belt_cell_pos).m_item;
        //		VERIFY								(slot_cell && ((PIItem)slot_cell->m_pData)==_iitem);

        // npc_equipment.md: what the belt cell of the partner held goes to the ruck of the partner (asked first)
        bool result;
        if (partner_equip)
        {
            if (!slot_cell || !PartnerEquipmentCanMove(iitem, true, "belt", 0))
                return false;
            result = ToPartnerRuck(slot_cell, false, false, false);
            if (!result)
                return false;
        }
        else
            result = ToBag(slot_cell, false, false);
        VERIFY(result);

        result = ToBelt(itm, b_use_cursor_pos);
        return result;
    }
}
CUIDragDropListEx* CUIActorMenu::GetSlotList(u16 slot_idx)
{
    if (slot_idx == NO_ACTIVE_SLOT)
    {
        return NULL;
    }
    switch (slot_idx)
    {
    case KNIFE_SLOT: return m_pLists[eInventoryKnifeList]; break;

    case INV_SLOT_2: return m_pLists[eInventoryPistolList]; break;

    case INV_SLOT_3: return m_pLists[eInventoryAutomaticList]; break;

    case BACKPACK_SLOT: return m_pLists[eInventoryBackpackList]; break;

    case OUTFIT_SLOT: return m_pLists[eInventoryOutfitList]; break;

    case HELMET_SLOT: return m_pLists[eInventoryHelmetList]; break;

    case DETECTOR_SLOT: return m_pLists[eInventoryDetectorList]; break;

    case PDA_SLOT: return m_pLists[eInventoryPdaList]; break;

    case BOLT_SLOT: return m_pLists[eInventoryBoltList]; break;

    case BINOCULAR_SLOT: return m_pLists[eInventoryBinocularList]; break;

    case GRENADE_SLOT: return m_pLists[eInventoryGrenadeList]; break;

    case TORCH_SLOT:
    case ARTEFACT_SLOT: // fake
        if (m_currMenuMode == mmTrade)
        {
            return m_pLists[eTradeActorBagList];
        }
        // npc_equipment.md: these slots of the partner have no list of their own - its items show in its bag
        if (m_pEquipOwner)
            return m_pLists[eSearchLootBagList];
        return m_pLists[eInventoryBagList];
        break;
    };
    return NULL;
}

bool CUIActorMenu::TryUseItem(CUICellItem* cell_itm)
{
    if (!cell_itm)
    {
        return false;
    }
    PIItem item = (PIItem)cell_itm->m_pData;

    CBottleItem* pBottleItem = smart_cast<CBottleItem*>(item);
    CMedkit* pMedkit = smart_cast<CMedkit*>(item);
    CAntirad* pAntirad = smart_cast<CAntirad*>(item);
    CEatableItem* pEatableItem = smart_cast<CEatableItem*>(item);

    if (!(pMedkit || pAntirad || pEatableItem || pBottleItem))
        return false;
    if (!item->Useful())
        return false;

    //cell_itm->UpdateConditionProgressBar(); //Alundaio

    u16 recipient = m_pActorInvOwner->object_id();
    if (item->parent_id() != recipient)
    {
        // move_item_from_to	(itm->parent_id(), recipient, itm->object_id());
        cell_itm->OwnerList()->RemoveItem(cell_itm, false);
    }

    SendEvent_Item_Eat(item, recipient);
    PlaySnd(eItemUse);
    //SetCurrentItem(nullptr);
    return true;
}

bool CUIActorMenu::ToQuickSlot(CUICellItem* itm)
{
    PIItem iitem = (PIItem)itm->m_pData;
    CEatableItemObject* eat_item = smart_cast<CEatableItemObject*>(iitem);
    if (!eat_item)
        return false;

    //Alundaio: Fix deep recursion if placing icon greater then col/row set in actor_menu.xml
    Ivector2 iWH = iitem->GetInvGridRect().rb;
    if (iWH.x > 1 || iWH.y > 1)
        return false;
    //Alundaio: END

    if (m_pQuickSlot)
    {
        u8 slot_idx = u8(m_pQuickSlot->PickCell(GetUICursor().GetCursorPosition()).x);
        if (slot_idx == 255)
            return false;

        m_pQuickSlot->SetItem(create_cell_item(iitem), GetUICursor().GetCursorPosition());
        xr_strcpy(ACTOR_DEFS::g_quick_use_slots[slot_idx], iitem->m_section_id.c_str());
    }
    return true;
}

bool CUIActorMenu::OnItemDropped(PIItem itm, CUIDragDropListEx* new_owner, CUIDragDropListEx* old_owner)
{
    CUICellItem* _citem = (new_owner->ItemsCount() == 1) ? new_owner->GetItemIdx(0) : NULL;
    PIItem _iitem = _citem ? (PIItem)_citem->m_pData : NULL;

    if (!_iitem)
        return false;
    if (!_iitem->CanAttach(itm))
        return false;

    if (old_owner != m_pLists[eInventoryBagList])
        return false;

    PIItem currentItem = CurrentIItem();
    CScope* pScope = smart_cast<CScope*>(currentItem);
    CWeapon* wpn = smart_cast<CWeapon*>(_iitem);
    bool result = false;
    if (pScope && wpn)
    {
        result = wpn->DeterminateParentSlotForAddon(currentItem, _iitem);
        if (!result)
            return result;
    }
    AttachAddon(_iitem, currentItem);

    return true;
}

void CUIActorMenu::TryHidePropertiesBox()
{
    if (m_UIPropertiesBox->IsShown())
    {
        m_UIPropertiesBox->Hide();
    }
}

void CUIActorMenu::ActivatePropertiesBox()
{
    TryHidePropertiesBox();
    if (!(m_currMenuMode == mmInventory || m_currMenuMode == mmDeadBodySearch || m_currMenuMode == mmUpgrade || m_currMenuMode == mmTrade))
    {
        return;
    }

    PIItem item = CurrentIItem();
    if (!item)
    {
        return;
    }

    CUICellItem* cell_item = CurrentItem();
    m_UIPropertiesBox->RemoveAll();
    bool b_show = false;

    if (m_pEquipOwner)
    {
        // npc_equipment.md: an item of the partner - only dress / undress it (the rest of the lines act for the
        // actor); an item of the actor - no dress lines (they would dress the partner from the bag of the actor)
        if (IsPartnerEquipItem(item))
            PropertiesBoxForSlots(item, b_show);
        else
        {
            PropertiesBoxForWeapon(cell_item, item, b_show);
            PropertiesBoxForAddon(item, b_show);
            PropertiesBoxForUsing(item, b_show);
            PropertiesBoxForPlaying(item, b_show);
        }
    }
    else if (m_currMenuMode == mmInventory || m_currMenuMode == mmDeadBodySearch)
    {
        PropertiesBoxForSlots(item, b_show);
        PropertiesBoxForWeapon(cell_item, item, b_show);
        PropertiesBoxForAddon(item, b_show);
        PropertiesBoxForUsing(item, b_show);
        PropertiesBoxForPlaying(item, b_show);
        if (m_currMenuMode == mmInventory)
            PropertiesBoxForDrop(cell_item, item, b_show);
    }
    // else if ( m_currMenuMode == mmDeadBodySearch )
    //{
    //	PropertiesBoxForUsing( item, b_show );
    //}
    else if (m_currMenuMode == mmUpgrade)
    {
        PropertiesBoxForRepair(item, b_show);
    }
    //Alundaio: Ability to donate item to npc during trade
    else if (m_currMenuMode == mmTrade)
    {
        CUIDragDropListEx* invlist = GetListByType(iActorBag);
        if (invlist->IsOwner(cell_item))
            PropertiesBoxForSellItem(item, b_show);
        if (invlist->IsOwner(cell_item))
            PropertiesBoxForSellAllItems(item, b_show);
        if (invlist->IsOwner(cell_item))
            PropertiesBoxForDonate(item, b_show);
    }
    //-Alundaio
    // P45 (plans/addon_api_ideas/spec.md): the lines of the addons, the event inventory_item_menu_add_property of
    // actor_menu_inventory.script (as pda.property_box_add_properties of the map). A line added from Lua has the tag 0.
    // The handlers may take the item away: it is not used after the call
    if (CGameObject* GO = smart_cast<CGameObject*>(item))
    {
        luabind::functor<void> funct;
        if (GEnv.ScriptEngine->functor("actor_menu_inventory.property_box_add_properties", funct))
        {
            const u32 lines_before = m_UIPropertiesBox->GetItemsCount();
            funct(m_UIPropertiesBox, GO->lua_game_object(), static_cast<int>(m_currMenuMode));
            if (m_UIPropertiesBox->GetItemsCount() > lines_before)
                b_show = true;
        }
    }
    if (b_show)
    {
        m_UIPropertiesBox->AutoUpdateSize();

        Fvector2 cursor_pos;
        Frect vis_rect;
        GetAbsoluteRect(vis_rect);
        cursor_pos = GetUICursor().GetCursorPosition();
        cursor_pos.sub(vis_rect.lt);
        m_UIPropertiesBox->Show(vis_rect, cursor_pos);
        PlaySnd(eProperties);
    }
}

void CUIActorMenu::PropertiesBoxForSlots(PIItem item, bool& b_show)
{
    CCustomOutfit* pOutfit = smart_cast<CCustomOutfit*>(item);
    CHelmet* pHelmet = smart_cast<CHelmet*>(item);
    // npc_equipment.md: in the equipment mode the lines dress / undress the partner
    CInventory& inv = EquipOwner()->inventory();

    // Флаг-признак для невлючения пункта контекстного меню: Dreess Outfit, если костюм уже надет
    bool bAlreadyDressed = false;
    u16 cur_slot = item->BaseSlot();

    if (!pOutfit && !pHelmet && cur_slot != NO_ACTIVE_SLOT && !inv.SlotIsPersistent(cur_slot) &&
        inv.ItemFromSlot(cur_slot) != item /*&& inv.CanPutInSlot(item, cur_slot)*/)
    {
        m_UIPropertiesBox->AddItem("st_move_to_slot", NULL, INVENTORY_TO_SLOT_ACTION);
        b_show = true;
    }
    if (item->Belt() && inv.CanPutInBelt(item))
    {
        m_UIPropertiesBox->AddItem("st_move_on_belt", NULL, INVENTORY_TO_BELT_ACTION);
        b_show = true;
    }

    if (item->Ruck() && inv.CanPutInRuck(item) && (cur_slot == NO_ACTIVE_SLOT || !inv.SlotIsPersistent(cur_slot)))
    {
        if (!pOutfit)
        {
            if (!pHelmet)
            {
                const bool has_translation = StringTable().has_translation("st_unequip");
                if (m_currMenuMode == mmDeadBodySearch || !has_translation)
                    m_UIPropertiesBox->AddItem("st_move_to_bag", nullptr, INVENTORY_TO_BAG_ACTION);
                else
                    m_UIPropertiesBox->AddItem("st_unequip", nullptr, INVENTORY_TO_BAG_ACTION);
            }
            else
                m_UIPropertiesBox->AddItem("st_undress_helmet", NULL, INVENTORY_TO_BAG_ACTION);
        }
        else
            m_UIPropertiesBox->AddItem("st_undress_outfit", NULL, INVENTORY_TO_BAG_ACTION);

        bAlreadyDressed = true;
        b_show = true;
    }
    if (pOutfit && !bAlreadyDressed)
    {
        m_UIPropertiesBox->AddItem("st_dress_outfit", NULL, INVENTORY_TO_SLOT_ACTION);
        b_show = true;
    }

    CCustomOutfit* outfit_in_slot = EquipOwner()->GetOutfit();
    if (pHelmet && !bAlreadyDressed && (!outfit_in_slot || outfit_in_slot->IsHelmetAllowed()))
    {
        m_UIPropertiesBox->AddItem("st_dress_helmet", NULL, INVENTORY_TO_SLOT_ACTION);
        b_show = true;
    }
}

void CUIActorMenu::PropertiesBoxForWeapon(CUICellItem* cell_item, PIItem item, bool& b_show)
{
    //отсоединение аддонов от вещи
    CWeapon* pWeapon = smart_cast<CWeapon*>(item);
    if (!pWeapon)
        return;

    if (pWeapon->m_addon_items.size() > 0)
    {
        for (auto [addon_id, addon]: pWeapon->m_addon_items)
        {
            if (!pWeapon->IsAddonCanBeDetached(addon))
                continue;
            shared_str addon_name{StringTable().translate(pSettings->r_string(addon->addon_item_name.c_str(), "inv_name"))};
            shared_str str{make_string(StringTable().translate("st_detach_addon").c_str(), addon_name.c_str()).c_str()};
            DetachItemData* data = xr_new<DetachItemData>();
            data->addon_id = addon_id;
            m_UIPropertiesBox->AddItem(str.c_str(), (void*)data, INVENTORY_DETACH_WEAPON_ADDON);
            b_show = true;
        }
    }

    if (pWeapon->GrenadeLauncherAttachable())
    {
        if (pWeapon->IsGrenadeLauncherAttached())
        {
            m_UIPropertiesBox->AddItem("st_detach_gl", NULL, INVENTORY_DETACH_GRENADE_LAUNCHER_ADDON);
            b_show = true;
        }
        else
        {
        }
    }
    if (!pWeapon->bUseAttachmentSystem && pWeapon->ScopeAttachable())
    {
        if (pWeapon->IsScopeAttached())
        {
            m_UIPropertiesBox->AddItem("st_detach_scope", NULL, INVENTORY_DETACH_SCOPE_ADDON);
            b_show = true;
        }
        else
        {
        }
    }
    if (!pWeapon->bUseAttachmentSystem && pWeapon->SilencerAttachable())
    {
        if (pWeapon->IsSilencerAttached())
        {
            m_UIPropertiesBox->AddItem("st_detach_silencer", NULL, INVENTORY_DETACH_SILENCER_ADDON);
            b_show = true;
        }
        else
        {
        }
    }
    if (smart_cast<CWeaponMagazined*>(pWeapon) && IsGameTypeSingle())
    {
        bool b = (pWeapon->GetAmmoElapsed() != 0);
        if (!b)
        {
            for (u32 i = 0; i < cell_item->ChildsCount(); ++i)
            {
                CWeaponMagazined* weap_mag = smart_cast<CWeaponMagazined*>((CWeapon*)cell_item->Child(i)->m_pData);
                if (weap_mag && weap_mag->GetAmmoElapsed())
                {
                    b = true;
                    break; // for
                }
            }
        }
        if (b)
        {
            m_UIPropertiesBox->AddItem("st_unload_magazine", NULL, INVENTORY_UNLOAD_MAGAZINE);
            b_show = true;
        }
    }
}

void CUIActorMenu::GenerateMenuItemForAddon(PIItem weapon_item, PIItem addon_item)
{
    CScope* pScope = smart_cast<CScope*>(addon_item);
    CWeapon* wpn = smart_cast<CWeapon*>(weapon_item);

    auto slots = wpn->getAvaliableSlots();
    for (auto slot : slots)
    {
        // if (pScope->HasScopeTexture() && (slot.parent != 0 || slot.slot_name != "slot_1"))
        //     continue;
        if (pScope->m_slot_type != slot.slot_type)
            continue;

        if (slot.parent == 0 && !wpn->IsAddonAllowedInSlot(slot.slot_name, pScope->m_section_id))
            continue;

        shared_str ort = nullptr;
        shared_str slot_name = StringTable().translate(slot.slot_name.c_str());

        if (pScope->m_has_ort)
            ort = StringTable().translate("st_attach_ort_l");
        shared_str str = StringTable().translate("st_attach_scope_to_pistol");
        xr_sprintf(str, "%s %s", str.c_str(), weapon_item->m_name.c_str());
        if (slot.parent != 0)
        {
            shared_str addon_name = StringTable().translate(pSettings->r_string(slot.parent_section, "inv_name"));
            xr_sprintf(str, "%s %s", str.c_str(), addon_name.c_str());
        }
        xr_sprintf(str, "%s %s%s", str.c_str(), slot_name.c_str(), ort.c_str() != nullptr ? ort.c_str() : "");
        if (slot.busy_by.c_str() != nullptr)
        {
            shared_str addon_name = StringTable().translate(pSettings->r_string(slot.busy_by.c_str(), "inv_name"));
            str = StringTable().translate("st_attach_replace_addon");
            xr_sprintf(str, "%s %s%s %s", str.c_str(), addon_name.c_str(), ort.c_str() != nullptr ? ort.c_str() : "", weapon_item->m_name.c_str());
        }

        AttchItemData* item = xr_new<AttchItemData>();
        item->m_Item = weapon_item;
        item->attach_to_slot_name = slot.slot_name;
        item->parent_addon = slot.parent;
        if (pScope->m_has_ort)
            item->attach_to_ort = CInventoryItem::EIIAddonOrt::FOrtLeft;
        m_UIPropertiesBox->AddItem(str.c_str(), (void*)item, INVENTORY_ATTACH_ADDON);

        if (pScope->m_has_ort)
        {
            ort = StringTable().translate("st_attach_ort_r");
            str = StringTable().translate("st_attach_scope_to_pistol");
            xr_sprintf(str, "%s %s", str.c_str(), weapon_item->m_name.c_str());
            if (slot.parent != 0)
            {
                shared_str addon_name = StringTable().translate(pSettings->r_string(slot.parent_section, "inv_name"));
                xr_sprintf(str, "%s %s", str.c_str(), addon_name.c_str());
            }
            xr_sprintf(str, "%s %s%s", str.c_str(), slot_name.c_str(), ort.c_str() != nullptr ? ort.c_str() : "");
            if (slot.busy_by.c_str() != nullptr)
            {
                shared_str addon_name = StringTable().translate(pSettings->r_string(slot.busy_by.c_str(), "inv_name"));
                str = StringTable().translate("st_attach_replace_addon");
                xr_sprintf(str, "%s %s%s", str.c_str(), addon_name.c_str(), ort.c_str() != nullptr ? ort.c_str() : "");
            }
            AttchItemData* item2 = xr_new<AttchItemData>();
            item2->m_Item = weapon_item;
            item2->attach_to_slot_name = slot.slot_name;
            item2->parent_addon = slot.parent;
            item2->attach_to_ort = CInventoryItem::EIIAddonOrt::FOrtRight;
            m_UIPropertiesBox->AddItem(str.c_str(), (void*)item2, INVENTORY_ATTACH_ADDON);
        }
    }
}
void CUIActorMenu::PropertiesBoxForAddon(PIItem item, bool& b_show)
{
    //присоединение аддонов к активному слоту (2 или 3)

    CScope* pScope = smart_cast<CScope*>(item);
    CSilencer* pSilencer = smart_cast<CSilencer*>(item);
    CGrenadeLauncher* pGrenadeLauncher = smart_cast<CGrenadeLauncher*>(item);
    CInventory* inv = &m_pActorInvOwner->inventory();

    PIItem item_in_slot_2 = inv->ItemFromSlot(INV_SLOT_2);
    PIItem item_in_slot_3 = inv->ItemFromSlot(INV_SLOT_3);

    if (!item_in_slot_2 && !item_in_slot_3)
        return;

    CWeapon* wpn_2 = smart_cast<CWeapon*>(item_in_slot_2);
    CWeapon* wpn_3 = smart_cast<CWeapon*>(item_in_slot_3);

    if (pScope)
    {
        if (item_in_slot_2 && wpn_2 && item_in_slot_2->CanAttach(pScope))
        {
            if (wpn_2->bUseAttachmentSystem)
                GenerateMenuItemForAddon(item_in_slot_2, item);
            else
            {
                shared_str str = StringTable().translate("st_attach_scope_to_pistol");
                xr_sprintf(str, "%s %s", str.c_str(), item_in_slot_2->m_name.c_str());
                AttchItemData* item = xr_new<AttchItemData>();
                item->m_Item = item_in_slot_2;
                m_UIPropertiesBox->AddItem(str.c_str(), (void*)item, INVENTORY_ATTACH_ADDON);
            }

            b_show = true;
        }
        if (item_in_slot_3 && wpn_3 && item_in_slot_3->CanAttach(pScope))
        {
            if (wpn_3->bUseAttachmentSystem)
                GenerateMenuItemForAddon(item_in_slot_3, item);
            else
            {
                shared_str str = StringTable().translate("st_attach_scope_to_pistol");
                xr_sprintf(str, "%s %s", str.c_str(), item_in_slot_3->m_name.c_str());
                AttchItemData* item = xr_new<AttchItemData>();
                item->m_Item = item_in_slot_3;
                m_UIPropertiesBox->AddItem(str.c_str(), (void*)item, INVENTORY_ATTACH_ADDON);
            }

            b_show = true;
        }
        return;
    }

    if (pSilencer)
    {
        if (item_in_slot_2 && item_in_slot_2->CanAttach(pSilencer))
        {
            shared_str str = StringTable().translate("st_attach_silencer_to_pistol");
            xr_sprintf(str, "%s %s", str.c_str(), item_in_slot_2->m_name.c_str());
            AttchItemData* item = xr_new<AttchItemData>();
            item->m_Item = item_in_slot_2;
            m_UIPropertiesBox->AddItem(str.c_str(), (void*)item, INVENTORY_ATTACH_ADDON);
            b_show = true;
        }
        if (item_in_slot_3 && item_in_slot_3->CanAttach(pSilencer))
        {
            shared_str str = StringTable().translate("st_attach_silencer_to_pistol");
            xr_sprintf(str, "%s %s", str.c_str(), item_in_slot_3->m_name.c_str());
            AttchItemData* item = xr_new<AttchItemData>();
            item->m_Item = item_in_slot_3;
            m_UIPropertiesBox->AddItem(str.c_str(), (void*)item, INVENTORY_ATTACH_ADDON);
            b_show = true;
        }
        return;
    }

    if (pGrenadeLauncher)
    {
        if (item_in_slot_2 && item_in_slot_2->CanAttach(pGrenadeLauncher))
        {
            shared_str str = StringTable().translate("st_attach_gl_to_rifle");
            xr_sprintf(str, "%s %s", str.c_str(), item_in_slot_2->m_name.c_str());
            AttchItemData* item = xr_new<AttchItemData>();
            item->m_Item = item_in_slot_2;
            m_UIPropertiesBox->AddItem(str.c_str(), (void*)item, INVENTORY_ATTACH_ADDON);
            b_show = true;
        }
        if (item_in_slot_3 && item_in_slot_3->CanAttach(pGrenadeLauncher))
        {
            shared_str str = StringTable().translate("st_attach_gl_to_rifle");
            xr_sprintf(str, "%s %s", str.c_str(), item_in_slot_3->m_name.c_str());
            AttchItemData* item = xr_new<AttchItemData>();
            item->m_Item = item_in_slot_3;
            m_UIPropertiesBox->AddItem(str.c_str(), (void*)item, INVENTORY_ATTACH_ADDON);
            b_show = true;
        }
    }
}

void CUIActorMenu::PropertiesBoxForUsing(PIItem item, bool& b_show)
{
    pcstr act_str = nullptr;
    CGameObject* GO = smart_cast<CGameObject*>(item);
    shared_str section_name = GO->cNameSect();

    //ability to set eat string from settings
    act_str = READ_IF_EXISTS(pSettings, r_string, section_name, "default_use_text", nullptr);
    if (act_str)
    {
        m_UIPropertiesBox->AddItem(act_str, nullptr, INVENTORY_EAT_ACTION);
        b_show = true;
    }
    else
    {
        CMedkit* pMedkit = smart_cast<CMedkit*>(item);
        CAntirad* pAntirad = smart_cast<CAntirad*>(item);
        CEatableItem * pEatableItem = smart_cast<CEatableItem*>(item);
        CBottleItem* pBottleItem = smart_cast<CBottleItem*>(item);

        if (pMedkit || pAntirad)
            act_str = "st_use";
        else if (pBottleItem)
            act_str = "st_drink";
        else if (pEatableItem)
        {
            // XXX: Xottab_DUTY: remove this..
            if (!xr_strcmp(section_name, "vodka") || !xr_strcmp(section_name, "energy_drink"))
                act_str = "st_drink";
            else if (!xr_strcmp(section_name, "bread") || !xr_strcmp(section_name, "kolbasa") || !xr_strcmp(
                section_name, "conserva"))
                act_str = "st_eat";
            else
                act_str = "st_use";
        }
        if (act_str)
        {
            m_UIPropertiesBox->AddItem(act_str, nullptr, INVENTORY_EAT_ACTION);
            b_show = true;
        }
    }

    //1st Custom Use action
    pcstr functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use1_functor", nullptr);
    if (functor_name)
    {
        luabind::functor<pcstr> funct1;
        if (GEnv.ScriptEngine->functor(functor_name, funct1))
        {
            act_str = funct1(GO->lua_game_object());
            if (act_str)
            {
                m_UIPropertiesBox->AddItem(act_str, nullptr, INVENTORY_EAT2_ACTION);
                b_show = true;
            }
        }
    }

    // 2nd Custom Use action
    functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use2_functor", nullptr);
    if (functor_name)
    {
        luabind::functor<pcstr> funct1;
        if (GEnv.ScriptEngine->functor(functor_name, funct1))
        {
            act_str = funct1(GO->lua_game_object());
            if (act_str)
            {
                m_UIPropertiesBox->AddItem(act_str, nullptr, INVENTORY_EAT3_ACTION);
                b_show = true;
            }
        }
    }

    // 3rd Custom Use action
    functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use3_functor", nullptr);
    if (functor_name)
    {
        luabind::functor<pcstr> funct1;
        if (GEnv.ScriptEngine->functor(functor_name, funct1))
        {
            act_str = funct1(GO->lua_game_object());
            if (act_str)
            {
                m_UIPropertiesBox->AddItem(act_str, nullptr, INVENTORY_EAT4_ACTION);
                b_show = true;
            }
        }
    }

    // 4th Custom Use action
    functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use4_functor", nullptr);
    if (functor_name)
    {
        luabind::functor<pcstr> funct1;
        if (GEnv.ScriptEngine->functor(functor_name, funct1))
        {
            act_str = funct1(GO->lua_game_object());
            if (act_str)
            {
                m_UIPropertiesBox->AddItem(act_str, nullptr, INVENTORY_EAT5_ACTION);
                b_show = true;
            }
        }
    }
}

void CUIActorMenu::PropertiesBoxForPlaying(PIItem item, bool& b_show)
{
    CPda* pPda = smart_cast<CPda*>(item);
    if (!pPda || !pPda->CanPlayScriptFunction())
        return;

    LPCSTR act_str = "st_play";
    m_UIPropertiesBox->AddItem(act_str, NULL, INVENTORY_PLAY_ACTION);
    b_show = true;
}

void CUIActorMenu::PropertiesBoxForDrop(CUICellItem* cell_item, PIItem item, bool& b_show)
{
    if (!item->IsQuestItem())
    {
        m_UIPropertiesBox->AddItem("st_drop", NULL, INVENTORY_DROP_ACTION);
        b_show = true;

        if (cell_item->ChildsCount())
        {
            m_UIPropertiesBox->AddItem("st_drop_all", (void*)33, INVENTORY_DROP_ACTION);
        }
    }
}

void CUIActorMenu::PropertiesBoxForRepair(PIItem item, bool& b_show)
{
    CCustomOutfit* pOutfit = smart_cast<CCustomOutfit*>(item);
    CWeapon* pWeapon = smart_cast<CWeapon*>(item);
    CHelmet* pHelmet = smart_cast<CHelmet*>(item);

    if ((pOutfit || pWeapon || pHelmet) && item->GetCondition() < 0.99f)
    {
        m_UIPropertiesBox->AddItem("ui_inv_repair", NULL, INVENTORY_REPAIR);
        b_show = true;
    }
}

//Alundaio: Ability to donate item during trade
void CUIActorMenu::PropertiesBoxForDonate(PIItem item, bool& b_show)
{
    if (!item->IsQuestItem())
    {
        m_UIPropertiesBox->AddItem("st_donate", nullptr, INVENTORY_DONATE_ACTION);
        b_show = true;
    }
}
//-Alundaio

void CUIActorMenu::PropertiesBoxForSellItem(PIItem item, bool& b_show)
{
    if (!item->IsQuestItem())
    {
        m_UIPropertiesBox->AddItem("st_sell_item", nullptr, INVENTORY_SELL_ITEM);
        b_show = true;
    }
}
void CUIActorMenu::PropertiesBoxForSellAllItems(PIItem item, bool& b_show)
{
    if (!item->IsQuestItem())
    {
        m_UIPropertiesBox->AddItem("st_sell_all_items", nullptr, INVENTORY_SELL_ALL_ITEMS);
        b_show = true;
    }
}

void CUIActorMenu::ProcessPropertiesBoxClicked(CUIWindow* w, void* d)
{
    PIItem item = CurrentIItem();
    CUICellItem* cell_item = CurrentItem();
    CUIListBoxItem* clicked_item = m_UIPropertiesBox->GetClickedItem();
    if (!clicked_item || !item || !cell_item || !cell_item->OwnerList())
    {
        return;
    }
    CWeapon* weapon = smart_cast<CWeapon*>(item);

    switch (clicked_item->GetTAG())
    {
    case INVENTORY_TO_SLOT_ACTION: ToSlot(cell_item, true, item->BaseSlot()); break;
    case INVENTORY_TO_BELT_ACTION: ToBelt(cell_item, false); break;
    case INVENTORY_TO_BAG_ACTION:
        // npc_equipment.md: undressing the partner puts the item to its ruck
        if (IsPartnerEquipItem(item))
            ToPartnerRuck(cell_item, false, false, true);
        else
            ToBag(cell_item, false, false, true);
        break;
    case INVENTORY_DONATE_ACTION: DonateCurrentItem(cell_item); break;
    case INVENTORY_SELL_ITEM: ToActorTrade(cell_item, false, false); break;
    case INVENTORY_SELL_ALL_ITEMS: ToActorTrade(cell_item, false, true); break;
    case INVENTORY_EAT_ACTION: TryUseItem(cell_item); break;
    case INVENTORY_EAT2_ACTION:
    {
        const CGameObject* GO = smart_cast<CGameObject*>(item);
        if (cpcstr functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use1_action_functor", nullptr))
        {
            luabind::functor<bool> funct1;
            if (GEnv.ScriptEngine->functor(functor_name, funct1))
            {
                if (funct1(GO->lua_game_object()))
                    TryUseItem(cell_item);
            }
        }
        break;
    }
    case INVENTORY_EAT3_ACTION:
    {
        const CGameObject* GO = smart_cast<CGameObject*>(item);
        if (cpcstr functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use2_action_functor", nullptr))
        {
            luabind::functor<bool> funct2;
            if (GEnv.ScriptEngine->functor(functor_name, funct2))
            {
                if (funct2(GO->lua_game_object()))
                    TryUseItem(cell_item);
            }
        }
        break;
    }
    case INVENTORY_EAT4_ACTION:
    {
        const CGameObject* GO = smart_cast<CGameObject*>(item);
        if (cpcstr functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use3_action_functor", nullptr))
        {
            luabind::functor<bool> funct3;
            if (GEnv.ScriptEngine->functor(functor_name, funct3))
            {
                if (funct3(GO->lua_game_object()))
                    TryUseItem(cell_item);
            }
        }
        break;
    }
    case INVENTORY_EAT5_ACTION:
    {
        const CGameObject* GO = smart_cast<CGameObject*>(item);
        if (cpcstr functor_name = READ_IF_EXISTS(pSettings, r_string, GO->cNameSect(), "use4_action_functor", nullptr))
        {
            luabind::functor<bool> funct4;
            if (GEnv.ScriptEngine->functor(functor_name, funct4))
            {
                if (funct4(GO->lua_game_object()))
                    TryUseItem(cell_item);
            }
        }
        break;
    }
    case INVENTORY_DROP_ACTION:
    {
        void* d = clicked_item->GetData();
        if (d == (void*)33)
        {
            DropAllCurrentItem();
        }
        else
        {
            SendEvent_Item_Drop(item, m_pActorInvOwner->object_id());
        }
        break;
    }
    case INVENTORY_ATTACH_ADDON:
    {
        PIItem item = CurrentIItem(); // temporary storing because of AttachAddon is setting curiitem to NULL
        AttchItemData* data = (AttchItemData*)clicked_item->GetData();
        item->attach_to_slot_name = data->attach_to_slot_name;
        item->parent_addon = data->parent_addon;
        item->attach_to_ort = data->attach_to_ort;
        AttachAddon(data->m_Item, item);
        if (m_currMenuMode == mmDeadBodySearch)
            RemoveItemFromList(m_pLists[eSearchLootBagList], item);

        break;
    }
    case INVENTORY_DETACH_SCOPE_ADDON:
        if (weapon)
        {
            DetachAddon(weapon->GetScopeName().c_str());
            for (u32 i = 0; i < cell_item->ChildsCount(); ++i)
            {
                CUICellItem* child_itm = cell_item->Child(i);
                PIItem child_iitm = (PIItem)(child_itm->m_pData);
                CWeapon* wpn = smart_cast<CWeapon*>(child_iitm);
                if (child_iitm && wpn)
                {
                    DetachAddon(wpn->GetScopeName().c_str(), child_iitm);
                }
            }
        }
        break;
    case INVENTORY_DETACH_SILENCER_ADDON:
        if (weapon)
        {
            DetachAddon(weapon->GetSilencerName().c_str());
            for (u32 i = 0; i < cell_item->ChildsCount(); ++i)
            {
                CUICellItem* child_itm = cell_item->Child(i);
                PIItem child_iitm = (PIItem)(child_itm->m_pData);
                CWeapon* wpn = smart_cast<CWeapon*>(child_iitm);
                if (child_iitm && wpn)
                {
                    DetachAddon(wpn->GetSilencerName().c_str(), child_iitm);
                }
            }
        }
        break;
    case INVENTORY_DETACH_WEAPON_ADDON:
        if (weapon)
        {
            DetachItemData* data = (DetachItemData*)(clicked_item->GetData());
            DetachAddon(data->addon_id);
        }
        break;
    case INVENTORY_DETACH_GRENADE_LAUNCHER_ADDON:
        if (weapon)
        {
            DetachAddon(weapon->GetGrenadeLauncherName().c_str());
            for (u32 i = 0; i < cell_item->ChildsCount(); ++i)
            {
                CUICellItem* child_itm = cell_item->Child(i);
                PIItem child_iitm = (PIItem)(child_itm->m_pData);
                CWeapon* wpn = smart_cast<CWeapon*>(child_iitm);
                if (child_iitm && wpn)
                {
                    DetachAddon(wpn->GetGrenadeLauncherName().c_str(), child_iitm);
                }
            }
        }
        break;
    case INVENTORY_RELOAD_MAGAZINE:
        if (weapon)
        {
            weapon->Action(kWPN_RELOAD, CMD_START);
        }
        break;
    case INVENTORY_UNLOAD_MAGAZINE:
    {
        CWeaponMagazined* weap_mag = smart_cast<CWeaponMagazined*>((CWeapon*)cell_item->m_pData);
        if (!weap_mag)
        {
            break;
        }
        weap_mag->UnloadMagazine();
        for (u32 i = 0; i < cell_item->ChildsCount(); ++i)
        {
            CUICellItem* child_itm = cell_item->Child(i);
            CWeaponMagazined* child_weap_mag = smart_cast<CWeaponMagazined*>((CWeapon*)child_itm->m_pData);
            if (child_weap_mag)
            {
                child_weap_mag->UnloadMagazine();
            }
        }
        break;
    }
    case INVENTORY_REPAIR:
    {
        TryRepairItem(this, 0);
        return;
        break;
    }
    case INVENTORY_PLAY_ACTION:
    {
        CPda* pPda = smart_cast<CPda*>(item);
        if (!pPda)
            break;
        pPda->PlayScriptFunction();
        break;
    }
    case 0:
    {
        // P45: a line of an addon (AddItem_script, the tag 0) - the event inventory_item_menu_property_clicked of
        // actor_menu_inventory.script. The handler may take the item away: `item` is not used after the call
        CGameObject* GO = smart_cast<CGameObject*>(item);
        luabind::functor<void> funct;
        if (GO && GEnv.ScriptEngine->functor("actor_menu_inventory.property_box_clicked", funct))
            funct(m_UIPropertiesBox, GO->lua_game_object(), static_cast<int>(m_currMenuMode));
        break;
    }
    } // switch

    //SetCurrentItem(nullptr);
    UpdateItemsPlace();
} // ProcessPropertiesBoxClicked

void CUIActorMenu::UpdateOutfit()
{
    // npc_equipment.md: the outfit and the belt of the partner in the equipment mode
    CInventoryOwner* equip_owner = EquipOwner();
    const u32 maxCount = equip_owner->inventory().BeltMaxWidth();
    if (auto count = smart_cast<CUIStatic*>(FindChild("belt_count")))
    {
        string32 text;
        xr_sprintf(text, "%u / %u", equip_owner->inventory().BeltWidth(), maxCount);
        count->SetText(text);
    }
    const Ivector2 maxCap = m_pLists[eInventoryBeltList]->CalculateCapacity(maxCount);
    m_pLists[eInventoryBeltList]->SetMaxCellsCapacity(maxCap);

    CCustomOutfit* outfit = equip_owner->GetOutfit();
    if (m_pLists[eInventoryHelmetList])
    {
        if (outfit && !outfit->IsHelmetAllowed())
            m_pLists[eInventoryHelmetList]->SetCellsCapacity({ 0, 0 });
        else
            m_pLists[eInventoryHelmetList]->SetCellsCapacity(m_pLists[eInventoryHelmetList]->MaxCellsCapacity());
    }

    if (m_OutfitInfo)
    {
        m_OutfitInfo->UpdateInfo(outfit, nullptr, true, true);
    }

    if (ShadowOfChernobylMode)
    {
        m_pLists[eInventoryBeltList]->ResetCellsCapacity();
        return;
    }
    if (!outfit)
    {
        MoveArtefactsToBag();
        m_pLists[eInventoryBeltList]->SetCellsCapacity({ 0, 0 });
        return;
    }

    const u32 af_count = equip_owner->inventory().BeltWidth();
    const Ivector2 cap = m_pLists[eInventoryBeltList]->CalculateCapacity(af_count);
    m_pLists[eInventoryBeltList]->SetCellsCapacity(cap);
}

void CUIActorMenu::MoveArtefactsToBag()
{
    while (m_pLists[eInventoryBeltList]->ItemsCount())
    {
        CUICellItem* ci = m_pLists[eInventoryBeltList]->GetItemIdx(0);
        VERIFY(ci && ci->m_pData);
        // npc_equipment.md: the belt of the partner goes to its ruck
        if (m_pEquipOwner)
        {
            if (!ToPartnerRuck(ci, false, false, false))
                break;
        }
        else
            ToBag(ci, false, false);
    } // for i
    m_pLists[eInventoryBeltList]->ClearAll(true);
}

void CUIActorMenu::RefreshCurrentItemCell()
{
    CUICellItem* ci = CurrentItem();
    if (!ci)
        return;

    if (ci->ChildsCount() > 0)
    {
        CUIDragDropListEx* invlist = GetListByType(iActorBag);

        if (invlist->IsOwner(ci))
        {
            CUICellItem* parent = invlist->RemoveItem(ci, true);

            while (parent->ChildsCount())
            {
                CUICellItem* child = parent->PopChild(nullptr);
                invlist->SetItem(child);
            }

            invlist->SetItem(parent, GetUICursor().GetCursorPosition());
        }
    }
}
