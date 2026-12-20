#include "pch.hpp"
#include "UITheme.h"
#include "UIProgressBar.h"

#include "xrEngine/editor_helper.h"

CUIProgressBar::CUIProgressBar()
    : CUIWindow("CUIProgressBar"), m_UIProgressItem("Progress"), m_UIBackgroundItem("Background")
{
    Enable(false);

    AttachChild(&m_UIBackgroundItem);
    AttachChild(&m_UIProgressItem);
}

void CUIProgressBar::InitProgressBar(Fvector2 pos, Fvector2 size, EOrientMode mode)
{
    m_orient_mode = mode;
    SetWndPos(pos);
    SetWndSize(size);
    UpdateProgressBar();
}

float CUIProgressBar::Fraction() const
{
    if (m_MaxPos <= m_MinPos)
        return 0.f;
    float value = (m_ProgressPos.x - m_MinPos) / (m_MaxPos - m_MinPos);
    clamp(value, 0.f, 1.f);
    return value;
}

u32 CUIProgressBar::FillColor(u32 base) const
{
    using namespace UITheme;
    // The longer segment of a comparison always keeps its own semantic color.
    if (m_comparison != Comparison::None)
    {
        const Part part = m_comparison == Comparison::Lower ? Less : More;
        return m_allowThemeColors ? Style(themeBinding, part).Color(m_comparisonColor) : m_comparisonColor;
    }
    if (!m_allowThemeColors || !themeBinding)
        return base;

    const auto& fill = Style(themeBinding, Fill);
    const auto& low = Style(themeBinding, Minimum);
    const auto& mid = Style(themeBinding, Middle);
    const auto& high = Style(themeBinding, Maximum);
    constexpr u8 colorFields = RGB | Alpha;
    if (!((low.fields | mid.fields | high.fields) & colorFields))
        return fill.Color(base);

    const Fcolor first = low.Color(fill.Color(m_bUseColor ? m_minColor.get() : base));
    const Fcolor last = high.Color(fill.Color(m_bUseColor ? m_maxColor.get() : base));
    Fcolor color;
    if (mid.fields & colorFields || m_bUseMiddleColor)
    {
        Fcolor center;
        center.lerp(first, last, 0.5f);
        const Fcolor middle = mid.Color(m_bUseColor && m_bUseMiddleColor ? fill.Color(m_middleColor.get()) : center.get());
        color.lerp(first, middle, last, Fraction());
    }
    else
        color.lerp(first, last, Fraction());
    return color.get();
}

void CUIProgressBar::UpdateProgressBar()
{
    const float fCurrentLength = Fraction();

    switch (m_orient_mode)
    {
    case om_horz:
    case om_back:
    case om_fromcenter:
        m_CurrentLength = GetWidth() * fCurrentLength;
        break;
    case om_vert:
    case om_down:
    case om_vfromcenter:
        m_CurrentLength = GetHeight() * fCurrentLength;
        break;
    default:
        m_CurrentLength = 0.0f;
    }

    if (m_bUseColor)
    {
        if (m_bUseGradient)
        {
            Fcolor curr;
            if (m_bUseMiddleColor)
                curr.lerp(m_minColor, m_middleColor, m_maxColor, fCurrentLength);
            else
                curr.lerp(m_minColor, m_maxColor, fCurrentLength);
            m_UIProgressItem.SetTextureColor(curr.get());
        }
        else
            m_UIProgressItem.SetTextureColor(m_maxColor.get());
    }
}

void CUIProgressBar::SetProgressPos(float pos)
{
    m_ProgressPos.y = pos;
    clamp(m_ProgressPos.y, m_MinPos, m_MaxPos);
    UpdateProgressBar();
}

void CUIProgressBar::ForceSetProgressPos(float pos)
{
    clamp(pos, m_MinPos, m_MaxPos);
    m_ProgressPos = { pos, pos };
    UpdateProgressBar();
}

float _sign(const float& v) { return (v > 0.0f) ? +1.0f : -1.0f; }
void CUIProgressBar::Update()
{
    inherited::Update();
    if (!fsimilar(m_ProgressPos.x, m_ProgressPos.y))
    {
        if (m_MaxPos <= m_MinPos)
            return;
        float _diff = m_ProgressPos.y - m_ProgressPos.x;

        float _length = (m_MaxPos - m_MinPos);
        float _val = _length * (1.0f - m_inertion) * Device.fTimeDelta / Device.time_factor();

        _val = _min(_abs(_val), _abs(_diff));
        _val *= _sign(_diff);
        m_ProgressPos.x += _val;
        UpdateProgressBar();
    }
}

void CUIProgressBar::Draw()
{
    Frect rect;
    GetAbsoluteRect(rect);

    if (IsShownBackground())
    {
        UI().PushScissor(rect);
        m_UIBackgroundItem.Draw();
        UI().PopScissor();
    }

    Frect progress_rect;

    switch (m_orient_mode)
    {
    case om_horz: progress_rect.set(0, 0, m_CurrentLength, GetHeight()); break;
    case om_vert: progress_rect.set(0, GetHeight() - m_CurrentLength, GetWidth(), GetHeight()); break;
    case om_back: progress_rect.set(GetWidth() - m_CurrentLength, 0, GetWidth(), GetHeight()); break;
    case om_down: progress_rect.set(0, 0, GetWidth(), m_CurrentLength); break;
    case om_fromcenter:
    {
        const float center = GetWidth() / 2.f;
        progress_rect.set(center - m_CurrentLength * 0.5f, 0, center + m_CurrentLength * 0.5f, GetHeight());
        break;
    }
    case om_vfromcenter:
    {
        const float center = GetHeight() / 2.f;
        progress_rect.set(0, center - m_CurrentLength * 0.5f, GetWidth(), center + m_CurrentLength * 0.5f);
        break;
    }
    default: NODEFAULT; break;
    }

    if (m_CurrentLength > 0)
    {
        Fvector2 pos = m_UIProgressItem.GetWndPos();
        progress_rect.add(rect.left + pos.x, rect.top + pos.y);

        UI().PushScissor(progress_rect);
        const u32 original = m_UIProgressItem.GetTextureColor();
        m_UIProgressItem.SetTextureColor(FillColor(original));
        m_UIProgressItem.Draw();
        m_UIProgressItem.SetTextureColor(original);
        UI().PopScissor();
    }
}

void CUIProgressBar::FillDebugInfo()
{
#ifndef MASTER_GOLD
    CUIWindow::FillDebugInfo();

    if (!ImGui::CollapsingHeader(CUIProgressBar::GetDebugType()))
        return;

    ImGui::DragFloat2("Position (current vs destination)", reinterpret_cast<float*>(&m_ProgressPos));
    ImGui::DragFloat("Current length", &m_CurrentLength);

    bool update{};
    update |= ImGui::DragFloat("Min position", &m_MinPos);
    update |= ImGui::DragFloat("Max position", &m_MaxPos);
    update |= ImGui::DragFloat("Inertion", &m_inertion);
    ImGui::Separator();

    constexpr pcstr styles[om_count] =
    {
        "Horizontal (left to right)",
        "Vertical (bottom to top)",
        "Horizontal (right to left)",
        "Vertical (top to bottom)",
        "Horizontal (from center to sides)",
        "Vertical (from center to sides)",
    };
    update |= xray::imgui::Selector("Mode", m_orient_mode, styles, om_count);

    update |= ImGui::Button("Update");

    bool v = IsShownBackground();
    if (ImGui::Checkbox("Background", &v))
        ShowBackground(v);

    v = m_bUseColor;
    if (ImGui::Checkbox("Color", &v))
    {
        m_bUseColor = v;
        update |= true;
    }

    v = m_bUseMiddleColor;
    if (ImGui::Checkbox("Middle color", &v))
    {
        m_bUseMiddleColor = v;
        update |= true;
    }

    v = m_bUseGradient;
    if (ImGui::Checkbox("Gradient", &v))
    {
        m_bUseGradient = v;
        update |= true;
    }

    ImGui::Separator();

    update |= ImGui::ColorEdit4("Min color", reinterpret_cast<float*>(&m_minColor));
    update |= ImGui::ColorEdit4("Middle color", reinterpret_cast<float*>(&m_middleColor));
    update |= ImGui::ColorEdit4("Max color", reinterpret_cast<float*>(&m_maxColor));

    if (update)
        UpdateProgressBar();
#endif
}
