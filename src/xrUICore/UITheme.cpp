#include "pch.hpp"
#include "UITheme.h"
#include <cstdio>
#include "Static/UIStatic.h"
#include "Buttons/UI3tButton.h"
#include "TabControl/UITabButton.h"
#include "ListWnd/UIListItem.h"
#include "Windows/UIFrameWindow.h"
#include "XML/UITextureMaster.h"
#include "XML/UIXmlInitBase.h"
#include "XML/xrUIXmlParser.h"
#include "xrEngine/GameFont.h"

namespace UITheme
{
// The registry stores IDs only. A binding prepares its materials once for
// the actual kind/orientation of its owner. XML shaders and UVs stay intact.
struct Material
{
    CUIStaticItem image;
    xr_vector<ui_shader> shaders;
    Frect rects[9]{};

    void Load(const xr_string& id, bool frame, bool line)
    {
        if (!frame && !line)
        {
            CUITextureMaster::InitTexture(id.c_str(), &image);
            return;
        }
        // Same order as EFramePart and RectSegment.
        constexpr pcstr nine[] = { "_back", "_l", "_r", "_t", "_b", "_lt", "_rb", "_rt", "_lb" };
        constexpr pcstr three[] = { "_b", "_back", "_e" };
        shaders.resize(frame ? 1 : 3);
        for (int i = 0; i < (frame ? 9 : 3); ++i)
            CUITextureMaster::InitTexture((id + (frame ? nine[i] : three[i])).c_str(),
                "hud" DELIMITER "default", shaders[frame ? 0 : i], rects[i]);
    }
};

struct Binding
{
    CUIWindow* node{};
    CUIStatic* label{};
    CUIButton* button{};
    bool toggle{}, selected{}, textApplied{};
    CUILines* lines{};
    const bool* inputFocus{};
    bool (*selectionState)(CUIWindow&){};
    Binding* owner{};
    xr_set<Binding*> children;
    Part visualPart{NoPart}, textPart{Caption};
    bool inheritState{};
    xr_map<xr_string, Material> materials;
    xr_vector<Visual> visuals;
    Key key;
    Element local;
    bool hasLocal{};
    const Element* current{};
    u8 state{255};
};

namespace
{
Sheet published;
xr_map<CUIWindow*, Binding> bindings;
xr_string providerName;
u32 generation{}, contentGeneration{};
xr_set<xr_string> warnings;
// Many cells can request the same image. Validity depends on the loaded UI
// resources, while material instances and mutable colors stay per node.
xr_set<std::pair<xr_string, xr_string>> validTextures;

bool ValidTexture(const xr_string& texture, pcstr kind)
{
    const auto key = std::make_pair(texture, xr_string(kind));
    if (validTextures.find(key) != validTextures.end())
        return true;
    if (!CUITextureMaster::CanUseTexture(texture.c_str(), kind))
        return false;
    validTextures.insert(key);
    return true;
}

const Paint& For(const Element* style, Part part, u8 state)
{
    static const Paint original;
    if (!style)
        return original;
    const auto& states = (*style)[part];
    const auto it = states.find(state);
    return it == states.end() ? original : it->second;
}

const Element* Lookup(const Key& key)
{
    auto found = published.find(key);
    if (found == published.end() && !std::get<1>(key).empty())
        found = published.find(Key{std::get<0>(key), "", std::get<2>(key)});
    const auto& id = std::get<2>(key);
    if (found == published.end() && !id.empty() && id.front() == '@' && id.find('/') != xr_string::npos)
    {
        const auto generic = id.substr(0, id.find('/') + 1) + "*";
        found = published.find(Key{std::get<0>(key), std::get<1>(key), generic});
        if (found == published.end())
            found = published.find(Key{std::get<0>(key), "", generic});
    }
    return found == published.end() ? nullptr : &found->second;
}

// Local controls share template lookups until the next publication or font reset.
// Cache successful lookups only: XML can be unavailable during early startup.
xr_map<xr_string, CGameFont*> resolvedFonts;

// Only the setup path resolves templates, never an update or a draw.
struct Resources
{
    CUIXml xml;
    bool tried{}, loaded{};
    xr_map<xr_string, CGameFont*> fonts;

    CGameFont* FontFor(const xr_string& id)
    {
        if (const auto cached = resolvedFonts.find(id); cached != resolvedFonts.end())
            return cached->second;
        auto [it, fresh] = fonts.try_emplace(id, nullptr);
        if (!fresh)
            return it->second;
        if (!tried)
        {
            tried = true;
            loaded = xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "gw_ui.xml", false);
        }
        if (loaded && xml.GetRoot() && !id.empty() && id.size() < 200 &&
            id.front() != ':' && id.back() != ':' && id.find("::") == xr_string::npos)
        {
            const auto* node = xml.NavigateToNode(id.c_str());
            const auto* text = node ? xml.NavigateToNode(node, "text") : nullptr;
            pcstr name = text ? xml.ReadAttrib(text, "font", nullptr) : nullptr;
            if (CUIXmlInitBase::CanResolveFont(name))
                CUIXmlInitBase::ResolveFont(name, it->second);
        }
        if (!it->second)
            Warn(id.c_str(), "unavailable font template");
        else
            resolvedFonts.emplace(id, it->second);
        return it->second;
    }

    void Prepare(Element& style)
    {
        for (auto& [part, states] : style.parts)
            if (part == Caption || part == RowText || part >= Column)
                for (auto& [mask, paint] : states)
                    paint.font = (paint.fields & Font) ? FontFor(paint.fontTemplate) : nullptr;
    }
};

void PrepareGraphics(Binding& b)
{
    b.visuals.clear();
    b.materials.clear();
    if (!b.current)
        return;

    auto* line = smart_cast<CUIFrameLineWnd*>(b.node);
    const bool rowLine = b.visualPart == Row && smart_cast<CUIListItem*>(b.node);
    const bool frame = smart_cast<CUIFrameWindow*>(b.node) != nullptr;
    if (!line && !frame && !b.label)
        return; // the container delegates rendering to its children
    auto* button = smart_cast<CUI3tButton*>(b.node);
    const bool lineButton = button && !button->m_background && button->m_back_frameline;
    const bool vertical = line ? !line->IsHorizontal() : lineButton && button->vertical;
    const auto& style = *b.current;
    const Part part = !b.hasLocal && b.owner ? b.visualPart :
        line || frame ? Frame : !style[Fill].empty() ? Fill : !style[Icon].empty() ? Icon : Background;

    if (style[part].empty())
        return;
    b.visuals.resize(18);
    xr_map<xr_string, xr_string> kinds;
    for (const auto& [state, paint] : style[part])
    {
        auto& visual = b.visuals[state];
        visual.paint = &paint;
        // The progress owner resolves gradients and comparison colors at draw time.
        visual.textureOnly = part == Fill;
        if (!(paint.fields & Texture))
            continue;
        auto [kind, fresh] = kinds.try_emplace(paint.texture);
        if (fresh)
        {
            const pcstr slice = vertical ? "frame_line_vertical" : "frame_line";
            const pcstr single = frame ? "frame" : line || rowLine || lineButton ? slice : "image";
            const pcstr group = !lineButton ? "button" : vertical ? "button_line_vertical" : "button_line";
            if (ValidTexture(paint.texture, single))
                kind->second = "single";
            else if (button && ValidTexture(paint.texture, group))
                kind->second = "states";
            else
                Warn(paint.texture.c_str(), "missing or incompatible texture set");
        }
        if (kind->second.empty())
            continue;
        xr_string id = paint.texture;
        if (kind->second == "states")
            id += (state & Disabled) ? "_d" : (state & (Pressed | Selected)) ? "_t" : (state & Hover) ? "_h" : "_e";
        auto [entry, added] = b.materials.try_emplace(id);
        auto& material = entry->second;
        if (added)
            material.Load(id, frame, line || rowLine || lineButton);
        if (frame || line || rowLine || lineButton)
        {
            visual.shaders = material.shaders.data();
            visual.rects = material.rects;
        }
        else
            visual.image = &material.image;
    }
}

void Refresh(Binding& binding)
{
    binding.current = binding.hasLocal ? &binding.local : binding.owner ? binding.owner->current : Lookup(binding.key);
    // A hover-only caption must not allocate a lines object in Update.
    if (binding.label && binding.current && !(*binding.current)[binding.textPart].empty())
        binding.label->TextItemControl();
    PrepareGraphics(binding);
    binding.state = 255;
    Update(binding);
    // Passive progress sprites are leaves. No composite controls to discover.
    if (binding.owner && binding.inheritState && binding.textPart == NoPart &&
        (binding.visualPart == Background || binding.visualPart == Fill))
        return;
    // Children share their logical owner's resolved sheet, including a detached
    // popup. Reconnect after XML reload so new private subcontrols are included.
    Parts::Resize(*binding.node, binding.current ? binding.current->barWidth : 0.f);
    if (binding.current)
        Parts::Connect(*binding.node, *binding.current);
}

Binding& Ensure(CUIWindow& node)
{
    auto& binding = bindings[&node];
    node.themeBinding = &binding;
    binding.node = &node;
    binding.label = smart_cast<CUIStatic*>(&node);
    binding.lines = Parts::Lines(node);
    binding.inputFocus = Parts::InputFocus(node);
    binding.selectionState = Parts::SelectionState(node);
    binding.button = smart_cast<CUIButton*>(&node);
    binding.toggle = smart_cast<CUITabButton*>(&node) != nullptr;
    return binding;
}
} // namespace

void Warn(pcstr key, pcstr reason)
{
    if (warnings.emplace(xr_string(key) + ":" + reason).second)
        Msg("~ [ui.theme] provider=%s generation=%u key=%s: %s", providerName.c_str(), generation, key, reason);
}

Visual View(const Binding* binding)
{
    return binding && binding->state < binding->visuals.size() ? binding->visuals[binding->state] : Visual{};
}

const Paint& Style(const Binding* binding, Part part)
{
    return For(binding ? binding->current : nullptr, part, binding ? binding->state : 0);
}

void Select(CUIWindow& node, bool selected)
{
    if (auto* b = node.themeBinding)
    {
        b->selected = selected;
        Update(*b);
    }
}

void DrawBackground(CUIWindow& child, Binding* parent)
{
    // Private state children draw synchronously and never own the button's
    // binding. Keep the existing draw path, including offsets and clipping.
    auto* previous = child.themeBinding;
    child.themeBinding = parent;
    child.Draw();
    child.themeBinding = previous;
}

void Update(Binding& b)
{
    if (!b.current && b.state != 255)
        return;
    const bool captured = b.owner && (b.visualPart == Thumb || b.visualPart == Decrement || b.visualPart == Increment) &&
        b.owner->node->GetMouseCapturer() == b.node;
    const bool pushed = captured || (b.button && b.button->GetButtonState() == CUIButton::BUTTON_PUSHED);
    const bool toggle = b.toggle || (b.button && b.button->IsSwitch());
    const bool focused = b.inputFocus ? *b.inputFocus : GEnv.UI && UI().Focus().GetFocused() == b.node;
    const bool selected = b.selected || (pushed && toggle) || (b.selectionState && b.selectionState(*b.node));
    const u8 state = b.inheritState && b.owner ? b.owner->state :
        StateMask(selected, focused, b.node->CursorOverWindow(), pushed && !toggle,
            !b.node->IsEnabled() || (b.owner && (b.owner->state & Disabled)));
    if (state == b.state)
        return;
    const bool refresh = b.state == 255;
    b.state = state;
    if (b.label || b.lines)
    {
        const auto& text = For(b.current, b.hasLocal ? Caption : b.textPart, state);
        if (text.fields || b.textApplied)
        {
            if (b.lines)
                b.lines->SetTheme(text, refresh);
            else
                b.label->ApplyTextTheme(text, refresh);
        }
        b.textApplied = text.fields != 0;
    }
    for (auto* child : b.children)
        Update(*child);
}

static void ReleaseChildren(Binding& b)
{
    while (!b.children.empty())
    {
        auto* child = *b.children.begin();
        auto* node = child->node;
        const auto key = child->key;
        Unbind(*node);
        if (std::get<0>(key) == "native_controls")
            AutoBind(*node, std::get<2>(key).c_str());
    }
}

void Forget(CUIWindow& node)
{
    auto& b = *node.themeBinding;
    ReleaseChildren(b);
    if (b.owner)
        b.owner->children.erase(&b);
    node.themeBinding = nullptr;
    bindings.erase(&node);
}

void Unbind(CUIWindow& node)
{
    if (auto* b = node.themeBinding)
    {
        ReleaseChildren(*b);
        if (b->current && b->current->barWidth > 0.f)
            Parts::Resize(node, 0.f);
        b->current = nullptr;
        b->state = 255;
        Update(*b);
        Forget(node);
    }
}

void Bind(CUIWindow& node, pcstr window, pcstr context, pcstr element)
{
    Unbind(node);
    auto& b = Ensure(node);
    b.key = Key{window, context ? context : "", element};
    Refresh(b);
}

void Link(CUIWindow& owner, CUIWindow& node, Part visual, Part text, bool inheritState)
{
    auto* parent = owner.themeBinding;
    if (!parent || !parent->current || &owner == &node)
        return;
    if (node.themeBinding && node.themeBinding->hasLocal)
        return;
    Key previous;
    if (node.themeBinding)
        previous = node.themeBinding->key;
    Unbind(node);
    auto& child = Ensure(node);
    child.key = std::move(previous);
    child.owner = parent;
    parent->children.insert(&child);
    child.visualPart = visual;
    child.textPart = text;
    if (text >= Column && text != NoPart && (*parent->current)[text].empty())
        child.textPart = RowText;
    child.inheritState = inheritState;
    Refresh(child);
}

void Detach(CUIWindow& node)
{
    if (node.themeBinding && node.themeBinding->owner)
        Unbind(node);
}

void AutoBind(CUIWindow& node, pcstr kind)
{
    // Keep an inexpensive key across core -> provider switches. No materials
    // or child bindings are prepared until a matching rule is published.
    if (!node.themeBinding || (!node.themeBinding->owner && !node.themeBinding->hasLocal))
        Bind(node, "native_controls", "", kind);
}

bool SetLocal(CUIWindow& node, Element&& style)
{
    if (!GEnv.UI || !Parts::Supports(node))
        return false;
    Resources resources;
    resources.Prepare(style);
    auto& b = Ensure(node);
    ReleaseChildren(b);
    b.selected = false;
    b.local = std::move(style);
    b.hasLocal = true;
    Refresh(b);
    return true;
}

void ClearLocal(CUIWindow& node)
{
    auto* b = node.themeBinding;
    if (!b || !b->hasLocal)
        return;
    if (!b->owner && std::get<0>(b->key).empty())
        return Unbind(node);
    ReleaseChildren(*b);
    b->hasLocal = false;
    b->selected = false;
    b->local = {};
    Refresh(*b);
}

void Publish(Sheet&& sheet, pcstr provider, u32 content)
{
    ++generation;
    providerName = provider;
    contentGeneration = content;
    warnings.clear();
    validTextures.clear();
    resolvedFonts.clear();
    Resources resources;
    for (auto& [key, style] : sheet)
        resources.Prepare(style);
    published.swap(sheet);
    xr_vector<CUIWindow*> roots;
    for (auto& [node, b] : bindings)
        if (!b.owner)
            roots.push_back(node);
    for (auto* root : roots)
    {
        if (!root->themeBinding || root->themeBinding->owner)
            continue;
        auto& b = *root->themeBinding;
        ReleaseChildren(b);
        if (std::get<0>(b.key).empty())
        {
            Unbind(*b.node);
            continue;
        }
        b.hasLocal = false;
        b.selected = false;
        b.local = {};
        Refresh(b);
    }
}

void Clear()
{
    Publish({}, "core", 0);
}

void ResetResources()
{
    ++generation;
    warnings.clear();
    validTextures.clear();
    resolvedFonts.clear();
    Resources resources;
    for (auto& [key, style] : published)
        resources.Prepare(style);
    for (auto& [node, b] : bindings)
        if (b.hasLocal)
            resources.Prepare(b.local);
    for (auto& [node, b] : bindings)
    {
        b.state = 255;
        PrepareGraphics(b);
    }
    for (auto& [node, b] : bindings)
        if (!b.owner)
            Update(b);
}

void Trace(CUIWindow& node)
{
    auto* b = node.themeBinding;
    if (!b)
    {
        Msg("* [ui.theme] unbound");
        return;
    }
    const Binding* root = b;
    while (root->owner)
        root = root->owner;
    const auto& [window, context, id] = root->key;
    const auto visual = View(b);

    const Part text = b->hasLocal ? Caption : b->textPart;
    for (u8 i = 0; i < PartCount || (i == PartCount && text >= Column && text != NoPart); ++i)
    {
        const Part part = i == PartCount ? text : Part(i);
        char column[24]{};
        if (part >= Column)
            std::snprintf(column, sizeof(column), "column_%u", unsigned(part - Column + 1));
        const auto& paint = For(b->current, part, b->state);
        u32 applied = paint.fields & (RGB | Alpha);
        if (part == text)
        {
            if (!b->label && !b->lines)
                applied = 0;
            else if (paint.font)
                applied |= Font;
        }
        else if ((part == Caret || part == Selection) && b->inputFocus)
            applied &= RGB | Alpha;
        else if (visual.paint != &paint)
            applied = 0;
        else
        {
            // Fill colors are resolved by the owning indicator at draw time.
            if (visual.textureOnly)
                applied = 0;
            if (visual.image || visual.shaders)
                applied |= Texture;
        }
        Msg("* [ui.theme] provider=%s generation=%u content=%u window=%s context=%s key=%s part=%s state=%u "
            "source=%s fields=%u applied=%u cancelled=%u rgb=%06x alpha=%u size=%s texture=%s",
            providerName.c_str(), generation, contentGeneration, window.c_str(), context.c_str(), id.c_str(),
            part >= Column ? column : PartNames[i], b->state, !applied ? "XML" : b->hasLocal ? "local" : "theme",
            paint.fields, applied, paint.cancelled, paint.rgb, paint.alpha, paint.fontTemplate.c_str(), paint.texture.c_str());
    }
}
} // namespace UITheme
