#include "pch.hpp"
#include "UITheme.h"
#include "ComboBox/UIComboBox.h"
#include "EditBox/UIEditBox.h"
#include "EditBox/UIEditBoxEx.h"
#include "EditBox/UIMultiLineEdit.h"
#include "ListBox/UIListBoxItem.h"
#include "ListWnd/UIListItem.h"
#include "ListWnd/UIListWnd.h"
#include "PropertiesBox/UIPropertiesBox.h"
#include "SpinBox/UICustomSpin.h"
#include "TabControl/UITabControl.h"
#include "TabControl/UITabButton.h"
#include "TrackBar/UITrackBar.h"
#include "ScrollBar/UIFixedScrollBar.h"
#include "ScrollBar/UIScrollBox.h"
#include "ProgressBar/UIDoubleProgressBar.h"
#include "ProgressBar/UIProgressShape.h"
#include "Windows/UIFrameLineWnd.h"
#include "Buttons/UI3tButton.h"

namespace UITheme
{
bool Parts::Supports(CUIWindow& node)
{
    return smart_cast<CUIStatic*>(&node) || smart_cast<CUIFrameWindow*>(&node) ||
        smart_cast<CUIFrameLineWnd*>(&node) || smart_cast<CUIScrollView*>(&node) ||
        smart_cast<CUIListWnd*>(&node) || smart_cast<CUIComboBox*>(&node) ||
        smart_cast<CUITabControl*>(&node) || smart_cast<CUICustomSpin*>(&node) ||
        smart_cast<CUITrackBar*>(&node) || smart_cast<CUIScrollBar*>(&node) ||
        smart_cast<CUIProgressBar*>(&node) || smart_cast<CUIDoubleProgressBar*>(&node);
}

CUILines* Parts::Lines(CUIWindow& node)
{
    auto* spin = smart_cast<CUICustomSpin*>(&node);
    return spin ? spin->m_pLines : nullptr;
}

const bool* Parts::InputFocus(CUIWindow& node)
{
    if (auto* edit = smart_cast<CUICustomEdit*>(&node))
        return &edit->m_bInputFocus;
    if (auto* edit = smart_cast<CUIMultiLineEdit*>(&node))
        return &edit->m_bInputFocus;
    return nullptr;
}

bool (*Parts::SelectionState(CUIWindow& node))(CUIWindow&)
{
    if (smart_cast<CUIListBoxItem*>(&node))
        return [](CUIWindow& item) { return static_cast<CUIListBoxItem&>(item).GetSelected(); };
    if (smart_cast<CUIListItem*>(&node))
        return [](CUIWindow& item)
        {
            auto* owner = smart_cast<CUIListWnd*>(item.GetParent());
            return owner && owner->GetSelectedItem() == static_cast<CUIListItem&>(item).GetIndex();
        };
    return nullptr;
}

void Parts::Resize(CUIWindow& node, float width)
{
    if (auto* bar = smart_cast<CUIScrollBar*>(&node))
        if (!bar->m_themeHidden && !smart_cast<CUIFixedScrollBar*>(bar))
            bar->SetThemeWidth(width);
}

// The popup may be rendered separately. Passive labels inherit the logical
// owner's state, interactive children keep their own hover, selection and press.
void Parts::Connect(CUIWindow& node, const Element& style)
{
    const auto frame = [&node](CUIWindow* child, Part part)
    {
        if (child)
            Link(node, *child, part, NoPart, true);
    };
    const auto states = [&frame](CUI_IB_FrameLineWnd& control, Part part)
    {
        for (auto state : { S_Enabled, S_Disabled, S_Highlighted, S_Touched })
            frame(control.Get(state), part);
    };
    if (auto* edit = smart_cast<CUIEditBoxEx*>(&node))
        frame(edit->m_pFrameWindow, Frame);
    if (auto* edit = smart_cast<CUIEditBox*>(&node))
        frame(edit->m_frameLine, Frame);
    if (auto* edit = smart_cast<CUIMultiLineEdit*>(&node))
        frame(edit->m_frameLine, Frame);
    if (auto* item = smart_cast<CUIListBoxItem*>(&node))
    {
        size_t index = 0;
        for (auto* label : item->m_textFields)
        {
            if (item->IsChild(label))
                Link(node, *label, NoPart, index < 128 ? Part(Column + index) : RowText, true);
            ++index;
        }
    }
    const bool styleBar = !style[Rail].empty() || !style[Thumb].empty() ||
        !style[Decrement].empty() || !style[Increment].empty();
    if (auto* view = smart_cast<CUIScrollView*>(&node))
    {
        if (view->m_VScrollBar && styleBar)
            Link(node, *view->m_VScrollBar, NoPart);
        if (view->m_pad)
            for (auto* child : view->Items())
                if (auto* item = smart_cast<CUIListBoxItem*>(child))
                    Link(node, *item, Row);
    }
    if (auto* bar = smart_cast<CUIScrollBar*>(&node); bar && !bar->m_themeHidden)
    {
        frame(bar->m_FrameBackground, Rail);
        Link(node, *bar->m_DecButton, Decrement);
        Link(node, *bar->m_IncButton, Increment);
        if (auto* fixed = smart_cast<CUIFixedScrollBar*>(bar))
            Link(node, *fixed->m_ScrollBox, Thumb);
        else
            Link(node, *bar->m_ScrollBox, Thumb);
    }
    if (auto* progress = smart_cast<CUIProgressBar*>(&node))
    {
        if (!style[Background].empty())
            frame(&progress->m_UIBackgroundItem, Background);
        // FillColor reads the owner directly. Only a replacement texture
        // needs a separate binding for the private sprite.
        for (const auto& [state, paint] : style[Fill])
            if (paint.fields & Texture)
            {
                frame(&progress->m_UIProgressItem, Fill);
                break;
            }
        return;
    }
    if (auto* pair = smart_cast<CUIDoubleProgressBar*>(&node))
    {
        frame(&pair->m_progress_one, NoPart);
        frame(&pair->m_progress_two, NoPart);
    }
    if (auto* shape = smart_cast<CUIProgressShape*>(&node))
    {
        frame(shape->m_pBackground, Background);
        if (shape->m_pTexture)
            Link(node, *shape->m_pTexture, NoPart, Caption, true);
    }
    if (auto* list = smart_cast<CUIListWnd*>(&node))
    {
        if (list->m_ScrollBar && styleBar)
            Link(node, *list->m_ScrollBar, NoPart);
        for (auto* item : list->m_ItemList)
            Link(node, *item, Row, RowText);
    }
    if (auto* box = smart_cast<CUIComboBox*>(&node))
    {
        states(box->m_frameLine, Frame);
        Link(node, box->m_text, NoPart, Caption, true);
        frame(&box->m_list_frame, Popup);
        Link(node, box->m_list_box, NoPart);
    }
    if (auto* menu = smart_cast<CUIPropertiesBox*>(&node))
        Link(node, menu->m_UIListWnd, NoPart);
    if (auto* tabs = smart_cast<CUITabControl*>(&node))
        for (auto* tab : *tabs->GetButtonsVector())
            Link(node, *tab, Background, Caption);
    if (auto* spin = smart_cast<CUICustomSpin*>(&node))
    {
        frame(spin->m_pFrameLine, Frame);
        Link(node, *spin->m_pBtnUp, Up);
        Link(node, *spin->m_pBtnDown, Down);
    }
    if (auto* track = smart_cast<CUITrackBar*>(&node))
    {
        states(*track, Track);
        Link(node, *track->m_pSlider, Thumb);
        Link(node, *track->m_static, NoPart, Caption, true);
    }
}
} // namespace UITheme
