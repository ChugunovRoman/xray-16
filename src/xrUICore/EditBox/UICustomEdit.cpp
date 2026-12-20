#include "pch.hpp"
#include "UITheme.h"
#include "UICustomEdit.h"
#include "Lines/UILines.h"
#include "xrCore/Text/Utf8Utils.hpp"
#include "xrEngine/line_edit_control.h"
#include "xrEngine/xr_input.h"

// XXX: replace u32 and int with size_t

CUICustomEdit::CUICustomEdit() : CUIStatic("CUICustomEdit")
{
    m_editor_control = xr_new<text_editor::line_edit_control>(EDIT_BUF_SIZE);
    Init(EDIT_BUF_SIZE);

    TextItemControl()->SetVTextAlignment(valCenter);
    TextItemControl()->SetTextComplexMode(false);
    TextItemControl()->SetColoringMode(false);
    TextItemControl()->SetCutWordsMode(true);
    TextItemControl()->SetUseNewLineMode(false);

    m_out_str[0] = '\0';
    m_dx_cur = 0.0f;
    m_read_mode = false;
    m_force_update = true;
    m_last_key_state_time = 0;
    m_next_focus_capturer = NULL;

    UI().Focus().RegisterFocusable(this);
}

CUICustomEdit::~CUICustomEdit()
{
    if (m_bInputFocus && pInput)
        ec().on_ir_release();
    xr_delete(m_editor_control);
    UI().Focus().UnregisterFocusable(this);
}

text_editor::line_edit_control& CUICustomEdit::ec()
{
    VERIFY(m_editor_control);
    return *m_editor_control;
}

text_editor::line_edit_control const& CUICustomEdit::ec() const
{
    VERIFY(m_editor_control);
    return *m_editor_control;
}

void CUICustomEdit::Register_callbacks()
{
    ec().assign_callback(SDL_SCANCODE_ESCAPE, text_editor::ks_free, Callback(this, &CUICustomEdit::press_escape));
    ec().assign_callback(SDL_SCANCODE_RETURN, text_editor::ks_free, Callback(this, &CUICustomEdit::press_commit));
    ec().assign_callback(SDL_SCANCODE_KP_ENTER, text_editor::ks_free, Callback(this, &CUICustomEdit::press_commit));
    ec().assign_callback(SDL_SCANCODE_GRAVE, text_editor::ks_free, Callback(this, &CUICustomEdit::nothing));
    ec().assign_callback(SDL_SCANCODE_TAB, text_editor::ks_free, Callback(this, &CUICustomEdit::press_tab));
}

void CUICustomEdit::Init(u32 max_char_count, bool number_only_mode, bool read_mode, bool fn_mode)
{
    if (m_bInputFocus)
        CaptureFocus(false);
    if (read_mode)
    {
        m_editor_control->init(max_char_count, text_editor::im_read_only);
        m_editor_control->set_selected_mode(true);
        m_read_mode = true;
    }
    else
    {
        if (number_only_mode)
        {
            m_editor_control->init(max_char_count, text_editor::im_number_only);
        }
        else if (fn_mode)
        {
            m_editor_control->init(max_char_count, text_editor::im_file_name_mode);
        }
        else
        {
            m_editor_control->init(max_char_count);
        }
        m_editor_control->set_selected_mode(true);
        m_read_mode = false;
    }

    Register_callbacks();
    ClearText();

    m_bInputFocus = false;
    UITheme::AutoBind(*this, "native_edit");
}

void CUICustomEdit::InitCustomEdit(Fvector2 pos, Fvector2 size)
{
    inherited::SetWndPos(pos);
    inherited::SetWndSize(size);
}

void CUICustomEdit::SetPasswordMode(bool mode)
{
    TextItemControl()->SetPasswordMode(mode);
    ec().set_password(mode);
    m_force_update = true;
}

void CUICustomEdit::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    //���-�� ������ �������� ����������
    if (msg == WINDOW_KEYBOARD_CAPTURE_LOST && m_bInputFocus)
    {
        CaptureFocus(false);
        GetMessageTarget()->SendMessage(this, EDIT_TEXT_COMMIT, NULL);
    }
}

bool CUICustomEdit::OnMouseAction(float x, float y, EUIMessages mouse_action)
{
    //	if (m_bFocusByDbClick)
    {
        if (mouse_action == WINDOW_LBUTTON_DB_CLICK && !m_bInputFocus)
        {
            CaptureFocus(true);
        }
    }

    if (mouse_action == WINDOW_LBUTTON_DOWN && !m_bInputFocus)
    {
        CaptureFocus(true);
    }
    return false;
}

bool CUICustomEdit::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    if (!m_bInputFocus)
        return false;

    switch (keyboard_action)
    {
    case WINDOW_KEY_PRESSED:
        ec().on_key_press(dik);
        return true;

    case WINDOW_KEY_HOLD:
        ec().on_key_hold(dik);
        return true;

    case WINDOW_KEY_RELEASED:
        ec().on_key_release(dik);
        return true;
    }

    return false;
}

bool CUICustomEdit::OnTextInput(pcstr text)
{
    if (!m_bInputFocus)
        return false;

    ec().on_text_input(text);
    return true;
}

void CUICustomEdit::Update()
{
    ec().on_frame();

    if (!ec().get_key_state(text_editor::ks_force))
    {
        m_last_key_state_time = Device.dwTimeGlobal;
    }

    inherited::Update();
}

void CUICustomEdit::Draw()
{
    auto* text = TextItemControl();
    if (!text->GetFont())
        text->SetText(ec().str_edit());
    auto* font = text->GetFont();
    if (!font)
        return inherited::Draw();
    UIEditPaint::FontState saved(*font);
    const bool masked = text->IsPasswordMode();
    const float scale = UI().ClientToScreenScaledX(1.f);
    float reserve = m_bInputFocus ? font->SizeOf_("_") : 0.f;
    UI().ClientToScreenScaledWidth(reserve);
    const float available = std::max(0.f, GetWidth() - reserve - std::abs(text->m_TextOffset.x));
    if (ec().need_update() || m_force_update || m_layoutFont != font || m_layoutWidth != available ||
        m_layoutHeight != font->CurrentHeight_() || m_layoutScale != scale || m_layoutMasked != masked)
    {
        m_layoutFont = font;
        m_layoutWidth = available;
        m_layoutHeight = font->CurrentHeight_();
        m_layoutScale = scale;
        m_layoutMasked = masked;
        const auto visible = UIEditPaint::Visible(*font, ec().str_edit(), xr_strlen(ec().str_before_cursor()),
            sizeof(m_out_str) - 1, m_layoutWidth, masked);
        m_visibleStart = visible.start;
        std::memcpy(m_out_str, ec().str_edit() + visible.start, visible.length);
        m_out_str[visible.length] = '\0';
        text->SetText(m_out_str);
        m_dx_cur = visible.cursor;
        m_force_update = false;
    }
    inherited::Draw();
}

void CUICustomEdit::DrawText()
{
    auto* text = TextItemControl();
    auto* font = text->GetFont();
    if (!font || !m_bInputFocus)
        return inherited::DrawText();
    text->m_wndSize = GetWndSize();
    Frect clip;
    GetAbsoluteRect(clip);
    UI().PushScissor(clip);
    const size_t bytes = xr_strlen(m_out_str);
    float x = clip.left + text->m_TextOffset.x + text->GetIndentByAlign();
    if (text->GetTextAlignment() != CGameFont::alLeft)
    {
        float width = UIEditPaint::Width(*font, m_out_str, bytes, text->IsPasswordMode());
        UI().ClientToScreenScaledWidth(width);
        x -= text->GetTextAlignment() == CGameFont::alCenter ? width * 0.5f : width;
    }
    const float y = clip.top + text->m_TextOffset.y + text->GetVIndentByAlign();
    float height = font->CurrentHeight_();
    UI().ClientToScreenScaledHeight(height);
    m_paint.Range(*font, ec().str_edit(), m_visibleStart, bytes, ec().selection_begin(), ec().selection_end(),
        x, y, height, GetSelectionColor(), text->IsPasswordMode());
    inherited::DrawText();
    Fvector2 out{x, y + 2.f};
    UI().ClientToScreenScaled(out);
    font->SetColor(GetCaretColor());
    font->SetAligment(CGameFont::alLeft);
    Fvector2 right = clip.rb;
    UI().ClientToScreenScaled(right);
    font->Out(std::min(out.x + m_dx_cur, right.x - font->SizeOf_("_")), out.y, "_");
    font->OnRender();
    UI().PopScissor();
}

void CUICustomEdit::Show(bool status)
{
    m_force_update = true;
    inherited::Show(status);
}

void CUICustomEdit::ClearText() { ec().set_edit(""); }
void CUICustomEdit::SetText(LPCSTR str) { ec().set_edit(str); }
LPCSTR CUICustomEdit::GetText() const { return ec().str_edit(); }
void CUICustomEdit::Enable(bool status)
{
    if (!status && m_bInputFocus)
        CaptureFocus(false);
    inherited::Enable(status);
}

// =======================================================

void CUICustomEdit::nothing(){};

void CUICustomEdit::press_escape()
{
    if (xr_strlen(ec().str_edit()) != 0)
    {
        if (!m_read_mode)
        {
            ec().set_edit("");
        }
    }
    else
    {
        CaptureFocus(false);
        GetMessageTarget()->SendMessage(this, EDIT_TEXT_CANCEL, NULL);
    }
}

void CUICustomEdit::press_commit()
{
    CaptureFocus(false);
    GetMessageTarget()->SendMessage(this, EDIT_TEXT_COMMIT, NULL);
}

void CUICustomEdit::press_tab()
{
    if (!m_next_focus_capturer)
        return;

    CaptureFocus(false);
    GetMessageTarget()->SendMessage(this, EDIT_TEXT_COMMIT, NULL);
    m_next_focus_capturer->CaptureFocus(true);
}

void CUICustomEdit::CaptureFocus(bool bCapture)
{
    if (bCapture == m_bInputFocus)
        return;
    if (bCapture && (!GetParent() || !IsEnabled() || !IsShown()))
        return;
    if (bCapture)
    {
        GetParent()->SetKeyboardCapture(this, true);
        ec().on_ir_capture();
    }
    else
    {
        if (GetParent() && GetParent()->GetKeyboardCapturer() == this)
            GetParent()->SetKeyboardCapture(this, false);
        ec().on_ir_release();
    }

    m_bInputFocus = bCapture;
    if (bCapture)
        m_paint.Prepare();
    if (themeBinding)
        UITheme::Update(*themeBinding);
}
