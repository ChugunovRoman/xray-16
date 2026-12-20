#include "pch.hpp"
#include "UITheme.h"
#include "UIProgressShape.h"
#include "Include/xrRender/UIShader.h"
#include "Include/xrRender/UIRender.h"

CUIProgressShape::CUIProgressShape() : CUIStatic("CUIProgressShape") {}

void CUIProgressShape::SetPos(float pos)
{
    m_stage = pos;
    clamp(m_stage, 0.f, 1.f);
}
void CUIProgressShape::SetPos(int pos, int max)
{
    SetPos(max > 0 ? float(pos) / float(max) : 0.f);
    if (m_bText)
    {
        CUIStatic* origin = m_pTexture ? m_pTexture : this;
        string256 buff;
        origin->SetText(xr_itoa(pos, buff, 10));
    }
}

void CUIProgressShape::SetTextVisible(bool b) { m_bText = b; }
static void make_rot_tex(Fvector2& pt, const Frect& rect, float sin_a, float cos_a)
{
    pt.x = -rect.width() * 0.5f * sin_a;
    pt.y = -rect.height() * 0.5f * cos_a;
}

float calc_color(u32 idx, u32 total, float stage, float max_stage, bool blend)
{
    if (!total || max_stage <= 0.f || stage <= 0.f)
        return 0.f;
    if (stage >= max_stage)
        return 1.f;
    float kk = (stage / max_stage) * (float(total + 1));
    if (blend)
    {
        return (1 / (exp((float(idx) - kk) * 0.9f) + 1.0f));
    }

    if ((float)idx < kk)
    {
        return 1.0f;
    }
    return 0.0f;
}

void CUIProgressShape::Draw()
{
    if (m_pBackground)
        m_pBackground->Draw();

    CUIStatic* origin = m_pTexture ? m_pTexture : this;

    if (m_bText)
    {
        origin->DrawText();
    }

    if (!m_sectorCount || m_stage <= 0.f)
        return;

    const auto& paint = UITheme::Style(themeBinding, UITheme::Fill);
    auto* image = (paint.fields & UITheme::Texture) ? UITheme::View(themeBinding).image : nullptr;
    auto& item = image ? *image : origin->GetUIStaticItem();
    auto& shader = item.GetShader();
    GEnv.UIRender->SetShader(*shader);
    if (shader->BaseTexturePending())
        return;

    Fvector2 tsize{};
    shader->GetBaseTextureResolution(tsize);
    if (tsize.x <= 0.f || tsize.y <= 0.f)
        return;

    GEnv.UIRender->StartPrimitive(m_sectorCount * 3, IUIRender::ptTriList, UI().m_currentPointType);

    Frect pos_rect;
    origin->GetAbsoluteRect(pos_rect);
    UI().ClientToScreenScaled(pos_rect.lt, pos_rect.x1, pos_rect.y1);
    UI().ClientToScreenScaled(pos_rect.rb, pos_rect.x2, pos_rect.y2);

    Fvector2 center_pos;
    pos_rect.getcenter(center_pos);

    Frect tex_rect;
    if (item.uFlags.test(CUIStaticItem::flValidTextureRect))
        tex_rect = item.GetTextureRect();
    else
        tex_rect.set(0.f, 0.f, tsize.x, tsize.y);

    tex_rect.lt.x /= tsize.x;
    tex_rect.lt.y /= tsize.y;
    tex_rect.rb.x /= tsize.x;
    tex_rect.rb.y /= tsize.y;

    Fvector2 center_tex;
    tex_rect.getcenter(center_tex);

    float curr_angle = m_angle_begin;
    float sin_a = _sin(curr_angle);
    float cos_a = _cos(curr_angle);
    Fvector2 prev_pos_pt, prev_tex_pt;
    make_rot_tex(prev_pos_pt, pos_rect, sin_a, cos_a);
    make_rot_tex(prev_tex_pt, tex_rect, sin_a, cos_a);

    float angle_range = PI_MUL_2;
    if (m_bClockwise)
    {
        angle_range = -abs(m_angle_end - m_angle_begin);
    }
    else
    {
        angle_range = abs(m_angle_end - m_angle_begin);
    }

    for (u32 i = 0; i < m_sectorCount; ++i)
    {
        const float opacity = calc_color(i + 1, m_sectorCount, m_stage, 1.0f, m_blend);
        const u32 base = color_argb_f(opacity, 1.0f, 1.0f, 1.0f);
        const u32 color = m_allowThemeColors ? paint.Color(base) : base;

        GEnv.UIRender->PushPoint(center_pos.x, center_pos.y, 0, color, center_tex.x, center_tex.y);

        Fvector2 tp;
        tp.set(prev_pos_pt);
        tp.add(center_pos);

        Fvector2 tx;
        tx.set(prev_tex_pt);
        tx.add(center_tex);

        Fvector2 tp1;
        Fvector2 tx1;
        tp1.set(tp);
        tx1.set(tx);

        curr_angle += angle_range / float(m_sectorCount);

        sin_a = _sin(curr_angle);
        cos_a = _cos(curr_angle);

        make_rot_tex(prev_pos_pt, pos_rect, sin_a, cos_a);
        make_rot_tex(prev_tex_pt, tex_rect, sin_a, cos_a);

        tp.set(prev_pos_pt);
        tp.add(center_pos);

        tx.set(prev_tex_pt);
        tx.add(center_tex);

        if (m_bClockwise)
        {
            GEnv.UIRender->PushPoint(tp1.x, tp1.y, 0, color, tx1.x, tx1.y);
            GEnv.UIRender->PushPoint(tp.x, tp.y, 0, color, tx.x, tx.y);
        }
        else
        {
            GEnv.UIRender->PushPoint(tp.x, tp.y, 0, color, tx.x, tx.y);
            GEnv.UIRender->PushPoint(tp1.x, tp1.y, 0, color, tx1.x, tx1.y);
        }
    }

    GEnv.UIRender->FlushPrimitive();
}
