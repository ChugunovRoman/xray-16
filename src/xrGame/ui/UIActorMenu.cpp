#include "StdAfx.h"
#include "UIActorMenu.h"
#include "UIActorStateInfo.h"
#include "Actor.h"
#include "UIGameSP.h"
#include "Inventory.h"
#include "inventory_item.h"
#include "InventoryBox.h"
#include "Common/object_broker.h"
#include "ai/monsters/basemonster/base_monster.h"
#include "UIInventoryUtilities.h"
#include "game_cl_base.h"
#include "Level.h"
#include "GameObject.h"
#include "Weapon.h"
#include "PDA.h"
#include "Bolt.h"
#include "Grenade.h"
#include "WeaponBinoculars.h"
#include "WeaponMagazinedWGrenade.h"
#include "WeaponAmmo.h"
#include "Silencer.h"
#include "Scope.h"
#include "GrenadeLauncher.h"
#include "trade_parameters.h"
#include "ActorHelmet.h"
#include "ActorBackpack.h"
#include "CustomOutfit.h"
#include "CustomDetector.h"
#include "eatable_item.h"
#include "xrUICore/ProgressBar/UIProgressBar.h"
#include "xrUICore/Cursor/UICursor.h"
#include "xrUICore/ui_base.h"
#include "UICellItem.h"
#include "UICharacterInfo.h"
#include "UIItemInfo.h"
#include "UIDragDropListEx.h"
#include "UIDragDropReferenceList.h"
#include "UIInventoryUpgradeWnd.h"
#include "xrUICore/Buttons/UI3tButton.h"
#include "xrUICore/Buttons/UIBtnHint.h"
#include "UIMessageBoxEx.h"
#include "xrUICore/PropertiesBox/UIPropertiesBox.h"
#include "UIMainIngameWnd.h"
#include "UICellItemFactory.h"
#include "UICellCustomItems.h"
#include "trade.h"

extern int g_inv_inv_cell_size;
extern int g_quick_unload_upgraded;
extern int g_quick_unload_new;
extern int g_quick_unload_scopes;
extern int g_quick_unload_gl;
extern int g_quick_unload_silencers;

void CUIActorMenu::SetActor(CInventoryOwner* io)
{
    R_ASSERT(!IsShown());
    m_last_time = Device.dwTimeGlobal;
    m_pActorInvOwner = io;
}

void CUIActorMenu::SetPartner(CInventoryOwner* io)
{
    R_ASSERT(!IsShown());
    m_pPartnerInvOwner = io;
    m_partnerInvOwnerNetId = u16(-1);
    if (io)
    {
        if (CGameObject* go = smart_cast<CGameObject*>(io))
            m_partnerInvOwnerNetId = go->ID();
    }
}

void CUIActorMenu::InitActorInfo()
{
    if (!GetModeSpecificActorInfo())
        return;
    if (IsGameTypeSingle())
    {
        if (m_pActorInvOwner)
            GetModeSpecificActorInfo()->InitCharacter(m_pActorInvOwner->object_id());
        else
            GetModeSpecificActorInfo()->ClearInfo();
    }
    else
    {
        UpdateActorMP();
    }
}

void CUIActorMenu::InitPartnerInfo()
{
    if (m_pPartnerInvOwner)
    {
        CBaseMonster* monster = smart_cast<CBaseMonster*>(m_pPartnerInvOwner);
        if (monster)
        {
            GetModeSpecificPartnerInfo(m_currMenuMode)->ClearInfo();
            if (monster)
            {
                shared_str monster_tex_name = pSettings->r_string(monster->cNameSect(), "icon");
                GetModeSpecificPartnerInfo(m_currMenuMode)->UIIcon().InitTexture(monster_tex_name.c_str());
                GetModeSpecificPartnerInfo(m_currMenuMode)->UIIcon().SetStretchTexture(true);
            }
        }
        else
        {
            GetModeSpecificPartnerInfo(m_currMenuMode)->InitCharacter(m_pPartnerInvOwner->object_id());
        }

        SetInvBox(nullptr);
    }
    else
        GetModeSpecificPartnerInfo(m_currMenuMode)->ClearInfo();
}

void CUIActorMenu::SetInvBox(CInventoryBox* box)
{
    R_ASSERT(!IsShown());
    m_pInvBox = box;
    m_invBoxNetId = box ? box->ID() : u16(-1);
    if (box)
    {
        m_pInvBox->set_in_use(true);
        SetPartner(nullptr);
    }
}

void CUIActorMenu::SetMenuMode(EMenuMode mode)
{
    SetCurrentItem(NULL);
    if (m_hint_wnd)
        m_hint_wnd->set_text(NULL);
    m_message_static = nullptr;

    m_reload_lists_frame = 0;
    if (mode != m_currMenuMode)
    {
        switch (m_currMenuMode)
        {
        case mmUndefined: break;
        case mmInventory: DeInitInventoryMode(); break;
        case mmTrade: DeInitTradeMode(); break;
        case mmUpgrade: DeInitUpgradeMode(); break;
        case mmDeadBodySearch: DeInitDeadBodySearchMode(); break;
        default: NODEFAULT; break;
        }

        if (CUIGameCustom* ui = CurrentGameUI(); ui && ui->UIMainIngameWnd)
            ui->UIMainIngameWnd->ShowZoneMap(false);

        m_currMenuMode = mode;
        switch (mode)
        {
        case mmUndefined: ResetMode(); break;
        case mmInventory: InitInventoryMode(); break;
        case mmTrade: InitTradeMode(); break;
        case mmUpgrade: InitUpgradeMode(); break;
        case mmDeadBodySearch: InitDeadBodySearchMode(); break;
        default: NODEFAULT; break;
        }
        InitActorInfo();
        if (m_currMenuMode != mmUndefined && m_currMenuMode != mmInventory)
            InitPartnerInfo();
        highlight_equipped();
        CurModeToScript();
    } // if

    if (m_pActorInvOwner)
    {
        UpdateOutfit();
        UpdateActor();
    }
    UpdateButtonsLayout();
}

void CUIActorMenu::PlaySnd(eActorMenuSndAction a)
{
    if (sounds[a]._handle())
        sounds[a].play(NULL, sm_2D | sm_IgnoreTimeFactor);
}

void CUIActorMenu::SendMessage(CUIWindow* pWnd, s16 msg, void* pData) { CUIWndCallback::OnEvent(pWnd, msg, pData); }
void CUIActorMenu::Show(bool status)
{
    inherited::Show(status);
    if (status)
    {
        SetMenuMode(m_currMenuMode);
        PlaySnd(eSndOpen);
        if (m_ActorStateInfo)
            m_ActorStateInfo->UpdateActorInfo(m_pActorInvOwner);
    }
    else
    {
        PlaySnd(eSndClose);
        SetMenuMode(mmUndefined);
    }
    if (m_ActorStateInfo)
        m_ActorStateInfo->Show(status);
    m_message_static = nullptr;
}

void CUIActorMenu::ShowDialog(bool bDoHideIndicators)
{
    CUIDialogWnd::ShowDialog(bDoHideIndicators);

    CUIDragDropListEx* bag{};
    switch (m_currMenuMode)
    {
    case mmInventory:      bag = m_pLists[eInventoryBagList]; break;
    case mmTrade:          bag = m_pLists[eTradeActorBagList]; break;
    case mmUpgrade:        bag = m_pLists[eInventoryBagList]; break;
    case mmDeadBodySearch: bag = m_pLists[eSearchLootActorBagList]; break;
    }

    if (bag && bag->ItemsCount() && pInput->IsCurrentInputTypeController())
    {
        UI().Focus().SetFocused(bag->GetItemIdx(0));
    }
}

void CUIActorMenu::Draw()
{
    if (CUIGameCustom* ui = CurrentGameUI(); ui && ui->UIMainIngameWnd)
    {
        ui->UIMainIngameWnd->DrawZoneMap();
        ui->UIMainIngameWnd->DrawMainIndicatorsForInventory();
    }

    inherited::Draw();
    const bool confirming = (m_message_box_yes_no && m_message_box_yes_no->IsShown()) ||
        (m_message_box_ok && m_message_box_ok->IsShown());
    if (m_ItemInfo && !confirming)
        m_ItemInfo->Draw();
    if (m_hint_wnd && !confirming)
        m_hint_wnd->Draw();
    if (m_message_static)
        m_message_static->Draw();
}

void CUIActorMenu::SetInvGridSize(CUIDragDropListEx* dragdrop_inv)
{
    string32 section;
    xr_sprintf(section, "inventory_size_%d", g_inv_inv_cell_size);
    const bool is_16x9 = UICore::is_widescreen();
    string64 _prefix;
    xr_sprintf(_prefix, "%s", is_16x9 ? "_16x9" : "");
    string128 val_name;

    if (pSettings->section_exist(section))
    {
        Ivector2 w_cell_sz, w_cells;

        strconcat(val_name, "cell_width", _prefix);
        w_cell_sz.x = pSettings->r_u16(section, val_name);
        strconcat(val_name, "cell_height", _prefix);
        w_cell_sz.y = pSettings->r_u16(section, val_name);
        strconcat(val_name, "rows_num", _prefix);
        w_cells.y = pSettings->r_u16(section, val_name);
        strconcat(val_name, "cols_num", _prefix);
        w_cells.x = pSettings->r_u16(section, val_name);

        Ivector2 current_capacity = dragdrop_inv->CellsCapacity();
        w_cells.y = current_capacity.y;

        dragdrop_inv->SetCellSize(w_cell_sz);
        dragdrop_inv->SetStartCellsCapacity(w_cells);
    }
    else
        Msg("Section: '%s' not found in system.ltx", section);
}

void CUIActorMenu::Update()
{
    // Death scripts can remove gear while the search window is already open.
    // Validate the cached cells by identity before any icon or hint reads the item.
    if (m_currMenuMode == mmDeadBodySearch && !m_pEquipOwner && m_pPartnerInvOwner)
    {
        if (!EnsureTradePartnerValid())
        {
            HideDialog();
            return;
        }
        const auto& inv = m_pPartnerInvOwner->inventory();
        if (m_partner_equipment_frame != inv.ModifyFrame() || inv.ModifyFrame() == Device.dwFrame)
        {
            m_partner_equipment_frame = inv.ModifyFrame();
            auto* bag = m_pLists[eSearchLootBagList];
            auto missing = [&inv](CUICellItem* cell)
            {
                return std::find(inv.m_all.begin(), inv.m_all.end(), static_cast<PIItem>(cell->m_pData)) == inv.m_all.end();
            };
            for (u32 i = 0; i < bag->ItemsCount(); ++i)
            {
                auto* root = bag->GetItemIdx(i);
                bool stale = missing(root);
                for (u16 j = 0; !stale && j < root->ChildsCount(); ++j)
                    stale = missing(root->Child(j));
                if (!stale)
                    continue;
                bag->DestroyDragItem();
                InfoCurItem(nullptr);
                ReloadBagLists();
                if (!IsShown())
                    return;
                break;
            }
        }
    }

    // One active actor menu. Reflow only on a live profile change.
    static int gridProfile = g_inv_inv_cell_size;
    if (gridProfile != g_inv_inv_cell_size && m_currMenuMode != mmUndefined)
    {
        for (auto list : m_pLists)
            if (list)
                list->DestroyDragItem();
        if (!CUIDragDropListEx::m_drag_item)
        {
            gridProfile = g_inv_inv_cell_size;
            m_UIPropertiesBox->Hide();
            const u16 currentId = m_currentIItemNetId;
            SetCurrentItem(nullptr);
            auto reflow = [this, currentId](CUIDragDropListEx* list)
            {
                if (!list)
                    return;
                // Keep complete stacks and item identities in their original lists.
                // ClearAll(false) alone would detach the individual stack members.
                const int scroll = list->ScrollPos();
                auto* selected = list->GetSelectedItem();
                void* selectedData = nullptr;
                for (u32 i = 0; selected && i < list->ItemsCount(); ++i)
                    if (list->GetItemIdx(i) == selected)
                        selectedData = selected->m_pData;
                xr_vector<CUICellItem*> roots;
                roots.reserve(list->ItemsCount());
                while (list->ItemsCount())
                    roots.push_back(list->RemoveItem(list->GetItemIdx(0), true));
                list->ClearAll(false);
                SetInvGridSize(list);
                for (auto root : roots)
                    list->SetItem(root);
                list->ReinitScroll();
                list->RestoreGridView(selectedData, scroll);
                if (currentId != u16(-1))
                {
                    for (u32 i = 0; i < list->ItemsCount(); ++i)
                    {
                        auto* cell = list->GetItemIdx(i);
                        if (cell->m_pData && static_cast<PIItem>(cell->m_pData)->object_id() == currentId)
                        {
                            SetCurrentItem(cell);
                            break;
                        }
                    }
                }
            };
            if (m_currMenuMode == mmTrade)
            {
                reflow(m_pLists[eTradePartnerList]);
                reflow(m_pLists[eTradePartnerBagList]);
                reflow(m_pLists[eTradeActorList]);
                reflow(m_pLists[eTradeActorBagList]);
            }
            else if (m_currMenuMode == mmDeadBodySearch)
            {
                reflow(m_pLists[eSearchLootBagList]);
                reflow(m_pLists[eSearchLootActorBagList]);
                reflow(m_pLists[eInventoryBagList]);
            }
            else
                reflow(m_pLists[eInventoryBagList]);
        }
    }
    { // all mode
        m_last_time = Device.dwTimeGlobal;
        if (m_pActorInvOwner && m_ActorStateInfo)
            m_ActorStateInfo->UpdateActorInfo(m_pActorInvOwner);
    }

    switch (m_currMenuMode)
    {
    case mmUndefined: break;
    case mmInventory:
    {
        if (m_clock_value)
        {
            m_clock_value->SetText(InventoryUtilities::GetGameTimeAsString(
                InventoryUtilities::etpTimeToMinutes).c_str());
        }

        if (CUIGameCustom* ui = CurrentGameUI(); ui && ui->UIMainIngameWnd)
            ui->UIMainIngameWnd->UpdateZoneMap();
        break;
    }
    case mmTrade:
    {
        if (!EnsureTradePartnerValid())
        {
            HideDialog();
            break;
        }

        if (m_pPartnerInvOwner->inventory().ModifyFrame() != m_trade_partner_inventory_state)
            InitPartnerInventoryContents();
        CheckDistance();
        if (m_message_static)
        {
            m_message_static->Update();
            if (!m_message_static->IsActual())
            {
                if (CUIGameCustom* ui = CurrentGameUI())
                {
                    ui->RemoveCustomStatic("not_enough_money_mine");
                    ui->RemoveCustomStatic("not_enough_money_other");
                }
                m_message_static = nullptr;
            }
        }
        break;
    }
    case mmUpgrade:
    {
        UpdateUpgradeItem();
        CheckDistance();
        break;
    }
    case mmDeadBodySearch:
    {
        // Alundaio: remove distance check when opening inventory boxes
        //CheckDistance();
        // npc_equipment.md: the side of the partner follows its inventory
        if (m_pEquipOwner)
            UpdatePartnerEquipment();
        break;
    }
    default: R_ASSERT(0); break;
    }

    // CUIActorMenu:reload_lists() of Lua: the mode could have closed the window above
    if (m_reload_lists_frame && Device.dwFrame >= m_reload_lists_frame && !CUIDragDropListEx::m_drag_item &&
        m_currMenuMode != mmUndefined)
    {
        m_reload_lists_frame = 0;
        ReloadBagLists();
    }

    inherited::Update();
    if (m_ItemInfo)
        m_ItemInfo->Update();
    if (m_hint_wnd)
        m_hint_wnd->Update();
}

bool CUIActorMenu::StopAnyMove() // true = актёр не идёт при открытом меню
{
    switch (m_currMenuMode)
    {
    case mmInventory: return false;
    case mmUndefined:
    case mmTrade:
    case mmUpgrade:
    case mmDeadBodySearch: return true;
    }
    return true;
}

bool CUIActorMenu::NeedCenterCursor() const
{
    CUIDragDropListEx* bag{};
    switch (m_currMenuMode)
    {
    case mmInventory:      bag = m_pLists[eInventoryBagList]; break;
    case mmTrade:          bag = m_pLists[eTradeActorBagList]; break;
    case mmUpgrade:        bag = m_pLists[eInventoryBagList]; break;
    case mmDeadBodySearch: bag = m_pLists[eSearchLootActorBagList]; break;
    }

    if (bag)
        return bag->ItemsCount() == 0;

    return CUIDialogWnd::NeedCenterCursor();
}

bool CUIActorMenu::EnsureTradePartnerValid()
{
    if (!g_pGameLevel)
        return false;

    // Prefer ID from SetPartner: net_Find first avoids touching a possibly stale m_pPartnerInvOwner.
    if (m_partnerInvOwnerNetId != u16(-1))
    {
        IGameObject* found = Level().Objects.net_Find(m_partnerInvOwnerNetId);
        CInventoryOwner* io = found ? smart_cast<CInventoryOwner*>(found) : nullptr;
        if (!io)
        {
            m_pPartnerInvOwner = nullptr;
            m_partnerInvOwnerNetId = u16(-1);
            return false;
        }
        m_pPartnerInvOwner = io;
        return true;
    }

    if (!m_pPartnerInvOwner)
        return false;

    CGameObject* go = smart_cast<CGameObject*>(m_pPartnerInvOwner);
    if (!go)
    {
        m_pPartnerInvOwner = nullptr;
        return false;
    }
    m_partnerInvOwnerNetId = go->ID();
    return EnsureTradePartnerValid();
}

CInventoryOwner* CUIActorMenu::GetValidPartner()
{
    if (m_currMenuMode == mmUndefined || m_currMenuMode == mmInventory)
        return nullptr;
    return EnsureTradePartnerValid() ? m_pPartnerInvOwner : nullptr;
}

bool CUIActorMenu::EnsureInvBoxValid()
{
    if (!g_pGameLevel || m_invBoxNetId == u16(-1))
        return false;

    // By the id: the box may have been destroyed since SetInvBox, m_pInvBox is not touched before it is found
    IGameObject* found = Level().Objects.net_Find(m_invBoxNetId);
    CInventoryBox* box = found ? smart_cast<CInventoryBox*>(found) : nullptr;
    if (!box)
    {
        m_pInvBox = nullptr;
        m_invBoxNetId = u16(-1);
        return false;
    }
    m_pInvBox = box;
    return true;
}

CInventoryBox* CUIActorMenu::GetValidInvBox()
{
    if (m_currMenuMode != mmDeadBodySearch)
        return nullptr;
    return EnsureInvBoxValid() ? m_pInvBox : nullptr;
}

void CUIActorMenu::CheckDistance()
{
    if (m_pPartnerInvOwner)
    {
        if (!EnsureTradePartnerValid())
        {
            HideDialog();
            return;
        }
    }

    CGameObject* pActorGO = smart_cast<CGameObject*>(m_pActorInvOwner);
    CGameObject* pPartnerGO = smart_cast<CGameObject*>(m_pPartnerInvOwner);
    CGameObject* pBoxGO = smart_cast<CGameObject*>(m_pInvBox);
    if (!pActorGO || (!pPartnerGO && !pBoxGO))
    {
        HideDialog();
        return;
    }

    if (pPartnerGO)
    {
        if ((pActorGO->Position().distance_to(pPartnerGO->Position()) > 3.0f) &&
            !m_pPartnerInvOwner->NeedOsoznanieMode())
        {
            g_btnHint->Discard();
            HideDialog();
        }
    }
    else // pBoxGO
    {
        VERIFY(pBoxGO);
        if (pActorGO->Position().distance_to(pBoxGO->Position()) > 3.0f)
        {
            g_btnHint->Discard();
            HideDialog();
        }
    }
}

EDDListType CUIActorMenu::GetListType(CUIDragDropListEx* l)
{
    if (l == m_pLists[eInventoryBagList])
        return iActorBag;
    if (l == m_pLists[eInventoryBeltList])
        return iActorBelt;

    if (l == m_pLists[eInventoryKnifeList] && m_pLists[eInventoryKnifeList] != nullptr)
        return iActorSlot;
    if (l == m_pLists[eInventoryAutomaticList])
        return iActorSlot;
    if (l == m_pLists[eInventoryPistolList])
        return iActorSlot;
    if (l == m_pLists[eInventoryBackpackList] && m_pLists[eInventoryBackpackList] != nullptr)
        return iActorSlot;
    if (l == m_pLists[eInventoryOutfitList])
        return iActorSlot;
    if (l == m_pLists[eInventoryHelmetList] && m_pLists[eInventoryHelmetList] != nullptr)
        return iActorSlot;
    if (l == m_pLists[eInventoryDetectorList] && m_pLists[eInventoryDetectorList] != nullptr)
        return iActorSlot;
    if (l == m_pLists[eInventoryBinocularList] && m_pLists[eInventoryBinocularList] != nullptr)
        return iActorSlot;
    if (l == m_pLists[eInventoryGrenadeList] && m_pLists[eInventoryGrenadeList] != nullptr)
        return iActorSlot;
    if (l == m_pLists[eInventoryBoltList] && m_pLists[eInventoryBoltList] != nullptr)
        return iActorSlot;
    if (l == m_pLists[eInventoryPdaList] && m_pLists[eInventoryPdaList] != nullptr)
        return iActorSlot;

    if (l == m_pLists[eTradeActorBagList])
        return iActorBag;
    if (l == m_pLists[eTradeActorList])
        return iActorTrade;
    if (l == m_pLists[eTradePartnerBagList])
        return iPartnerTradeBag;
    if (l == m_pLists[eTradePartnerList])
        return iPartnerTrade;
    if (l == m_pLists[eSearchLootBagList])
        return iDeadBodyBag;
    if (l == m_pLists[eSearchLootActorBagList])
        return iActorBag;

    if (l == m_pQuickSlot && m_pQuickSlot != nullptr)
        return iQuickSlot;
    if (l == m_pLists[eTrashList] && m_pLists[eTrashList] != nullptr)
        return iTrashSlot;

    NODEFAULT;

    return iInvalid;
}

CUIDragDropListEx* CUIActorMenu::GetListByType(EDDListType t)
{
    switch (t)
    {
    case iActorBag:
    {
        if (m_currMenuMode == mmTrade)
            return m_pLists[eTradeActorBagList];
        else if (m_currMenuMode == mmDeadBodySearch)
            return m_pLists[eSearchLootActorBagList];
        else
            return m_pLists[eInventoryBagList];
    }
    break;
    case iDeadBodyBag: { return m_pLists[eSearchLootBagList];
    }
    break;
    case iActorBelt: { return m_pLists[eInventoryBeltList];
    }
    break;
    default: { R_ASSERT2("invalid type call [%d]", t);
    }
    break;
    }
    return NULL;
}

void CUIActorMenu::QuickUnloadWeapons()
{
    R_ASSERT(m_pActorInvOwner);
    R_ASSERT(m_pActorInvOwner->cast_game_object());

    bool any_wpn_was_unloaded = false;

    TIItemContainer const ruck_list = m_pActorInvOwner->inventory().m_ruck;

    for (PIItem const item : ruck_list)
    {
        CWeapon* const wpn = item->cast_weapon();
        if (!wpn)
            continue;

        CWeaponMagazined* const m_wpn = wpn->cast_weapon_magazined();

        if (!m_wpn)
            continue;

        if (g_quick_unload_upgraded && m_wpn->has_any_upgrades())
            continue;
        if (g_quick_unload_new && m_wpn->GetCondition() > 0.95f)
            continue;

        int const count = m_wpn->GetAmmoElapsed();
        LPCSTR const ammo_sec = pSettings->r_string(m_wpn->m_section_id, "ammo_class");
        R_ASSERT2(ammo_sec, make_string("! ERROR: Weapon [%s] doesn't contain property 'ammo_class' in config file!", m_wpn->m_section_id.c_str()));

        string128 _ammoItem;
        int const count_type = _GetItemCount(ammo_sec);

        if (m_wpn->GetAmmoType() > count_type)
            _GetItem(ammo_sec, 0, _ammoItem);
        else
            _GetItem(ammo_sec, m_wpn->GetAmmoType(), _ammoItem);

        // an ammo section that does not exist (an addon wrote a wrong ammo_class): the weapon is skipped - its magazine
        // stays as it is (spawning that section would be a fatal error)
        if (!pSettings->section_exist(_ammoItem))
        {
            Msg("! [ui] weapon %s: ammo section '%s' does not exist, the weapon is not unloaded",
                m_wpn->m_section_id.c_str(), _ammoItem);
            continue;
        }

        m_wpn->SetAmmoElapsed(0);
        m_wpn->SpawnAmmo(count, _ammoItem, m_pActorInvOwner->cast_game_object()->ID());

        if (!m_wpn->bUseAttachmentSystem && g_quick_unload_scopes && m_wpn->ScopeAttachable() && m_wpn->IsScopeAttached())
            DetachAddon(m_wpn->GetScopeName().c_str(), item);

        if (!m_wpn->bUseAttachmentSystem && g_quick_unload_gl && m_wpn->GrenadeLauncherAttachable() && m_wpn->IsGrenadeLauncherAttached())
            DetachAddon(m_wpn->GetGrenadeLauncherName().c_str(), item);

        if (!m_wpn->bUseAttachmentSystem && g_quick_unload_silencers && m_wpn->SilencerAttachable() && m_wpn->IsSilencerAttached())
            DetachAddon(m_wpn->GetSilencerName().c_str(), item);

        if (m_wpn->bUseAttachmentSystem && !m_wpn->m_addon_items.empty())
        {
            xr_vector<u32> addons_to_detach;
            addons_to_detach.reserve(m_wpn->m_addon_items.size());
            for (auto& [addon_id, addon] : m_wpn->m_addon_items)
            {
                if (m_wpn->IsAddonCanBeDetached(addon))
                    addons_to_detach.push_back(addon_id);
            }
            for (u32 addon_id : addons_to_detach)
            {
                if (m_wpn->m_addon_items.find(addon_id) != m_wpn->m_addon_items.end())
                    DetachAddon(addon_id, item);
            }
        }

        any_wpn_was_unloaded = true;
    }

    if (any_wpn_was_unloaded)
        PlaySnd(eWpnUnload);
}

CUICellItem* CUIActorMenu::CurrentItem() { return m_pCurrentCellItem; }
PIItem CUIActorMenu::CurrentIItem()
{
    if (!m_pCurrentCellItem)
        return nullptr;

    void* const cell_data = m_pCurrentCellItem->m_pData;
    if (!cell_data)
        return nullptr;

    if (m_currentIItemNetId != u16(-1))
    {
        IGameObject* o = Level().Objects.net_Find(m_currentIItemNetId);
        PIItem resolved = o ? smart_cast<PIItem>(o) : nullptr;
        if (!resolved || static_cast<void*>(resolved) != cell_data)
        {
            SetCurrentItem(nullptr);
            return nullptr;
        }
        return resolved;
    }

    return static_cast<PIItem>(cell_data);
}
void CUIActorMenu::SetCurrentItem(CUICellItem* itm)
{
    m_repair_mode = false;
    m_pCurrentCellItem = itm;
    m_currentIItemNetId = u16(-1);
    if (itm)
    {
        if (PIItem p = static_cast<PIItem>(itm->m_pData))
        {
            if (CGameObject* go = p->cast_game_object())
                m_currentIItemNetId = go->ID();
        }
    }
    if (!itm)
    {
        InfoCurItem(NULL);
    }
    TryHidePropertiesBox();

    if (auto* info = GetModeSpecificItemInfo())
    {
        u32 item_price = u32(-1);
        PIItem compare_item = nullptr;
        pcstr trade_tip = nullptr;
        if (PIItem current_item = itm ? (PIItem)itm->m_pData : nullptr)
        {
            u16 compare_slot = current_item->BaseSlot();
            if (compare_slot != NO_ACTIVE_SLOT)
            {
                // npc_equipment.md: compared with what the partner wears in the equipment mode
                compare_item = EquipOwner()->inventory().ItemFromSlot(compare_slot);
            }

            if (GetMenuMode() != mmTrade)
                item_price = current_item->Cost();
            else
            {
                CInventoryOwner* item_owner = smart_cast<CInventoryOwner*>(current_item->m_pInventory->GetOwner());

                if (item_owner && item_owner == m_pActorInvOwner)
                    item_price = m_partner_trade->GetItemPrice(current_item, true);
                else
                    item_price = m_partner_trade->GetItemPrice(current_item, false);

                // if(item_price>500)
                //	item_price = iFloor(item_price/10+0.5f)*10;

                CWeaponAmmo* ammo = smart_cast<CWeaponAmmo*>(current_item);
                if (ammo)
                {
                    for (u32 j = 0; j < itm->ChildsCount(); ++j)
                    {
                        u32 tmp_price = 0;
                        PIItem jitem = (PIItem)itm->Child(j)->m_pData;
                        CInventoryOwner* ammo_owner = smart_cast<CInventoryOwner*>(jitem->m_pInventory->GetOwner());
                        if (ammo_owner && ammo_owner == m_pActorInvOwner)
                            tmp_price = m_partner_trade->GetItemPrice(jitem, true);
                        else
                            tmp_price = m_partner_trade->GetItemPrice(jitem, false);

                        // if(tmp_price>500)
                        //	tmp_price = iFloor(tmp_price/10+0.5f)*10;

                        item_price += tmp_price;
                    }
                }
                if (!current_item->CanTrade() || (!m_pPartnerInvOwner->trade_parameters().enabled(
                    CTradeParameters::action_buy(0), current_item->object().cNameSect()) &&
                    item_owner && item_owner == m_pActorInvOwner))
                {
                    item_price = u32(-1);
                    trade_tip = "st_no_trade_tip_1";
                }
                else if (current_item->GetCondition() < m_pPartnerInvOwner->trade_parameters().buy_item_condition_factor)
                {
                    item_price = u32(-1);
                    trade_tip = "st_no_trade_tip_2";
                }
            }
        }
        info->InitItem(itm, compare_item, item_price, trade_tip);
    }

    if (m_currMenuMode == mmUpgrade)
    {
        SetupUpgradeItem();
    }
}

void CUIActorMenu::InfoCurItem(CUICellItem* cell_item)
{
    if (!m_ItemInfo)
        return;
    if (!cell_item)
    {
        m_ItemInfo->InitItem(nullptr);
        return;
    }
    PIItem current_item = (PIItem)cell_item->m_pData;

    PIItem compare_item = NULL;
    u16 compare_slot = current_item->BaseSlot();
    if (compare_slot != NO_ACTIVE_SLOT)
        compare_item = EquipOwner()->inventory().ItemFromSlot(compare_slot); // npc_equipment.md: the partner's

    if (compare_item == NULL)
        compare_item = current_item;

    if (GetMenuMode() == mmTrade)
    {
        CInventoryOwner* item_owner = smart_cast<CInventoryOwner*>(current_item->m_pInventory->GetOwner());
        u32 item_price = u32(-1);
        if (item_owner && item_owner == m_pActorInvOwner)
            item_price = m_partner_trade->GetItemPrice(current_item, true);
        else
            item_price = m_partner_trade->GetItemPrice(current_item, false);

        // if(item_price>500)
        //	item_price = iFloor(item_price/10+0.5f)*10;

        CWeaponAmmo* ammo = smart_cast<CWeaponAmmo*>(current_item);
        if (ammo)
        {
            for (u32 j = 0; j < cell_item->ChildsCount(); ++j)
            {
                u32 tmp_price = 0;
                PIItem jitem = (PIItem)cell_item->Child(j)->m_pData;
                CInventoryOwner* ammo_owner = smart_cast<CInventoryOwner*>(jitem->m_pInventory->GetOwner());
                if (ammo_owner && ammo_owner == m_pActorInvOwner)
                    tmp_price = m_partner_trade->GetItemPrice(jitem, true);
                else
                    tmp_price = m_partner_trade->GetItemPrice(jitem, false);

                // if(tmp_price>500)
                //	tmp_price = iFloor(tmp_price/10+0.5f)*10;

                item_price += tmp_price;
            }
        }

        if (!current_item->CanTrade() || (!m_pPartnerInvOwner->trade_parameters().enabled(
                                              CTradeParameters::action_buy(0), current_item->object().cNameSect()) &&
                                             item_owner && item_owner == m_pActorInvOwner))
            m_ItemInfo->InitItem(cell_item, compare_item, u32(-1), "st_no_trade_tip_1");
        else if (current_item->GetCondition() < m_pPartnerInvOwner->trade_parameters().buy_item_condition_factor)
            m_ItemInfo->InitItem(cell_item, compare_item, u32(-1), "st_no_trade_tip_2");
        else
            m_ItemInfo->InitItem(cell_item, compare_item, item_price);
    }
    else
        m_ItemInfo->InitItem(cell_item, compare_item, u32(-1));

    //	m_ItemInfo->InitItem	( current_item, compare_item );
    float dx_pos = GetWndRect().left;
    fit_in_rect(m_ItemInfo, Frect().set(0.0f, 0.0f, UI_BASE_WIDTH - dx_pos, UI_BASE_HEIGHT), 10.0f, dx_pos);
}

CUIItemInfo* CUIActorMenu::GetModeSpecificItemInfo()
{
    switch (m_currMenuMode)
    {
    case mmInventory:      return m_ItemInfoInventoryMode;
    case mmTrade:          return m_ItemInfoTradeMode;
    case mmDeadBodySearch: return m_ItemInfoSearchLootMode;
    }
    return nullptr;
}

CUICharacterInfo* CUIActorMenu::GetModeSpecificActorInfo() const
{
    switch (m_currMenuMode)
    {
    case mmTrade:          return m_TradeActorCharacterInfo;
    case mmDeadBodySearch: return m_SearchLootActorCharacterInfo;
    }
    return m_ActorCharacterInfo;
}

CUICharacterInfo* CUIActorMenu::GetModeSpecificPartnerInfo(EMenuMode fallback) const
{
    switch (m_currMenuMode)
    {
    case mmTrade:          return m_TradePartnerCharacterInfo;
    case mmDeadBodySearch: return m_SearchLootPartnerCharacterInfo;
    }

    if (m_PartnerCharacterInfo)
        return m_PartnerCharacterInfo;

    switch (fallback)
    {
    case mmTrade:          return m_TradePartnerCharacterInfo;
    case mmDeadBodySearch: return m_SearchLootPartnerCharacterInfo;
    }
    return nullptr;
}

void CUIActorMenu::UpdateItemsPlace()
{
    switch (m_currMenuMode)
    {
    case mmUndefined: break;
    case mmInventory: break;
    case mmTrade: UpdatePrices(); break;
    case mmUpgrade: SetupUpgradeItem(); break;
    case mmDeadBodySearch: UpdateDeadBodyBag(); break;
    default: R_ASSERT(0); break;
    }

    if (m_pActorInvOwner)
    {
        UpdateOutfit();
        UpdateActor();
    }

    highlight_equipped();
}

// ================================================================

void CUIActorMenu::clear_highlight_lists()
{
    if (m_pLists[eInventoryKnifeList])
        m_pLists[eInventoryKnifeList]->Highlight(false);
    m_pLists[eInventoryPistolList]->Highlight(false);
    m_pLists[eInventoryAutomaticList]->Highlight(false);
    if (m_pLists[eInventoryHelmetList])
        m_pLists[eInventoryHelmetList]->Highlight(false);
    if (m_pLists[eInventoryBackpackList])
        m_pLists[eInventoryBackpackList]->Highlight(false);
    if (m_pLists[eInventoryBinocularList])
        m_pLists[eInventoryBinocularList]->Highlight(false);
    if (m_pLists[eInventoryGrenadeList])
        m_pLists[eInventoryGrenadeList]->Highlight(false);
    if (m_pLists[eInventoryBoltList])
        m_pLists[eInventoryBoltList]->Highlight(false);
    if (m_pLists[eInventoryPdaList])
        m_pLists[eInventoryPdaList]->Highlight(false);
    m_pLists[eInventoryOutfitList]->Highlight(false);
    if (m_pLists[eInventoryDetectorList])
        m_pLists[eInventoryDetectorList]->Highlight(false);
    m_pLists[eInventoryBeltList]->Highlight(false);
    m_pLists[eInventoryBagList]->clear_select_armament();
    if (m_pQuickSlot)
        m_pQuickSlot->Highlight(false);

    switch (m_currMenuMode)
    {
    case mmUndefined: break;
    case mmInventory: break;
    case mmTrade:
        m_pLists[eTradeActorBagList]->clear_select_armament();
        m_pLists[eTradeActorList]->clear_select_armament();
        m_pLists[eTradePartnerBagList]->clear_select_armament();
        m_pLists[eTradePartnerList]->clear_select_armament();
        break;
    case mmUpgrade: break;
    case mmDeadBodySearch:
        m_pLists[eSearchLootBagList]->clear_select_armament();
        m_pLists[eSearchLootActorBagList]->clear_select_armament();
        break;
    }
    m_highlight_clear = true;
}
void CUIActorMenu::highlight_item_slot(CUICellItem* cell_item)
{
    PIItem item = (PIItem)cell_item->m_pData;
    if (!item)
        return;

    if (CUIDragDropListEx::m_drag_item)
        return;

    CWeapon* weapon = smart_cast<CWeapon*>(item);
    CGrenade* grenade = smart_cast<CGrenade*>(item);
    CHelmet* helmet = smart_cast<CHelmet*>(item);
    CBackpack* backpack = smart_cast<CBackpack*>(item);
    CCustomOutfit* outfit = smart_cast<CCustomOutfit*>(item);
    CCustomDetector* detector = smart_cast<CCustomDetector*>(item);
    CEatableItem* eatable = smart_cast<CEatableItem*>(item);
    CArtefact* artefact = smart_cast<CArtefact*>(item);
    CWeaponBinoculars* binoc = smart_cast<CWeaponBinoculars*>(item);
    CPda* pda = smart_cast<CPda*>(item);
    CBolt* bolt = smart_cast<CBolt*>(item);

    u16 slot_id = item->BaseSlot();
    if (weapon && slot_id == KNIFE_SLOT)
    {
        // dragdrop_knife is optional (a mod UI may have no knife slot), as the clear above checks
        if (m_pLists[eInventoryKnifeList])
            m_pLists[eInventoryKnifeList]->Highlight(true);
        return;
    }
    if (weapon && (slot_id == INV_SLOT_2 || slot_id == INV_SLOT_3))
    {
        m_pLists[eInventoryPistolList]->Highlight(true);
        m_pLists[eInventoryAutomaticList]->Highlight(true);
        return;
    }
    if (helmet && slot_id == HELMET_SLOT)
    {
        if (m_pLists[eInventoryHelmetList])
            m_pLists[eInventoryHelmetList]->Highlight(true);
        return;
    }
    if (backpack && slot_id == BACKPACK_SLOT)
    {
        if (m_pLists[eInventoryBackpackList])
            m_pLists[eInventoryBackpackList]->Highlight(true);
        return;
    }
    if (outfit && slot_id == OUTFIT_SLOT)
    {
        m_pLists[eInventoryOutfitList]->Highlight(true);
        return;
    }
    if (detector && slot_id == DETECTOR_SLOT)
    {
        if (m_pLists[eInventoryDetectorList])
            m_pLists[eInventoryDetectorList]->Highlight(true);
        return;
    }
    if (binoc && slot_id == BINOCULAR_SLOT)
    {
        if (m_pLists[eInventoryBinocularList])
            m_pLists[eInventoryBinocularList]->Highlight(true);
        return;
    }
    if (grenade && slot_id == GRENADE_SLOT)
    {
        if (m_pLists[eInventoryGrenadeList])
            m_pLists[eInventoryGrenadeList]->Highlight(true);
        return;
    }
    if (bolt && slot_id == BOLT_SLOT)
    {
        if (m_pLists[eInventoryBoltList])
            m_pLists[eInventoryBoltList]->Highlight(true);
        return;
    }
    if (pda && slot_id == PDA_SLOT)
    {
        if (m_pLists[eInventoryPdaList])
            m_pLists[eInventoryPdaList]->Highlight(true);
        return;
    }
    if (eatable)
    {
        if (cell_item->OwnerList() && GetListType(cell_item->OwnerList()) == iQuickSlot)
            return;

        if (m_pQuickSlot)
            m_pQuickSlot->Highlight(true);
        return;
    }
    if (artefact)
    {
        if (cell_item->OwnerList() && GetListType(cell_item->OwnerList()) == iActorBelt)
            return;

        m_pLists[eInventoryBeltList]->Highlight(true);
        return;
    }
}
void CUIActorMenu::set_highlight_item(CUICellItem* cell_item)
{
    PIItem item = (PIItem)cell_item->m_pData;
    if (!item)
        return;

    highlight_item_slot(cell_item);

    switch (m_currMenuMode)
    {
    case mmUndefined:
    case mmInventory:
    case mmUpgrade:
    {
        highlight_armament(item, m_pLists[eInventoryBagList]);
        highlight_outfits_for_patch(item, m_pLists[eInventoryBagList]);
        break;
    }
    case mmTrade:
    {
        highlight_armament(item, m_pLists[eTradeActorBagList]);
        highlight_armament(item, m_pLists[eTradeActorList]);
        highlight_armament(item, m_pLists[eTradePartnerBagList]);
        highlight_armament(item, m_pLists[eTradePartnerList]);
        break;
    }
    case mmDeadBodySearch:
    {
        highlight_armament(item, m_pLists[eSearchLootBagList]);
        highlight_armament(item, m_pLists[eSearchLootActorBagList]);
        break;
    }
    }
    m_highlight_clear = false;
}

void CUIActorMenu::highlight_armament(PIItem item, CUIDragDropListEx* ddlist)
{
    ddlist->clear_select_armament();
    highlight_ammo_for_weapon(item, ddlist);
    highlight_weapons_for_ammo(item, ddlist);
    highlight_weapons_for_addon(item, ddlist);
}

void CUIActorMenu::highlight_outfits_for_patch(PIItem patch_item, CUIDragDropListEx* ddlist)
{
    if (!patch_item)
        return;
    if (!ddlist)
        return;

    pcstr item_class = READ_IF_EXISTS(pSettings, r_string, patch_item->m_section_id.c_str(), "item_class", nullptr);
    if (!item_class || xr_strcmp(item_class, "outfit_patch") != 0)
        return;

    ddlist->clear_select_armament();

    u32 const cnt = ddlist->ItemsCount();
    for (u32 i = 0; i < cnt; ++i)
    {
        CUICellItem* ci = ddlist->GetItemIdx(i);
        PIItem item = (PIItem)ci->m_pData;
        if (!item)
            continue;

        CCustomOutfit* outfit = smart_cast<CCustomOutfit*>(item);
        if (!outfit)
            continue;

        ci->m_select_armament = true;
    }
}
void CUIActorMenu::highlight_ammo_for_weapon(PIItem weapon_item, CUIDragDropListEx* ddlist)
{
    VERIFY(weapon_item);
    VERIFY(ddlist);
    static xr_vector<shared_str> ammo_types;
    ammo_types.clear();

    CWeapon* weapon = smart_cast<CWeapon*>(weapon_item);
    if (!weapon)
        return;

    ammo_types.assign(weapon->m_ammoTypes.begin(), weapon->m_ammoTypes.end());

    CWeaponMagazinedWGrenade* wg = smart_cast<CWeaponMagazinedWGrenade*>(weapon_item);
    if (wg)
        if (wg->IsGrenadeLauncherAttached() && wg->m_ammoTypes2.size())
            ammo_types.insert(ammo_types.end(), wg->m_ammoTypes2.begin(), wg->m_ammoTypes2.end());

    if (ammo_types.size() == 0)
        return;

    xr_vector<shared_str>::iterator ite = ammo_types.end();

    u32 const cnt = ddlist->ItemsCount();
    for (u32 i = 0; i < cnt; ++i)
    {
        CUICellItem* ci = ddlist->GetItemIdx(i);
        PIItem item = (PIItem)ci->m_pData;
        if (!item)
            continue;

        CWeaponAmmo* ammo = smart_cast<CWeaponAmmo*>(item);
        if (!ammo)
        {
            highlight_addons_for_weapon(weapon_item, ci);
            continue; // for i
        }
        shared_str const& ammo_name = item->object().cNameSect();

        xr_vector<shared_str>::iterator itb = ammo_types.begin();
        for (; itb != ite; ++itb)
        {
            if (ammo_name._get() == (*itb)._get())
            {
                ci->m_select_armament = true;
                break; // itb
            }
        }
    } // for i
}

void CUIActorMenu::highlight_weapons_for_ammo(PIItem ammo_item, CUIDragDropListEx* ddlist)
{
    VERIFY(ammo_item);
    VERIFY(ddlist);
    CWeaponAmmo* ammo = smart_cast<CWeaponAmmo*>(ammo_item);
    if (!ammo)
    {
        return;
    }

    shared_str const& ammo_name = ammo_item->object().cNameSect();

    u32 const cnt = ddlist->ItemsCount();
    for (u32 i = 0; i < cnt; ++i)
    {
        CUICellItem* ci = ddlist->GetItemIdx(i);
        PIItem item = (PIItem)ci->m_pData;
        if (!item)
        {
            continue;
        }
        CWeapon* weapon = smart_cast<CWeapon*>(item);
        if (!weapon)
        {
            continue;
        }

        xr_vector<shared_str>::iterator itb = weapon->m_ammoTypes.begin();
        xr_vector<shared_str>::iterator ite = weapon->m_ammoTypes.end();
        for (; itb != ite; ++itb)
        {
            if (ammo_name._get() == (*itb)._get())
            {
                ci->m_select_armament = true;
                break; // for itb
            }
        }

        CWeaponMagazinedWGrenade* wg = smart_cast<CWeaponMagazinedWGrenade*>(item);
        if (!wg || !wg->IsGrenadeLauncherAttached() || !wg->m_ammoTypes2.size())
        {
            continue; // for i
        }
        itb = wg->m_ammoTypes2.begin();
        ite = wg->m_ammoTypes2.end();
        for (; itb != ite; ++itb)
        {
            if (ammo_name._get() == (*itb)._get())
            {
                ci->m_select_armament = true;
                break; // for itb
            }
        }
    } // for i
}

bool CUIActorMenu::highlight_addons_for_weapon(PIItem weapon_item, CUICellItem* ci)
{
    PIItem item = (PIItem)ci->m_pData;
    if (!item)
        return false;

    CScope* pScope = smart_cast<CScope*>(item);
    if (pScope && weapon_item->CanAttach(pScope))
    {
        ci->m_select_armament = true;
        return true;
    }

    CSilencer* pSilencer = smart_cast<CSilencer*>(item);
    if (pSilencer && weapon_item->CanAttach(pSilencer))
    {
        ci->m_select_armament = true;
        return true;
    }

    CGrenadeLauncher* pGrenadeLauncher = smart_cast<CGrenadeLauncher*>(item);
    if (pGrenadeLauncher && weapon_item->CanAttach(pGrenadeLauncher))
    {
        ci->m_select_armament = true;
        return true;
    }

    return false;
}

void CUIActorMenu::highlight_weapons_for_addon(PIItem addon_item, CUIDragDropListEx* ddlist)
{
    VERIFY(addon_item);
    VERIFY(ddlist);

    CScope* pScope = smart_cast<CScope*>(addon_item);
    CSilencer* pSilencer = smart_cast<CSilencer*>(addon_item);
    CGrenadeLauncher* pGrenadeLauncher = smart_cast<CGrenadeLauncher*>(addon_item);

    if (!pScope && !pSilencer && !pGrenadeLauncher)
        return;

    u32 const cnt = ddlist->ItemsCount();
    for (u32 i = 0; i < cnt; ++i)
    {
        CUICellItem* ci = ddlist->GetItemIdx(i);
        PIItem item = (PIItem)ci->m_pData;
        if (!item)
            continue;

        CWeapon* weapon = smart_cast<CWeapon*>(item);
        if (!weapon)
            continue;

        if (pScope && weapon->CanAttach(pScope))
        {
            ci->m_select_armament = true;
            continue;
        }
        if (pSilencer && weapon->CanAttach(pSilencer))
        {
            ci->m_select_armament = true;
            continue;
        }
        if (pGrenadeLauncher && weapon->CanAttach(pGrenadeLauncher))
        {
            ci->m_select_armament = true;
            continue;
        }

    } // for i
}

void CUIActorMenu::highlight_equipped() const
{
    // Highlight 'equipped' items in actor bag
    CUIDragDropListEx* slot_list = m_pLists[eInventoryBagList];
    u32 const cnt = slot_list->ItemsCount();
    for (u32 i = 0; i < cnt; ++i)
    {
        CUICellItem* ci = slot_list->GetItemIdx(i);
        const auto item = static_cast<PIItem>(ci->m_pData);
        if (!item)
            continue;

        if (item->m_highlight_equipped && item->m_pInventory && item->m_pInventory->ItemFromSlot(item->BaseSlot()) == item)
            ci->m_select_equipped = true;
        else
            ci->m_select_equipped = false;
    }
}

// -------------------------------------------------------------------

void CUIActorMenu::ClearAllLists()
{
    m_pLists[eInventoryBagList]->ClearAll(true);

    m_pLists[eInventoryBeltList]->ClearAll(true);
    m_pLists[eInventoryOutfitList]->ClearAll(true);
    if (m_pLists[eInventoryHelmetList])
        m_pLists[eInventoryHelmetList]->ClearAll(true);
    if (m_pLists[eInventoryDetectorList])
        m_pLists[eInventoryDetectorList]->ClearAll(true);
    if (m_pLists[eInventoryBinocularList])
        m_pLists[eInventoryBinocularList]->ClearAll(true);
    if (m_pLists[eInventoryGrenadeList])
        m_pLists[eInventoryGrenadeList]->ClearAll(true);
    if (m_pLists[eInventoryBoltList])
        m_pLists[eInventoryBoltList]->ClearAll(true);
    if (m_pLists[eInventoryPdaList])
        m_pLists[eInventoryPdaList]->ClearAll(true);
    if (m_pLists[eInventoryBackpackList])
        m_pLists[eInventoryBackpackList]->ClearAll(true);
    if (m_pLists[eInventoryKnifeList])
        m_pLists[eInventoryKnifeList]->ClearAll(true);
    m_pLists[eInventoryPistolList]->ClearAll(true);
    m_pLists[eInventoryAutomaticList]->ClearAll(true);
    if (m_pQuickSlot)
        m_pQuickSlot->ClearAll(true);

    m_pLists[eTradeActorBagList]->ClearAll(true);
    m_pLists[eTradeActorList]->ClearAll(true);
    m_pLists[eTradePartnerBagList]->ClearAll(true);
    m_pLists[eTradePartnerList]->ClearAll(true);
    m_pLists[eSearchLootBagList]->ClearAll(true);
    m_pLists[eSearchLootActorBagList]->ClearAll(true);
}

void CUIActorMenu::ShowMessage(pcstr text, pcstr staticMessage /*= nullptr*/, float staticMsgTtl /*= -1.0f*/)
{
    if (m_message_box_ok)
        CallMessageBoxOK(text);
    else if (staticMessage && ShadowOfChernobylMode)
    {
        if (CUIGameCustom* ui = CurrentGameUI())
            m_message_static = ui->AddCustomStatic(staticMessage, true, staticMsgTtl);
    }
}

void CUIActorMenu::CallMessageBoxYesNo(LPCSTR text)
{
    if (!m_message_box_yes_no)
    {
        OnMesBoxYes(this, nullptr);
        return;
    }
    InfoCurItem(nullptr);
    m_message_box_yes_no->SetText(text);
    auto message = smart_cast<CUIStatic*>(m_message_box_yes_no->FindChild("service_message"));
    auto yes = m_message_box_yes_no->FindChild("button_yes");
    auto no = m_message_box_yes_no->FindChild("button_no");
    if (message && yes && no)
    {
        auto caption = smart_cast<CUIStatic*>(m_message_box_yes_no->FindChild("service_title"));
        if (caption)
        {
            auto item = CurrentIItem();
            if (item) caption->SetText(item->NameItem());
            else caption->SetTextST("gw_reflex_confirm");
            caption->AdjustHeightToText();
            message->SetWndPos({message->GetWndPos().x, caption->GetHeight() + 16.f});
        }
        message->AdjustHeightToText();
        const float buttonY = message->GetWndPos().y + message->GetHeight() + 12.f;
        yes->SetWndPos({yes->GetWndPos().x, buttonY});
        no->SetWndPos({no->GetWndPos().x, buttonY});
        const float height = buttonY + yes->GetHeight() + 11.f;
        message->GetParent()->SetHeight(height);
        m_message_box_yes_no->SetHeight(height);
        m_message_box_yes_no->SetWndPos({m_message_box_yes_no->GetWndPos().x, (768.f - height) * .5f});
    }
    m_message_box_yes_no->func_on_ok = CUIWndCallback::void_function(this, &CUIActorMenu::OnMesBoxYes);
    m_message_box_yes_no->func_on_no = CUIWndCallback::void_function(this, &CUIActorMenu::OnMesBoxNo);
    m_message_box_yes_no->ShowDialog(false);
}

void CUIActorMenu::CallMessageBoxOK(LPCSTR text)
{
    if (!m_message_box_ok)
        return;
    m_message_box_ok->SetText(text);
    m_message_box_ok->ShowDialog(false);
}

void CUIActorMenu::ResetMode()
{
    ClearAllLists();
    m_pMouseCapturer = NULL;
    m_UIPropertiesBox->Hide();
    SetCurrentItem(NULL);
}

void CUIActorMenu::UpdateActorMP()
{
    if (!&Level() || !Level().game || !Game().local_player || !m_pActorInvOwner || IsGameTypeSingle())
    {
        GetModeSpecificActorInfo()->ClearInfo();
        m_ActorMoney->SetText("");
        return;
    }

    int money = Game().local_player->money_for_round;

    string64 buf;
    xr_sprintf(buf, "%d %s", money, StringTable().GetCurrency().c_str());
    m_ActorMoney->SetText(buf);

    GetModeSpecificActorInfo()->InitCharacterMP(Game().local_player->getName(), "ui_npc_u_nebo_1");
}

bool CUIActorMenu::CanSetItemToList(PIItem item, CUIDragDropListEx* l, u16& ret_slot)
{
    u16 item_slot = item->BaseSlot();
    if (GetSlotList(item_slot) == l)
    {
        ret_slot = item_slot;
        return true;
    }

    if (item_slot == INV_SLOT_3 && l == m_pLists[eInventoryPistolList] && CallOfPripyatMode)
    {
        ret_slot = INV_SLOT_2;
        return true;
    }

    if (item_slot == INV_SLOT_2 && l == m_pLists[eInventoryAutomaticList] && CallOfPripyatMode)
    {
        ret_slot = INV_SLOT_3;
        return true;
    }

    return false;
}

void CUIActorMenu::HighlightSectionInSlot(pcstr section, EDDListType type, u16 slot_id /*= 0*/)
{
    CUIDragDropListEx* slot_list = GetListByType(type);
    if (!slot_list)
        slot_list = m_pLists[eInventoryBagList];
    if (!slot_list)
        return;

    u32 const cnt = slot_list->ItemsCount();
    for (u32 i = 0; i < cnt; ++i)
    {
        CUICellItem* ci = slot_list->GetItemIdx(i);
        const PIItem item = static_cast<PIItem>(ci->m_pData);
        if (!item)
            continue;

        if (strcmp(section, item->m_section_id.c_str()) != 0)
            continue;

        ci->m_select_armament = true;
    }

    m_highlight_clear = false;
}

void CUIActorMenu::HighlightForEachInSlot(const luabind::functor<bool>& functor, EDDListType type, u16 slot_id)
{
    if (!functor)
        return;

    CUIDragDropListEx* slot_list = GetListByType(type);
    if (!slot_list)
        slot_list = m_pLists[eInventoryBagList];
    if (!slot_list)
        return;

    u32 const cnt = slot_list->ItemsCount();
    for (u32 i = 0; i < cnt; ++i)
    {
        CUICellItem* ci = slot_list->GetItemIdx(i);
        PIItem item = (PIItem)ci->m_pData;
        if (!item)
            continue;

        if (functor(item->object().cast_game_object()->lua_game_object()) == false)
            continue;

        ci->m_select_armament = true;
    }

    m_highlight_clear = false;
}

CScriptGameObject* CUIActorMenu::GetCurrentItemAsGameObject()
{
    CGameObject* GO = smart_cast<CGameObject*>(CurrentIItem());
    if (GO)
        return GO->lua_game_object();

    return nullptr;
}
