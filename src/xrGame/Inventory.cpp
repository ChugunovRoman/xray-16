#include "pch_script.h"
#include "addon_object_events.h"
#include "Inventory.h"
#include "Actor.h"
#include "ActorCondition.h"
#include "CustomOutfit.h"
#include "CustomDetector.h"
#include "trade.h"
#include "Weapon.h"
#include "Grenade.h"
#include "Bolt.h"

#include "ui/UIInventoryUtilities.h"
#include "ui/UIActorMenu.h"

#include "eatable_item.h"
#include "eatable_item_object.h"
#include "xrScriptEngine/script_engine.hpp"
#include "xrMessages.h"
#include "xrEngine/xr_level_controller.h"
#include "Level.h"
#include "ai_space.h"
#include "EntityCondition.h"
#include "game_base_space.h"
#include "UIGameCustom.h"
#include "clsid_game.h"
#include "static_cast_checked.hpp"
#include "player_hud.h"
#include "xrNetServer/NET_Messages.h"

using namespace InventoryUtilities;

extern int g_enhancend_anims;

// what to block
u16 INV_STATE_LADDER = (1 << INV_SLOT_3 | 1 << BINOCULAR_SLOT);
u16 INV_STATE_CAR = INV_STATE_LADDER;
u16 INV_STATE_BLOCK_ALL = 0xffff;
u16 INV_STATE_INV_WND = INV_STATE_BLOCK_ALL;
u16 INV_STATE_BUY_MENU = INV_STATE_BLOCK_ALL;
int g_auto_ammo_unload = 0;

bool defaultSlotActiveness[] =
{
    false, // no slot
    true, // knife
    true, // pistol
    true, // automatic
    true, // grenades
    true, // binocular
    true, // bolt
    false, // outfit
    false, // pda
    false, // detector
    false, // torch
    true, // artefact
    false // helmet
};

CInventory::CInventory()
{
    m_fMaxWeight = pSettings->r_float("inventory", "max_weight");
    m_iMaxBelt = pSettings->read_if_exists<s32>("inventory", "max_belt", 5);

    u16 slotsCount = SLOTS_COUNT;
    pSettings->read_if_exists<u16>(slotsCount, "inventory", "slots_count", "slots"); // slots_count in CS/COP, slots in SOC

    // slots_count + 1 because [0] is the inactive slot
    m_slots.reserve(slotsCount + 1u);

    // Inactive slot [0]
    m_slots.emplace_back(CInventorySlot{});

    // Dynamically create as many slots as we may define in system.ltx
    u16 i = 0;
    do
    {
        ++i;

        string256 slot_persistent;
        string256 slot_active;
        xr_sprintf(slot_persistent, "slot_persistent_%d", i);
        xr_sprintf(slot_active,     "slot_active_%d",     i);

        if (!pSettings->line_exist("inventory", slot_persistent))
        {
            --i;
            break;
        }

        const bool isPersistent = pSettings->r_bool("inventory", slot_persistent);
        const bool isActive = pSettings->read_if_exists<bool>("inventory", slot_active,
            ShadowOfChernobylMode ? defaultSlotActiveness[i] : false);

        m_slots.emplace_back(CInventorySlot{ nullptr, isPersistent, isActive });
    } while (true);

    m_iLastSlot = i;
#ifndef MASTER_GOLD
    if (m_iLastSlot != slotsCount)
    {
        Log("~ Not critical, but check [inventory] section in your system.ltx.");
        Msg("~ slots_count = %u, but real slots count is %u", slotsCount, m_iLastSlot);
    }
#endif

    m_blocked_slots.resize(m_slots.size());
    // ^ no need to initialize members of array
    // ^ resize will default initialize everything with 0

    InitPriorityGroupsForQSwitch();
    m_isActivatingNextGrenade = false;
}

CInventory::~CInventory() {}
void CInventory::Clear()
{
    m_all.clear();
    m_ruck.clear();
    m_belt.clear();

    for (u16 i = FirstSlot(); i <= LastSlot(); i++)
        m_slots[i].m_pIItem = NULL;

    m_pOwner = NULL;

    CalcTotalWeight();
    InvalidateState();
}

bool CInventory::HandleTakeBolt(CInventoryItem* pIItem)
{
    CBolt* pBolt = smart_cast<CBolt*>(pIItem);
    if (pBolt)
    {
        if (pIItem->IsItem("bolt"))
        {
            pBolt->DestroyObject();
            PIItem boltBagInSlot = GetBoltBag();

            if (boltBagInSlot)
            {
                CBolt* bag = smart_cast<CBolt*>(boltBagInSlot);
                bag->AddCount(1);
                bag->RefreshInventoryDescription();
            }
            else
                Level().spawn_item("bolt_bag_one", Actor()->Position(), false, Actor()->ID());
        }

        if (pIItem->IsItem("bolt_bag") || pIItem->IsItem("bolt_bag_one"))
        {
            PIItem boltBagInSlot = GetBoltBag();
            int countBags = GetCount("bolt_bag", true);

            if (countBags > 1)
            {
                CBolt* bag = smart_cast<CBolt*>(boltBagInSlot);
                bag->AddCount(pBolt->GetCount());
                bag->RefreshInventoryDescription();
                pBolt->DestroyObject();
            }
        }
    }

    CWeaponAmmo* pAmmo = smart_cast<CWeaponAmmo*>(pIItem);
    if (pAmmo && pAmmo->parent_id() == 0 && xr_strcmp(pAmmo->m_section_id.c_str(), "ammo_bolt") == 0)
    {
        u16 count = READ_IF_EXISTS(pSettings, r_u16, pAmmo->m_section_id, "box_size", 20);
        PIItem bagItem = GetBoltBag();

        if (bagItem)
        {
            CBolt* foundBolt = smart_cast<CBolt*>(bagItem);
            foundBolt->AddCount(count);
            foundBolt->RefreshInventoryDescription();
            pAmmo->DestroyObject();
        }
        else
        {
            Level().spawn_item("bolt_bag", Actor()->Position(), false, Actor()->ID());
            Level().spawn_item("ammo_bolt", Actor()->Position(), false, Actor()->ID());
            pAmmo->DestroyObject();
        }
    }
    return false;
}

void CInventory::Take(CGameObject* pObj, bool bNotActivate, bool strict_placement)
{
    CInventoryItem* pIItem = smart_cast<CInventoryItem*>(pObj);
    VERIFY(pIItem);
    VERIFY(pIItem->m_pInventory == NULL);
    VERIFY(CanTakeItem(pIItem));

    pIItem->m_pInventory = this;
    pIItem->SetDropManual(FALSE);
    pIItem->AllowTrade();
    // if net_Import for pObj arrived then the pObj will pushed to CrPr list (correction prediction)
    // usually net_Import arrived for objects that not has a parent object..
    // for unknown reason net_Import arrived for object that has a parent, so correction prediction schema will crash
    Level().RemoveObject_From_4CrPr(pObj);

    m_all.push_back(pIItem);

    // npc_equipment.md: an NPC whose equipment the player sets up keeps the saved place of an item (a load: a moved
    // item has its place reset by OnH_*_Independent). Its belt goes strictly - the outfit giving the belt its width may
    // come after the belt items
    const bool keep_place = !strict_placement && m_pOwner->equipment_editable() &&
        (pIItem->m_ItemCurrPlace.type == eItemPlaceSlot || pIItem->m_ItemCurrPlace.type == eItemPlaceBelt);
    if (!strict_placement && !keep_place)
        pIItem->m_ItemCurrPlace.type = eItemPlaceUndefined;

    bool result = false;
    switch (pIItem->m_ItemCurrPlace.type)
    {
    case eItemPlaceBelt:
        result = Belt(pIItem, strict_placement || keep_place);
        if (!result)
            pIItem->m_ItemCurrPlace.type = eItemPlaceUndefined;
#ifdef DEBUG
        if (!result)
            Msg("cant put in belt item %s", pIItem->object().cName().c_str());
#endif

        break;
    case eItemPlaceRuck:
        result = Ruck(pIItem, strict_placement);
        if (!result)
            pIItem->m_ItemCurrPlace.type = eItemPlaceUndefined;
#ifdef DEBUG
        if (!result)
            Msg("cant put in ruck item %s", pIItem->object().cName().c_str());
#endif

        break;
    case eItemPlaceSlot:
        result = Slot(pIItem->m_ItemCurrPlace.slot_id, pIItem, bNotActivate, strict_placement);
        if (!result)
            pIItem->m_ItemCurrPlace.type = eItemPlaceUndefined;
#ifdef DEBUG
        if (!result)
            Msg("cant slot in slot item %s", pIItem->object().cName().c_str());
#endif
        break;
    }

    if (pIItem->CurrPlace() == eItemPlaceUndefined)
    {
        const bool slotFirst = pSettingsOpenXRay->read_if_exists<bool>("compatibility", "default_to_slot", ShadowOfChernobylMode);
        const bool defaultToRuck = pIItem->RuckDefault();
        // npc_equipment.md: an outfit, a PDA, a belt item that an equipment_editable NPC got (a corpse, the player) is
        // put on only by the player - the NPC does not dress itself in looted armour
        const bool by_player_only = m_pOwner->equipment_editable();

        if (slotFirst || !defaultToRuck)
        {
            if ((!by_player_only || !m_pOwner->EquipmentSlotOverride(pIItem->BaseSlot())) &&
                CanPutInSlot(pIItem, pIItem->BaseSlot()))
            {
                result = Slot(pIItem->BaseSlot(), pIItem, bNotActivate, strict_placement);
            }
            else if (!defaultToRuck && !by_player_only && CanPutInBelt(pIItem))
            {
                result = Belt(pIItem, strict_placement);
            }
        }

        if (!result)
        {
            result = Ruck(pIItem, strict_placement);
            VERIFY(result);
            CWeaponMagazined* pWeapon = smart_cast<CWeaponMagazined*>(pIItem);
            if (pWeapon && result && !defaultToRuck && g_auto_ammo_unload)
            {
                pWeapon->UnloadMagazine();
            }
        }
    }

    m_pOwner->OnItemTake(pIItem);

    CalcTotalWeight();
    InvalidateState();

    pIItem->object().processing_deactivate();
    VERIFY(pIItem->CurrPlace() != eItemPlaceUndefined);

    if (CurrentGameUI())
    {
        IGameObject* pActor_owner = smart_cast<IGameObject*>(m_pOwner);

        if (Level().CurrentViewEntity() == pActor_owner)
        {
            CurrentGameUI()->OnInventoryAction(pIItem, GE_OWNERSHIP_TAKE);
        }
        else if (CurrentGameUI()->GetActorMenu().GetMenuMode() == mmDeadBodySearch)
        {
            if (m_pOwner == CurrentGameUI()->GetActorMenu().GetPartner())
                CurrentGameUI()->OnInventoryAction(pIItem, GE_OWNERSHIP_TAKE);
        }
    };

    HandleTakeBolt(pIItem);
}

bool CInventory::DropItem(CGameObject* pObj, bool just_before_destroy, bool dont_create_shell)
{
    CInventoryItem* pIItem = smart_cast<CInventoryItem*>(pObj);
    VERIFY(pIItem);
    VERIFY(pIItem->m_pInventory);
    VERIFY(pIItem->m_pInventory == this);
    VERIFY2(pIItem->m_ItemCurrPlace.type != eItemPlaceUndefined, make_string("item scetion=[%s], m_ItemCurrPlace.type=[%d]", pIItem->m_section_id.c_str(), pIItem->m_ItemCurrPlace.type));

    pIItem->object().processing_activate();

    switch (pIItem->CurrPlace())
    {
    case eItemPlaceBelt:
    {
        VERIFY(InBelt(pIItem));
        TIItemContainer::iterator temp_iter = std::find(m_belt.begin(), m_belt.end(), pIItem);
        if (temp_iter != m_belt.end())
        {
            m_belt.erase(temp_iter);
        }
        else
        {
            Msg("! ERROR: CInventory::Drop item not found in belt...");
        }
        pIItem->object().processing_deactivate();
    }
    break;
    case eItemPlaceRuck:
    {
        VERIFY(InRuck(pIItem));
        TIItemContainer::iterator temp_iter = std::find(m_ruck.begin(), m_ruck.end(), pIItem);
        if (temp_iter != m_ruck.end())
        {
            m_ruck.erase(temp_iter);
        }
        else
        {
            Msg("! ERROR: CInventory::Drop item not found in ruck...");
        }
    }
    break;
    case eItemPlaceSlot:
    {
        VERIFY(InSlot(pIItem));
        if (m_iActiveSlot == pIItem->CurrSlot())
        {
            CActor* pActor = smart_cast<CActor*>(m_pOwner);
            if (!pActor || pActor->g_Alive())
            {
                if (just_before_destroy)
                {
#ifdef DEBUG
                    Msg("---DropItem activating slot [-1], forced, Frame[%d]", Device.dwFrame);
#endif // #ifdef DEBUG
                    Activate(NO_ACTIVE_SLOT, true);
                }
                else
                {
#ifdef DEBUG
                    Msg("---DropItem activating slot [-1], Frame[%d]", Device.dwFrame);
#endif // #ifdef DEBUG
                    Activate(NO_ACTIVE_SLOT);
                }
            }
        }
        m_slots[pIItem->CurrSlot()].m_pIItem = NULL;
        pIItem->object().processing_deactivate();
    }
    break;
    default: NODEFAULT;
    };
    TIItemContainer::iterator it = std::find(m_all.begin(), m_all.end(), pIItem);
    if (it != m_all.end())
        m_all.erase(std::find(m_all.begin(), m_all.end(), pIItem));
    else
        Msg("! CInventory::Drop item not found in inventory!!! item sect=[%s]", pIItem->m_section_id.c_str());

    pIItem->m_pInventory = NULL;

    m_pOwner->OnItemDrop(smart_cast<CInventoryItem*>(pObj), just_before_destroy);

    CalcTotalWeight();
    InvalidateState();
    m_drop_last_frame = true;

    if (CurrentGameUI())
    {
        IGameObject* pActor_owner = smart_cast<IGameObject*>(m_pOwner);

        if (Level().CurrentViewEntity() == pActor_owner)
            CurrentGameUI()->OnInventoryAction(pIItem, GE_OWNERSHIP_REJECT);
    };
    pObj->H_SetParent(0, dont_create_shell);
    return true;
}

// put item in slot
bool CInventory::Slot(u16 slot_id, PIItem pIItem, bool bNotActivate, bool strict_placement)
{
    VERIFY(pIItem);
    auto* actor = smart_cast<CActor*>(m_pOwner);
    if (actor && !actor->conditions().SurvivalWeaponAllowed(pIItem, true)) return false;

    if (ItemFromSlot(slot_id) == pIItem)
        return false;

    if (!IsGameTypeSingle())
    {
        u16 real_parent = pIItem->object().H_Parent() ? pIItem->object().H_Parent()->ID() : u16(-1);
        if (GetOwner()->object_id() != real_parent)
        {
            Msg("! WARNING: CL: actor [%d] tries to place to slot not own item [%d], that has parent [%d]",
                GetOwner()->object_id(), pIItem->object_id(), real_parent);
            return false;
        }
    }

    //.	Msg("To Slot %s[%d]", *pIItem->object().cName(), pIItem->object().ID());

    if (!strict_placement && !CanPutInSlot(pIItem, slot_id))
    {
//#ifdef _DEBUG
        //Msg("there is item %s[%d,%x] in slot %d[%d,%x]", ItemFromSlot(pIItem->GetSlot())->object().cName().c_str(),
        //    ItemFromSlot(pIItem->GetSlot())->object().ID(), ItemFromSlot(pIItem->GetSlot()), pIItem->GetSlot(),
        //    pIItem->object().ID(), pIItem);
//#endif
        //.		if(m_slots[pIItem->GetSlot()].m_pIItem == pIItem && !bNotActivate )
        //.			Activate(pIItem->GetSlot());

        return false;
    }

    m_slots[slot_id].m_pIItem = pIItem;

    // remove from rucksack or belt
    TIItemContainer::iterator it_ruck = std::find(m_ruck.begin(), m_ruck.end(), pIItem);
    TIItemContainer::iterator it_belt = std::find(m_belt.begin(), m_belt.end(), pIItem);
    if (!IsGameTypeSingle())
    {
        if (it_ruck != m_ruck.end())
        {
            m_ruck.erase(it_ruck);
            R_ASSERT(it_belt == m_belt.end());
        }
        else if (it_belt != m_belt.end())
        {
            m_belt.erase(it_belt);
            R_ASSERT(it_ruck == m_ruck.end());
        }
        else
        {
            u16 real_parent = pIItem->object().H_Parent() ? pIItem->object().H_Parent()->ID() : u16(-1);
            R_ASSERT2(GetOwner()->object_id() == real_parent,
                make_string("! ERROR: CL: actor [%d] doesn't contain [%d], real parent is [%d]",
                    GetOwner()->object_id(), pIItem->object_id(), real_parent)
                    .c_str());
        }
#ifdef MP_LOGGING
        Msg("--- Actor [%d] places to slot item [%d]", GetOwner()->object_id(), pIItem->object_id());
#endif //#ifdef MP_LOGGING
    }
    else
    {
        if (it_ruck != m_ruck.end())
            m_ruck.erase(it_ruck);
        if (it_belt != m_belt.end())
            m_belt.erase(it_belt);
    }

    bool in_slot = InSlot(pIItem);
    if (in_slot && (pIItem->CurrSlot() != slot_id))
    {
        if (GetActiveSlot() == pIItem->CurrSlot())
            Activate(NO_ACTIVE_SLOT);

        m_slots[pIItem->CurrSlot()].m_pIItem = NULL;
    }

    if ((m_iActiveSlot == slot_id) || ((m_iActiveSlot == NO_ACTIVE_SLOT) && (m_iNextActiveSlot == NO_ACTIVE_SLOT) && (!bNotActivate)))
    {
#ifdef DEBUG
        Msg("---To Slot: activating slot [%d], Frame[%d]", slot_id, Device.dwFrame);
#endif // #ifdef DEBUG
        Activate(slot_id);
    }
    SInvItemPlace p = pIItem->m_ItemCurrPlace;
    m_pOwner->OnItemSlot(pIItem, pIItem->m_ItemCurrPlace);
    pIItem->m_ItemCurrPlace.type = eItemPlaceSlot;
    pIItem->m_ItemCurrPlace.slot_id = slot_id;
    pIItem->OnMoveToSlot(p);

    if (CCustomOutfit* pOutfit = smart_cast<CCustomOutfit*>(pIItem))
    {
        CActor* pActor = smart_cast<CActor*>(m_pOwner);
        if (pActor && Level().CurrentViewEntity() == smart_cast<IGameObject*>(pActor) && g_player_hud[0] && g_player_hud[0]->attached_item())
        {
            CWeapon* wpn = smart_cast<CWeapon*>(g_player_hud[0]->attached_item()->m_parent_hud_item);
            if (wpn && wpn->bUseAttachmentSystem)
            {
                g_player_hud[0]->attached_item()->set_rest_poses();
                wpn->calc_aim_addon_offset();
            }
        }
    }

    pIItem->object().processing_activate();

    return true;
}

bool CInventory::Belt(PIItem pIItem, bool strict_placement)
{
    if (!strict_placement && !CanPutInBelt(pIItem))
        return false;

    // item was in slot
    bool in_slot = InSlot(pIItem);
    if (in_slot)
    {
        if (GetActiveSlot() == pIItem->CurrSlot())
            Activate(NO_ACTIVE_SLOT);

        m_slots[pIItem->CurrSlot()].m_pIItem = NULL;
    }

    m_belt.insert(m_belt.end(), pIItem);

    if (!in_slot)
    {
        TIItemContainer::iterator it = std::find(m_ruck.begin(), m_ruck.end(), pIItem);
        if (m_ruck.end() != it)
            m_ruck.erase(it);
    }

    CalcTotalWeight();
    InvalidateState();

    SInvItemPlace p = pIItem->m_ItemCurrPlace;
    pIItem->m_ItemCurrPlace.type = eItemPlaceBelt;
    m_pOwner->OnItemBelt(pIItem, p);
    pIItem->OnMoveToBelt(p);

    if (in_slot)
        pIItem->object().processing_deactivate();

    pIItem->object().processing_activate();

    return true;
}

bool CInventory::Ruck(PIItem pIItem, bool strict_placement)
{
    if (!strict_placement && !CanPutInRuck(pIItem))
        return false;

    if (!IsGameTypeSingle())
    {
        u16 real_parent = pIItem->object().H_Parent() ? pIItem->object().H_Parent()->ID() : u16(-1);
        if (GetOwner()->object_id() != real_parent)
        {
            Msg("! WARNING: CL: actor [%d] tries to place to ruck not own item [%d], that has parent [%d]",
                GetOwner()->object_id(), pIItem->object_id(), real_parent);
            return false;
        }
    }

    bool in_slot = InSlot(pIItem);
    // item was in slot
    if (in_slot)
    {
        if (GetActiveSlot() == pIItem->CurrSlot())
            Activate(NO_ACTIVE_SLOT);

        m_slots[pIItem->CurrSlot()].m_pIItem = NULL;
    }
    else
    {
        // item was on belt or just picked up from ground
        TIItemContainer::iterator it = std::find(m_belt.begin(), m_belt.end(), pIItem);
        if (m_belt.end() != it)
            m_belt.erase(it);

        if (!IsGameTypeSingle())
        {
            u16 item_parent_id = pIItem->object().H_Parent() ? pIItem->object().H_Parent()->ID() : u16(-1);
            u16 inventory_owner_id = GetOwner()->object_id();
            R_ASSERT2(item_parent_id == inventory_owner_id,
                make_string("! ERROR: CL: Actor[%d] tries to place to ruck not own item [%d], real item owner is [%d]",
                    inventory_owner_id, pIItem->object_id(), item_parent_id)
                    .c_str());
#ifdef MP_LOGGING
            Msg("--- Actor [%d] place to ruck item [%d]", inventory_owner_id, pIItem->object_id());
#endif
        }
    }

    m_ruck.insert(m_ruck.end(), pIItem);

    CalcTotalWeight();
    InvalidateState();

    m_pOwner->OnItemRuck(pIItem, pIItem->m_ItemCurrPlace);
    SInvItemPlace prev_place = pIItem->m_ItemCurrPlace;
    pIItem->m_ItemCurrPlace.type = eItemPlaceRuck;
    pIItem->OnMoveToRuck(prev_place);

    if (in_slot)
        pIItem->object().processing_deactivate();

    CGrenade* pGrenade = smart_cast<CGrenade*>(pIItem);
    if (pGrenade)
    {
        bool new_type = true;
        for (auto grenade_type : m_available_grenade_types)
        {
            if (!xr_strcmp(pGrenade->cNameSect(), grenade_type))
                new_type = false;
        }
        if (new_type)
        {
            m_available_grenade_types.push_back(pGrenade->cNameSect());
            std::sort(m_available_grenade_types.begin(), m_available_grenade_types.end());
        }
    }

    return true;
}
/*
void CInventory::Activate_deffered	(u32 slot, u32 _frame)
{
     m_iLoadActiveSlot			= slot;
     m_iLoadActiveSlotFrame		= _frame;
}*/

void CInventory::Activate(u16 slot, bool bForce)
{
    if (!OnServer())
    {
        return;
    }

    PIItem tmp_item = NULL;
    if (slot != NO_ACTIVE_SLOT)
        tmp_item = ItemFromSlot(slot);

    auto* actor = smart_cast<CActor*>(m_pOwner);
    if (actor && !actor->conditions().SurvivalWeaponAllowed(tmp_item, true)) return;

    if (tmp_item && IsSlotBlocked(tmp_item) && (!bForce))
    {
        // to restore after unblocking ...
        SetPrevActiveSlot(slot);
        return;
    }

    if (GetActiveSlot() == slot || (GetNextActiveSlot() == slot && !bForce))
    {
        m_iNextActiveSlot = slot;
#ifdef DEBUG
//		Msg("--- There's no need to activate slot [%d], next active slot is [%d]", slot, m_iNextActiveSlot);
#endif
        return;
    }

    R_ASSERT2(slot <= LastSlot(), make_string("wrong slot number. Slot = %d, LastSlot() = %d", slot, LastSlot()).c_str());

    if (slot != NO_ACTIVE_SLOT && !m_slots[slot].CanBeActivated())
        return;

#ifdef DEBUG
//	Msg("--- Activating slot [%d], inventory owner: [%s], Frame[%d]", slot, m_pOwner->Name(), Device.dwFrame);
#endif // #ifdef DEBUG

    // check slots
    if (GetActiveSlot() == NO_ACTIVE_SLOT)
    {
        if (tmp_item)
        {
            // The empty melee slot has a virtual HUD. Finish lowering before the knife attaches.
            if (slot == KNIFE_SLOT && actor && !bForce && gw_fists::defer_knife(*actor))
                return;
            m_iNextActiveSlot = slot;
        }
        else
        {
            if (slot == GRENADE_SLOT) // fake for grenade
            {
                PIItem gr = SameSlot(GRENADE_SLOT, NULL, true);
                if (gr)
                    Slot(GRENADE_SLOT, gr);
            }
        }
    }
    // check slots
    else if (slot == NO_ACTIVE_SLOT || tmp_item)
    {
        PIItem active_item = ActiveItem();
        if (active_item && !bForce)
        {
            if (CHudItem* tempItem = active_item->cast_hud_item())
                tempItem->SendDeactivateItem();
            else
            {
#ifndef MASTER_GOLD
                Msg("! Can't cast [%s] to CHudItem", active_item->object().cNameSect().c_str());
#endif
                active_item->DeactivateItem();
            }

#ifdef DEBUG
//			Msg("--- Inventory owner [%s]: send deactivate item [%s]", m_pOwner->Name(), active_item->NameItem());
#endif // #ifdef DEBUG
        }
        else // in case where weapon is going to destroy
        {
            if (tmp_item)
                tmp_item->ActivateItem();

            m_iActiveSlot = slot;
        }
        m_iNextActiveSlot = slot;
    }
}

PIItem CInventory::ItemFromSlot(u16 slot) const
{
    VERIFY(NO_ACTIVE_SLOT != slot);
    if (slot < m_slots.size())
        return m_slots[slot].m_pIItem;
    return nullptr;
}

void CInventory::SendActionEvent(u16 cmd, u32 flags)
{
    CActor* pActor = smart_cast<CActor*>(m_pOwner);
    if (!pActor)
        return;

    NET_Packet P;
    pActor->u_EventGen(P, GE_INV_ACTION, pActor->ID());
    P.w_u16(cmd);
    P.w_u32(flags);
    P.w_s32(pActor->GetZoomRndSeed());
    P.w_s32(pActor->GetShotRndSeed());
    pActor->u_EventSend(P, net_flags(TRUE, TRUE, FALSE, TRUE));
};

bool CInventory::Action(u16 cmd, u32 flags)
{
    CActor* pActor = smart_cast<CActor*>(m_pOwner);
    if (pActor && (cmd == kWPN_FIRE || cmd == kWPN_RELOAD || cmd == kWPN_FUNC || cmd == kWPN_ZOOM || cmd == kWPN_ZOOM_SECOND)
        && !pActor->conditions().SurvivalWeaponAllowed(ActiveItem(), true))
    {
        // A restored/previously equipped forbidden weapon cannot attack or reload.
        if (auto* weapon = smart_cast<CWeapon*>(ActiveItem())) weapon->Action(kWPN_FIRE, CMD_STOP);
        return false;
    }

    if (pActor)
    {
        switch (cmd)
        {
        case kWPN_FIRE: { pActor->SetShotRndSeed();
        }
        break;
        case kWPN_ZOOM_SECOND:
        case kWPN_ZOOM: { pActor->SetZoomRndSeed();
        }
        break;
        };
    };

    if (g_pGameLevel && OnClient() && pActor)
    {
        switch (cmd)
        {
        case kUSE: break;

        case kDROP:
        {
            if ((flags & CMD_STOP) && !IsGameTypeSingle())
            {
                PIItem tmp_item = ActiveItem();
                if (tmp_item)
                {
                    tmp_item->DenyTrade();
                }
            }
            SendActionEvent(cmd, flags);
            return true;
        }
        break;

        case kWPN_NEXT:
        case kWPN_RELOAD:
        case kWPN_FIRE:
        case kWPN_FUNC:
        case kWPN_FIREMODE_NEXT:
        case kWPN_FIREMODE_PREV:
        case kWPN_ZOOM:
        case kWPN_ZOOM_SECOND:
        case kTORCH:
        case kNIGHT_VISION: { SendActionEvent(cmd, flags);
        }
        break;
        }
    }

    if (g_player_hud[1]->attached_item())
    {
        CCustomDetector* detector = smart_cast<CCustomDetector*>(g_player_hud[1]->attached_item()->m_parent_hud_item);
        if (detector && !detector->IsActive()) {
            switch (cmd)
            {
            case kWPN_1:
            case kWPN_2:
            case kWPN_3:
            case kWPN_4:
            case kWPN_5:
            case kWPN_6:
            {
                latest_action = xr_new<LatestAction>(cmd, flags);
                return false;
            }
            }
        }
    }

    if (ActiveItem() && ActiveItem()->Action(cmd, flags))
        return true;
    bool b_send_event = false;
    switch (cmd)
    {
    case kWPN_1:
    case kWPN_2:
    case kWPN_3:
    case kWPN_4:
    case kWPN_5:
    case kWPN_6:
    {
        b_send_event = true;
        if (cmd == kWPN_6 && !IsGameTypeSingle())
            return false;

        u16 slot = u16(cmd - kWPN_1 + 1);
        if (flags & CMD_START)
        {
            ActiveWeapon(slot);
        }
    }
    break;
    case kARTEFACT:
    {
        b_send_event = true;
        if (flags & CMD_START)
        {
            if (GetActiveSlot() == ARTEFACT_SLOT && ActiveItem() /*&& IsGameTypeSingle()*/)
            {
                Activate(NO_ACTIVE_SLOT);
            }
            else
            {
                Activate(ARTEFACT_SLOT);
            }
        }
    }
    break;
    }

    if (b_send_event && g_pGameLevel && OnClient() && pActor)
        SendActionEvent(cmd, flags);

    return false;
}

void CInventory::ActiveWeapon(u16 slot)
{
    // weapon is in active slot
    if (GetActiveSlot() == slot && ActiveItem())
    {
        if (IsGameTypeSingle())
            Activate(NO_ACTIVE_SLOT);
        else
            ActivateNextItemInActiveSlot();

        return;
    }
    Activate(slot);
    /*
        if ( IsGameTypeSingle() )
        {
            Activate(slot);
            return;
        }
        if ( GetActiveSlot() == slot )
        {
            return;
        }

        Activate(slot);
        if ( slot != NO_ACTIVE_SLOT && ItemFromSlot(slot) == NULL )
        {
            u16 prev_activ = GetActiveSlot();
            m_iActiveSlot  = slot;
            if ( !ActivateNextItemInActiveSlot() )
            {
                m_iActiveSlot = prev_activ;
            }
        }*/
}

void CInventory::Update()
{
    if (OnServer())
    {
        if (m_iActiveSlot != m_iNextActiveSlot)
        {
            IGameObject* pActor_owner = smart_cast<IGameObject*>(m_pOwner);
            if (Level().CurrentViewEntity() == pActor_owner)
            {
                if ((m_iNextActiveSlot != NO_ACTIVE_SLOT) && ItemFromSlot(m_iNextActiveSlot) &&
                    !g_player_hud[1]->allow_activation(ItemFromSlot(m_iNextActiveSlot)->cast_hud_item()))
                    return;
            }
            if (ActiveItem())
            {
                CHudItem* hi = ActiveItem()->cast_hud_item();

                if (hi && !hi->IsHidden())
                {
                    if (hi->GetState() == CHUDState::eIdle && hi->GetNextState() == CHUDState::eIdle)
                        hi->SendDeactivateItem();

                    UpdateDropTasks();
                    return;
                }
            }

            if (m_isActivatingNextGrenade)
                ActivateNextGrenade();

            if (GetNextActiveSlot() != NO_ACTIVE_SLOT)
            {
                PIItem tmp_next_active = ItemFromSlot(GetNextActiveSlot());
                if (tmp_next_active)
                {
                    if (IsSlotBlocked(tmp_next_active))
                    {
                        Activate(m_iActiveSlot);
                        return;
                    }
                    else
                    {
                        tmp_next_active->ActivateItem();
                    }
                }
            }

            m_iActiveSlot = GetNextActiveSlot();
        }
        if (GetNextActiveSlot() != NO_ACTIVE_SLOT &&
            ActiveItem() &&
            ActiveItem()->cast_hud_item() &&
            ActiveItem()->cast_hud_item()->IsHidden())
        {
            ActiveItem()->ActivateItem();
        }

        if (latest_action && g_player_hud[1]->attached_item())
        {
            CCustomDetector* detector = smart_cast<CCustomDetector*>(g_player_hud[1]->attached_item()->m_parent_hud_item);
            if (detector && detector->IsActive()) {
                u16 slot = u16(latest_action->cmd - kWPN_1 + 1);
                ActiveWeapon(slot);

                xr_delete(latest_action);
            }
        }
    }
    UpdateDropTasks();
}

void CInventory::UpdateDropTasks()
{
    // check slots
    for (u16 i = FirstSlot(); i <= LastSlot(); ++i)
    {
        PIItem itm = ItemFromSlot(i);
        if (itm)
            UpdateDropItem(itm);
    }

    for (u16 i = 0; i < 2; ++i)
    {
        TIItemContainer& list = i ? m_ruck : m_belt;
        TIItemContainer::iterator it = list.begin();
        TIItemContainer::iterator it_e = list.end();

        for (; it != it_e; ++it)
        {
            UpdateDropItem(*it);
        }
    }

    if (m_drop_last_frame)
    {
        m_drop_last_frame = false;
        m_pOwner->OnItemDropUpdate();
    }
}

void CInventory::UpdateDropItem(PIItem pIItem)
{
    if (pIItem->GetDropManual())
    {
        pIItem->SetDropManual(FALSE);
        pIItem->DenyTrade();

        if (OnServer())
        {
            NET_Packet P;
            pIItem->object().u_EventGen(P, GE_OWNERSHIP_REJECT, pIItem->object().H_Parent()->ID());
            P.w_u16(u16(pIItem->object().ID()));
            pIItem->object().u_EventSend(P);
        }
    } // dropManual
}

// search for same item on belt/ruck
PIItem CInventory::Same(const PIItem pIItem, bool bSearchRuck) const
{
    const TIItemContainer& list = bSearchRuck ? m_ruck : m_belt;

    for (TIItemContainer::const_iterator it = list.begin(); list.end() != it; ++it)
    {
        const PIItem l_pIItem = *it;

        if ((l_pIItem != pIItem) && !xr_strcmp(l_pIItem->object().cNameSect(), pIItem->object().cNameSect()))
            return l_pIItem;
    }
    return NULL;
}

// search for item for slot on belt/ruck

PIItem CInventory::SameSlot(const u16 slot, PIItem pIItem, bool bSearchRuck) const
{
    if (slot == NO_ACTIVE_SLOT)
        return NULL;

    const TIItemContainer& list = bSearchRuck ? m_ruck : m_belt;

    for (TIItemContainer::const_iterator it = list.begin(); list.end() != it; ++it)
    {
        PIItem _pIItem = *it;
        if (_pIItem != pIItem && _pIItem->BaseSlot() == slot)
            return _pIItem;
    }

    return NULL;
}

// get count of items of specified type in inventory
int CInventory::GetCount(LPCSTR name, bool bSearchRuck) const
{
    int count = 0;
    const TIItemContainer& list = bSearchRuck ? m_ruck : m_belt;

    for (TIItemContainer::const_iterator it = list.begin(); list.end() != it; ++it)
    {
        PIItem pIItem = *it;
        if (strstr(pIItem->object().cNameSect().c_str(), name) && pIItem->Useful())
            count++;
    }
    PIItem boltBag = ItemFromSlot(BOLT_SLOT);
    if (boltBag && strstr(boltBag->object().cNameSect().c_str(), name))
        count++;
    return count;
}
PIItem CInventory::GetBoltBag() const
{
    PIItem boltBag = ItemFromSlot(BOLT_SLOT);
    if (boltBag && (boltBag->IsItem("bolt_bag") || boltBag->IsItem("bolt_bag_one")))
        return boltBag;

    boltBag = Get("bolt_bag", true);
    if (boltBag)
        return boltBag;

    boltBag = Get("bolt_bag_one", true);
    if (boltBag)
        return boltBag;

    return nullptr;
}

// find item in inventory by name
PIItem CInventory::Get(LPCSTR name, bool bSearchRuck) const
{
    const TIItemContainer& list = bSearchRuck ? m_ruck : m_belt;

    for (TIItemContainer::const_iterator it = list.begin(); list.end() != it; ++it)
    {
        PIItem pIItem = *it;
        if (!xr_strcmp(pIItem->object().cNameSect(), name) && pIItem->Useful())
            return pIItem;
    }
    return NULL;
}

PIItem CInventory::Get(CLASS_ID cls_id, bool bSearchRuck) const
{
    const TIItemContainer& list = bSearchRuck ? m_ruck : m_belt;

    for (TIItemContainer::const_iterator it = list.begin(); list.end() != it; ++it)
    {
        PIItem pIItem = *it;
        if (pIItem->object().CLS_ID == cls_id && pIItem->Useful())
            return pIItem;
    }
    return NULL;
}

PIItem CInventory::Get(const u16 id, bool bSearchRuck) const
{
    const TIItemContainer& list = bSearchRuck ? m_ruck : m_belt;

    for (TIItemContainer::const_iterator it = list.begin(); list.end() != it; ++it)
    {
        PIItem pIItem = *it;
        if (pIItem->object().ID() == id)
            return pIItem;
    }
    return NULL;
}

// search both (ruck and belt)
PIItem CInventory::GetAny(LPCSTR name) const
{
    PIItem itm = Get(name, false);
    if (!itm)
        itm = Get(name, true);
    return itm;
}

PIItem CInventory::item(CLASS_ID cls_id) const
{
    const TIItemContainer& list = m_all;

    for (TIItemContainer::const_iterator it = list.begin(); list.end() != it; ++it)
    {
        PIItem pIItem = *it;
        if (pIItem->object().CLS_ID == cls_id && pIItem->Useful())
            return pIItem;
    }
    return NULL;
}

float CInventory::TotalWeight() const
{
    VERIFY(m_fTotalWeight >= 0.f);
    return m_fTotalWeight;
}

float CInventory::CalcTotalWeight()
{
    float weight = 0;
    for (TIItemContainer::const_iterator it = m_all.begin(); m_all.end() != it; ++it)
        weight += (*it)->Weight();

    m_fTotalWeight = weight;
    return m_fTotalWeight;
}

u32 CInventory::dwfGetSameItemCount(LPCSTR caSection, bool SearchAll)
{
    u32 l_dwCount = 0;
    TIItemContainer& l_list = SearchAll ? m_all : m_ruck;
    for (TIItemContainer::iterator l_it = l_list.begin(); l_list.end() != l_it; ++l_it)
    {
        PIItem l_pIItem = *l_it;
        if (!xr_strcmp(l_pIItem->object().cNameSect(), caSection))
            ++l_dwCount;
    }

    return (l_dwCount);
}
u32 CInventory::dwfGetGrenadeCount(LPCSTR caSection, bool SearchAll)
{
    u32 l_dwCount = 0;
    TIItemContainer& l_list = SearchAll ? m_all : m_ruck;
    for (TIItemContainer::iterator l_it = l_list.begin(); l_list.end() != l_it; ++l_it)
    {
        PIItem l_pIItem = *l_it;
        if (l_pIItem->object().CLS_ID == CLSID_GRENADE_F1 || l_pIItem->object().CLS_ID == CLSID_GRENADE_RGD5)
            ++l_dwCount;
    }

    return (l_dwCount);
}

bool CInventory::bfCheckForObject(ALife::_OBJECT_ID tObjectID)
{
    TIItemContainer& l_list = m_all;
    for (TIItemContainer::iterator l_it = l_list.begin(); l_list.end() != l_it; ++l_it)
    {
        PIItem l_pIItem = *l_it;
        if (l_pIItem->object().ID() == tObjectID)
            return (true);
    }
    return (false);
}

CInventoryItem* CInventory::get_object_by_id(ALife::_OBJECT_ID tObjectID)
{
    TIItemContainer& l_list = m_all;
    for (TIItemContainer::iterator l_it = l_list.begin(); l_list.end() != l_it; ++l_it)
    {
        PIItem l_pIItem = *l_it;
        if (l_pIItem->object().ID() == tObjectID)
            return (l_pIItem);
    }
    return (0);
}

// eat item
#include "game_object_space.h"
#include "xrScriptEngine/script_callback_ex.h"
#include "script_game_object.h"
bool CInventory::Eat(PIItem pIItem)
{
    // check if item is edible
    CEatableItem* pItemToEat = smart_cast<CEatableItem*>(pIItem);
    if (!pItemToEat)
        return false;

    CEntityAlive* entity_alive = smart_cast<CEntityAlive*>(m_pOwner);
    if (!entity_alive)
        return false;

    CInventoryOwner* IO = smart_cast<CInventoryOwner*>(entity_alive);
    if (!IO)
        return false;

    CInventory* pInventory = pItemToEat->m_pInventory;
    if (!pInventory || pInventory != this)
        return false;
    if (pInventory != IO->m_inventory)
        return false;
    if (pItemToEat->object().H_Parent()->ID() != entity_alive->ID())
        return false;

    // Stage B (B4.1): on_before_item_use comes before the item is used, so a subscriber can really cancel it.
    if (!gw::addons::objevents::BeforeItemUse(entity_alive, &pIItem->object()))
        return false;

    if (g_enhancend_anims && m_pOwner->object_id() == 0 && pSettings->line_exist(pIItem->m_section_id, "hud"))
    {
        // if (CCustomDetector* detector = smart_cast<CCustomDetector*>(Actor()->inventory().ItemFromSlot(DETECTOR_SLOT)))
        // {
        //     if (detector->IsActive())
        //     {
        //         detector->HideDetector(CCustomDetector::eQuick);
        //         CEatableItemObject* pItemToEatObj = smart_cast<CEatableItemObject*>(pIItem);
        //         if (pItemToEatObj)
        //             pItemToEatObj->SetRestoreDetector(true);
        //     }
        // }

        CurrentGameUI()->GetActorMenu().HideDialog();

        Activate(NO_ACTIVE_SLOT);

        pInventory->Slot(pIItem->BaseSlot(), pIItem, false, false);
        NET_Packet P;
        CGameObject::u_EventGen(P, GEG_PLAYER_ITEM2SLOT, pIItem->object().H_Parent()->ID());
        P.w_u16(pIItem->object().ID());
        P.w_u16(pIItem->BaseSlot());
        CGameObject::u_EventSend(P);

        Activate(pIItem->BaseSlot());
    }
    else
    {
        if (!pItemToEat->UseBy(entity_alive))
            return false;
    }

#ifdef MP_LOGGING
    Msg("--- Actor [%d] use or eat [%d][%s]", entity_alive->ID(), pItemToEat->object().ID(),
        pItemToEat->object().cNameSect().c_str());
#endif // MP_LOGGING

    // _G.CInventory__eat is gone (stage B-5): on_before_item_use is sent by the engine above, before UseBy.

    CActor* pActor = smart_cast<CActor*>(Level().CurrentControlEntity());
    if (pActor && pActor->m_inventory == this)
    {
        if (IsGameTypeSingle())
        {
            pActor->callback(GameObject::eUseObject)(smart_cast<CGameObject*>(pIItem)->lua_game_object());
            gw::addons::objevents::ActorItemUse(smart_cast<CGameObject*>(pIItem));
        }

        if (pItemToEat->IsUsingCondition() && pItemToEat->GetRemainingUses() < 1 && pItemToEat->CanDelete())
            CurrentGameUI()->GetActorMenu().RefreshCurrentItemCell();

        CurrentGameUI()->GetActorMenu().SetCurrentItem(nullptr);
    }

    if ((g_enhancend_anims == 0 || !pSettings->line_exist(pIItem->m_section_id, "hud")) && pItemToEat->Empty())
    {
        if (!pItemToEat->CanDelete())
            return false;

        pIItem->SetDropManual(true);
    }

    return true;
}

bool CInventory::ClientEat(PIItem pIItem)
{
    CEatableItem* pItemToEat = smart_cast<CEatableItem*>(pIItem);
    if (!pItemToEat)
        return false;

    CEntityAlive* entity_alive = smart_cast<CEntityAlive*>(m_pOwner);
    if (!entity_alive)
        return false;

    CInventoryOwner* IO = smart_cast<CInventoryOwner*>(entity_alive);
    if (!IO)
        return false;

    CInventory* pInventory = pItemToEat->m_pInventory;
    if (!pInventory || pInventory != this)
        return false;
    if (pInventory != IO->m_inventory)
        return false;
    if (pItemToEat->object().H_Parent()->ID() != entity_alive->ID())
        return false;

    NET_Packet P;
    CGameObject::u_EventGen(P, GEG_PLAYER_ITEM_EAT, pIItem->parent_id());
    P.w_u16(pIItem->object().ID());
    CGameObject::u_EventSend(P);
    return true;
}

bool CInventory::InSlot(const CInventoryItem* pIItem) const
{
    if (pIItem->CurrPlace() != eItemPlaceSlot)
        return false;

    VERIFY(m_slots[pIItem->CurrSlot()].m_pIItem == pIItem);

    return true;
}

bool CInventory::InBelt(const CInventoryItem* pIItem) const
{
    if (Get(pIItem->object().ID(), false))
        return true;
    return false;
}

bool CInventory::InRuck(const CInventoryItem* pIItem) const
{
    if (Get(pIItem->object().ID(), true))
        return true;
    return false;
}

bool CInventory::CanPutInSlot(PIItem pIItem, u16 slot_id) const
{
    const auto* actor = smart_cast<CActor*>(m_pOwner);
    if (actor && !actor->conditions().SurvivalWeaponAllowed(pIItem, true)) return false;
    if (!m_bSlotsUseful)
        return false;

    // npc_equipment.md: an equipment_editable NPC takes the slots its class refuses (CAI_Stalker: outfit, PDA)
    if (!GetOwner()->CanPutInSlot(pIItem, slot_id) && !GetOwner()->EquipmentSlotOverride(slot_id))
        return false;

    if (slot_id == HELMET_SLOT)
    {
        CCustomOutfit* pOutfit = m_pOwner->GetOutfit();
        if (pOutfit && !pOutfit->IsHelmetAllowed())
            return false;
    }

    if (slot_id != NO_ACTIVE_SLOT && NULL == ItemFromSlot(slot_id))
        return true;

    return false;
}
// checks if we can put item on belt
// checks if we can put item in ruck
bool CInventory::CanPutInBelt(PIItem pIItem)
{
    if (InBelt(pIItem))
        return false;
    if (!m_bBeltUseful)
        return false;
    if (!pIItem || !pIItem->Belt())
        return false;
    if (m_belt.size() >= BeltWidth())
        return false;

    return FreeRoom_inBelt(m_belt, pIItem, BeltWidth(), 1);
}
// checks if we can put item on belt
// checks if we can put item in ruck
bool CInventory::CanPutInRuck(PIItem pIItem) const
{
    if (InRuck(pIItem))
        return false;
    return true;
}

u32 CInventory::dwfGetObjectCount() { return (m_all.size()); }
CInventoryItem* CInventory::tpfGetObjectByIndex(int iIndex)
{
    if ((iIndex >= 0) && (iIndex < (int)m_all.size()))
    {
        TIItemContainer& l_list = m_all;
        int i = 0;
        for (TIItemContainer::iterator l_it = l_list.begin(); l_list.end() != l_it; ++l_it, ++i)
            if (i == iIndex)
                return (*l_it);
    }
    else
    {
        GEnv.ScriptEngine->script_log(LuaMessageType::Error, "invalid inventory index!");
        return (0);
    }
    R_ASSERT(false);
    return (0);
}

CInventoryItem* CInventory::GetItemFromInventory(LPCSTR caItemName)
{
    TIItemContainer& l_list = m_all;

    u32 crc = crc32(caItemName, xr_strlen(caItemName));

    for (TIItemContainer::iterator l_it = l_list.begin(); l_list.end() != l_it; ++l_it)
        if ((*l_it)->object().cNameSect()._get()->dwCRC == crc)
        {
            VERIFY(0 == xr_strcmp((*l_it)->object().cNameSect().c_str(), caItemName));
            return (*l_it);
        }
    return (0);
}

bool CInventory::CanTakeItem(CInventoryItem* inventory_item) const
{
    if (!inventory_item || !m_pOwner)
        return false;

    if (inventory_item->object().getDestroy())
        return false;

    if (!inventory_item->CanTake())
        return false;
    TIItemContainer::const_iterator it;
    for (it = m_all.begin(); it != m_all.end(); ++it)
        if ((*it)->object().ID() == inventory_item->object().ID())
            break;
    VERIFY3(it == m_all.end(), "item already exists in inventory", inventory_item->object().cName().c_str());

    CActor* pActor = smart_cast<CActor*>(m_pOwner);
    // actor can always take items
    if (!pActor && (TotalWeight() + inventory_item->Weight() > m_pOwner->MaxCarryWeight()))
        return false;

    return true;
}

u32 CInventory::BeltWidth() const
{
    if (ShadowOfChernobylMode)
        return m_iMaxBelt;
    CActor* pActor = smart_cast<CActor*>(m_pOwner);
    if (pActor)
    {
        CCustomOutfit* outfit = pActor->GetOutfit();
        if (outfit)
        {
            return outfit->get_artefact_count();
        }
    }
    // npc_equipment.md: the belt of an equipment_editable NPC, like the actor's: as wide as its outfit allows
    else if (m_pOwner && m_pOwner->equipment_editable())
    {
        if (CCustomOutfit* outfit = m_pOwner->GetOutfit())
            return outfit->get_artefact_count();
    }
    return 0; // m_iMaxBelt;
}

u32 CInventory::BeltMaxWidth() const
{
    return m_iMaxBelt;
}

void CInventory::AddAvailableItems(TIItemContainer& items_container, bool for_trade, bool bOverride /*= false*/) const
{
    for (TIItemContainer::const_iterator it = m_ruck.begin(); m_ruck.end() != it; ++it)
    {
        PIItem pIItem = *it;
        if (!for_trade || pIItem->CanTrade())
        {
            if (bOverride)
            {
                luabind::functor<bool> funct;
                if (GEnv.ScriptEngine->functor("actor_menu_inventory.CInventory_ItemAvailableToTrade", funct))
                {
                    if (!funct(m_pOwner->cast_game_object()->lua_game_object(), pIItem->cast_game_object()->lua_game_object()))
                        continue;
                }
            }
            items_container.push_back(pIItem);
        }
    }

    if (m_bBeltUseful)
    {
        for (TIItemContainer::const_iterator it = m_belt.begin(); m_belt.end() != it; ++it)
        {
            PIItem pIItem = *it;
            if (!for_trade || pIItem->CanTrade())
            {
                if (bOverride)
                {
                    luabind::functor<bool> funct;
                    if (GEnv.ScriptEngine->functor("actor_menu_inventory.CInventory_ItemAvailableToTrade", funct))
                    {
                        if (!funct(m_pOwner->cast_game_object()->lua_game_object(), pIItem->cast_game_object()->lua_game_object()))
                            continue;
                    }
                }
                items_container.push_back(pIItem);
            }
        }
    }

    if (m_bSlotsUseful)
    {
        u16 I = FirstSlot();
        u16 E = LastSlot();
        for (; I <= E; ++I)
        {
            PIItem item = ItemFromSlot(I);
            if (item && (!for_trade || item->CanTrade()))
            {
                if (!SlotIsPersistent(I) || item->BaseSlot() == GRENADE_SLOT)
                {
                    if (bOverride)
                    {
                        luabind::functor<bool> funct;
                        if (GEnv.ScriptEngine->functor("actor_menu_inventory.CInventory_ItemAvailableToTrade", funct))
                        {
                            if (!funct(m_pOwner->cast_game_object()->lua_game_object(), item->cast_game_object()->lua_game_object()))
                                continue;
                        }
                    }
                    items_container.push_back(item);
                }
            }
        }
    }
}

bool CInventory::isBeautifulForActiveSlot(CInventoryItem* pIItem)
{
    if (!IsGameTypeSingle())
        return (true);

    u16 I = FirstSlot();
    u16 E = LastSlot();
    for (; I <= E; ++I)
    {
        PIItem item = ItemFromSlot(I);
        if (item && item->IsNecessaryItem(pIItem))
            return (true);
    }
    return (false);
}

void CInventory::InvalidateState() throw()
{
    m_dwModifyFrame = Device.dwFrame;
}

void CInventory::Items_SetCurrentEntityHud(bool current_entity)
{
    TIItemContainer::iterator it;
    for (it = m_all.begin(); m_all.end() != it; ++it)
    {
        PIItem pIItem = *it;
        CWeapon* pWeapon = smart_cast<CWeapon*>(pIItem);
        if (pWeapon)
        {
            pWeapon->InitAddons();
            pWeapon->UpdateAddonsVisibility();
        }
    }
};

// call this only via Actor()->SetWeaponHideState()
void CInventory::SetSlotsBlocked(u16 mask, bool bBlock)
{
    R_ASSERT(OnServer() || Level().IsDemoPlayStarted());

    for (u16 i = FirstSlot(), ie = LastSlot(); i <= ie; ++i)
    {
        if (mask & (1 << i))
        {
            if (bBlock)
                BlockSlot(i);
            else
                UnblockSlot(i);
        }
    }

    if (bBlock)
    {
        TryDeactivateActiveSlot();
    }
    else
    {
        TryActivatePrevSlot();
    }
}

void CInventory::TryActivatePrevSlot()
{
    u16 ActiveSlot = GetActiveSlot();
    u16 PrevActiveSlot = GetPrevActiveSlot();
    u16 NextActiveSlot = GetNextActiveSlot();
    if (((ActiveSlot == NO_ACTIVE_SLOT) || (NextActiveSlot == NO_ACTIVE_SLOT)) && (PrevActiveSlot != NO_ACTIVE_SLOT))
    {
        PIItem prev_active_item = ItemFromSlot(PrevActiveSlot);
        if (prev_active_item && !IsSlotBlocked(prev_active_item) && m_slots[PrevActiveSlot].CanBeActivated())
        {
#ifndef MASTER_GOLD
            Msg("Set slots blocked: activating prev slot [%d], Frame[%d]", PrevActiveSlot, Device.dwFrame);
#endif // #ifndef MASTER_GOLD
            Activate(PrevActiveSlot);
            SetPrevActiveSlot(NO_ACTIVE_SLOT);
        }
    }
}

void CInventory::TryDeactivateActiveSlot()
{
    u16 ActiveSlot = GetActiveSlot();
    u16 NextActiveSlot = GetNextActiveSlot();

    if ((ActiveSlot == NO_ACTIVE_SLOT) && (NextActiveSlot == NO_ACTIVE_SLOT))
        return;

    PIItem active_item = (ActiveSlot != NO_ACTIVE_SLOT) ? ItemFromSlot(ActiveSlot) : NULL;
    PIItem next_active_item = (NextActiveSlot != NO_ACTIVE_SLOT) ? ItemFromSlot(NextActiveSlot) : NULL;

    if (active_item && (IsSlotBlocked(active_item) || !m_slots[ActiveSlot].CanBeActivated()))
    {
#ifndef MASTER_GOLD
        Msg("Set slots blocked: activating slot [-1], Frame[%d]", Device.dwFrame);
#endif // #ifndef MASTER_GOLD
        ItemFromSlot(ActiveSlot)->DiscardState();
        Activate(NO_ACTIVE_SLOT);
        SetPrevActiveSlot(ActiveSlot);
    }
    else if (next_active_item && (IsSlotBlocked(next_active_item) || !m_slots[NextActiveSlot].CanBeActivated()))
    {
        Activate(NO_ACTIVE_SLOT);
        SetPrevActiveSlot(NextActiveSlot);
    }
}

void CInventory::BlockSlot(u16 slot_id)
{
    VERIFY2(slot_id <= LastSlot(), make_string("wrong slot number. Slot = %d, LastSlot() = %d", slot_id, LastSlot()).c_str());

    ++m_blocked_slots[slot_id];

    VERIFY2(m_blocked_slots[slot_id] < 5, make_string("blocked slot [%d] overflow").c_str());
}

void CInventory::UnblockSlot(u16 slot_id)
{
    VERIFY2(slot_id <= LastSlot(), make_string("wrong slot number. Slot = %d, LastSlot() = %d", slot_id, LastSlot()).c_str());
    VERIFY2(m_blocked_slots[slot_id] > 0, make_string("blocked slot [%d] underflow").c_str());

    --m_blocked_slots[slot_id];
}

bool CInventory::IsSlotBlocked(u16 slot_id) const
{
    VERIFY2(slot_id <= LastSlot(), make_string("wrong slot number. Slot = %d, LastSlot() = %d", slot_id, LastSlot()).c_str());
    return m_blocked_slots[slot_id] > 0;
}

bool CInventory::IsSlotBlocked(PIItem const iitem) const
{
    VERIFY(iitem);
    return IsSlotBlocked(iitem->BaseSlot());
}
