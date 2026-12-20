#include "pch.hpp"
#include "UITheme.h"
#include "UIFixedScrollBar.h"
#include "Buttons/UI3tButton.h"
#include "Windows/UIFrameLineWnd.h"
#include "UIScrollBox.h"
#include "XML/UIXmlInitBase.h"
#include "Cursor/UICursor.h"

CUIFixedScrollBar::CUIFixedScrollBar()
    : m_ScrollBox(xr_new<CUI3tButton>())
{
    m_ScrollBox->SetAutoDelete(true);
    AttachChild(m_ScrollBox);
}

bool CUIFixedScrollBar::InitScrollBar(Fvector2 pos, bool horizontal, cpcstr profile)
{
    string256 _path;
    CUIXml xml_doc;
    xml_doc.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "scroll_bar.xml");

    const float width = xml_doc.ReadAttribFlt(profile, 0, "width", 17.0f);
    const float height = xml_doc.ReadAttribFlt(profile, 0, "height", 17.0f);
    const float width_v = xml_doc.ReadAttribFlt(profile, 0, "width_v", 17.0f);
    const float height_v = xml_doc.ReadAttribFlt(profile, 0, "height_v", 17.0f);
    m_hold_delay = xml_doc.ReadAttribFlt(profile, 0, "hold_delay", 50.0f);
    m_ScrollBoxOffset.x = xml_doc.ReadAttribInt(profile, 0, "scroll_box_offset_x", 0);
    m_ScrollBoxOffset.y = xml_doc.ReadAttribInt(profile, 0, "scroll_box_offset_y", 0);

    inherited::SetWndPos(pos);
    m_bIsHorizontal = horizontal;

    if (m_bIsHorizontal)
    {
        inherited::SetWndSize(Fvector2().set(width, height));

        strconcat(_path, profile, ":left_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_DecButton);

        strconcat(_path, profile, ":right_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_IncButton);

        strconcat(_path, profile, ":box");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_ScrollBox);

        strconcat(_path, profile, ":back");
        if (!CUIXmlInitBase::InitFrameLine(xml_doc, _path, 0, m_FrameBackground, false))
            return false;
    }
    else
    {
        inherited::SetWndSize(Fvector2().set(width_v, height_v));

        strconcat(_path, profile, ":up_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_DecButton);

        strconcat(_path, profile, ":down_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_IncButton);

        strconcat(_path, profile, ":box_v");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_ScrollBox);

        strconcat(_path, profile, ":back_v");
        if (!CUIXmlInitBase::InitFrameLine(xml_doc, _path, 0, m_FrameBackground, false))
            return false;
    }

    UpdateScrollBar();
    UI().Focus().UnregisterFocusable(m_ScrollBox);
    CUIScrollBar::m_ScrollBox->Show(false);
    m_themeHidden = xr_strcmp(profile, "invisible") == 0 || xr_strcmp(profile, "wheel_only") == 0;
    if (!m_themeHidden)
        UITheme::AutoBind(*this, "native_scroll");
    else
        UITheme::Unbind(*this);
    return true;
}
void CUIFixedScrollBar::UpdateScrollBar()
{
    const auto box = LayoutThumb(m_bIsHorizontal ? m_ScrollBoxOffset.x : m_ScrollBoxOffset.y);
    if (m_bIsHorizontal)
    {
        m_ScrollBox->SetWidth(box.y);
        m_ScrollBox->SetWndPos({ box.x, m_ScrollBox->GetWndPos().y });
    }
    else
    {
        m_ScrollBox->SetHeight(box.y);
        m_ScrollBox->SetWndPos({ m_ScrollBox->GetWndPos().x, box.x });
    }
    m_ScrollBox->Show(IsRelevant() && box.y > 0.f);
    ClampByViewRect();
}

void CUIFixedScrollBar::ClampByViewRect()
{
    if (m_bIsHorizontal)
    {
        if (m_ScrollBox->GetWndRect().left <= m_DecButton->GetWidth() + m_ScrollBoxOffset.x)
            m_ScrollBox->SetWndPos(
                Fvector2().set(m_ScrollBoxOffset.x + m_DecButton->GetWidth(), m_ScrollBox->GetWndRect().top));
        else if (m_ScrollBox->GetWndRect().right >= m_IncButton->GetWndPos().x - m_ScrollBoxOffset.x)
            m_ScrollBox->SetWndPos(
                Fvector2().set(m_IncButton->GetWndRect().left - m_ScrollBox->GetWidth() - m_ScrollBoxOffset.x,
                    m_ScrollBox->GetWndRect().top));
    }
    else
    {
        if (m_ScrollBox->GetWndRect().top <= m_DecButton->GetHeight() + m_ScrollBoxOffset.y)
            m_ScrollBox->SetWndPos(
                Fvector2().set(m_ScrollBox->GetWndRect().left, m_ScrollBoxOffset.y + m_DecButton->GetHeight()));
        else if (m_ScrollBox->GetWndRect().bottom >= m_IncButton->GetWndPos().y - m_ScrollBoxOffset.y)
            m_ScrollBox->SetWndPos(Fvector2().set(m_ScrollBox->GetWndRect().left,
                m_IncButton->GetWndPos().y - m_ScrollBox->GetHeight() - m_ScrollBoxOffset.y));
    }
}

u32 last_hold_tm = 0;
bool CUIFixedScrollBar::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    if (keyboard_action == WINDOW_KEY_HOLD && GetMouseCapturer() != m_ScrollBox)
    {
        if (dik == MOUSE_1 && (last_hold_tm + m_hold_delay) < Device.dwTimeContinual)
        {
            if (OnMouseDownEx())
            {
                last_hold_tm = Device.dwTimeContinual;
                return true;
            }
        }
    }
    return inherited::OnKeyboardAction(dik, keyboard_action);
}

bool CUIFixedScrollBar::OnMouseAction(float x, float y, EUIMessages mouse_action)
{
    switch (mouse_action)
    {
    case WINDOW_MOUSE_WHEEL_DOWN:
    {
        TryScrollInc(true);
        return true;
    }
    case WINDOW_MOUSE_WHEEL_UP:
    {
        TryScrollDec(true);
        return true;
    }
    case WINDOW_LBUTTON_UP:
    {
        if (GetMouseCapturer())
            SetCapture(GetMouseCapturer(), false);
        m_mouse_state = 0;
        return true;
    }
    case WINDOW_LBUTTON_DOWN:
    {
        if (m_ScrollBox->IsShown() && m_ScrollBox->GetWndRect().in(x, y))
            SetCapture(m_ScrollBox, true);
        else if (OnMouseDownEx() && m_mouse_state)
            SetCapture(m_mouse_state == 1 ? m_DecButton : m_IncButton, true);
        return true;
    }
    case WINDOW_MOUSE_MOVE:
    {
        const bool im_capturer = (GetMouseCapturer() == m_ScrollBox);
        if (im_capturer)
        {
            Fvector2 pos = m_ScrollBox->GetWndPos();
            const Fvector2 delta = GetUICursor().GetCursorPositionDelta();
            if (m_bIsHorizontal)
                pos.x += delta.x;
            else
                pos.y += delta.y;

            m_ScrollBox->SetWndPos(pos);
            m_ScrollBox->GetMessageTarget()->SendMessage(m_ScrollBox, SCROLLBOX_MOVE);
        }
        return true;
    }
    };

    return inherited::OnMouseAction(x, y, mouse_action);
}

bool CUIFixedScrollBar::OnMouseDown(int mouse_btn)
{
    if (mouse_btn == MOUSE_1 && OnMouseDownEx())
        return true;

    return inherited::OnMouseDown(mouse_btn);
}
bool CUIFixedScrollBar::OnMouseDownEx()
{
    Fvector2 cursor_pos = GetUICursor().GetCursorPosition();
    Frect box_rect, dec_rect, inc_rect;
    m_ScrollBox->GetAbsoluteRect(box_rect);
    m_DecButton->GetAbsoluteRect(dec_rect);
    m_IncButton->GetAbsoluteRect(inc_rect);
    if (dec_rect.in(cursor_pos) && (m_mouse_state != 2))
    {
        TryScrollDec();
        m_mouse_state = 1;
        return true;
    }
    if (inc_rect.in(cursor_pos) && (m_mouse_state != 1))
    {
        TryScrollInc();
        m_mouse_state = 2;
        return true;
    }

    Frect dec2_rect, inc2_rect;
    if (m_bIsHorizontal)
    {
        dec2_rect.set(dec_rect.x2, dec_rect.y1, box_rect.x1, box_rect.y2);
        inc2_rect.set(box_rect.x2, box_rect.y1, inc_rect.x1, inc_rect.y2);
    }
    else
    {
        dec2_rect.set(dec_rect.x1, dec_rect.y2, box_rect.x2, box_rect.y1);
        inc2_rect.set(box_rect.x1, box_rect.y2, inc_rect.x2, inc_rect.y1);
    }
    if (dec2_rect.in(cursor_pos) && (m_mouse_state != 2))
    {
        TryScrollDec(false);
        //		m_mouse_state = 1;
        return true;
    }
    if (inc2_rect.in(cursor_pos) && (m_mouse_state != 1))
    {
        TryScrollInc(false);
        //		m_mouse_state = 2;
        return true;
    }
    return false;
}
void CUIFixedScrollBar::OnMouseUp(int mouse_btn) { m_mouse_state = 0; }
void CUIFixedScrollBar::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    if (pWnd == m_DecButton)
    {
        if (msg == BUTTON_CLICKED || msg == BUTTON_DOWN)
            TryScrollDec();
    }
    else if (pWnd == m_IncButton)
    {
        if (msg == BUTTON_CLICKED || msg == BUTTON_DOWN)
            TryScrollInc();
    }
    else if (pWnd == m_ScrollBox)
    {
        if (msg == SCROLLBOX_MOVE)
        {
            //вычислить новое положение прокрутки
            ClampByViewRect();
            if (m_bIsHorizontal)
            {
                SetPosScrollFromView(m_ScrollBox->GetWndPos().x, m_ScrollBox->GetWidth(),
                    m_DecButton->GetWidth() + m_ScrollBoxOffset.x);
                if (GetMessageTarget())
                    GetMessageTarget()->SendMessage(this, SCROLLBAR_HSCROLL);
            }
            else
            {
                SetPosScrollFromView(m_ScrollBox->GetWndPos().y, m_ScrollBox->GetHeight(),
                    m_DecButton->GetHeight() + m_ScrollBoxOffset.y);
                if (GetMessageTarget())
                    GetMessageTarget()->SendMessage(this, SCROLLBAR_VSCROLL);
            }
        }
    }
    CUIWindow::SendMessage(pWnd, msg, pData);
}

void CUIFixedScrollBar::SetPosScrollFromView(float view_pos, float view_size, float view_offs)
{
    // Preserve fractional cursor travel. Mapping the integer scroll position
    // back to the thumb on each move would discard slow drags.
    CUIScrollBar::SetPosScrollFromView(view_pos, view_size, view_offs);
}
