#pragma once
#include <algorithm>
#include <cstring>
#include "xrUICore/UITheme.h"
#include "xrUICore/Static/UIStaticItem.h"
#include "xrUICore/XML/UITextureMaster.h"
#include "xrCore/Text/Utf8Utils.hpp"
#include "xrEngine/GameFont.h"

namespace UIEditPaint
{
// Editor offsets are UTF-8 byte positions. Measure the same glyphs that
// CUILines draws, including the masked password and proportional fonts.
inline float Width(CGameFont& font, pcstr start, size_t bytes, bool password)
{
    xr_string part(start, bytes);
    if (password)
        part.assign(XRay::Utf8::LengthCodepoints(part.c_str()), '*');
    return font.SizeOf_(part.c_str());
}

struct Slice
{
    size_t start{}, length{};
    float cursor{};
};

inline Slice Visible(CGameFont& font, pcstr value, size_t cursor, size_t limit, float width, bool password)
{
    Slice result;
    cursor = std::min(cursor, std::strlen(value));
    const auto fits = [&](size_t from, size_t to)
    {
        if (to - from > limit)
            return false;
        float pixels = Width(font, value + from, to - from, password);
        UI().ClientToScreenScaledWidth(pixels);
        return pixels <= width;
    };
    while (result.start < cursor && !fits(result.start, cursor))
        result.start = XRay::Utf8::Next(value + result.start) - value;
    result.cursor = Width(font, value + result.start, cursor - result.start, password);
    size_t end = cursor;
    while (value[end])
    {
        const size_t next = XRay::Utf8::Next(value + end) - value;
        if (next - result.start > limit || (!fits(result.start, next) && end != result.start))
            break;
        end = next;
    }
    result.length = end - result.start;
    return result;
}

struct FontState
{
    CGameFont& font;
    u32 color;
    CGameFont::EAligment alignment;
    explicit FontState(CGameFont& f) : font(f), color(f.GetColor()), alignment(f.GetAlignment()) {}
    ~FontState()
    {
        font.SetColor(color);
        font.SetAligment(alignment);
    }
};

struct Palette
{
    CUIStaticItem selection;
    bool ready{}, customCaret{};
    u32 caret{0xffffffff}, highlight{0x804d91c6};

    void Prepare()
    {
        if (ready)
            return;
        constexpr pcstr white = "ui\\gw_survival_v2\\white";
        if (CUITextureMaster::CanUseTexture(white, "image"))
        {
            CUITextureMaster::InitTexture(white, &selection);
            ready = true;
        }
    }

    void Range(CGameFont& font, pcstr value, size_t begin, size_t count, size_t first, size_t last,
        float x, float y, float height, u32 color, bool password)
    {
        first = std::max(first, begin);
        last = std::min(last, begin + count);
        if (!ready || first >= last || !(color >> 24))
            return;
        float left = Width(font, value + begin, first - begin, password);
        float right = Width(font, value + begin, last - begin, password);
        UI().ClientToScreenScaledWidth(left);
        UI().ClientToScreenScaledWidth(right);
        if (right <= left)
            return;
        selection.SetTextureColor(color);
        selection.SetPos(x + left, y);
        selection.SetSize(Fvector2().set(right - left, height));
        selection.Render();
    }
};
} // namespace UIEditPaint
