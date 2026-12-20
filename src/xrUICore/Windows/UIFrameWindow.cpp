#include "pch.hpp"

#include "UIFrameWindow.h"
#include "UITheme.h"
#include <cmath>

#include "Static/UIStatic.h"
#include "XML/UITextureMaster.h"

void draw_rect(Fvector2 LTp, Fvector2 RBp, Fvector2 LTt, Fvector2 RBt, u32 clr, Fvector2 const& ts);

CUIFrameWindow::CUIFrameWindow(pcstr window_name)
    : CUIWindow(window_name),
      m_bTextureVisible(false),
      m_texture_color(color_argb(255, 255, 255, 255)) {}

void CUIFrameWindow::SetWndSize(const Fvector2& sz)
{
    Fvector2 size = sz;
    Fvector2 size_test = sz;
    UI().ClientToScreenScaled(size_test);

    if (m_bTextureVisible)
    { // fit to min size
        Fvector2 min_size;
        min_size.x = m_tex_rect[fmLT].width() + m_tex_rect[fmRT].width();
        min_size.y = m_tex_rect[fmLT].height() + m_tex_rect[fmLB].height();

        if (size_test.x < min_size.x)
        {
            UI().ClientToScreenScaledWidth(min_size.x);
            size.x = min_size.x;
        }
        if (size_test.y < min_size.y)
        {
            UI().ClientToScreenScaledHeight(min_size.y);
            size.y = min_size.y;
        }
    }

    inherited::SetWndSize(size);
}

bool CUIFrameWindow::InitTextureEx(pcstr texture, pcstr shader, bool fatal /*= true*/)
{
    string256 buf;

    const bool back_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_back"), shader, m_shader, m_tex_rect[fmBK]);
    const bool left_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_l"), shader, m_shader, m_tex_rect[fmL]);
    const bool right_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_r"), shader, m_shader, m_tex_rect[fmR]);
    const bool top_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_t"), shader, m_shader, m_tex_rect[fmT]);
    const bool bottom_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_b"), shader, m_shader, m_tex_rect[fmB]);

    const bool leftTop_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_lt"), shader, m_shader, m_tex_rect[fmLT]);
    const bool rightBottom_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_rb"), shader, m_shader, m_tex_rect[fmRB]);
    const bool rightTop_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_rt"), shader, m_shader, m_tex_rect[fmRT]);
    const bool leftBottom_exist = CUITextureMaster::InitTexture(strconcat(sizeof(buf), buf, texture, "_lb"), shader, m_shader, m_tex_rect[fmLB]);

    bool failed = false;

    if (fatal)
    {
        R_ASSERT2(back_exist, texture);
        R_ASSERT2(left_exist, texture);
        R_ASSERT2(right_exist, texture);
        R_ASSERT2(top_exist, texture);
        R_ASSERT2(bottom_exist, texture);

        R_ASSERT2(leftTop_exist, texture);
        R_ASSERT2(rightBottom_exist, texture);
        R_ASSERT2(rightTop_exist, texture);
        R_ASSERT2(leftBottom_exist, texture);
    }
    /*else*/ // Always set failed flag to be able to play in debug
    {
        failed |= !back_exist;
        failed |= !left_exist;
        failed |= !right_exist;
        failed |= !top_exist;
        failed |= !bottom_exist;

        failed |= !leftTop_exist;
        failed |= !rightBottom_exist;
        failed |= !rightTop_exist;
        failed |= !leftBottom_exist;
    }

    const bool LT_and_T_are_similar_by_height = fsimilar(m_tex_rect[fmLT].height(), m_tex_rect[fmT].height());
    const bool LT_and_RT_are_similar_by_height = fsimilar(m_tex_rect[fmLT].height(), m_tex_rect[fmRT].height());

    //const bool L_and_BK_are_similar_by_height = fsimilar(m_tex_rect[fmL].height(), m_tex_rect[fmBK].height());
    const bool L_and_R_are_similar_by_height = fsimilar(m_tex_rect[fmL].height(), m_tex_rect[fmR].height());

    const bool LB_and_B_are_similar_by_height = fsimilar(m_tex_rect[fmLB].height(), m_tex_rect[fmB].height());
    const bool LB_and_RB_are_similar_by_height = fsimilar(m_tex_rect[fmLB].height(), m_tex_rect[fmRB].height());

    const bool LT_and_L_are_similar_by_width = fsimilar(m_tex_rect[fmLT].width(), m_tex_rect[fmL].width());
    const bool LT_and_LB_are_similar_by_width = fsimilar(m_tex_rect[fmLT].width(), m_tex_rect[fmLB].width());

    //const bool T_and_BK_are_similar_by_width = fsimilar(m_tex_rect[fmT].width(), m_tex_rect[fmBK].width());
    const bool T_and_B_are_similar_by_width = fsimilar(m_tex_rect[fmT].width(), m_tex_rect[fmB].width());

    const bool RT_and_R_are_similar_by_width = fsimilar(m_tex_rect[fmRT].width(), m_tex_rect[fmR].width());
    const bool RT_and_RB_are_similar_by_width = fsimilar(m_tex_rect[fmRT].width(), m_tex_rect[fmRB].width());

    if (fatal)
    {
        R_ASSERT2(LT_and_T_are_similar_by_height, texture);
        R_ASSERT2(LT_and_RT_are_similar_by_height, texture);

        //R_ASSERT2(L_and_BK_are_similar_by_height, texture);
        R_ASSERT2(L_and_R_are_similar_by_height, texture);

        R_ASSERT2(LB_and_B_are_similar_by_height, texture);
        R_ASSERT2(LB_and_RB_are_similar_by_height, texture);

        R_ASSERT2(LT_and_L_are_similar_by_width, texture);
        R_ASSERT2(LT_and_LB_are_similar_by_width, texture);

        //R_ASSERT2(T_and_BK_are_similar_by_width, texture);
        R_ASSERT2(T_and_B_are_similar_by_width, texture);

        R_ASSERT2(RT_and_R_are_similar_by_width, texture);
        R_ASSERT2(RT_and_RB_are_similar_by_width, texture);
    }
    else
    {
        if (!LT_and_T_are_similar_by_height && leftTop_exist && top_exist)
            Msg("! textures %s_lt and %s_t are not similar by height", texture, texture);
        if (!LT_and_RT_are_similar_by_height && leftTop_exist && rightTop_exist)
            Msg("! textures %s_lt and %s_rt are not similar by height", texture, texture);

        if (!L_and_R_are_similar_by_height && left_exist && right_exist)
            Msg("! textures %s_l and %s_r are not similar by height", texture, texture);

        if (!LB_and_B_are_similar_by_height && leftBottom_exist && bottom_exist)
            Msg("! textures %s_lb and %s_b are not similar by height", texture, texture);
        if (!LB_and_RB_are_similar_by_height && leftBottom_exist && rightBottom_exist)
            Msg("! textures %s_lb and %s_rb are not similar by height", texture, texture);

        if (!LT_and_L_are_similar_by_width && leftTop_exist && left_exist)
            Msg("! textures %s_lt and %s_l are not similar by width", texture, texture);
        if (!LT_and_LB_are_similar_by_width && leftTop_exist && leftBottom_exist)
            Msg("! textures %s_lt and %s_lb are not similar by width", texture, texture);

        if (!T_and_B_are_similar_by_width && top_exist && bottom_exist)
            Msg("! textures %s_t and %s_b are not similar by width", texture, texture);

        if (!RT_and_R_are_similar_by_width && rightTop_exist && right_exist)
            Msg("! textures %s_rt and %s_r are not similar by width", texture, texture);
        if (!RT_and_RB_are_similar_by_width && rightTop_exist && rightBottom_exist)
            Msg("! textures %s_rt and %s_rb are not similar by width", texture, texture);
    }

    m_bTextureVisible = !failed;
    return !failed;
}

bool CUIFrameWindow::InitTexture(pcstr texture, bool fatal)
{
    return InitTextureEx(texture, "hud" DELIMITER "default", fatal);
}

void CUIFrameWindow::Draw()
{
    if (m_bTextureVisible)
        DrawElements();

    inherited::Draw();
}

CUIStatic* CUIFrameWindow::GetTitleText(bool create_on_demand /*= false*/)
{
    if (create_on_demand && !m_title_text)
    {
        m_title_text = xr_new<CUIStatic>("title");
        m_title_text->SetAutoDelete(true);
        AttachChild(m_title_text);
    }
    return m_title_text;
}


// Small theme tiles on a large window can exceed the dynamic vertex stream.
// Bound every lock, including after a resolution change or a window resize.
static constexpr u32 MaxFrameTiles = 8192;

void CUIFrameWindow::DrawElements()
{
    const auto visual = UITheme::View(themeBinding);
    const auto* parts = visual.rects ? visual.rects : m_tex_rect;
    const auto& shader = visual.shaders ? visual.shaders[0] : m_shader;
    const u32 color = visual.Color(m_texture_color);
    GEnv.UIRender->SetShader(*shader);
    // 50r-slow-disk-async-textures.md: the texture is still being read (a slow disk) - not drawn this frame
    if (shader->BaseTexturePending())
        return;

    Fvector2 ts{};
    shader->GetBaseTextureResolution(ts);

    Frect rect;
    GetAbsoluteRect(rect);
    UI().ClientToScreenScaled(rect.lt);
    UI().ClientToScreenScaled(rect.rb);

    Fvector2 back_len = {0.0f, 0.0f};
    back_len.x = rect.width() - parts[fmLT].width() - parts[fmRT].width();
    back_len.y = rect.height() - parts[fmLT].height() - parts[fmRB].height();
    // Estimate the first batch. Count actual tiles as well, since the float
    // loop can round a partial last tile differently from the estimate.
    float tiles = 4.f;
    if (back_len.x > 0.f)
        tiles += 2.f * std::ceil(back_len.x / parts[fmT].width());
    if (back_len.y > 0.f)
        tiles += 2.f * std::ceil(back_len.y / parts[fmL].height());
    if (back_len.x > 0.f && back_len.y > 0.f)
        tiles += std::ceil(back_len.x / parts[fmBK].width()) * std::ceil(back_len.y / parts[fmBK].height());

    const u32 first = tiles < MaxFrameTiles ? u32(tiles) : MaxFrameTiles;
    u32 remaining = first - 4; // four corners below
    GEnv.UIRender->StartPrimitive(6 * first, IUIRender::ptTriList, UI().m_currentPointType);

    Fvector2 LTt, RBt;
    Fvector2 LTp, RBp;

    Frect tmp = rect;
    get_points(parts, tmp, fmLT, LTp, RBp, LTt, RBt);
    draw_rect(LTp, RBp, LTt, RBt, color, ts);

    tmp.lt.x = rect.lt.x;
    tmp.lt.y = rect.rb.y - parts[fmLB].height();
    get_points(parts, tmp, fmLB, LTp, RBp, LTt, RBt);
    draw_rect(LTp, RBp, LTt, RBt, color, ts);

    tmp.lt.x = rect.rb.x - parts[fmRT].width();
    tmp.lt.y = rect.lt.y;
    ;
    get_points(parts, tmp, fmRT, LTp, RBp, LTt, RBt);
    draw_rect(LTp, RBp, LTt, RBt, color, ts);

    tmp.lt.x = rect.rb.x - parts[fmRB].width();
    tmp.lt.y = rect.rb.y - parts[fmRB].height();
    get_points(parts, tmp, fmRB, LTp, RBp, LTt, RBt);
    draw_rect(LTp, RBp, LTt, RBt, color, ts);

    if (back_len.x > 0.0f)
    {
        tmp.lt = rect.lt;
        tmp.lt.x += parts[fmLT].width();
        tmp.rb.x = rect.rb.x - parts[fmRT].width();
        tmp.rb.y = rect.lt.y + parts[fmT].height();
        draw_tile_line(parts, color, tmp, fmT, true, ts, remaining);

        tmp.lt.x = rect.lt.x + parts[fmLT].width();
        tmp.lt.y = rect.rb.y - parts[fmB].height();
        tmp.rb.x = rect.rb.x - parts[fmRT].width();
        tmp.rb.y = rect.rb.y;
        draw_tile_line(parts, color, tmp, fmB, true, ts, remaining);
    }

    if (back_len.y > 0.0f)
    {
        tmp.lt = rect.lt;
        tmp.lt.y += parts[fmLT].height();
        tmp.rb.x = rect.lt.x + parts[fmL].width();
        tmp.rb.y = rect.rb.y - parts[fmLB].height();
        draw_tile_line(parts, color, tmp, fmL, false, ts, remaining);

        tmp.lt.x = rect.rb.x - parts[fmR].width();
        tmp.lt.y = rect.lt.y + parts[fmRT].height();
        ;
        tmp.rb.x = rect.rb.x;
        tmp.rb.y = rect.rb.y - parts[fmRB].height();
        draw_tile_line(parts, color, tmp, fmR, false, ts, remaining);
    }

    if (back_len.x > 0.0f && back_len.y > 0.0f)
    {
        tmp.lt.x = rect.lt.x + parts[fmLT].width();
        tmp.lt.y = rect.lt.y + parts[fmLT].height();
        tmp.rb.x = rect.rb.x - parts[fmRB].width();
        tmp.rb.y = rect.rb.y - parts[fmRB].height();
        draw_tile_rect(parts, color, tmp, fmBK, ts, remaining);
    }

    GEnv.UIRender->FlushPrimitive();
}

bool CUIFrameWindow::get_points(const Frect* parts, Frect const& r, int i, Fvector2& LTp, Fvector2& RBp, Fvector2& LTt, Fvector2& RBt)
{
    LTt = parts[i].lt;
    RBt = parts[i].rb;

    LTp = r.lt;
    RBp = r.lt;
    RBp.x += parts[i].width();
    RBp.y += parts[i].height();

    float rem_x = r.width() - parts[i].width();
    float rem_y = r.height() - parts[i].height();
    if (rem_x < 0.0f)
    {
        RBt.x += rem_x;
        RBp.x += rem_x;
    }
    if (rem_y < 0.0f)
    {
        RBt.y += rem_y;
        RBp.y += rem_y;
    }

    return true;
}

void CUIFrameWindow::draw_tile_line(const Frect* parts, u32 color, Frect rect, int i, bool b_horz, Fvector2 const& ts, u32& remaining)
{
    Fvector2 LTt, RBt;
    Fvector2 LTp, RBp;

    float& cursor = b_horz ? rect.lt.x : rect.lt.y;
    const float end = b_horz ? rect.rb.x : rect.rb.y;
    while (cursor + EPS_L < end)
    {
        get_points(parts, rect, i, LTp, RBp, LTt, RBt);
        const float next = b_horz ? RBp.x : RBp.y;
        if (!(next > cursor))
            break;
        cursor = next;
        if (!remaining)
        {
            GEnv.UIRender->FlushPrimitive();
            GEnv.UIRender->StartPrimitive(6 * MaxFrameTiles, IUIRender::ptTriList, UI().m_currentPointType);
            remaining = MaxFrameTiles;
        }
        --remaining;
        draw_rect(LTp, RBp, LTt, RBt, color, ts);
    }
}

void CUIFrameWindow::draw_tile_rect(const Frect* parts, u32 color, Frect rect, int i, Fvector2 const& ts, u32& remaining)
{
    Frect tmp = rect;
    while (rect.lt.x + EPS_L < rect.rb.x)
    {
        draw_tile_line(parts, color, rect, i, false, ts, remaining);
        const float next = rect.lt.x + parts[i].width();
        if (!(next > rect.lt.x))
            break;
        rect.lt.x = _min(next, tmp.rb.x);
    }
}
