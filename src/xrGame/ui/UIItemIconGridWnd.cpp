#include "StdAfx.h"

#include "UIItemIconGridWnd.h"
#include "UIXmlInit.h"
#include "xrUICore/ScrollBar/UIScrollBar.h"
#include "xrUICore/Static/UIStaticItem.h"
#include "xrUICore/XML/UITextureMaster.h"
#include "xrCore/FS.h"

#include <algorithm>
#include <cmath>

namespace
{
// NB: unity builds merge several .cpp files of xrGame into one TU, so anonymous-namespace names must stay unique
// across the directory (UIFactionVisualGridWnd.cpp declares its own kMinCellSize).
constexpr float kMinIconCellSize = 8.0f;
// The live icon textures: a texture of an object that is not shown is dropped above this. The icons of 9k sections
// would cost gigabytes (GetEquipmentIconShader keeps every shader it made for good), the grid keeps only the ones
// around the view.
constexpr u32 kMaxLiveIcons = 512;
// CUIScrollBar clamps to max - page + 1, but sizes the thumb as page / (max - min).
// Two logical ticks per row keep the thumb movable even with just one extra row.
constexpr int kIconRowScrollStep = 2;
// How many icons a frame may finish reading itself (a slow disk reads a file of an icon in the background, and asking its
// size finishes that read on the spot - a few ms per file, so the whole visible screen at once would be a freeze). The
// icons under the cursor and the selected one are not counted. 0 - never wait, only draw what is ready already.
constexpr u32 kForcesPerFrame = 4;
constexpr char kHighlightTexture[] = "ui_inGame2_armor_highlighter";
constexpr char kDefaultShader[] = "hud" DELIMITER "default";

void draw_flat(const ui_shader& shader, const Frect& texture_rect, const Frect& rect, const Fvector2& origin, u32 color)
{
    if (!shader || !shader->inited())
        return;

    CUIStaticItem item;
    item.SetShader(shader);
    item.SetTextureRect(texture_rect);
    item.SetTextureColor(color);
    item.SetPos(origin.x + rect.left, origin.y + rect.top);
    item.SetSize(Fvector2().set(rect.width(), rect.height()));
    item.Render();
}

// A texture stretched to the rect (the icon is already fitted into it by the caller)
void draw_texture(const ui_shader& shader, const Frect& rect, const Fvector2& origin, u32 color)
{
    if (!shader || !shader->inited() || shader->BaseTexturePending())
        return;

    Fvector2 resolution{};
    if (!shader->GetBaseTextureResolution(resolution) || resolution.x <= 0.0f || resolution.y <= 0.0f)
        return;

    draw_flat(shader, Frect().set(0.0f, 0.0f, resolution.x, resolution.y), rect, origin, color);
}

} // namespace

CUIItemIconGridWnd::CUIItemIconGridWnd() : CUIWindow("CUIItemIconGridWnd")
{
    m_cell_size.set(36.0f, 40.0f);
    m_cell_spacing.set(2.0f, 2.0f);
    m_padding.set(4.0f, 4.0f);

    m_vScrollBar = xr_new<CUIScrollBar>();
    m_vScrollBar->SetAutoDelete(true);
    m_vScrollBar->SetMessageTarget(this);
    m_vScrollBar->Show(false);
    AttachChild(m_vScrollBar);
}

CUIItemIconGridWnd::~CUIItemIconGridWnd() = default;

void CUIItemIconGridWnd::InitFromXML(CUIXml& xml, pcstr path, int index)
{
    CUIXmlInit::InitWindow(xml, path, index, this);

    m_cell_size.x = std::max(kMinIconCellSize, xml.ReadAttribFlt(path, index, "cell_width", m_cell_size.x));
    m_cell_size.y = std::max(kMinIconCellSize, xml.ReadAttribFlt(path, index, "cell_height", m_cell_size.y));
    m_cell_spacing.x = std::max(0.0f, xml.ReadAttribFlt(path, index, "cell_spacing_x", m_cell_spacing.x));
    m_cell_spacing.y = std::max(0.0f, xml.ReadAttribFlt(path, index, "cell_spacing_y", m_cell_spacing.y));
    m_padding.x = std::max(0.0f, xml.ReadAttribFlt(path, index, "padding_x", m_padding.x));
    m_padding.y = std::max(0.0f, xml.ReadAttribFlt(path, index, "padding_y", m_padding.y));
    m_icon_scale = std::clamp(xml.ReadAttribFlt(path, index, "icon_scale", m_icon_scale), 0.1f, 1.0f);
    m_columns_forced = static_cast<u32>(std::max(0, xml.ReadAttribInt(path, index, "cols", 0)));
    m_rows_forced = static_cast<u32>(std::max(0, xml.ReadAttribInt(path, index, "rows", 0)));

    SetupScrollBar();

    RecalcGrid();
    UpdateScrollBar();

    // TODO(gw_spawner): temporary diagnostics, remove before the release
    Msg("~ [gw_spawner][grid] init '%s': wnd=%.0f x %.0f, cell=%.0f x %.0f, spacing=%.0f x %.0f, padding=%.0f x %.0f, "
        "icon_scale=%.2f, columns=%u, rows=%u, scroll=%.0f",
        path, GetWidth(), GetHeight(), m_cell_size.x, m_cell_size.y, m_cell_spacing.x, m_cell_spacing.y, m_padding.x,
        m_padding.y, m_icon_scale, m_columns, m_rows, m_vScrollBar ? m_vScrollBar->GetWidth() : 0.0f);
}

// The scroll bar stands at the right edge of the view: the length is the height of the widget without its padding
void CUIItemIconGridWnd::SetupScrollBar()
{
    const float top = m_padding.y;
    const float length = std::max(1.0f, GetHeight() - 2.0f * m_padding.y);
    m_vScrollBar->InitScrollBar(Fvector2().set(0.0f, top), length, false);
    m_vScrollBar->SetWndPos(Fvector2().set(GetWidth() - m_padding.x - m_vScrollBar->GetWidth(), top));
    m_scrollbar_inited = true;
    m_wnd_size.set(GetWidth(), GetHeight());
}

void CUIItemIconGridWnd::ReportItems()
{
    Frect client{};
    GetAbsoluteRect(client);
    Msg("~ [gw_spawner][grid] draw: client=%.0f,%.0f..%.0f,%.0f, rows=%u, rows_total=%u, offset=%u, items=%u", client.left,
        client.top, client.right, client.bottom, m_rows, m_rows_total, m_row_offset, static_cast<u32>(m_items.size()));

    u32 pending = 0;
    for (u32 i = 0; i < m_items.size(); ++i)
    {
        if (!ItemInRows(i)) // only the icons of the view are asked for: no shader for the whole catalogue
            continue;

        const ui_shader* icon = GetIcon(m_sections[i].c_str());
        if (icon && (*icon)->BaseTexturePending())
            ++pending;
    }

    Msg("~ [gw_spawner][grid]   icons: pending=%u of %u, forces_left=%u, force_skip=%u, hovered=%d, selected=%d", pending,
        static_cast<u32>(m_items.size()), m_forces_left, m_force_skip, m_hovered, m_selected);

    for (u32 i = 0; i < m_items.size() && i < 6; ++i)
    {
        const SItem& item = m_items[i];
        const Frect rect = GetItemRect(i);
        const ui_shader* icon = GetIcon(m_sections[i].c_str());
        Fvector2 resolution{};
        const bool ready = icon && (*icon)->GetBaseTextureResolution(resolution);
        Msg("~ [gw_spawner][grid]   %u '%s' %ux%u at row %u col %u -> %.0f,%.0f..%.0f,%.0f, icon=%s %.0fx%.0f%s", i,
            m_sections[i].c_str(), item.w, item.h, item.row, item.col, rect.left, rect.top, rect.right, rect.bottom,
            icon ? "yes" : "no", ready ? resolution.x : 0.0f, ready ? resolution.y : 0.0f,
            (icon && (*icon)->BaseTexturePending()) ? " (pending)" : "");
    }
}

void CUIItemIconGridWnd::SetSections(const TSectionList& sections)
{
    m_sections = sections;
    m_row_offset = 0;
    m_hovered = -1;
    m_selected = -1;
    RebuildLayout();
    TrimIcons();
    UpdateScrollBar();
}

void CUIItemIconGridWnd::ClearList() { SetSections({}); }

pcstr CUIItemIconGridWnd::GetSelected() const
{
    if (m_selected < 0 || static_cast<u32>(m_selected) >= m_sections.size())
        return "";

    return m_sections[m_selected].c_str();
}

void CUIItemIconGridWnd::SelectOne(pcstr section)
{
    if (!section || !section[0])
        return;

    for (u32 i = 0; i < m_sections.size(); ++i)
    {
        if (xr_strcmp(m_sections[i].c_str(), section) != 0)
            continue;

        m_selected = static_cast<int>(i);
        const SItem& item = m_items[i];
        if (item.row < m_row_offset)
            ScrollToRow(item.row);
        else if (item.row + item.h > m_row_offset + std::max(1u, m_rows))
            ScrollToRow(item.row + item.h - std::max(1u, m_rows));
        return;
    }
}

void CUIItemIconGridWnd::SetLbuttonCallback(const luabind::functor<void>& functor, const luabind::object& context)
{
    m_f_lbutton_lua.set(functor, context);
}

void CUIItemIconGridWnd::Update()
{
    inherited::Update();

    // The script sets the size of the grid after the xml (the room of the panel is known only there): the columns, the
    // rows and the scroll bar are made again for it
    if (m_scrollbar_inited && (GetWidth() != m_wnd_size.x || GetHeight() != m_wnd_size.y) && GetWidth() > 0.0f &&
        GetHeight() > 0.0f)
    {
        SetupScrollBar();
        RecalcGrid();
    }

    UpdateScrollBar();
}

void CUIItemIconGridWnd::Draw()
{
    Frect client{};
    GetAbsoluteRect(client);
    UI().PushScissor(client);

    m_pending_seen = 0; // the rotation of the budget of the icon reads starts from the first one again

    // TODO(gw_spawner): temporary diagnostics, remove before the release
    static u32 last_report = 0;
    if (Device.dwFrame - last_report > 240)
    {
        last_report = Device.dwFrame;
        ReportItems();
    }

    const u32 columns = std::max(1u, m_columns);
    const u32 last_row = std::min(m_rows_total, m_row_offset + std::max(1u, m_rows));

    for (u32 row = m_row_offset; row < last_row; ++row)
    {
        for (u32 col = 0; col < columns; ++col)
        {
            const int index = CellAt(row, col);
            if (index < 0)
                continue;

            // an object takes several cells: it is drawn once, the way its own cells lead to it
            SItem& item = m_items[static_cast<u32>(index)];
            if (item.drawn_frame == Device.dwFrame)
                continue;
            item.drawn_frame = Device.dwFrame;

            DrawItem(static_cast<u32>(index), GetItemRect(static_cast<u32>(index)), client.lt, m_hovered == index,
                m_selected == index);
        }
    }

    UI().PopScissor();

    // the budget of this frame is spent: the next frame starts after the icons it has already tried
    const u32 forced = kForcesPerFrame - std::min(kForcesPerFrame, m_forces_left);
    m_force_skip = forced ? m_force_skip + forced : 0;

    inherited::Draw(); // the scroll bar
}

// The flat texture of the highlights and of the placeholders of the objects without an icon: it is made once (the lookup
// in CUITextureMaster is not free and the selection is drawn every frame)
bool CUIItemIconGridWnd::InitVeil()
{
    if (m_veil_inited)
        return m_veil_shader && m_veil_shader->inited();

    m_veil_inited = true;
    if (!CUITextureMaster::InitTexture(kHighlightTexture, kDefaultShader, m_veil_shader, m_veil_texture_rect))
        return false;

    return m_veil_shader && m_veil_shader->inited();
}

void CUIItemIconGridWnd::DrawVeil(const Frect& rect, const Fvector2& origin, u32 color)
{
    if (!InitVeil())
        return;

    draw_flat(m_veil_shader, m_veil_texture_rect, rect, origin, color);
}

// The engine of a slow disk (plans/optimization_mt/50r-slow-disk-async-textures.md) makes the texture of an icon in the
// background: BaseTexturePending stays true until the reading thread is done, and the size is asked - and the read
// finished on the spot - only by CTexture::get_Width (CTexture::async_ensure). So the grid must not wait for it: whoever
// is drawn asks the size itself (ReadyIcon), but only a few icons per frame do that, so no frame pays for a whole screen
// of files; the icon under the cursor and the selected one never wait.
bool CUIItemIconGridWnd::ForceIcon(u32 index)
{
    if (m_force_frame != Device.dwFrame)
    {
        m_force_frame = Device.dwFrame;
        m_forces_left = kForcesPerFrame;
        m_pending_seen = 0;
    }

    const int self = static_cast<int>(index);
    if (self == m_hovered || self == m_selected)
        return true;

    // the icons the previous frames already tried are passed over, so a file that cannot be read in one go does not eat
    // the whole budget of every frame
    if (m_pending_seen++ < m_force_skip)
        return false;

    if (!m_forces_left)
        return false;

    --m_forces_left;
    return true;
}

// The size of the picture of an object; false - it is not made yet (the cell stays a placeholder until a later frame)
bool CUIItemIconGridWnd::ReadyIcon(u32 index, const ui_shader& shader, Fvector2& resolution)
{
    if (shader->BaseTexturePending() && !ForceIcon(index))
        return false;

    if (!shader->GetBaseTextureResolution(resolution)) // this call finishes a background read
        return false;

    return !shader->BaseTexturePending() && resolution.x > 0.0f && resolution.y > 0.0f;
}

void CUIItemIconGridWnd::DrawItem(u32 index, const Frect& rect, const Fvector2& origin, bool hovered, bool selected)
{
    if (selected)
        DrawVeil(rect, origin, color_rgba(255, 200, 80, 80));
    if (hovered)
        DrawVeil(rect, origin, color_rgba(255, 255, 255, 64));

    const ui_shader* icon = GetIcon(m_sections[index].c_str());
    if (!icon)
    {
        // the section has no picture at all (a creature, an anomaly, a section without inv_icon): a dim cell, so the
        // grid still reads as a grid
        DrawVeil(rect, origin, color_rgba(255, 255, 255, 16));
        return;
    }

    Fvector2 resolution{};
    if (!ReadyIcon(index, *icon, resolution))
    {
        // the picture is made in the background right now: a slightly brighter cell until it is there
        DrawVeil(rect, origin, color_rgba(255, 255, 255, 34));
        return;
    }

    // the icon is fitted into the cells of the object (the aspect of the picture is kept: an inventory icon of two
    // cells in width is wide) and a bit of air is left around it
    const float air = 2.0f;
    const float box_w = std::max(1.0f, rect.width() - 2.0f * air);
    const float box_h = std::max(1.0f, rect.height() - 2.0f * air);
    const float scale = std::min(box_w / resolution.x, box_h / resolution.y) * m_icon_scale;
    const float width = resolution.x * scale;
    const float height = resolution.y * scale;

    Frect icon_rect{};
    icon_rect.left = rect.left + (rect.width() - width) * 0.5f;
    icon_rect.top = rect.top + (rect.height() - height) * 0.5f;
    icon_rect.right = icon_rect.left + width;
    icon_rect.bottom = icon_rect.top + height;

    draw_texture(*icon, icon_rect, origin, color_rgba(255, 255, 255, 255));
}

const ui_shader* CUIItemIconGridWnd::GetIcon(pcstr section)
{
    const shared_str key(section);
    auto it = m_icons.find(key);
    if (it != m_icons.end())
    {
        it->second.used = ++m_icon_use;
        return &it->second.shader;
    }

    if (m_no_icon.find(key) != m_no_icon.end())
        return nullptr;

    pcstr icon = (pSettings->section_exist(section) && pSettings->line_exist(section, "inv_icon"))
        ? pSettings->r_string(section, "inv_icon")
        : nullptr;

    string512 texture{};
    if (icon && icon[0])
        xr_sprintf(texture, sizeof(texture), "ui\\%s", icon);

    string512 file{};
    if (texture[0])
        xr_sprintf(file, sizeof(file), "%s.dds", texture);

    if (!file[0] || !FS.exist("$game_textures$", file))
    {
        m_no_icon.insert(key);
        return nullptr;
    }

    SIcon& entry = m_icons[key];
    entry.shader->create(kDefaultShader, texture);
    entry.used = ++m_icon_use;

    if (!entry.shader->inited())
    {
        m_icons.erase(key);
        m_no_icon.insert(key);
        return nullptr;
    }

    TrimIcons();

    it = m_icons.find(key);
    return (it != m_icons.end()) ? &it->second.shader : nullptr;
}

void CUIItemIconGridWnd::TrimIcons()
{
    const u32 limit = std::max(kMaxLiveIcons, std::max(1u, m_columns) * std::max(1u, m_rows) * 2u);
    if (m_icons.size() <= limit)
        return;

    // Protect a section if any of its items is visible, including duplicates.
    xr_set<shared_str> visible;
    for (u32 i = 0; i < m_sections.size(); ++i)
        if (ItemInRows(i))
            visible.insert(m_sections[i]);

    // Include old categories as well: they are no longer in m_sections, but
    // their cached shaders still own texture references.
    xr_vector<shared_str> candidates;
    candidates.reserve(m_icons.size());
    for (const auto& entry : m_icons)
        if (visible.find(entry.first) == visible.end())
            candidates.push_back(entry.first);

    std::sort(candidates.begin(), candidates.end(), [this](const shared_str& left, const shared_str& right)
    {
        return m_icons.find(left)->second.used < m_icons.find(right)->second.used;
    });

    const u32 keep = kMaxLiveIcons / 2;
    const u32 drop = (m_icons.size() > keep) ? static_cast<u32>(m_icons.size() - keep) : 0;
    for (u32 i = 0; i < drop && i < candidates.size(); ++i)
        m_icons.erase(candidates[i]);
}

// The objects take the place of their picture in the inventory grid (inv_grid_width x inv_grid_height) and keep the order
// of the list: a rifle of 6 x 2 is six cells wide and two tall, a suit two by two, as in the inventory. A cursor walks the
// grid from left to right and from the top down, an object goes into the first place after the cursor where all of its
// cells are free. A bit per cell of a row keeps the busy cells (the grid is a few columns wide) and the cursor only moves
// forward, so the whole list is laid out in one pass - 9k objects in a few hundred thousand operations - and no place is
// ever taken behind an object already placed: the order of the list stays the order of the icons.
void CUIItemIconGridWnd::RebuildLayout()
{
    const u32 columns = std::max(1u, m_columns);
    const u32 count = static_cast<u32>(m_sections.size());

    m_items.assign(count, SItem());
    m_rows_total = 0;
    m_cells.clear();
    m_hovered = -1;

    if (!count)
    {
        m_row_offset = 0;
        m_selected = -1;
        return;
    }

    xr_vector<u32> row_masks;
    row_masks.reserve(count / std::max(1u, columns) + 2u);

    u32 cursor_row = 0; // the first place of the grid that is not passed yet
    u32 cursor_col = 0;

    for (u32 i = 0; i < count; ++i)
    {
        const pcstr section = m_sections[i].c_str();
        u32 w = 1;
        u32 h = 1;
        if (pSettings->section_exist(section))
        {
            if (pSettings->line_exist(section, "inv_grid_width"))
                w = pSettings->r_u32(section, "inv_grid_width");
            if (pSettings->line_exist(section, "inv_grid_height"))
                h = pSettings->r_u32(section, "inv_grid_height");
        }
        w = std::clamp(w, 1u, columns);
        h = std::clamp(h, 1u, 8u);

        const u32 window = (w >= 32u) ? 0xFFFFFFFFu : ((1u << w) - 1u);

        u32 row = cursor_row;
        u32 col = cursor_col;
        for (;;)
        {
            if (col + w > columns) // the row has no room left for the object
            {
                ++row;
                col = 0;
                continue;
            }

            if (row_masks.size() < row + h)
                row_masks.resize(row + h, 0u);

            const u32 mask = window << col;
            bool free = true;
            for (u32 k = 0; k < h; ++k)
            {
                if (row_masks[row + k] & mask)
                {
                    free = false;
                    break;
                }
            }

            if (free)
                break;

            ++col; // a taller object above takes these cells
        }

        SItem& item = m_items[i];
        item.row = row;
        item.col = col;
        item.w = static_cast<u8>(w);
        item.h = static_cast<u8>(h);

        const u32 mask = window << col;
        for (u32 k = 0; k < h; ++k)
            row_masks[row + k] |= mask;

        m_rows_total = std::max(m_rows_total, row + h);

        cursor_row = row;
        cursor_col = col + w;
        if (cursor_col >= columns)
        {
            ++cursor_row;
            cursor_col = 0;
        }
    }

    m_cells.assign(size_t(m_rows_total) * columns, -1);
    for (u32 i = 0; i < count; ++i)
    {
        const SItem& item = m_items[i];
        for (u32 y = 0; y < item.h; ++y)
        {
            for (u32 x = 0; x < item.w; ++x)
                m_cells[size_t(item.row + y) * columns + item.col + x] = static_cast<int>(i);
        }
    }

    if (m_selected >= 0 && static_cast<u32>(m_selected) >= count)
        m_selected = -1;

    ClampRowOffset();
}

void CUIItemIconGridWnd::RecalcGrid()
{
    // the scroll bar is always reserved: the columns must not change when it appears
    const float scroll_width = (m_vScrollBar && m_scrollbar_inited) ? m_vScrollBar->GetWidth() : 0.0f;
    const float width = std::max(1.0f, GetWidth() - 2.0f * m_padding.x - scroll_width - m_cell_spacing.x);
    const float height = std::max(1.0f, GetHeight() - 2.0f * m_padding.y);

    const float step_x = m_cell_size.x + m_cell_spacing.x;
    const float step_y = m_cell_size.y + m_cell_spacing.y;

    m_columns = m_columns_forced
        ? m_columns_forced
        : std::max(1u, static_cast<u32>(std::floor((width + m_cell_spacing.x) / step_x)));
    m_rows = m_rows_forced
        ? m_rows_forced
        : std::max(1u, static_cast<u32>(std::floor((height + m_cell_spacing.y) / step_y)));

    RebuildLayout();
    TrimIcons();
}

int CUIItemIconGridWnd::CellAt(u32 row, u32 col) const
{
    const u32 columns = std::max(1u, m_columns);
    if (row >= m_rows_total || col >= columns)
        return -1;

    const size_t index = size_t(row) * columns + col;
    return index < m_cells.size() ? m_cells[index] : -1;
}

bool CUIItemIconGridWnd::ItemInRows(u32 index) const
{
    if (index >= m_items.size())
        return false;

    const SItem& item = m_items[index];
    return item.row + item.h > m_row_offset && item.row < m_row_offset + std::max(1u, m_rows);
}

Frect CUIItemIconGridWnd::GetGridRect() const
{
    Frect rect{};
    rect.left = m_padding.x;
    rect.top = m_padding.y;
    rect.right = GetWidth() - m_padding.x;
    rect.bottom = GetHeight() - m_padding.y;
    if (m_scrollbar_inited && m_vScrollBar)
        rect.right -= m_vScrollBar->GetWidth() + m_cell_spacing.x;

    return rect;
}

Frect CUIItemIconGridWnd::GetItemRect(u32 index) const
{
    const Frect grid = GetGridRect();
    const SItem& item = m_items[index];
    const float step_x = m_cell_size.x + m_cell_spacing.x;
    const float step_y = m_cell_size.y + m_cell_spacing.y;
    const float row = static_cast<float>(static_cast<int>(item.row) - static_cast<int>(m_row_offset));

    Frect rect{};
    rect.left = grid.left + static_cast<float>(item.col) * step_x;
    rect.top = grid.top + row * step_y;
    rect.right = rect.left + static_cast<float>(item.w) * step_x - m_cell_spacing.x;
    rect.bottom = rect.top + static_cast<float>(item.h) * step_y - m_cell_spacing.y;
    return rect;
}

int CUIItemIconGridWnd::GetCellIndexAt(float x, float y) const
{
    Fvector2 point;
    point.set(x, y);
    const Frect grid = GetGridRect();
    if (!grid.in(point))
        return -1;

    const float step_x = m_cell_size.x + m_cell_spacing.x;
    const float step_y = m_cell_size.y + m_cell_spacing.y;
    if (step_x <= 0.0f || step_y <= 0.0f)
        return -1;

    const u32 columns = std::max(1u, m_columns);
    const u32 col = static_cast<u32>((x - grid.left) / step_x);
    const u32 row = m_row_offset + static_cast<u32>((y - grid.top) / step_y);
    if (col >= columns || row >= m_rows_total)
        return -1;

    // the air between the cells is not a cell
    const float cell_left = grid.left + static_cast<float>(col) * step_x;
    const float cell_top = grid.top + static_cast<float>(static_cast<int>(row) - static_cast<int>(m_row_offset)) * step_y;
    if (x > cell_left + m_cell_size.x || y > cell_top + m_cell_size.y)
        return -1;

    return CellAt(row, col);
}

void CUIItemIconGridWnd::ClampRowOffset()
{
    const u32 total = GetTotalRows();
    const u32 visible = std::max(1u, m_rows);
    const u32 max_offset = (total > visible) ? (total - visible) : 0;
    if (m_row_offset > max_offset)
        m_row_offset = max_offset;
}

void CUIItemIconGridWnd::UpdateScrollBar()
{
    if (!m_vScrollBar || !m_scrollbar_inited)
        return;

    const u32 rows = GetTotalRows();
    const u32 visible = std::max(1u, m_rows);
    const bool need = rows > visible;

    m_vScrollBar->Show(need);
    m_vScrollBar->Enable(need);
    if (!need)
    {
        if (m_vScrollBar->GetScrollPos() != 0)
            m_vScrollBar->SetScrollPos(0);
        return;
    }

    // Use logical rows for the range, page and position, independent of the
    // unused pixels below the last full row. The range maximum is inclusive.
    m_vScrollBar->SetStepSize(kIconRowScrollStep);
    m_vScrollBar->SetRange(0, static_cast<int>(rows) * kIconRowScrollStep - 1);
    m_vScrollBar->SetPageSize(static_cast<int>(visible) * kIconRowScrollStep);

    const int pos = static_cast<int>(m_row_offset) * kIconRowScrollStep;
    if (m_vScrollBar->GetScrollPos() != pos)
        m_vScrollBar->SetScrollPos(pos);
}

void CUIItemIconGridWnd::ScrollToRow(u32 row)
{
    m_row_offset = row;
    ClampRowOffset();
    UpdateScrollBar();
    m_hovered = -1;
}

bool CUIItemIconGridWnd::PressAtCursor()
{
    const int index = GetCellIndexAt(cursor_pos.x, cursor_pos.y);
    if (index < 0)
        return false;

    m_selected = index;
    m_f_lbutton_lua(m_sections[static_cast<u32>(index)].c_str());
    return true;
}

bool CUIItemIconGridWnd::OnMouseAction(float x, float y, EUIMessages mouse_action)
{
    const u32 prev_row = m_row_offset;
    const int prev_scroll = m_vScrollBar ? m_vScrollBar->GetScrollPos() : 0;
    const bool handled = inherited::OnMouseAction(x, y, mouse_action);

    if (mouse_action == WINDOW_MOUSE_WHEEL_UP || mouse_action == WINDOW_MOUSE_WHEEL_DOWN ||
        mouse_action == WINDOW_MOUSE_WHEEL_LEFT || mouse_action == WINDOW_MOUSE_WHEEL_RIGHT)
    {
        const int scroll = m_vScrollBar ? m_vScrollBar->GetScrollPos() : 0;
        return handled || prev_row != m_row_offset || prev_scroll != scroll;
    }

    return handled;
}

void CUIItemIconGridWnd::OnMouseMove() { m_hovered = GetCellIndexAt(cursor_pos.x, cursor_pos.y); }

void CUIItemIconGridWnd::OnMouseScroll(float iDirection)
{
    const int direction = static_cast<int>(iDirection);
    if (direction == WINDOW_MOUSE_WHEEL_UP || direction == WINDOW_MOUSE_WHEEL_LEFT)
        ScrollToRow(m_row_offset > 0 ? m_row_offset - 1 : 0);
    else if (direction == WINDOW_MOUSE_WHEEL_DOWN || direction == WINDOW_MOUSE_WHEEL_RIGHT)
        ScrollToRow(m_row_offset + 1);

    m_hovered = GetCellIndexAt(cursor_pos.x, cursor_pos.y);
}

bool CUIItemIconGridWnd::OnMouseDown(int mouse_btn)
{
    if (inherited::OnMouseDown(mouse_btn))
        return true;

    if (mouse_btn != MOUSE_1)
        return false;

    return PressAtCursor();
}

// A press the engine already counted as a double click is a press of the object as well: the caller counts the double
// clicks itself (the engine's own conversion is lost while a notification is on the screen)
bool CUIItemIconGridWnd::OnDbClick() { return PressAtCursor(); }

void CUIItemIconGridWnd::OnFocusLost()
{
    inherited::OnFocusLost();
    m_hovered = -1;
}

void CUIItemIconGridWnd::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    if (pWnd == m_vScrollBar && msg == SCROLLBAR_VSCROLL)
    {
        const u32 row = static_cast<u32>(std::max(0, m_vScrollBar->GetScrollPos()) / kIconRowScrollStep);
        if (row != m_row_offset)
            ScrollToRow(row);
        return;
    }

    inherited::SendMessage(pWnd, msg, pData);
}
