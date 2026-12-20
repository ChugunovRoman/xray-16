#pragma once
#include "xrUICore/Static/UIStatic.h"
#include "UIEditPaint.h"

namespace text_editor
{
class ENGINE_API line_edit_control;
enum init_mode : u32;
};

class XRUICORE_API CUICustomEdit : public CUIStatic
{
    friend struct UITheme::Parts;
protected:
    using inherited = CUIStatic;

public:
    CUICustomEdit();
    ~CUICustomEdit() override;

    void Init(u32 max_char_count, bool number_only_mode = false, bool read_mode = false, bool fn_mode = false);

    virtual void InitCustomEdit(Fvector2 pos, Fvector2 size);
    virtual void SendMessage(CUIWindow* pWnd, s16 msg, void* pData = NULL);

    virtual bool OnMouseAction(float x, float y, EUIMessages mouse_action);
    virtual bool OnKeyboardAction(int dik, EUIMessages keyboard_action);

    bool OnTextInput(pcstr text) override;

    virtual void Update();
    virtual void Draw();
    void DrawText() override;
    virtual void Show(bool status);

    void CaptureFocus(bool bCapture);
    bool HasInputFocus() const { return m_bInputFocus; }
    void SetCaretColor(u32 color) { m_paint.caret = color; m_paint.customCaret = true; }
    u32 GetCaretColor()
    {
        return UITheme::Style(themeBinding, UITheme::Caret).Color(m_paint.customCaret ? m_paint.caret : GetTextColor());
    }
    void SetSelectionColor(u32 color) { m_paint.highlight = color; }
    u32 GetSelectionColor() const { return UITheme::Style(themeBinding, UITheme::Selection).Color(m_paint.highlight); }
    void SetNextFocusCapturer(CUICustomEdit* next_capturer) { m_next_focus_capturer = next_capturer; };
    void ClearText();
    void SetText(LPCSTR str) override;
    LPCSTR GetText() const override;

    virtual void Enable(bool status);

    void SetPasswordMode(bool mode = true);

    pcstr GetDebugType() override { return "CUICustomEdit"; }

protected:
    void Register_callbacks();

    void nothing();
    void press_escape();
    void press_commit();
    void press_tab();

protected:
    typedef fastdelegate::FastDelegate0<void> Callback;

    static constexpr size_t EDIT_BUF_SIZE = 256;

    text_editor::line_edit_control* m_editor_control;
    text_editor::line_edit_control& ec();
    text_editor::line_edit_control const& ec() const;

    u32 m_last_key_state_time;
    char m_out_str[EDIT_BUF_SIZE];
    float m_dx_cur{};
    size_t m_visibleStart{};
    CGameFont* m_layoutFont{};
    float m_layoutWidth{}, m_layoutHeight{}, m_layoutScale{};
    bool m_layoutMasked{};

    UIEditPaint::Palette m_paint;
    bool m_bInputFocus{};
    bool m_force_update;
    bool m_read_mode;

    CUICustomEdit* m_next_focus_capturer;
};
