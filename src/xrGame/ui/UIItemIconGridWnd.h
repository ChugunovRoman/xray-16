#pragma once

#include "xrUICore/Windows/UIWindow.h"
#include "xrUICore/ui_defs.h"
#include "xrScriptEngine/script_callback_ex.h"
#include "xrCommon/xr_map.h"
#include "xrCommon/xr_set.h"

class CUIXml;
class CUIScrollBar;

// The grid of icons for lists of any length (the catalogue of the debug spawner: thousands of sections).
//
// It lays the objects out as the inventory does: an object takes inv_grid_width x inv_grid_height cells (a rifle with a
// 2 x 1 picture is two cells wide, a suit two by two), the cells are packed left to right and from the top down. Unlike
// CUIDragDropListEx it makes no window per cell: the list is an array of section names, only the objects of the visible
// rows are drawn (CUIStaticItem, the way of CUIFactionVisualGridWnd), and the icon of an object is made from its section
// of the ini (inv_icon) on the first show of that object - the live icon textures are capped (kMaxLiveIcons, the least
// recently used are dropped) and the weapon_inv_icon render queue is not touched at all. So neither the frame time nor
// the memory grows with the length of the list: 9 000 objects cost the same as 90.
class CUIItemIconGridWnd final : public CUIWindow
{
public:
    using inherited = CUIWindow;
    using TSectionList = xr_vector<shared_str>;

    CUIItemIconGridWnd();
    ~CUIItemIconGridWnd() override;

    // xml: cell_width / cell_height (one cell of the inventory grid), cell_spacing_x / cell_spacing_y,
    // padding_x / padding_y, icon_scale (0..1), cols / rows (0 - as many as fit into the widget)
    void InitFromXML(CUIXml& xml, pcstr path, int index = 0);

    void SetSections(const TSectionList& sections); // the whole list at once: no engine object per object
    void ClearList();
    [[nodiscard]] u32 ItemCount() const { return static_cast<u32>(m_sections.size()); }
    [[nodiscard]] pcstr GetSelected() const;
    void SelectOne(pcstr section); // select the object and scroll it into the view
    void SetDraggingEnabled(bool) {} // the API of CUIDragDropListEx: there is no dragging here

    // A left click on an object (a double click is counted by the caller: the engine's own one is lost while a window of
    // the notification layer takes the press)
    void SetLbuttonCallback(const luabind::functor<void>& functor, const luabind::object& context);

    void Update() override;
    void Draw() override;
    void SendMessage(CUIWindow* pWnd, s16 msg, void* pData = nullptr) override;
    bool OnMouseAction(float x, float y, EUIMessages mouse_action) override;
    void OnMouseMove() override;
    void OnMouseScroll(float iDirection) override;
    bool OnMouseDown(int mouse_btn) override;
    bool OnDbClick() override;
    void OnFocusLost() override;

    pcstr GetDebugType() override { return "CUIItemIconGridWnd"; }

public:
    CScriptCallbackEx<void> m_f_lbutton_lua;

private:
    // An object of the grid: the place and the size it takes, in the cells of the grid (the size is the one of the
    // inventory picture of the object)
    struct SItem
    {
        u32 row{0};
        u32 col{0};
        u8 w{1};
        u8 h{1};
        u32 drawn_frame{0};
    };

    struct SIcon
    {
        ui_shader shader;
        u32 used{0}; // the stamp of the last use (the LRU of the texture cache)
    };

    void RebuildLayout(); // the places of the objects by their sizes in the inventory grid
    void RecalcGrid();
    [[nodiscard]] int CellAt(u32 row, u32 col) const;
    [[nodiscard]] bool ItemInRows(u32 index) const;

    const ui_shader* GetIcon(pcstr section); // nil: the section has no icon (a placeholder)
    void TrimIcons();
    bool InitVeil();
    void DrawVeil(const Frect& rect, const Fvector2& origin, u32 color);
    bool ForceIcon(u32 index); // may this icon be finished on the spot this frame
    bool ReadyIcon(u32 index, const ui_shader& shader, Fvector2& resolution);

    [[nodiscard]] u32 GetTotalRows() const { return m_rows_total; }
    [[nodiscard]] Frect GetGridRect() const;
    [[nodiscard]] Frect GetItemRect(u32 index) const;
    [[nodiscard]] int GetCellIndexAt(float x, float y) const;
    void ClampRowOffset();
    void UpdateScrollBar();
    void SetupScrollBar();
    void ScrollToRow(u32 row);
    bool PressAtCursor();
    void DrawItem(u32 index, const Frect& rect, const Fvector2& origin, bool hovered, bool selected);

private:
    xr_vector<shared_str> m_sections;
    xr_vector<SItem> m_items; // the place and the size of every object, in the cells of the grid
    xr_vector<int> m_cells; // the object of every cell (-1 - free); the size of the whole grid
    u32 m_rows_total{0};

    xr_map<shared_str, SIcon> m_icons; // the made icons, the least recently used are dropped above the cap
    xr_set<shared_str> m_no_icon; // the sections without an icon: not asked for again

    ui_shader m_veil_shader; // the flat texture of the highlights and of the placeholders (made once)
    Frect m_veil_texture_rect{};
    bool m_veil_inited{false};

    Fvector2 m_wnd_size{}; // the size the grid was laid out for

    u32 m_pending_seen{0}; // the icons met as not ready in this frame (the rotation of the budget)
    u32 m_force_skip{0}; // how many of them the budget of this frame passes over
    void ReportItems(); // TODO(gw_spawner): temporary diagnostics, remove before the release

    u32 m_force_frame{0}; // the frame the budget of icon reads finished on the spot was taken in
    u32 m_forces_left{0}; // how many icons this frame may still finish reading themselves

    u32 m_columns{1};
    u32 m_rows{1};
    u32 m_columns_forced{0}; // cols / rows of the xml: 0 - as many as fit
    u32 m_rows_forced{0};
    Fvector2 m_cell_size{};
    Fvector2 m_cell_spacing{};
    Fvector2 m_padding{};
    float m_icon_scale{1.0f};

    u32 m_row_offset{0};
    int m_hovered{-1}; // the object under the cursor, -1 - none
    int m_selected{-1};

    u32 m_icon_use{0}; // the counter of the LRU stamps
    CUIScrollBar* m_vScrollBar{};
    bool m_scrollbar_inited{false};

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CUIWindow);
};
