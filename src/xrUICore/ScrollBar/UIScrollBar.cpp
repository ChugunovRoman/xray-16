#include "pch.hpp"
#include "UITheme.h"
#include "UIScrollBar.h"
#include "ScrollView/UIScrollView.h"
#include "Buttons/UI3tButton.h"
#include "UIScrollBox.h"
#include "XML/UIXmlInitBase.h"
#include "XML/UITextureMaster.h"
#include "Cursor/UICursor.h"

CUIScrollBar::CUIScrollBar()
    : CUIWindow("CUIScrollBar"),
      m_DecButton(xr_new<CUI3tButton>()),
      m_IncButton(xr_new<CUI3tButton>()),
      m_ScrollBox(xr_new<CUIScrollBox>()),
      m_FrameBackground(xr_new<CUIFrameLineWnd>("Frame background"))
{
    m_DecButton->SetAutoDelete(true);
    AttachChild(m_DecButton);

    m_IncButton->SetAutoDelete(true);
    AttachChild(m_IncButton);

    // GW: the background goes under the box (the thumb): the frame line of the background is drawn over its children
    // and an opaque track texture hid the thumb of the scrollbars of the mod
    m_FrameBackground->SetAutoDelete(true);
    AttachChild(m_FrameBackground);

    m_ScrollBox->SetAutoDelete(true);
    AttachChild(m_ScrollBox);

    // All buttons are automatically registered
    // but we don't need scrollbar buttons, since
    // scrolling when using gamepad is to be handled
    // by the parent of the scroll bar
    auto& focus = UI().Focus();
    focus.UnregisterFocusable(m_DecButton);
    focus.UnregisterFocusable(m_IncButton);
}

bool CUIScrollBar::InitScrollBar(Fvector2 pos, float length, bool bIsHorizontal, cpcstr profile)
{
    string256 _path;
    CUIXml xml_doc;
    xml_doc.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "scroll_bar.xml");

    const float default_height = xml_doc.ReadAttribFlt(profile, 0, "height", 16.f);
    const float height = bIsHorizontal ? default_height : xml_doc.ReadAttribFlt(profile, 0, "height_v", default_height);

    m_hold_delay = xml_doc.ReadAttribFlt(profile, 0, "hold_delay", 50.0f);

    inherited::SetWndPos(pos);
    m_bIsHorizontal = bIsHorizontal;
    m_themeHidden = false;

    // Workarounds for compatibility with old resources (SoC, CS)
    CUIStatic* tempScroll = nullptr;
    CUIStatic* tempBackground = nullptr;

    m_FrameBackground->SetHorizontal(m_bIsHorizontal);
    if (m_bIsHorizontal)
    {
        inherited::SetWndSize(Fvector2().set(length, height));

        strconcat(_path, profile, ":left_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_DecButton);
        m_DecButton->SetWndPos(Fvector2().set(0, 0));

        strconcat(_path, profile, ":right_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_IncButton);
        m_IncButton->SetWndPos(Fvector2().set(length - m_IncButton->GetWidth(), 0.0f));

        strconcat(_path, profile, ":box");
        if (!CUIXmlInitBase::InitFrameLine(xml_doc, _path, 0, m_ScrollBox, false))
        {
            tempScroll = xr_new<CUIStatic>("temporary scroll");
            if (CUIXmlInitBase::InitStatic(xml_doc, _path, 0, tempScroll, false))
                tempScroll->Show(true);
        }

        strconcat(_path, profile, ":back:texture");
        cpcstr texture = xml_doc.Read(_path, 0, nullptr);
        R_ASSERT(texture);

        if (!m_FrameBackground->InitTexture(texture, false))
        {
            tempBackground = xr_new<CUIStatic>("temporary background");
            tempBackground->SetWidth(GetWidth());
            strconcat(_path, profile, ":back");
            if (CUIXmlInitBase::InitStatic(xml_doc, _path, 0, tempBackground, false))
                tempBackground->Show(true);
        }
    }
    else
    {
        inherited::SetWndSize(Fvector2().set(height, length));

        strconcat(_path, profile, ":up_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_DecButton);
        m_DecButton->SetWndPos(Fvector2().set(0, 0));

        strconcat(_path, profile, ":down_arrow");
        CUIXmlInitBase::Init3tButton(xml_doc, _path, 0, m_IncButton);
        m_IncButton->SetWndPos(Fvector2().set(0.0f, length - m_IncButton->GetHeight()));

        strconcat(_path, profile, ":box_v");
        if (!CUIXmlInitBase::InitFrameLine(xml_doc, _path, 0, m_ScrollBox, false))
        {
            tempScroll = xr_new<CUIStatic>("temporary scroll");
            if (CUIXmlInitBase::InitStatic(xml_doc, _path, 0, tempScroll, false))
                tempScroll->Show(true);
        }

        strconcat(_path, profile, ":back_v:texture");
        cpcstr texture = xml_doc.Read(_path, 0, nullptr);
        R_ASSERT(texture);

        if (!m_FrameBackground->InitTexture(texture, false))
        {
            tempBackground = xr_new<CUIStatic>("temporary background");
            tempBackground->SetHeight(GetHeight());
            strconcat(_path, profile, ":back_v");
            if (CUIXmlInitBase::InitStatic(xml_doc, _path, 0, tempBackground, false))
                tempBackground->Show(true);
        }
    }

    m_ScrollBox->SetHorizontal(m_bIsHorizontal);

    if (tempBackground && tempBackground->IsShown())
    {
        if (m_bIsHorizontal)
            SetHeight(tempBackground->GetHeight());
        else
            SetWidth(tempBackground->GetWidth());

        m_FrameBackground->SetShader(tempBackground->GetShader());
        m_FrameBackground->SetTextureRect(tempBackground->GetTextureRect(), CUIFrameLineWnd::flBack);
        m_FrameBackground->SetTextureRect({ 0, 0, 0, 0 }, CUIFrameLineWnd::flFirst);
        m_FrameBackground->SetTextureRect({ 0, 0, 0, 0 }, CUIFrameLineWnd::flSecond);
        m_FrameBackground->SetTextureVisible(true);
    }

    if (tempScroll && tempScroll->IsShown())
    {
        m_ScrollBox->SetShader(tempScroll->GetShader());
        m_ScrollBox->SetTextureRect(tempScroll->GetTextureRect(), CUIFrameLineWnd::flBack);
        m_ScrollBox->SetTextureRect({ 0, 0, 0, 0 }, CUIFrameLineWnd::flFirst);
        m_ScrollBox->SetTextureRect({ 0, 0, 0, 0 }, CUIFrameLineWnd::flSecond);
        m_ScrollBox->SetTextureVisible(true);
    }

    UpdateScrollBar();

    bool result = true;

    if (tempScroll && !tempScroll->IsShown())
        result = false;

    if (tempBackground && !tempBackground->IsShown())
        result = false;

    xr_delete(tempScroll);
    xr_delete(tempBackground);

    m_profileWidth = 0.f;
    m_themeHidden = height <= 0.f || xr_strcmp(profile, "wheel_only") == 0 || xr_strcmp(profile, "invisible") == 0;
    if (result && !m_themeHidden)
        UITheme::AutoBind(*this, "native_scroll");
    else
        UITheme::Unbind(*this);
    return result;
}

void CUIScrollBar::SetThemeWidth(float width)
{
    // External owners such as the inventory grid lay out the bar and its rows
    // together. Only scroll views and standalone bars can relayout here.
    auto* view = smart_cast<CUIScrollView*>(GetParent());
    if (GetParent() && (!view || view->ScrollBar() != this || view->HasBarWidthOverride()))
        return;
    if (width > 0.f)
    {
        if (!m_profileWidth)
            m_profileWidth = m_bIsHorizontal ? GetHeight() : GetWidth();
    }
    else if (m_profileWidth > 0.f)
    {
        width = m_profileWidth;
        m_profileWidth = 0.f;
    }
    else
        return;

    SetBarWidth(width);
    if (view)
        view->ForceUpdate();
}

void CUIScrollBar::SetBarWidth(float width)
{
    if (m_themeHidden)
        return;
    width = _max(1.f, width);
    if (m_bIsHorizontal)
    {
        SetHeight(width);
        m_DecButton->SetHeight(GetHeight());
        m_IncButton->SetHeight(GetHeight());
    }
    else
    {
        SetWidth(width);
        m_DecButton->SetWidth(GetWidth());
        m_IncButton->SetWidth(GetWidth());
    }
}

void CUIScrollBar::SetWidth(float width)
{
    if (width <= 0.0f)
        width = 1.0f;
    inherited::SetWidth(width);
    UpdateScrollBar();
}

void CUIScrollBar::SetHeight(float height)
{
    if (height <= 0.0f)
        height = 1.0f;
    inherited::SetHeight(height);
    UpdateScrollBar();
}

void CUIScrollBar::SetStepSize(int step)
{
    m_iStepSize = step;
}

void CUIScrollBar::SetRange(int iMin, int iMax)
{
    m_iMinPos = iMin;
    m_iMaxPos = _max(iMax, iMin);
    SetScrollPosClamped(m_iScrollPos);
    UpdateScrollBar();
}
void CUIScrollBar::Show(bool b)
{
    if (!m_b_enabled)
        return;
    inherited::Show(b);
}

void CUIScrollBar::Enable(bool b)
{
    if (!m_b_enabled)
        return;
    inherited::Enable(b);
}

// Use the same axis, arrow extents and profile inset for dragging and layout.
// Keep one unit of travel on short tracks, even with a wide themed thumb.
Fvector2 CUIScrollBar::LayoutThumb(int inset)
{
    const float start = m_bIsHorizontal ? m_DecButton->GetWidth() : m_DecButton->GetHeight();
    const float end = m_bIsHorizontal ? GetWidth() - m_IncButton->GetWidth() : GetHeight() - m_IncButton->GetHeight();
    const float thickness = m_bIsHorizontal ? GetHeight() : GetWidth();
    m_ScrollWorkArea = _max(0, iFloor(end - start - 2 * inset));
    const int extent = _max(1, m_iMaxPos - m_iMinPos + 1);
    const int limit = _max(0, m_ScrollWorkArea - 1);
    int length = iFloor(float(m_ScrollWorkArea) * _min(extent, _max(m_iPageSize, 1)) / extent);
    clamp(length, _min(limit, _max(1, iFloor(thickness))), limit);
    m_IncButton->SetWndPos(m_bIsHorizontal ? Fvector2{ end, 0.f } : Fvector2{ 0.f, end });
    return { float(PosViewFromScroll(length, iFloor(start) + inset)), float(length) };
}

void CUIScrollBar::UpdateScrollBar()
{
    const auto box = LayoutThumb(0);
    const float track = float(m_ScrollWorkArea);
    if (m_bIsHorizontal)
    {
        m_ScrollBox->SetWndSize({ box.y, GetHeight() });
        m_ScrollBox->SetWndPos({ box.x, 0.f });
        m_FrameBackground->SetWndSize({ track, GetHeight() });
        m_FrameBackground->SetWndPos({ m_DecButton->GetWidth(), 0.f });
    }
    else
    {
        m_ScrollBox->SetWndSize({ GetWidth(), box.y });
        m_ScrollBox->SetWndPos({ 0.f, box.x });
        m_FrameBackground->SetWndSize({ GetWidth(), track });
        m_FrameBackground->SetWndPos({ 0.f, m_DecButton->GetHeight() });
    }
    m_ScrollBox->Show(IsRelevant() && box.y > 0.f);
    ClampByViewRect();
}

u32 last_hold_time = 0;

bool CUIScrollBar::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    if (keyboard_action == WINDOW_KEY_HOLD && GetMouseCapturer() != m_ScrollBox)
    {
        if (dik == MOUSE_1 && (last_hold_time + m_hold_delay) < Device.dwTimeContinual) // 100
        {
            if (OnMouseDownEx())
            {
                last_hold_time = Device.dwTimeContinual;
                return true;
            }
        }
    }
    return inherited::OnKeyboardAction(dik, keyboard_action);
}

bool CUIScrollBar::OnMouseAction(float x, float y, EUIMessages mouse_action)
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
        if (GetMouseCapturer() == m_DecButton || GetMouseCapturer() == m_IncButton)
            SetCapture(GetMouseCapturer(), false);
        m_mouse_state = 0;
        break;
    }
    } // switch (mouse_action)

    return inherited::OnMouseAction(x, y, mouse_action);
}

bool CUIScrollBar::OnMouseDown(int mouse_btn)
{
    if (mouse_btn == MOUSE_1)
    {
        if (OnMouseDownEx())
        {
            if (m_mouse_state)
                SetCapture(m_mouse_state == 1 ? m_DecButton : m_IncButton, true);
            return true;
        }
    }
    return inherited::OnMouseDown(mouse_btn);
}

bool CUIScrollBar::OnMouseDownEx()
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
        TryScrollDec(true);
        m_mouse_state = 1;
        return true;
    }

    if (inc2_rect.in(cursor_pos) && (m_mouse_state != 1))
    {
        TryScrollInc(true);
        m_mouse_state = 2;
        return true;
    }
    return false;
}

void CUIScrollBar::OnMouseUp(int mouse_btn) { m_mouse_state = 0; }
void CUIScrollBar::ClampByViewRect()
{
    if (m_bIsHorizontal)
    {
        if (m_ScrollBox->GetWndRect().left <= m_DecButton->GetWidth())
            m_ScrollBox->SetWndPos(Fvector2().set(m_DecButton->GetWidth(), m_ScrollBox->GetWndRect().top));
        else if (m_ScrollBox->GetWndRect().right >= m_IncButton->GetWndPos().x)
            m_ScrollBox->SetWndPos(Fvector2().set(
                m_IncButton->GetWndRect().left - m_ScrollBox->GetWidth(), m_ScrollBox->GetWndRect().top));
    }
    else
    {
        // limit vertical position (TOP) by position of button
        if (m_ScrollBox->GetWndRect().top <= m_DecButton->GetHeight())
            m_ScrollBox->SetWndPos(Fvector2().set(m_ScrollBox->GetWndRect().left, m_DecButton->GetHeight()));
        // limit vertical position (BOTTOM) by position of button
        else if (m_ScrollBox->GetWndRect().bottom >= m_IncButton->GetWndPos().y)
            m_ScrollBox->SetWndPos(
                Fvector2().set(m_ScrollBox->GetWndRect().left, m_IncButton->GetWndPos().y - m_ScrollBox->GetHeight()));
    }
}

void CUIScrollBar::SetPosScrollFromView(float view_pos, float view_size, float view_offs)
{
    const int scroll_size = ScrollSize();
    const float pos = view_pos - view_offs;
    const float work_size = m_ScrollWorkArea - view_size;
    if (work_size > 0.f)
        SetScrollPosClamped(m_iMinPos + iFloor(pos / work_size * scroll_size + 0.5f));
}

int CUIScrollBar::PosViewFromScroll(int view_size, int view_offs) const
{
    const int work_size = _max(0, m_ScrollWorkArea - view_size);
    const auto offset = static_cast<long long>(m_iScrollPos - m_iMinPos) * work_size;
    return view_offs + int(offset / ScrollSize());
}

void CUIScrollBar::SetScrollPosClamped(int iPos)
{
    m_iScrollPos = iPos;
    clamp(m_iScrollPos, m_iMinPos, _max(m_iMinPos, m_iMaxPos - m_iPageSize + 1));
}

void CUIScrollBar::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    if (pWnd == m_DecButton)
    {
        if (msg == BUTTON_CLICKED || msg == BUTTON_DOWN)
        {
            TryScrollDec();
        }
    }
    else if (pWnd == m_IncButton)
    {
        if (msg == BUTTON_CLICKED || msg == BUTTON_DOWN)
        {
            TryScrollInc();
        }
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
                    m_DecButton->GetWidth());
                if (GetMessageTarget())
                    GetMessageTarget()->SendMessage(this, SCROLLBAR_HSCROLL);
            }
            else
            {
                SetPosScrollFromView(m_ScrollBox->GetWndPos().y, m_ScrollBox->GetHeight(),
                    m_DecButton->GetHeight());
                if (GetMessageTarget())
                    GetMessageTarget()->SendMessage(this, SCROLLBAR_VSCROLL);
            }
        }
    }
    CUIWindow::SendMessage(pWnd, msg, pData);
}

void CUIScrollBar::TryScrollInc(bool by_scrollbox)
{
    if (ScrollInc(by_scrollbox))
        GetMessageTarget()->SendMessage(this, m_bIsHorizontal ? SCROLLBAR_HSCROLL : SCROLLBAR_VSCROLL);
}

void CUIScrollBar::TryScrollDec(bool by_scrollbox)
{
    if (ScrollDec(by_scrollbox))
        GetMessageTarget()->SendMessage(this, m_bIsHorizontal ? SCROLLBAR_HSCROLL : SCROLLBAR_VSCROLL);
}

bool CUIScrollBar::ScrollDec(bool by_scrollbox)
{
    if (m_iScrollPos > m_iMinPos)
    {
        if (m_iScrollPos > m_iStepSize)
        {
            if (by_scrollbox)
                SetScrollPos(m_iScrollPos - m_iStepSize * 4);
            else
                SetScrollPos(m_iScrollPos - m_iStepSize);
        }
        else
            SetScrollPos(0);

        return true;
    }

    return false;
}

bool CUIScrollBar::ScrollInc(bool by_scrollbox)
{
    if (m_iScrollPos < (m_iMaxPos - m_iPageSize + 1))
    {
        {
            if (by_scrollbox)
                SetScrollPos(m_iScrollPos + m_iStepSize * 4);
            else
                SetScrollPos(m_iScrollPos + m_iStepSize);
        }
        return true;
    }

    return false;
}

void CUIScrollBar::Reset()
{
    ResetAll();
    inherited::Reset();
}

bool CUIScrollBar::IsRelevant() const
{
    const bool can_inc = m_iScrollPos <= (m_iMaxPos - m_iPageSize);
    const bool can_dec = m_iScrollPos > m_iMinPos;
    return can_inc || can_dec;
}

void CUIScrollBar::Draw()
{
    if (!m_themeHidden)
        inherited::Draw();
}

void CUIScrollBar::Refresh() { SendMessage(m_ScrollBox, SCROLLBOX_MOVE, nullptr); }

void CUIScrollBar::FillDebugInfo()
{
#ifndef MASTER_GOLD
    CUIWindow::FillDebugInfo();

    if (!ImGui::CollapsingHeader(CUIScrollBar::GetDebugType()))
        return;

    ImGui::DragFloat("Hold delay", &m_hold_delay);
    if (ImGui::DragInt("Scroll position", &m_iScrollPos, 1.0f, m_iMinPos, ScrollSize()))
    {
        UpdateScrollBar();
        Refresh();
    }
    ImGui::DragInt("Step size", &m_iStepSize);
    ImGui::DragInt("Min position", &m_iMinPos);
    ImGui::DragInt("Max position", &m_iMaxPos);
    ImGui::DragInt("Page size", &m_iPageSize);
    ImGui::DragInt("Scroll work area", &m_ScrollWorkArea);

    ImGui::Checkbox("Enabled##CUIScrollbar", &m_b_enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Horizontal", &m_bIsHorizontal);
#endif
}
