#pragma once

#include "xrCore/xr_types.h"
#include "UIDialogWnd.h"
#include "xrUICore/Callbacks/UIWndCallback.h"
#include "xrServerEntities/inventory_space.h"
#include "xrUICore/Hint/UIHint.h"

#include <mutex>

class CUICharacterInfo;
class CUIDragDropListEx;
class CUIDragDropReferenceList;
class CUICellItem;
class CUIDragItem;
class ui_actor_state_wnd;
class CUIItemInfo;
class CUIOutfitInfo;
class CUIFrameLineWnd;
class CUIStatic;
class CUI3tButton;
class CInventoryOwner;
class CInventoryBox;
class CUIInventoryUpgradeWnd;
class UIInvUpgradeInfo;
class CUIMessageBoxEx;
class StaticDrawableWrapper;
class CUIPropertiesBox;
class CTrade;
class CUIProgressBar;
class CUITradeBar;
class CUIWeightBar;

namespace inventory
{
namespace upgrade
{
class Upgrade;
}
} // namespace upgrade, inventory

enum EDDListType
{
    iInvalid,
    iActorSlot,
    iActorBag,
    iActorBelt,

    iActorTrade,
    iPartnerTradeBag,
    iPartnerTrade,
    iDeadBodyBag,
    iQuickSlot,
    iTrashSlot,
    iListTypeMax
};

enum EMenuMode
{
    mmUndefined,
    mmInventory,
    mmTrade,
    mmUpgrade,
    mmDeadBodySearch,
};

class CUIActorMenu final : public CUIDialogWnd, public CUIWndCallback
{
    typedef CUIDialogWnd inherited;
    typedef inventory::upgrade::Upgrade Upgrade_type;

protected:
    enum eActorMenuSndAction
    {
        eSndOpen = 0,
        eSndClose,
        eItemToSlot,
        eItemToBelt,
        eItemToRuck,
        eProperties,
        eDropItem,
        eAttachAddon,
        eDetachAddon,
        eItemUse,
        eWpnUnload,
        eSndMax
    };

    enum eActorMenuListType
    {
        eInventoryKnifeList,
        eInventoryPistolList,
        eInventoryAutomaticList,

        eInventoryBackpackList,
        eInventoryOutfitList,
        eInventoryHelmetList,

        eInventoryBinocularList,
        eInventoryGrenadeList,
        eInventoryBoltList,
        eInventoryPdaList,

        eInventoryBeltList,
        eInventoryDetectorList,

        eInventoryBagList,

        eTradeActorList,
        eTradeActorBagList,

        eTradePartnerList,
        eTradePartnerBagList,

        eSearchLootBagList,
        eSearchLootActorBagList,

        eTrashList,

        eListCount
    };

    EMenuMode m_currMenuMode;
    ref_sound sounds[eSndMax];
    void PlaySnd(eActorMenuSndAction a);

    CInventoryOwner* m_pPartnerInvOwner{};
    u16 m_partnerInvOwnerNetId{ u16(-1) };
    CInventoryBox* m_pInvBox{};
    // The id of m_pInvBox (SetInvBox): the box is looked up by it before use, like the partner (EnsureInvBoxValid)
    u16 m_invBoxNetId{ u16(-1) };

    CTrade* m_actor_trade{};
    CTrade* m_partner_trade{};

    CUICellItem* m_pCurrentCellItem{};
    u16 m_currentIItemNetId{ u16(-1) };

    // Messages
    CUIPropertiesBox* m_UIPropertiesBox{};
    CUIMessageBoxEx* m_message_box_yes_no{};
    CUIMessageBoxEx* m_message_box_ok{};
    StaticDrawableWrapper* m_message_static{};

    // Windows
    CUIWindow* m_pInventoryWnd{};
    CUIWindow* m_pTradeWnd{};
    CUIWindow* m_pSearchLootWnd{};
    CUIInventoryUpgradeWnd* m_pUpgradeWnd{};
    UIInvUpgradeInfo* m_upgrade_info{};
    CUICellItem* m_upgrade_selected{};

    // Left side
    CUIStatic* m_LeftBackground{};

    // Character infos
    CUICharacterInfo* m_ActorCharacterInfo{};
    CUICharacterInfo* m_PartnerCharacterInfo{};
    CUICharacterInfo* m_TradeActorCharacterInfo{};
    CUICharacterInfo* m_TradePartnerCharacterInfo{};
    CUICharacterInfo* m_SearchLootActorCharacterInfo{};
    CUICharacterInfo* m_SearchLootPartnerCharacterInfo{};

    // Item infos
    CUIItemInfo* m_ItemInfo{};
    CUIItemInfo* m_ItemInfoInventoryMode{};
    CUIItemInfo* m_ItemInfoTradeMode{};
    CUIItemInfo* m_ItemInfoSearchLootMode{};
    CUIOutfitInfo* m_OutfitInfo{};

    // Money
    CUIStatic* m_ActorMoney{};
    CUIStatic* m_TradeActorMoney{};
    CUIStatic* m_PartnerMoney{};

    // Trade bar
    CUITradeBar* m_ActorTradeBar;
    CUITradeBar* m_PartnerTradeBar;

    // Weight bar
    CUIWeightBar* m_ActorWeightBar;
    CUIWeightBar* m_PartnerWeightBar;

    // Drag&Drop lists
    CUIDragDropListEx* m_pLists[eListCount]{};

    std::mutex push_items_mtx;

public:
    CUIDragDropReferenceList* m_pQuickSlot{};
    CUIDragDropListEx* dragdrop_bag;

protected:
    // Condition bars
    ui_actor_state_wnd* m_ActorStateInfo{};

    // Buttons
    CUI3tButton* m_trade_button{};
    CUI3tButton* m_trade_buy_button{};
    CUI3tButton* m_trade_sell_button{};
    CUI3tButton* m_takeall_button{};
    CUI3tButton* m_exit_button{};

    // Helpers
    CUIStatic* m_clock_value{};
    UIHint* m_hint_wnd{};

protected:
    u32 m_last_time;
    bool m_repair_mode;
    bool m_item_info_view;
    bool m_highlight_clear;
    u32 m_trade_partner_inventory_state;

public:
    CInventoryOwner* m_pActorInvOwner{};

    // plans/addon_companion_extended/npc_equipment.md - the mode "equipment of the partner" of the exchange window (mode
    // 4 with a live stalker): the slots and the belt show and take the items of the partner, its bag shows only its
    // ruck. Lua ActorMenu.set_partner_equipment(id) asks for it before npc:use(db.actor): the request is for the next
    // opening of the mode with that partner within PARTNER_EQUIPMENT_REQUEST_MS, it is cleared when the window closes
    void SetPartnerEquipmentRequest(u16 partner_id);
    bool IsPartnerEquipmentMode() const { return m_pEquipOwner != nullptr; }

protected:
    static constexpr u32 PARTNER_EQUIPMENT_REQUEST_MS = 3000;
    u16 m_partner_equipment_request_id{ u16(-1) };
    u32 m_partner_equipment_request_time{};
    // the partner whose equipment the slots show (nullptr: the actor's, the usual window)
    CInventoryOwner* m_pEquipOwner{};
    // what the slots / belt of the partner held when the window last looked (UpdatePartnerEquipment)
    xr_vector<u16> m_partner_equipment_slots;
    xr_vector<u16> m_partner_equipment_belt;
    u32 m_partner_equipment_frame{};
    bool m_quick_slot_was_shown{};
    CUIStatic* m_partner_equipment_caption{};

    // the owner of the slots and the belt of the window: the partner in the equipment mode, the actor otherwise
    CInventoryOwner* EquipOwner() const { return m_pEquipOwner ? m_pEquipOwner : m_pActorInvOwner; }
    // the item belongs to the partner of the equipment mode
    bool IsPartnerEquipItem(PIItem item) const;
    // asks Lua (actor_menu_inventory.CUIActorMenu_PartnerEquipmentCanMove) and checks that the partner carries an item
    // of the actor (count: the items of a stack). place: "slot" / "belt" / "ruck"
    bool PartnerEquipmentCanMove(PIItem item, bool to_npc, pcstr place, u16 slot_id, u32 count = 1);
    // an item (of the actor or of the partner: its slot, belt) to the ruck of the partner; ask = false - without asking
    // Lua (a forced move: a slot freed for another item, the belt of a removed outfit)
    bool ToPartnerRuck(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs, bool ask);
    void ReadPartnerEquipment(xr_vector<u16>& slots, xr_vector<u16>& belt) const;
    // remember the slots / belt of the partner; notify = send actor_menu_partner_equipment_changed for the differences
    void SnapshotPartnerEquipment(bool notify);
    void FillPartnerEquipmentBag();
    void InitPartnerEquipmentContents(); // rebuild the side of the partner
    void UpdatePartnerEquipment();       // every frame of the equipment mode
    void SendEvent_PartnerItem2Place(PIItem pItem, u16 event_type, u16 slot_id);
    void SendEvent_PartnerItem2Actor(PIItem pItem);

public:

    void SetMenuMode(EMenuMode mode);
    EMenuMode GetMenuMode() { return m_currMenuMode; };
    void SetActor(CInventoryOwner* io);
    void SetPartner(CInventoryOwner* io);
    CInventoryOwner* GetPartner() { return m_pPartnerInvOwner; };
    void SetInvBox(CInventoryBox* box);
    CInventoryBox* GetInvBox() { return m_pInvBox; };
    // For scripts: the partner / the box of the current mode only. In the inventory mode the members may still point to
    // the partner of an earlier trade or search that is gone now; the partner is checked by its net id.
    CInventoryOwner* GetValidPartner();
    CInventoryBox* GetValidInvBox();

private:
    void PropertiesBoxForSlots(PIItem item, bool& b_show);
    void PropertiesBoxForWeapon(CUICellItem* cell_item, PIItem item, bool& b_show);
    void GenerateMenuItemForAddon(PIItem weapon_item, PIItem addon_item);
    void PropertiesBoxForAddon(PIItem item, bool& b_show);
    void PropertiesBoxForUsing(PIItem item, bool& b_show);
    void PropertiesBoxForPlaying(PIItem item, bool& b_show);
    void PropertiesBoxForDrop(CUICellItem* cell_item, PIItem item, bool& b_show);
    void PropertiesBoxForRepair(PIItem item, bool& b_show);
    void PropertiesBoxForDonate(PIItem item, bool& b_show); //Alundaio
    void PropertiesBoxForSellItem(PIItem item, bool& b_show);
    void PropertiesBoxForSellAllItems(PIItem item, bool& b_show);

private:
    void clear_highlight_lists();
    void set_highlight_item(CUICellItem* cell_item);
    void highlight_item_slot(CUICellItem* cell_item);
    void highlight_armament(PIItem item, CUIDragDropListEx* ddlist);
    void highlight_outfits_for_patch(PIItem patch_item, CUIDragDropListEx* ddlist);
    void highlight_ammo_for_weapon(PIItem weapon_item, CUIDragDropListEx* ddlist);
    void highlight_weapons_for_ammo(PIItem ammo_item, CUIDragDropListEx* ddlist);
    bool highlight_addons_for_weapon(PIItem weapon_item, CUICellItem* ci);
    void highlight_weapons_for_addon(PIItem addon_item, CUIDragDropListEx* ddlist);
    void highlight_equipped() const;

protected:
    void Construct();
    void InitializeUniversal(CUIXml& uiXml);

    // Old style UI
    void InitializeInventoryMode(CUIXml& uiXml);
    void InitializeTradeMode(CUIXml& uiXml);
    void ApplyMenuTheme(pcstr context);
    void InitializeSearchLootMode(CUIXml& uiXml);
    // Old style UI

    void InitSounds(CUIXml& uiXml);
    void InitAllowedDrops();
    void InitCallbacks();

    void InitCellForSlot(u16 slot_idx);
    void InitInventoryContents(CUIDragDropListEx* pBagList, bool onlyBagList = false);
    // the slots and the belt of EquipOwner()
    void InitEquipmentCells();
    void ClearAllLists();

    // gwd_inventory_sorting / gwd_loot_tools (plans/addons_gwd_wave/spec.md A4, A11): Lua arranges the items of a bag
    // list before it is filled. actor_menu_inventory.CUIActorMenu_ArrangeItems(ids, list_name, mode) gets the ids in
    // the default order and returns nil (keep them) or the ids to show in their order (a missing id is not shown)
    void ArrangeBagItems(TIItemContainer& items, pcstr list_name) const;
    // the bag of the actor (its ruck) into list; exclude - a list whose items are not repeated (the deal of a trade)
    void FillActorBag(CUIDragDropListEx* list, bool onlyBagList, CUIDragDropListEx* exclude);
    // the bag of a corpse / a box / a live partner of the search mode (not the equipment mode)
    void FillSearchPartnerBag();
    // refills the bag lists of the current mode (RequestReloadLists)
    void ReloadBagLists();
    u32 m_reload_lists_frame{}; // the frame to refill the bags at, 0 - not asked

    void BindDragDropListEvents(CUIDragDropListEx* lst);
    void RegisterCallback(CUIWindow* window, s16 event, const CUIWndCallback::void_function& callback);

    static bool ShowIfExist(CUIWindow* window, bool status); // sorry

    EDDListType GetListType(CUIDragDropListEx* l);

public:
    CUIDragDropListEx* GetListByType(EDDListType t); //Alundaio: Made public

protected:
    CUIDragDropListEx* GetSlotList(u16 slot_idx);
    bool CanSetItemToList(PIItem item, CUIDragDropListEx* l, u16& ret_slot);

    xr_vector<EDDListType> m_allowed_drops[iListTypeMax];
    bool AllowItemDrops(EDDListType from, EDDListType to);

    bool OnItemDrop(CUICellItem* itm);
    bool DropItemOnAnotherItem(EDDListType t_old, EDDListType t_new, CUIDragDropListEx* old_owner, CUIDragDropListEx* new_owner);
    bool OnItemStartDrag(CUICellItem* itm);
    bool OnItemDbClick(CUICellItem* itm);
    bool OnItemSelected(CUICellItem* itm);
    bool OnItemRButtonClick(CUICellItem* itm);
    bool OnItemFocusReceive(CUICellItem* itm);
    bool OnItemFocusLost(CUICellItem* itm);
    bool OnItemFocusedUpdate(CUICellItem* itm);
    void OnDragItemOnTrash(CUIDragItem* item, bool b_receive);
    bool OnItemDropped(PIItem itm, CUIDragDropListEx* new_owner, CUIDragDropListEx* old_owner);

    void ResetMode();
    void InitInventoryMode();
    void DeInitInventoryMode();
    void InitTradeMode();
    void DeInitTradeMode();
    void InitUpgradeMode();
    void DeInitUpgradeMode();
    void InitDeadBodySearchMode();
    void DeInitDeadBodySearchMode();

    void InitActorInfo();
    void InitPartnerInfo();

    void CurModeToScript();
    void RepairEffect_CurItem();

public:
    //Alundaio: Made public
    bool ToSlot(CUICellItem* itm, bool force_place, u16 slot_id);
    bool ToBelt(CUICellItem* itm, bool b_use_cursor_pos);
    void SetCurrentItem(CUICellItem* itm);
    CUICellItem* CurrentItem();

protected:
    PIItem CurrentIItem();

    void InfoCurItem(CUICellItem* cell_item); // on update item
    CUIItemInfo* GetModeSpecificItemInfo();
    CUICharacterInfo* GetModeSpecificActorInfo() const;
    CUICharacterInfo* GetModeSpecificPartnerInfo(EMenuMode fallback) const;

    void ActivatePropertiesBox();
    void TryHidePropertiesBox();
    void ProcessPropertiesBoxClicked(CUIWindow* w, void* d);

    bool EnsureTradePartnerValid();
    // The search box still exists (found by its id, m_invBoxNetId): false - no box, m_pInvBox is dropped (a destroyed
    // box is never touched)
    bool EnsureInvBoxValid();
    void CheckDistance();
    void UpdateItemsPlace();

    void SetupUpgradeItem();
    void UpdateUpgradeItem();
    void TrySetCurUpgrade();
    void UpdateButtonsLayout();

    // inventory
    // ask_addons: an action of the player (drag, double click, the item menu) - asks actor_on_before_item_to_ruck;
    // false - a move made by the window itself (an item pushed out of its slot by another one)
    bool ToBag(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs, bool ask_addons = false);
    bool TryUseItem(CUICellItem* cell_itm);
    bool ToQuickSlot(CUICellItem* itm);

    void UpdateActorMP();
    void UpdateOutfit();
    void MoveArtefactsToBag();
    bool TryActiveSlot(CUICellItem* itm);
    void TryRepairItem(CUIWindow* w, void* d);
    bool CanUpgradeItem(PIItem item);

    bool ToActorTrade(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs);
    bool ToPartnerTrade(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs);
    bool ToPartnerTradeBag(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs);
    bool ToDeadBodyBag(CUICellItem* itm, bool b_use_cursor_pos, bool with_all_childs);

    void AttachAddon(PIItem item_to_upgrade, PIItem addon_item);
    void DetachAddon(LPCSTR addon_name, PIItem itm = NULL);
    void DetachAddon(u32 addon_id, PIItem itm = NULL);

    void SendEvent_Item2Slot(PIItem pItem, u16 parent, u16 slot_id);
    void SendEvent_Item2Belt(PIItem pItem, u16 parent);
    void SendEvent_Item2Ruck(PIItem pItem, u16 parent);
    // ask_addons: false - the caller asked actor_on_before_item_drop already (a stack dropped at once)
    void SendEvent_Item_Drop(PIItem pItem, u16 parent, bool ask_addons = true);
    void SendEvent_Item_Eat(PIItem pItem, u16 parent);
    void SendEvent_ActivateSlot(u16 slot, u16 recipient);
    void DropAllCurrentItem();
    void OnPressUserKey(bool take);

    // trade
    void InitPartnerInventoryContents();
    void ColorizeItem(CUICellItem* itm, bool colorize);
    float CalcItemsWeight(CUIDragDropListEx* pList);
    u32 CalcItemsPrice(CUIDragDropListEx* pList, CTrade* pTrade, bool bBuying);
    void UpdatePrices();
    bool CanMoveToPartner(PIItem pItem);
    void TransferItems(CUIDragDropListEx* pSellList, CUIDragDropListEx* pBuyList, CTrade* pTrade, bool bBuying);
    void TransferItemsToActorBagList(CUIDragDropListEx* pSrcList, CTrade* pTrade, bool bBuying);
    void TransferItemsToPartnerBagList(CUIDragDropListEx* pSrcList, CTrade* pTrade, bool bBuying);

public:
    CUIActorMenu();
    virtual ~CUIActorMenu();

    virtual bool StopAnyMove();
    bool NeedCenterCursor() const override;
    virtual void SendMessage(CUIWindow* pWnd, s16 msg, void* pData = NULL);
    virtual void Draw();
    virtual void Update();
    void SetInvGridSize(CUIDragDropListEx* dragdrop_inv);
    virtual void Show(bool status);
    void ShowDialog(bool bDoHideIndicators) override;

    virtual bool OnKeyboardAction(int dik, EUIMessages keyboard_action);
    virtual bool OnMouseAction(float x, float y, EUIMessages mouse_action);

    void ShowMessage(pcstr message, pcstr staticMessage = nullptr, float staticMsgTtl = -1.0f);

    void CallMessageBoxYesNo(LPCSTR text);
    void CallMessageBoxOK(LPCSTR text);
    void OnMesBoxYes(CUIWindow*, void*);
    void OnMesBoxNo(CUIWindow*, void*);

    void OnInventoryAction(PIItem pItem, u16 action_type);
    void ShowRepairButton(bool status);
    bool SetInfoCurUpgrade(Upgrade_type* upgrade_type, CInventoryItem* inv_item);
    void SeparateUpgradeItem();
    PIItem get_upgrade_item();
    bool DropAllItemsFromRuck(bool quest_force = false); // debug func

    void UpdateActor();
    void UpdatePartnerBag();
    void UpdateDeadBodyBag();

    // Lua CUIActorMenu:reload_lists(): the bags of the current mode are refilled a few frames later (an item moved by
    // Lua - transfer_item, release - arrives through net events) and not under a dragged cell
    void RequestReloadLists();

    void QuickUnloadWeapons();

    void OnBtnPerformTrade(CUIWindow* w, void* d);
    void OnBtnPerformTradeBuy(CUIWindow* w, void* d);
    void OnBtnPerformTradeSell(CUIWindow* w, void* d);
    void OnBtnExitClicked(CUIWindow* w, void* d);
    void TakeAllFromPartner(CUIWindow* w, void* d);
    void StoreAllToPartner(CUIWindow* w, void* d);
    void TakeAllFromInventoryBox();
    void StoreAllToInventoryBox();

    IC UIHint* get_hint_wnd() { return m_hint_wnd; }

	//AxelDominator && Alundaio consumable use condition
	void RefreshCurrentItemCell();

	CScriptGameObject* GetCurrentItemAsGameObject();
	void HighlightSectionInSlot(pcstr section, EDDListType type, u16 slot_id = 0);
	void HighlightForEachInSlot(const luabind::functor<bool>& functor, EDDListType type, u16 slot_id);
    bool ToSlotScript(CScriptGameObject* GO, bool force_place, u16 slot_id);
    bool ToBeltScript(CScriptGameObject* GO, bool b_use_cursor_pos);

	//-AxelDominator && Alundaio consumable use condition
	void DonateCurrentItem(CUICellItem* cell_item); //Alundaio: Donate item via context menu while in trade menu

    pcstr GetDebugType() override { return "CUIActorMenu"; }

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CUIDialogWnd);
}; // class CUIActorMenu
