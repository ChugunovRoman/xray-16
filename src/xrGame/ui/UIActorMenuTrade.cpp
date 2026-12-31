#include "pch_script.h"
#include "UIActorMenu.h"
#include "UITradeBar.h"
#include "UIWeightBar.h"
#include "xrUICore/Buttons/UI3tButton.h"
#include "UIDragDropListEx.h"
#include "UIDragDropReferenceList.h"
#include "UICharacterInfo.h"
#include "xrUICore/Windows/UIFrameLineWnd.h"
#include "UICellItem.h"
#include "UIInventoryUtilities.h"
#include "UICellItemFactory.h"
#include "InventoryOwner.h"
#include "Inventory.h"
#include "trade.h"
#include "Entity.h"
#include "Actor.h"
#include "Weapon.h"
#include "trade_parameters.h"
#include "inventory_item_object.h"
#include "ai/monsters/basemonster/base_monster.h"
#include "ai_space.h"
#include "xrScriptEngine/script_engine.hpp"
#include "UIGameSP.h"
#include "UITalkWnd.h"
#include "addon_object_events.h"

#include "xrNetServer/NET_Messages.h"

class CAI_ObjectLocation;

void CUIActorMenu::InitTradeMode()
{
    ApplyMenuTheme("trade");
    ShowIfExist(m_pTradeWnd, true);
    m_pLists[eInventoryBagList]->Show(false);
    GetModeSpecificPartnerInfo(mmTrade)->Show(true);
    m_PartnerMoney->Show(true);
    ShowIfExist(m_pQuickSlot, true);

    m_pLists[eTradeActorBagList]->Show(true);
    m_pLists[eTradeActorList]->Show(true);
    m_pLists[eTradePartnerBagList]->Show(true);
    m_pLists[eTradePartnerList]->Show(true);

    m_ActorTradeBar->Show(true);
    m_PartnerTradeBar->Show(true);
    ShowIfExist(m_LeftBackground, true);

    m_PartnerWeightBar->Show(true);
    ShowIfExist(m_trade_button, true);
    ShowIfExist(m_trade_buy_button, true);
    ShowIfExist(m_trade_sell_button, true);

    VERIFY(m_pPartnerInvOwner);
    m_pPartnerInvOwner->StartTrading();

    InitInventoryContents(m_pLists[eTradeActorBagList],
        m_pLists[eSearchLootActorBagList] != m_pLists[eInventoryBagList]);
    InitPartnerInventoryContents();

    m_actor_trade = m_pActorInvOwner->GetTrade();
    m_partner_trade = m_pPartnerInvOwner->GetTrade();
    VERIFY(m_actor_trade);
    VERIFY(m_partner_trade);
    m_actor_trade->StartTradeEx(m_pPartnerInvOwner);
    m_partner_trade->StartTradeEx(m_pActorInvOwner);

    UpdatePrices();
}
bool is_item_in_list(CUIDragDropListEx* pList, PIItem item)
{
    for (u16 i = 0; i < pList->ItemsCount(); i++)
    {
        CUICellItem* cell_item = pList->GetItemIdx(i);
        for (u16 k = 0; k < cell_item->ChildsCount(); k++)
        {
            CUICellItem* inv_cell_item = cell_item->Child(k);
            if ((PIItem)inv_cell_item->m_pData == item)
                return true;
        }
        if ((PIItem)cell_item->m_pData == item)
            return true;
    }
    return false;
}

void CUIActorMenu::InitPartnerInventoryContents()
{
    SetInvGridSize(m_pLists[eTradePartnerList]);
    SetInvGridSize(m_pLists[eTradePartnerBagList]);
    SetInvGridSize(m_pLists[eTradeActorList]);
    SetInvGridSize(m_pLists[eTradeActorBagList]);

    // Collect and refill within one frame. The old two-phase version cleared the list first and
    // filled it two frames later, so every inventory change left the list blank for two frames.
    TIItemContainer items_list;
    m_pPartnerInvOwner->inventory().AddAvailableItems(items_list, true);
    std::sort(items_list.begin(), items_list.end(), InventoryUtilities::GreaterRoomInRuck);
    ArrangeBagItems(items_list, "partner_bag");

    m_pLists[eTradePartnerBagList]->ClearAll(true);

    for (PIItem item : items_list)
    {
        if (!is_item_in_list(m_pLists[eTradePartnerList], item))
        {
            CUICellItem* itm = create_cell_item(item);
            m_pLists[eTradePartnerBagList]->SetItem(itm);
        }
    }

    m_trade_partner_inventory_state = m_pPartnerInvOwner->inventory().ModifyFrame();
}

void CUIActorMenu::ColorizeItem(CUICellItem* itm, bool colorize)
{
    if (colorize)
        itm->SetTextureColor(color_rgba(255, 100, 100, 255));
    else
        itm->SetTextureColor(color_rgba(255, 255, 255, 255));
}

void CUIActorMenu::DeInitTradeMode()
{
    if (m_actor_trade)
    {
        m_actor_trade->StopTrade();
    }
    if (m_partner_trade)
    {
        m_partner_trade->StopTrade();
    }
    if (m_pPartnerInvOwner)
    {
        m_pPartnerInvOwner->StopTrading();
    }

    ShowIfExist(m_pTradeWnd, false);
    m_pLists[eInventoryBagList]->Show(true);
    GetModeSpecificPartnerInfo(mmTrade)->Show(false);
    m_PartnerMoney->Show(false);

    m_pLists[eTradeActorBagList]->Show(false);
    m_pLists[eTradeActorList]->Show(false);
    m_pLists[eTradePartnerBagList]->Show(false);
    m_pLists[eTradePartnerList]->Show(false);

    m_ActorTradeBar->Show(false);
    m_PartnerTradeBar->Show(false);
    ShowIfExist(m_LeftBackground, false);

    m_PartnerWeightBar->Show(false);
    ShowIfExist(m_trade_button, false);
    ShowIfExist(m_trade_buy_button, false);
    ShowIfExist(m_trade_sell_button, false);

    if (!CurrentGameUI())
        return;

    if (CurrentGameUI())
    {
        CurrentGameUI()->RemoveCustomStatic("not_enough_money_mine");
        CurrentGameUI()->RemoveCustomStatic("not_enough_money_other");
    }

    //только если находимся в режиме single
    CUIGameSP* pGameSP = smart_cast<CUIGameSP*>(CurrentGameUI());
    if (!pGameSP)
        return;

    if (pGameSP->TalkMenu->IsShown())
    {
        pGameSP->TalkMenu->NeedUpdateQuestions();
    }
}

bool CUIActorMenu::ToActorTrade(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs)
{
    PIItem iitem = (PIItem)itm->m_pData;
    if (!CanMoveToPartner(iitem))
    {
        return false;
    }

    //	if(m_pActorInvOwner->inventory().CanPutInRuck(iitem))
    {
        CUIDragDropListEx* old_owner = itm->OwnerList();
        CUIDragDropListEx* new_owner = NULL;
        EDDListType old_owner_type = GetListType(old_owner);
        if (old_owner_type == iQuickSlot)
            return false;

        if (b_use_cursor_pos)
        {
            new_owner = CUIDragDropListEx::m_drag_item->BackList();
            VERIFY(new_owner == m_pLists[eTradeActorList]);
        }
        else
            new_owner = m_pLists[eTradeActorList];

        [[maybe_unused]] bool result = (old_owner_type != iActorBag) ? m_pActorInvOwner->inventory().Ruck(iitem) : true;
        VERIFY(result);

        if (with_all_childs)
        {
            auto count = itm->ChildsCount();
            for (u16 k = 0; k < count; k++)
            {
                CUICellItem* inv_cell_item = itm->Child(0);
                CUICellItem* ichld = old_owner->RemoveItem(inv_cell_item, (old_owner == new_owner));
                PIItem iitem_child = (PIItem)ichld->m_pData;

                if (b_use_cursor_pos)
                    new_owner->SetItem(ichld, old_owner->GetDragItemPosition());
                else
                    new_owner->SetItem(ichld);

                if (old_owner_type != iActorBag)
                    SendEvent_Item2Ruck(iitem_child, m_pActorInvOwner->object_id());
            }
        }

        CUICellItem* i = old_owner->RemoveItem(itm, (old_owner == new_owner));

        if (b_use_cursor_pos)
            new_owner->SetItem(i, old_owner->GetDragItemPosition());
        else
            new_owner->SetItem(i);

        if (old_owner_type != iActorBag)
        {
            SendEvent_Item2Ruck(iitem, m_pActorInvOwner->object_id());
        }
        return true;
    }
}

bool CUIActorMenu::ToPartnerTrade(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs)
{
    PIItem iitem = (PIItem)itm->m_pData;
    SInvItemPlace pl;
    pl.type = eItemPlaceRuck;
    if (!m_pPartnerInvOwner->AllowItemToTrade(iitem, pl))
    {
        /// R_ASSERT2( 0, make_string( "Partner can`t cell item (%s)", iitem->NameItem() ) );
        Msg("! Partner can`t cell item (%s)", iitem->NameItem());
        return false;
    }

    CUIDragDropListEx* old_owner = itm->OwnerList();
    CUIDragDropListEx* new_owner = NULL;

    if (b_use_cursor_pos)
    {
        new_owner = CUIDragDropListEx::m_drag_item->BackList();
        VERIFY(new_owner == m_pLists[eTradePartnerList]);
    }
    else
        new_owner = m_pLists[eTradePartnerList];

    if (with_all_childs)
    {
        auto count = itm->ChildsCount();
        for (u16 k = 0; k < count; k++)
        {
            CUICellItem* inv_cell_item = itm->Child(0);
            CUICellItem* ichld = old_owner->RemoveItem(inv_cell_item, (old_owner == new_owner));

            if (b_use_cursor_pos)
                new_owner->SetItem(ichld, old_owner->GetDragItemPosition());
            else
                new_owner->SetItem(ichld);
        }
    }

    CUICellItem* i = old_owner->RemoveItem(itm, (old_owner == new_owner));

    if (b_use_cursor_pos)
        new_owner->SetItem(i, old_owner->GetDragItemPosition());
    else
        new_owner->SetItem(i);

    UpdatePrices();
    return true;
}

bool CUIActorMenu::ToPartnerTradeBag(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs)
{
    CUIDragDropListEx* old_owner = itm->OwnerList();
    CUIDragDropListEx* new_owner = NULL;

    if (b_use_cursor_pos)
    {
        new_owner = CUIDragDropListEx::m_drag_item->BackList();
        VERIFY(new_owner == m_pLists[eTradePartnerBagList]);
    }
    else
        new_owner = m_pLists[eTradePartnerBagList];

    if (with_all_childs)
    {
        auto count = itm->ChildsCount();
        for (u16 k = 0; k < count; k++)
        {
            CUICellItem* inv_cell_item = itm->Child(0);
            CUICellItem* ichld = old_owner->RemoveItem(inv_cell_item, (old_owner == new_owner));

            if (b_use_cursor_pos)
                new_owner->SetItem(ichld, old_owner->GetDragItemPosition());
            else
                new_owner->SetItem(ichld);
        }
    }

    CUICellItem* i = old_owner->RemoveItem(itm, (old_owner == new_owner));

    if (b_use_cursor_pos)
        new_owner->SetItem(i, old_owner->GetDragItemPosition());
    else
        new_owner->SetItem(i);

    return true;
}

float CUIActorMenu::CalcItemsWeight(CUIDragDropListEx* pList)
{
    float res = 0.0f;

    for (u32 i = 0; i < pList->ItemsCount(); ++i)
    {
        CUICellItem* itm = pList->GetItemIdx(i);
            PIItem iitem = (PIItem)itm->m_pData;
            res += iitem->Weight();
            for (u32 j = 0; j < itm->ChildsCount(); ++j)
            {
                PIItem jitem = (PIItem)itm->Child(j)->m_pData;
                res += jitem->Weight();
            }
    }
    return res;
}

namespace
{
// The ids of the items of a trade list (a cell and the items stacked in it), for actor_on_before_trade_deal
void TradeListIds(CUIDragDropListEx* list, xr_vector<u16>& ids)
{
    ids.clear();
    for (u32 i = 0; i < list->ItemsCount(); ++i)
    {
        CUICellItem* cell = list->GetItemIdx(i);
        ids.push_back(static_cast<PIItem>(cell->m_pData)->object().ID());
        for (u32 j = 0; j < cell->ChildsCount(); ++j)
            ids.push_back(static_cast<PIItem>(cell->Child(j)->m_pData)->object().ID());
    }
}

// actor_on_before_trade_deal (engine gaps P08): false - a subscriber cancelled the deal, nothing is transferred.
// actor_list / partner_list: nullptr for the side the button does not trade (the buy and sell buttons)
bool TradeDealAllowed(CInventoryOwner* partner, CUIDragDropListEx* actor_list, CUIDragDropListEx* partner_list,
    int actor_price, int partner_price)
{
    xr_vector<u16> sold;
    xr_vector<u16> bought;
    if (actor_list)
        TradeListIds(actor_list, sold);
    if (partner_list)
        TradeListIds(partner_list, bought);
    return gw::addons::objevents::ActorBeforeTradeDeal(smart_cast<CGameObject*>(partner),
        static_cast<u32>(std::max(actor_price, 0)), static_cast<u32>(std::max(partner_price, 0)), sold, bought);
}
} // namespace

u32 CUIActorMenu::CalcItemsPrice(CUIDragDropListEx* pList, CTrade* pTrade, bool bBuying)
{
    u32 res = 0;
    for (u32 i = 0; i < pList->ItemsCount(); ++i)
    {
        CUICellItem* itm = pList->GetItemIdx(i);
            PIItem iitem = (PIItem)itm->m_pData;
            res += pTrade->GetItemPrice(iitem, bBuying);
            for (u32 j = 0; j < itm->ChildsCount(); ++j)
            {
                PIItem jitem = (PIItem)itm->Child(j)->m_pData;
                res += pTrade->GetItemPrice(jitem, bBuying);
        }
    }

    return res;
}

bool CUIActorMenu::CanMoveToPartner(PIItem pItem)
{
    if (!pItem->CanTrade())
        return false;

    if (!m_pPartnerInvOwner->trade_parameters().enabled(CTradeParameters::action_buy(0), pItem->object().cNameSect()))
    {
        return false;
    }

    if (pItem->GetCondition() < m_pPartnerInvOwner->trade_parameters().buy_item_condition_factor)
        return false;

    float r1 = CalcItemsWeight(m_pLists[eTradeActorList]); // actor
    float r2 = CalcItemsWeight(m_pLists[eTradePartnerList]); // partner
    float itmWeight = pItem->Weight();
    float partner_inv_weight = m_pPartnerInvOwner->inventory().CalcTotalWeight();
    float partner_max_weight = m_pPartnerInvOwner->MaxCarryWeight();

    if (partner_inv_weight - r2 + r1 + itmWeight > partner_max_weight)
    {
        return false;
    }
    return true;
}

void CUIActorMenu::UpdateActor()
{
    if (!m_pActorInvOwner)
        return;

    if (IsGameTypeSingle())
    {
        string64 buf;
        xr_sprintf(buf, "%d %s", m_pActorInvOwner->get_money(), StringTable().GetCurrency().c_str());
        m_ActorMoney->SetText(buf);
        if (m_ActorMoney != m_TradeActorMoney)
            m_TradeActorMoney->SetText(buf);
    }
    else
    {
        UpdateActorMP();
    }

    CActor* actor = smart_cast<CActor*>(m_pActorInvOwner);
    if (actor)
    {
        CWeapon* wp = smart_cast<CWeapon*>(actor->inventory().ActiveItem());
        if (wp)
        {
            wp->ForceUpdateAmmo();
        }
    } // actor

    m_ActorWeightBar->UpdateData(m_pActorInvOwner);
}

void CUIActorMenu::UpdatePartnerBag()
{
    CBaseMonster* monster = smart_cast<CBaseMonster*>(m_pPartnerInvOwner);
    if (monster)
    {
        m_PartnerMoney->SetText("");
    }
    else
    {
        string64 buf;
        if (m_pPartnerInvOwner->InfinitiveMoney())
            xr_sprintf(buf, "--- %s", StringTable().GetCurrency().c_str());
        else
            xr_sprintf(buf, "%d %s", m_pPartnerInvOwner->get_money(), StringTable().GetCurrency().c_str());
        m_PartnerMoney->SetText(buf);
    }

    const float total = CalcItemsWeight(m_pLists[eTradePartnerBagList]);
    m_PartnerWeightBar->UpdateData(total);
}

void CUIActorMenu::UpdatePrices()
{
    UpdateActor();
    UpdatePartnerBag();

    const u32 actor_price = CalcItemsPrice(m_pLists[eTradeActorList], m_partner_trade, true);
    const u32 partner_price = CalcItemsPrice(m_pLists[eTradePartnerList], m_partner_trade, false);

    const float actor_weight = CalcItemsWeight(m_pLists[eTradeActorList]);
    const float partner_weight = CalcItemsWeight(m_pLists[eTradePartnerList]);

    m_ActorTradeBar->UpdateData(actor_price, actor_weight);
    m_PartnerTradeBar->UpdateData(partner_price, partner_weight);
    if (auto balance = smart_cast<CUIStatic*>(m_ActorTradeBar->FindChild("balance")))
    {
        const bool mixed = m_pLists[eTradePartnerList]->ItemsCount() && m_pLists[eTradeActorList]->ItemsCount();
        balance->Show(mixed);
        if (mixed)
        {
            string128 text;
            const bool debit = partner_price > actor_price;
            const u32 delta = debit ? partner_price - actor_price : actor_price - partner_price;
            xr_sprintf(text, "%s %u %s", StringTable().translate(debit ? "gw_inv_debit" : "gw_inv_credit").c_str(),
                delta, StringTable().GetCurrency().c_str());
            balance->SetText(text);
        }
    }
}

void CUIActorMenu::OnBtnPerformTrade(CUIWindow* w, void* d)
{
    if (m_pLists[eTradeActorList]->ItemsCount() == 0 && m_pLists[eTradePartnerList]->ItemsCount() == 0)
        return;

    int actor_money = (int)m_pActorInvOwner->get_money();
    int partner_money = (int)m_pPartnerInvOwner->get_money();
    int actor_price = (int)CalcItemsPrice(m_pLists[eTradeActorList], m_partner_trade, true);
    int partner_price = (int)CalcItemsPrice(m_pLists[eTradePartnerList], m_partner_trade, false);
    bool inf_partner_money = m_pPartnerInvOwner->InfinitiveMoney();

    int delta_price = actor_price - partner_price;
    actor_money += delta_price;
    partner_money -= delta_price;

    if ((actor_money >= 0) && (partner_money >= 0 || inf_partner_money) && (actor_price >= 0 || partner_price > 0))
    {
        if (!TradeDealAllowed(m_pPartnerInvOwner, m_pLists[eTradeActorList], m_pLists[eTradePartnerList],
                actor_price, partner_price))
            return; // a subscriber cancelled it (and tells the player why itself); the lists stay as they are

        m_partner_trade->OnPerformTrade(partner_price, actor_price);

        // actor_on_trade_deal: the items of both lists are one deal (ActorTrade collects them)
        gw::addons::objevents::ActorTradeDealBegin();
        TransferItems(m_pLists[eTradeActorList], m_pLists[eTradePartnerBagList], m_partner_trade, true);
        TransferItems(m_pLists[eTradePartnerList], m_pLists[eTradeActorBagList], m_partner_trade, false);
        gw::addons::objevents::ActorTradeDealEnd(smart_cast<CGameObject*>(m_pPartnerInvOwner));
    }
    else
    {
        if (actor_money < 0)
        {
            ShowMessage("not_enough_money_actor", "not_enough_money_mine", 2.0f);
        }
        else if (partner_money < 0)
        {
            ShowMessage("not_enough_money_partner", "not_enough_money_other", 2.0f);
        }
        else
        {
            ShowMessage("trade_dont_make", "trade_dont_make", 2.0f);
        }
    }
    SetCurrentItem(nullptr);

    UpdateItemsPlace();
}

void CUIActorMenu::OnBtnPerformTradeBuy(CUIWindow* w, void* d)
{
    if (m_pLists[eTradePartnerList]->ItemsCount() == 0)
    {
        return;
    }

    int actor_money = (int)m_pActorInvOwner->get_money();
    int partner_money = (int)m_pPartnerInvOwner->get_money();
    int actor_price = 0; //(int)CalcItemsPrice( m_pLists[eTradeActorList],   m_partner_trade, true  );
    int partner_price = (int)CalcItemsPrice(m_pLists[eTradePartnerList], m_partner_trade, false);

    int delta_price = actor_price - partner_price;
    actor_money += delta_price;
    partner_money -= delta_price;

    if ((actor_money >= 0) /*&& ( partner_money >= 0 )*/ && (actor_price >= 0 || partner_price > 0))
    {
        if (!TradeDealAllowed(m_pPartnerInvOwner, nullptr, m_pLists[eTradePartnerList], actor_price, partner_price))
            return; // cancelled by a subscriber of actor_on_before_trade_deal

        m_partner_trade->OnPerformTrade(partner_price, actor_price);

        gw::addons::objevents::ActorTradeDealBegin(); // actor_on_trade_deal
        TransferItems(m_pLists[eTradePartnerList], m_pLists[eTradeActorBagList], m_partner_trade, false);
        gw::addons::objevents::ActorTradeDealEnd(smart_cast<CGameObject*>(m_pPartnerInvOwner));
    }
    else
    {
        if (actor_money < 0)
        {
            ShowMessage("not_enough_money_actor", "not_enough_money_mine", 2.0f);
        }
        // else if ( partner_money < 0 )
        //{
        //	ShowMessage( "not_enough_money_partner", "not_enough_money_other", 2.0f );
        //}
        else
        {
            ShowMessage("trade_dont_make", "trade_dont_make", 2.0f);
        }
    }
    SetCurrentItem(NULL);

    UpdateItemsPlace();
}
void CUIActorMenu::OnBtnPerformTradeSell(CUIWindow* w, void* d)
{
    if (m_pLists[eTradeActorList]->ItemsCount() == 0)
    {
        return;
    }

    int actor_money = (int)m_pActorInvOwner->get_money();
    int partner_money = (int)m_pPartnerInvOwner->get_money();
    int actor_price = (int)CalcItemsPrice(m_pLists[eTradeActorList], m_partner_trade, true);
    int partner_price = 0; //(int)CalcItemsPrice( m_pLists[eTradePartnerList], m_partner_trade, false );
    bool inf_partner_money = m_pPartnerInvOwner->InfinitiveMoney();

    int delta_price = actor_price - partner_price;
    actor_money += delta_price;
    partner_money -= delta_price;

    if ((actor_money >= 0) && (partner_money >= 0 || inf_partner_money) && (actor_price >= 0 || partner_price > 0))
    {
        if (!TradeDealAllowed(m_pPartnerInvOwner, m_pLists[eTradeActorList], nullptr, actor_price, partner_price))
            return; // cancelled by a subscriber of actor_on_before_trade_deal

        m_partner_trade->OnPerformTrade(partner_price, actor_price);

        gw::addons::objevents::ActorTradeDealBegin(); // actor_on_trade_deal
        TransferItems(m_pLists[eTradeActorList], m_pLists[eTradePartnerBagList], m_partner_trade, true);
        gw::addons::objevents::ActorTradeDealEnd(smart_cast<CGameObject*>(m_pPartnerInvOwner));
    }
    else
    {
        /*		if ( actor_money < 0 )
		{
			ShowMessage( "not_enough_money_actor", "not_enough_money_mine", 2.0f );
		}
		else */ if (partner_money < 0)
        {
            ShowMessage("not_enough_money_partner", "not_enough_money_other", 2.0f);
        }
        else
        {
            ShowMessage("trade_dont_make", "trade_dont_make", 2.0f);
        }
    }
    SetCurrentItem(NULL);

    UpdateItemsPlace();
}

void CUIActorMenu::TransferItems(
    CUIDragDropListEx* pSellList, CUIDragDropListEx* pBuyList, CTrade* pTrade, bool bBuying)
{
    while (pSellList->ItemsCount())
    {
        CUICellItem* cell_item = pSellList->RemoveItem(pSellList->GetItemIdx(0), false);
        PIItem item = (PIItem)cell_item->m_pData;
        pTrade->TransferItem(item, bBuying);

        if (bBuying)
        {
            SInvItemPlace pl;
            pl.type = eItemPlaceRuck;
            if (pTrade->pThis.inv_owner->CInventoryOwner::AllowItemToTrade(item, pl))
            {
                pBuyList->SetItem(cell_item);
            }
        }
        else
        {
            pBuyList->SetItem(cell_item);
        }
    }
    pTrade->pThis.inv_owner->set_money(pTrade->pThis.inv_owner->get_money(), true);
    pTrade->pPartner.inv_owner->set_money(pTrade->pPartner.inv_owner->get_money(), true);
}

//Alundaio: Donate current item while in trade menu
void CUIActorMenu::DonateCurrentItem(CUICellItem* cell_item)
{
    if (!m_partner_trade || !m_pLists[eTradePartnerList])
        return;

    CUIDragDropListEx* invlist = GetListByType(iActorBag);
    if (!invlist->IsOwner(cell_item))
        return;

    PIItem item = static_cast<PIItem>(cell_item->m_pData);
    if (!item)
        return;

    CUICellItem* itm = invlist->RemoveItem(cell_item, false);

    m_partner_trade->TransferItem(item, true, true);

    m_pLists[eTradePartnerList]->SetItem(itm);

    SetCurrentItem(nullptr);
    UpdateItemsPlace();
}
//-Alundaio
