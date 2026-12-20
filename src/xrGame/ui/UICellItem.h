#pragma once

#include "xrUICore/Static/UIStatic.h"
#include "UIDialogWnd.h"

class CUIDragItem;
class CUIDragDropListEx;
class CUICellItem;
class CUIProgressBar;

class XR_NOVTABLE ICustomDrawCellItem
{
public:
    virtual ~ICustomDrawCellItem() = 0;
    virtual void OnDraw(CUICellItem* cell) = 0;
};

inline ICustomDrawCellItem::~ICustomDrawCellItem() = default;

class XR_NOVTABLE ICustomDrawDragItem
{
public:
    virtual ~ICustomDrawDragItem() = 0;
    virtual void OnDraw(CUIDragItem* drag_item) = 0;
};

inline ICustomDrawDragItem::~ICustomDrawDragItem() = default;

class CUICellItem : public CUIStatic
{
private:
    typedef CUIStatic inherited;

protected:
    xr_vector<CUICellItem*> m_childs;

    CUIDragDropListEx* m_pParentList;
    bool m_conditionBackground{}, m_conditionGradient{}, m_hasOwnerTheme{};
    CUIProgressBar* m_pConditionState;
    Ivector2 m_grid_size;
    ICustomDrawCellItem* m_custom_draw;
    int m_accelerator;
    CUIStatic* m_text;
    CUIStatic* m_upgrade;
    CUIStatic* m_faction;
    Fvector2 m_upgrade_pos;
    Fvector2 m_faction_pos;

    float m_fCondition{ 1.0f };
    u32 m_iAmmoCount{0};
    bool b_isUseCondition{false};

    enum
    {
        needConditionBar = (1 << 0),
        needFactionIcon = (1 << 1),
        needUpgradeIcon = (1 << 2),
    };
    Flags8 create_flags;

    virtual void UpdateItemText();
    void init();

public:
    CUICellItem();
    CUICellItem(bool needCondBar, bool needFIcon, bool needUgrIcon);
    ~CUICellItem() override;

    bool b_has_any_upgrades{false};
    bool b_isAmmo{false};
    bool b_isWeapon{false};
    bool b_isHelmet{false};
    bool b_isPlastin{false};
    bool b_isOutfit{false};
    u16 base_slot_id{6};
    shared_str s_outfitFaction{""};

    virtual bool OnKeyboardAction(int dik, EUIMessages keyboard_action);
    virtual bool OnMouseAction(float x, float y, EUIMessages mouse_action);
    virtual void Draw();
    virtual void Update();
    virtual void OnAfterChild(CUIDragDropListEx* parent_list){};

    u32 ChildsCount();
    void PushChild(CUICellItem*);
    CUICellItem* PopChild(CUICellItem*);
    CUICellItem* Child(u32 idx) { return m_childs[idx]; };
    bool HasChild(CUICellItem* item);
    virtual bool EqualTo(CUICellItem* itm);
    IC const Ivector2& GetGridSize() { return m_grid_size; }; // size in grid
    IC void SetAccelerator(int dik) { m_accelerator = dik; };
    IC int GetAccelerator() const { return m_accelerator; };
    virtual CUIDragItem* CreateDragItem();

    IC float GetCondition() const { return m_fCondition; }
    IC void SetCondition(float val) { m_fCondition = val; }

    IC u32 GetAmmoCnt() const { return m_iAmmoCount; }
    IC void SetAmmoCnt(u32 val) { m_iAmmoCount = val; }

    CUIDragDropListEx* OwnerList() { return m_pParentList; }
    void ApplyOwnerTheme();
    void SetOwnerList(CUIDragDropListEx* p);
    void UpdateConditionProgressBar();
    void SetCustomDraw(ICustomDrawCellItem* c);
    void Mark(bool status);
    CUIStatic& get_ui_text() const { return *m_text; }
    virtual bool IsHelper() { return false; }
    virtual void SetIsHelper(bool is_helper) {}

    pcstr GetDebugType() override { return "CUICellItem"; }

public:
    static CUICellItem* m_mouse_selected_item;
    void* m_pData;
    int m_index;
    u32 m_drawn_frame;
    bool m_b_destroy_childs;
    bool m_selected;
    bool m_select_armament;
    bool m_select_equipped{};
    bool m_cur_mark;
    bool m_has_upgrade;

    bool data_is_string{false};
    shared_str m_section_id;
    shared_str m_section_attachs_id;
    float m_fSpawnProp;

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CUIStatic);
};

class CUIDragItem final : public CUIWindow, public pureRender, public pureFrame
{
    typedef CUIWindow inherited;
    CUIStatic m_static;
    CUICellItem* m_pParent;
    Fvector2 m_pos_offset;
    CUIDragDropListEx* m_back_list{};
    ICustomDrawDragItem* m_custom_draw{};

public:
    CUIDragItem(CUICellItem* parent);
    virtual void Init(const ui_shader& sh, const Frect& rect, const Frect& text_rect);
    virtual ~CUIDragItem();
    void SetCustomDraw(ICustomDrawDragItem* c);

    CUIStatic* wnd() { return &m_static; }
    virtual bool OnMouseAction(float x, float y, EUIMessages mouse_action);
    virtual void Draw();

    virtual void OnRender();
    virtual void OnFrame();

    CUICellItem* ParentItem() { return m_pParent; }
    void SetBackList(CUIDragDropListEx* l);
    CUIDragDropListEx* BackList() { return m_back_list; }
    Fvector2 GetPosition();

    pcstr GetDebugType() override { return "CUIDragItem"; }
};
