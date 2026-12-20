#pragma once
#include "ui_defs.h"
#include "xrCommon/xr_map.h"
#include <array>
#include <tuple>

class CGameFont;
class CUIWindow;
class CUIStaticItem;
class CUILines;

namespace UITheme
{
enum Part : u8
{
    Caption, Background, Frame, Icon, Caret, Selection, Row, RowText, Popup, Up, Down, Track, Thumb,
    Rail, Decrement, Increment, Fill, Minimum, Middle, Maximum, Less, More,
    PartCount, Column = 64, NoPart = 255
};
inline constexpr pcstr PartNames[] = {
    "caption", "bg", "frame", "icon", "caret", "selection", "row", "row_text", "popup", "up", "down", "track", "thumb",
    "rail", "decrement", "increment", "fill", "minimum", "middle", "maximum", "less", "more"
};
static_assert(std::size(PartNames) == PartCount);

inline Part ParsePart(const xr_string& name)
{
    for (u8 i = 0; i < PartCount; ++i)
        if (name == PartNames[i])
            return Part(i);
    if (name.size() > 7 && name.size() <= 10 && name.compare(0, 7, "column_") == 0 && name[7] != '0')
    {
        unsigned index = 0;
        for (size_t i = 7; i < name.size(); ++i)
        {
            if (name[i] < '0' || name[i] > '9')
                return NoPart;
            index = index * 10 + (name[i] - '0');
        }
        if (index && index <= 128)
            return Part(Column + index - 1);
    }
    return NoPart;
}
enum Field : u8 { RGB = 1, Alpha = 2, Font = 4, Texture = 8 };
enum State : u8 { Selected = 1, Focus = 2, Hover = 4, Pressed = 8, Disabled = 16 };

inline u8 StateMask(bool selected, bool focused, bool hover, bool pressed, bool disabled)
{
    return (selected ? Selected : 0) | (disabled ? Disabled :
        (focused ? Focus : 0) | (hover ? Hover : 0) | (pressed ? Pressed : 0));
}

struct Paint
{
    u8 fields{}, cancelled{};
    u32 rgb{};
    u8 alpha{255};
    xr_string fontTemplate, texture;
    CGameFont* font{}; // borrowed from the current UI font manager
    u32 Color(u32 base) const
    {
        const u32 opacity = ((base >> 24) * alpha + 127) / 255;
        return (opacity << 24) | ((fields & RGB) ? rgb : (base & 0xffffff));
    }
};

using States = xr_map<u8, Paint>;
struct Element
{
    xr_map<Part, States> parts;
    float barWidth{};
    States& operator[](Part part) { return parts[part]; }
    const States& operator[](Part part) const
    {
        static const States empty;
        const auto it = parts.find(part);
        return it == parts.end() ? empty : it->second;
    }
};
using Key = std::tuple<xr_string, xr_string, xr_string>; // window, context, element
using Sheet = xr_map<Key, Element>;
struct Binding;
struct Visual
{
    const Paint* paint{};
    CUIStaticItem* image{};
    const ui_shader* shaders{};
    const Frect* rects{};

    bool textureOnly{};
    u32 Color(u32 base) const { return paint && !textureOnly ? paint->Color(base) : base; }
};
XRUICORE_API Visual View(const Binding* binding);
XRUICORE_API const Paint& Style(const Binding* binding, Part part);
void Link(CUIWindow& owner, CUIWindow& node, Part visual, Part text = NoPart, bool inheritState = false);
void AutoBind(CUIWindow& node, pcstr kind);
void Detach(CUIWindow& node);

struct Parts
{
    static bool Supports(CUIWindow& node);
    static void Connect(CUIWindow& node, const Element& style);
    static void Resize(CUIWindow& node, float width);
    static CUILines* Lines(CUIWindow& node);
    static bool (*SelectionState(CUIWindow& node))(CUIWindow&);
    static const bool* InputFocus(CUIWindow& node);
};
void DrawBackground(CUIWindow& child, Binding* parent);
XRUICORE_API void Select(CUIWindow& node, bool selected);

XRUICORE_API void Publish(Sheet&& sheet, pcstr provider, u32 content);
XRUICORE_API void Clear();
XRUICORE_API void Bind(CUIWindow& node, pcstr window, pcstr context, pcstr element);
// Keep the factory result (including optional XML nodes) and its concrete type.
template <typename T>
T* Named(T* node, pcstr window, pcstr element, pcstr context = "")
{
    if (node)
        Bind(*node, window, context, element);
    return node;
}
XRUICORE_API void Unbind(CUIWindow& node);
XRUICORE_API bool SetLocal(CUIWindow& node, Element&& style);
XRUICORE_API void ClearLocal(CUIWindow& node);
XRUICORE_API void Trace(CUIWindow& node);
XRUICORE_API void Warn(pcstr key, pcstr reason);
void ResetResources();
void Forget(CUIWindow& node);
void Update(Binding& binding);
} // namespace UITheme
