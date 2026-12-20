////////////////////////////////////////////////////////////////////////////
//  Created     : 19.06.2018
//  Authors     : Xottab_DUTY (OpenXRay project)
//                FozeSt
//                Unfainthful
//
//  Copyright (C) GSC Game World - 2018
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "UILoadingScreen.h"
#include "UILoadingScreenHardcoded.h"

#include "UIHelper.h"
#include "xrUICore/XML/UITextureMaster.h"
#include "xrUICore/ProgressBar/UIProgressBar.h"
#include "xrUICore/FontManager/FontManager.h"
#include "xrUICore/Cursor/UICursor.h"
#include "xrEngine/IGame_Persistent.h"
#include "xrEngine/StringTable/StringTable.h"
#include "xrEngine/GameFont.h"
#include "Include/xrRender/UIShader.h"
#include "xrCore/Text/Utf8Utils.hpp"
#include <cmath>

namespace
{
void SetChangedText(CUIStatic* control, pcstr text)
{
    if (control && xr_strcmp(control->GetText(), text ? text : ""))
        control->SetText(text);
}

xr_string UpperCaption(pcstr text)
{
    // ASCII and Cyrillic uppercase mappings keep the UTF-8 byte length.
    // Keep ownership of the string in xrGame.
    xr_string result = text ? text : "";
    for (size_t offset = 0; offset < result.size();)
    {
        size_t length = 0;
        u32 code = XRay::Utf8::Decode(result.c_str() + offset, length);
        if (code >= 0x61 && code <= 0x7a)
            result[offset] = static_cast<char>(code - 0x20);
        else if (length == 2 && ((code >= 0x430 && code <= 0x44f) || code == 0x451))
        {
            code = code == 0x451 ? 0x401 : code - 0x20;
            result[offset] = static_cast<char>(0xc0 | (code >> 6));
            result[offset + 1] = static_cast<char>(0x80 | (code & 0x3f));
        }
        offset += length ? length : 1;
    }
    return result;
}

float SmoothStep(float value)
{
    value = clampr(value, 0.f, 1.f);
    return value * value * (3.f - 2.f * value);
}

float CssEaseInOut(float value)
{
    // Invert cubic-bezier(0.42, 0, 0.58, 1), then evaluate its Y coordinate.
    // Fixed bisection is independent of frame rate and never allocates.
    value = clampr(value, 0.f, 1.f);
    float low = 0.f, high = 1.f;
    for (unsigned i = 0; i < 12; ++i)
    {
        const float t = (low + high) * .5f;
        const float oneMinus = 1.f - t;
        const float x = 3.f * oneMinus * oneMinus * t * .42f +
            3.f * oneMinus * t * t * .58f + t * t * t;
        if (x < value)
            low = t;
        else
            high = t;
    }
    return SmoothStep((low + high) * .5f);
}

void SetOpacity(CUIStatic* control, float alpha)
{
    if (!control)
        return;
    const u32 value = u32(clampr(alpha, 0.f, 1.f) * 255.f + .5f);
    control->Show(value != 0);
    if (value)
        control->SetTextureColor(color_rgba(255, 255, 255, value));
}
} // namespace

UILoadingScreen::UILoadingScreen()
    : CUIWindow("UILoadingScreen"), alwaysShowStage(false),
      loadingProgress(nullptr), loadingProgressPercent(nullptr),
      loadingLogo(nullptr), loadingStage(nullptr), loadingHeader(nullptr),
      loadingTipNumber(nullptr), loadingTip(nullptr)
{
    UILoadingScreen::Initialize();
    CUIWindow::Show(false);
}

UILoadingScreen::~UILoadingScreen()
{
    loadingMusic.stop();
    g_loading_screen_music.store(false, std::memory_order_relaxed);
}

// Read the mounted file, not active_provider(): a menu switch rebuilds the UI before committing the new slot ids.
// Validate the whole description before attaching children so a bad provider can fall back to the stock screen.
bool UILoadingScreen::LoadLayers()
{
    CUIXml xml;
    if (!xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "gw_loading_screen.xml", false))
        return false;

    const int count = int(xml.GetNodesNum(xml.GetRoot(), "layer"));
    xr_vector<Layer> result;
    bool hasPrompt = false;
    for (int i = 0; i < count; ++i)
    {
        Layer layer{};
        const pcstr when = xml.ReadAttrib("layer", i, "when", "always");
        const pcstr bind = xml.ReadAttrib("layer", i, "bind", "");
        const pcstr texture = xml.Read("layer:texture", i, "");
        const pcstr caption = xml.Read("layer:text", i, "");
        auto reject = [i](pcstr reason)
        {
            Msg("! [ui.loading_screen] gw_loading_screen.xml layer %d: %s, using ui_mm_loading_screen.xml", i + 1, reason);
            return false;
        };

        if (!xr_strcmp(when, "loading"))
            layer.when = Layer::When::Loading;
        else if (!xr_strcmp(when, "ready"))
            layer.when = Layer::When::Ready;
        else if (xr_strcmp(when, "always"))
            return reject("unknown when");

        if (!xr_strcmp(bind, "progress"))
            layer.source = Layer::Source::Progress;
        else if (!xr_strcmp(bind, "percent"))
            layer.source = Layer::Source::Percent;
        else if (!xr_strcmp(bind, "phase"))
            layer.source = Layer::Source::Phase;
        else if (!xr_strcmp(bind, "level"))
            layer.source = Layer::Source::Level;
        else if (bind[0])
            return reject("unknown bind");

        // InitTexture checks the first sibling for a texture before looking up the indexed node.
        if (i == 0 && (!texture[0] || layer.when != Layer::When::Both || bind[0]))
            return reject("first layer must be a permanent background texture");
        if (!(xml.ReadAttribFlt("layer", i, "width") > 0.f && xml.ReadAttribFlt("layer", i, "height") > 0.f))
            return reject("missing or invalid size");
        string_path path;
        if (texture[0] && !CUITextureMaster::ItemExist(texture) && !FS.exist(path, "$game_textures$", texture, ".dds"))
            return reject("missing texture");
        if (layer.source == Layer::Source::Progress && !texture[0])
            return reject("progress requires a texture");
        const bool textBinding = layer.source != Layer::Source::Static && layer.source != Layer::Source::Progress;
        CGameFont* font = nullptr;
        if ((textBinding || xml.NavigateToNode("layer:text", i)) &&
            !CUIXmlInit::ResolveFont(xml.ReadAttrib("layer:text", i, "font", nullptr), font))
            return reject("missing or unknown font");
        for (pcstr node : {"layer:text", "layer:texture"})
        {
            u32 color;
            if (const pcstr name = xml.ReadAttrib(node, i, "color", nullptr); name && !CUIXmlInit::GetColor(name, color))
                return reject("unknown color");
        }
        if (caption[0] && layer.source == Layer::Source::Static)
        {
            layer.caption = caption;
            if (layer.when == Layer::When::Ready && StringTable().has_translation(caption))
                hasPrompt = true;
        }
        layer.pulseMs = float(xml.ReadAttribInt("layer", i, "pulse_ms", 0));
        layer.offsetMs = float(xml.ReadAttribInt("layer", i, "offset_ms", 0));
        result.push_back(layer);
    }
    if (!hasPrompt)
    {
        Msg("! [ui.loading_screen] gw_loading_screen.xml needs a translated ready prompt, using ui_mm_loading_screen.xml");
        return false;
    }

    SetWndSize({1024.f, 768.f});
    for (int i = 0; i < count; ++i)
    {
        Layer& layer = result[i];
        layer.control = UIHelper::CreateStatic(xml, "layer", i, this);
        layer.size = layer.control->GetWndSize();
        layer.textureColor = layer.control->GetTextureColor();
        layer.textColor = layer.control->GetTextColor();
        if (layer.source == Layer::Source::Progress)
            layer.control->SetStretchTexture(true);
    }
    musicPath = xml.ReadAttrib(xml.GetRoot(), "music", "");
    layers.swap(result);
    return true;
}

void UILoadingScreen::AnimateLayers(float elapsed)
{
    string16 percent;
    xr_sprintf(percent, "%u%%", unsigned(std::floor(progressFraction * 100.f)));
    for (const Layer& layer : layers)
    {
        auto* control = layer.control;
        const auto state = worldReady ? Layer::When::Ready : Layer::When::Loading;
        const bool visible = layer.when == Layer::When::Both || layer.when == state;
        control->Show(visible && (layer.source != Layer::Source::Progress || progressFraction > 0.f));
        if (!control->IsShown())
            continue;

        switch (layer.source)
        {
        case Layer::Source::Progress:
            control->SetWndSize({layer.size.x * progressFraction, layer.size.y});
            break;
        case Layer::Source::Percent: SetChangedText(control, percent); break;
        case Layer::Source::Phase: SetChangedText(control, phaseCaptions[phase - 1].c_str()); break;
        case Layer::Source::Level:
            SetChangedText(control, destination.size() ? destination.c_str() : loadingCaption.c_str());
            break;
        case Layer::Source::Static: break;
        }
        if (layer.pulseMs > 0.f)
        {
            const float t = (elapsed * 1000.f - layer.offsetMs) / layer.pulseMs;
            const float alpha = .65f + .35f * std::cos(PI_MUL_2 * t);
            control->SetTextureColor(subst_alpha(layer.textureColor, u32(color_get_A(layer.textureColor) * alpha)));
            control->SetTextColor(subst_alpha(layer.textColor, u32(color_get_A(layer.textColor) * alpha)));
        }
    }
}

void UILoadingScreen::Initialize()
{
    if (LoadLayers())
    {
        style = Style::Layers;
        return;
    }

    CUIXml xml;
    const bool loaded = xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "ui_mm_loading_screen.xml", false);
    if (!loaded)
    {
        xml.Set(GetLoadingScreenTexturesDescr());
        CUITextureMaster::ParseShTexInfo(xml, false);
        xml.ClearInternal();
        xml.Set(GetLoadingScreenXML());
    }

    pcstr backgroundNode = "background";
    string64 name;
    strconcat(name, "background_", StringTable().GetCurrentLanguage().c_str());
    if (xml.NavigateToNode(name))
        backgroundNode = name;

    if (loaded && xml.NavigateToNode("gw_v6_background"))
    {
        style = Style::V6;
        musicPath = "ui\\gw_loading_music";
        auto createText = [this, &xml](pcstr node, float spacing)
        {
            CUIStatic* text = UIHelper::CreateStatic(xml, node, this);
            // XML first uses a universally supported stock font. The loading
            // screen then selects its own cached font through the existing API,
            // without extending the shared XML font-name allowlist.
            const xr_string textNode = xr_string(node) + ":text";
            pcstr customFont = xml.ReadAttrib(textNode.c_str(), 0, "loading_font", "");
            if (customFont[0])
                text->SetFont(UI().Font().GetCustomFont(customFont));
            textSpacing.push_back({text, spacing});
            return text;
        };
        CUIXmlInit::InitWindow(xml, backgroundNode, 0, this);
        backdrop = UIHelper::CreateStatic(xml, "gw_v6_backdrop", this);
        UIHelper::CreateStatic(xml, "gw_v6_background", this);
        letters = UIHelper::CreateStatic(xml, "gw_v6_letters", this);
        UIHelper::CreateStatic(xml, "gw_v6_shade", this);
        readyVignette = UIHelper::CreateStatic(xml, "gw_v6_ready_vignette", this);
        label = createText("gw_v6_label", 4.f);
        label->SetTextComplexMode(false);
        label->SetEllipsis(true);
        loadingProgressPercent = createText("gw_v6_percent", 1.f);
        createText("gw_v6_percent_sign", 0.f);
        UIHelper::CreateStatic(xml, "gw_v6_bar_track", this);
        barGlow = UIHelper::CreateStatic(xml, "gw_v6_bar_glow", this);
        barFill = UIHelper::CreateStatic(xml, "gw_v6_bar_fill", this);
        barMarkerGlow = UIHelper::CreateStatic(xml, "gw_v6_bar_marker_glow", this);
        barMarker = UIHelper::CreateStatic(xml, "gw_v6_bar_marker", this);
        hint = createText("gw_v6_hint", 2.f);
        hint->SetTextComplexMode(false);
        hint->SetEllipsis(true);
        for (size_t i = 0; i < dots.size(); ++i)
        {
            xr_sprintf(name, "gw_v6_dot%u", unsigned(i));
            dots[i] = UIHelper::CreateStatic(xml, name, this);
        }
        for (CUIWindow* child : GetChildWndList())
            if (child != backdrop)
                CaptureLayout(child, true);
        RefreshLayout();
        letters->Show(false);
        readyVignette->Show(false);
        return;
    }

    // Keep the stock engine fallback when mod resources are unavailable.
    // The superseded Global War tunnel/radar presentation is no longer used.
    if (xml.ReadAttribInt("loading_progress", 0, "under_background", 1))
    {
        loadingProgress = UIHelper::CreateProgressBar(xml, "loading_progress", this);
        CUIXmlInit::InitWindow(xml, backgroundNode, 0, this);
    }
    else
    {
        CUIXmlInit::InitWindow(xml, backgroundNode, 0, this);
        loadingProgress = UIHelper::CreateProgressBar(xml, "loading_progress", this);
    }
    alwaysShowStage = xml.ReadAttribInt("loading_stage", 0, "always_show");
    pcstr logoNode = "loading_logo";
    strconcat(name, "loading_logo_", StringTable().GetCurrentLanguage().c_str());
    if (xml.NavigateToNode(name))
        logoNode = name;
    loadingLogo = UIHelper::CreateStatic(xml, logoNode, this);
    loadingProgressPercent = UIHelper::CreateStatic(xml, "loading_progress_percent", this, false);
    loadingStage = UIHelper::CreateStatic(xml, "loading_stage", this, false);
    loadingHeader = UIHelper::CreateStatic(xml, "loading_header", this, false);
    loadingTipNumber = UIHelper::CreateStatic(xml, "loading_tip_number", this, false);
    loadingTip = UIHelper::CreateStatic(xml, "loading_tip", this, false);
}

void UILoadingScreen::Update(const int stagesCompleted, const int stagesTotal)
{
    ScopeLock scope(&loadingLock);
    const float fraction = stagesTotal > 0 ? clampr(float(stagesCompleted) / stagesTotal, 0.f, 1.f) : 0.f;
    if (style != Style::Classic)
        UpdateProgress(worldReady ? 1.f : _min(.99f, fraction));
    else
    {
        progressFraction = fraction;
        loadingProgress->ForceSetProgressPos(fraction * loadingProgress->GetRange_max());
        if (loadingProgressPercent)
        {
            string16 text;
            xr_sprintf(text, "%.0f%%", loadingProgress->GetProgressPos());
            loadingProgressPercent->SetText(text);
        }
    }
    CUIWindow::Update();
}

void UILoadingScreen::Draw()
{
    ScopeLock scope(&loadingLock);
    if (style != Style::Classic)
    {
        if (style == Style::V6)
            RefreshLayout();
        GetUICursor().Hide();
        const auto now = std::chrono::steady_clock::now();
        if (sessionActive && !worldReady && LoadingScreenWorldReady())
        {
            worldReady = true;
            readyStart = now;
            SetPhase(6);
            UpdateProgress(1.f);
        }
        if (!worldReady && load_screen_renderer.IsActive())
            SetPhase(6); // Actual world precache/final verification, not elapsed time.
        const float elapsed = sessionActive ? std::chrono::duration<float>(now - animationStart).count() : 0.f;
        if (style == Style::Layers)
            AnimateLayers(elapsed);
        else
            Animate(elapsed);
        g_loading_screen_music.store(sessionActive && loadingMusic._feedback() && psSoundVMusic > 0.f,
            std::memory_order_relaxed);
    }
    CUIWindow::Draw();
}

void UILoadingScreen::SetLevelLogo(const char* name)
{
    ScopeLock scope(&loadingLock);
    if (style != Style::Classic)
        RefreshLevelName(); // Level_Set has just assigned the destination VFS path.
    else if (name && name[0])
        loadingLogo->InitTexture(name);
}

void UILoadingScreen::SetStageTitle(const char* title)
{
    ScopeLock scope(&loadingLock);
    if (style != Style::Classic)
    {
        if (!title || !title[0])
            return;
        for (const auto& stage : stageCaptions)
        {
            const size_t length = xr_strlen(stage.text.c_str());
            if (length && !strncmp(title, stage.text.c_str(), length))
            {
                SetPhase(stage.phase);
                break;
            }
        }
    }
    else if ((psActorFlags.test(AF_LOADING_STAGES) || alwaysShowStage) && loadingStage)
        loadingStage->SetText(title);
}

void UILoadingScreen::SetStageTip(const char* header, const char* tipNumber, const char* tip)
{
    ScopeLock scope(&loadingLock);
    // Only the classic layout uses rotating tips and a location thumbnail.
    if (style != Style::Classic)
        return;
    if (loadingHeader)
        loadingHeader->SetText(header);
    if (loadingTipNumber)
        loadingTipNumber->SetText(tipNumber);
    if (loadingTip)
        loadingTip->SetText(tip);
}

void UILoadingScreen::Show(bool show)
{
    ScopeLock scope(&loadingLock);
    CUIWindow::Show(show);
    if (style != Style::Classic && show && !sessionActive)
    {
        sessionActive = true;
        worldReady = false;
        destination = nullptr;
        animationStart = std::chrono::steady_clock::now();
        readyStart = animationStart;
        RefreshCaptions();
        SetPhase(1);
        UpdateProgress(0.f);
        if (style == Style::V6)
        {
            SetChangedText(label, loadingCaption.c_str());
            label->SetTextColor(color_rgba(227, 234, 240, 255));
            hint->SetTextColor(color_rgba(141, 158, 171, 255));
            letters->Show(false);
            readyVignette->Show(false);
        }
        else
        {
            for (const Layer& layer : layers)
                if (layer.caption.size())
                    layer.control->SetTextST(layer.caption.c_str());
        }
        if (musicPath.size() && !loadingMusic._handle())
        {
            string_path path;
            if (FS.exist(path, "$game_sounds$", musicPath.c_str(), ".ogg"))
                loadingMusic.create(musicPath.c_str(), st_Music, sg_SourceType);
        }
        if (loadingMusic._handle())
            loadingMusic.play(nullptr, sm_2D | sm_Looped);
        g_loading_screen_music.store(loadingMusic._feedback() && psSoundVMusic > 0.f,
            std::memory_order_relaxed);
    }
    if (!show)
    {
        sessionActive = false;
        worldReady = false;
        loadingMusic.stop();
        g_loading_screen_music.store(false, std::memory_order_relaxed);
        destination = nullptr;
        if (style == Style::V6)
        {
            letters->Show(false);
            readyVignette->Show(false);
        }
        else if (style == Style::Classic)
        {
            loadingLogo->GetStaticItem()->GetShader()->destroy();
            if (loadingStage)
                loadingStage->SetText(nullptr);
            if (loadingHeader)
                loadingHeader->SetText(nullptr);
            if (loadingTipNumber)
                loadingTipNumber->SetText(nullptr);
            if (loadingTip)
                loadingTip->SetText(nullptr);
        }
    }
}

bool UILoadingScreen::IsShown() const
{
    return CUIWindow::IsShown();
}

void UILoadingScreen::CaptureLayout(CUIWindow* window, bool root)
{
    originalLayout.push_back({window, window->GetWndPos(), window->GetWndSize(), root});
    for (auto* child : window->GetChildWndList())
        CaptureLayout(child, false);
}

void UILoadingScreen::RefreshLayout()
{
    if (!Device.dwWidth || !Device.dwHeight ||
        (layoutWidth == Device.dwWidth && layoutHeight == Device.dwHeight))
        return;

    layoutWidth = Device.dwWidth;
    layoutHeight = Device.dwHeight;
    const float aspect = float(layoutWidth) / layoutHeight;
    const float fitX = _min(1.f, (16.f / 9.f) / aspect);
    const float fitY = _min(1.f, aspect / (16.f / 9.f));
    // Always start from XML geometry, including the full progress bar and its
    // markers: their current rectangles have also been changed by progress.
    for (const auto& layout : originalLayout)
    {
        layout.window->SetWndPos({layout.position.x * fitX + (layout.root ? 512.f * (1.f - fitX) : 0.f),
            layout.position.y * fitY + (layout.root ? 384.f * (1.f - fitY) : 0.f)});
        layout.window->SetWndSize({layout.size.x * fitX, layout.size.y * fitY});
    }
    // FontManager rebuilds the fonts on resolution changes; spacing is in
    // physical pixels and must follow the same composition scale as at startup.
    const float compositionScale = _min(float(layoutWidth) / 2560.f, float(layoutHeight) / 1440.f);
    for (const auto& text : textSpacing)
        if (text.control->GetFont())
            text.control->GetFont()->SetLetterSpacing(text.spacing * compositionScale);

    barBounds = barFill->GetWndRect();
    glowBounds = barGlow->GetWndRect();
    markerBounds = barMarker->GetWndRect();
    markerGlowBounds = barMarkerGlow->GetWndRect();
    UpdateProgress(progressFraction);
}

void UILoadingScreen::RefreshLevelName()
{
    const FS_Path* levelPath = FS.get_path("$level$");
    if (!levelPath || !levelPath->m_Add || !levelPath->m_Add[0])
        return;
    xr_string folder = levelPath->m_Add;
    while (!folder.empty() && (folder.back() == '\\' || folder.back() == '/'))
        folder.pop_back();
    const auto separator = folder.find_last_of("\\/");
    if (separator != xr_string::npos)
        folder.erase(0, separator + 1);
    // An absent translation is not a user-facing destination; keep LOADING.
    if (!folder.empty() && StringTable().has_translation(folder.c_str()))
        destination = UpperCaption(StringTable().translate(folder.c_str()).c_str()).c_str();
}

void UILoadingScreen::RefreshCaptions()
{
    // The string table can change while the loading screen is hidden.
    string64 name;
    loadingCaption = UpperCaption(StringTable().translate("gw_loading_v6_loading").c_str()).c_str();
    readyCaption = UpperCaption(StringTable().translate("gw_loading_v6_ready").c_str()).c_str();
    continueCaption = UpperCaption(StringTable().translate("gw_loading_v6_continue").c_str()).c_str();
    for (size_t i = 0; i < phaseCaptions.size(); ++i)
    {
        xr_sprintf(name, "gw_loading_v6_phase%u", unsigned(i + 1));
        phaseCaptions[i] = UpperCaption(StringTable().translate(name).c_str()).c_str();
    }
    // Actual loader notifications, not a division of a fake percentage
    // curve. Some load paths legitimately skip entire groups.
    static const struct { pcstr id; unsigned phase; } stages[] = {
        {"st_prefetching_objects", 1},
        {"st_server_starting", 2}, {"st_creating_new_game", 2},
        {"st_loading_saved_game", 2}, {"st_loading_alife_simulator", 2},
        {"st_server_connecting", 2}, {"st_client_connecting_to", 2},
        {"st_opening_stream", 3}, {"st_loading_cform", 3},
        {"st_loading_geometry", 3}, {"st_loading_lights", 3},
        {"st_loading_details", 3}, {"st_loading_sectors_portals", 3},
        {"st_loading_shaders", 3}, {"st_loading_spatial_db", 3},
        {"st_loading_textures", 3},
        {"st_loading_ai_objects", 4}, {"st_client_spawning", 4},
        {"st_client_synchronising", 5}
    };
    stageCaptions.clear();
    for (const auto& stage : stages)
        if (StringTable().has_translation(stage.id))
            stageCaptions.push_back({StringTable().translate(stage.id), stage.phase});
}

void UILoadingScreen::SetPhase(unsigned value)
{
    phase = clampr(value, 1u, 6u);
    if (style == Style::V6 && !worldReady)
        SetChangedText(hint, phaseCaptions[phase - 1].c_str());
}

void UILoadingScreen::UpdateProgress(float fraction)
{
    progressFraction = clampr(fraction, 0.f, 1.f);
    if (style == Style::Layers)
        return;
    const float width = barBounds.width() * progressFraction;
    barFill->Show(width > 0.f);
    barGlow->Show(width > 0.f);
    if (width > 0.f)
    {
        barFill->SetWndSize({width, barBounds.height()});
        barGlow->SetWndSize({width + glowBounds.width() - barBounds.width(), glowBounds.height()});
    }
    barMarker->SetWndPos({markerBounds.x1 + width, markerBounds.y1});
    barMarkerGlow->SetWndPos({markerGlowBounds.x1 + width, markerGlowBounds.y1});
    barMarker->Show(!worldReady && width > 0.f);
    barMarkerGlow->Show(!worldReady && width > 0.f);
    string16 text;
    const unsigned percent = worldReady ? 100u : unsigned(std::floor(progressFraction * 100.f));
    xr_sprintf(text, "%02u", percent);
    SetChangedText(loadingProgressPercent, text);
}

void UILoadingScreen::Animate(float elapsed)
{
    if (worldReady)
    {
        const float readyElapsed = std::chrono::duration<float>(
            std::chrono::steady_clock::now() - readyStart).count();
        const float t = std::fmod(readyElapsed, 3.2f);
        const float breath = t <= 1.536f ? CssEaseInOut(t / 1.536f) :
            1.f - CssEaseInOut((t - 1.536f) / (3.2f - 1.536f));
        SetOpacity(letters, 0.f);
        SetOpacity(readyVignette, .16f + .62f * breath);
        SetChangedText(label, readyCaption.c_str());
        label->SetTextColor(color_rgba(213, 239, 255, 255));
        SetChangedText(hint, continueCaption.c_str());
        hint->SetTextColor(color_rgba(180, 215, 235, u32(255.f * (.65f + .35f * breath))));
        for (auto* dot : dots)
            dot->SetTextureColor(color_rgba(121, 219, 245, 255));
    }
    else
    {
        const float t = std::fmod(elapsed, 6.4f);
        float pulse = 0.f;
        if (t > 2.432f && t < 3.520f)
            pulse = .23f * CssEaseInOut((t - 2.432f) / (3.520f - 2.432f));
        else if (t >= 3.520f && t < 4.736f)
            pulse = .23f * (1.f - CssEaseInOut((t - 3.520f) / (4.736f - 3.520f)));
        SetOpacity(letters, pulse);
        SetOpacity(readyVignette, 0.f);
        const float captionTime = std::fmod(elapsed, 6.f);
        const bool hasDestination = destination.size() != 0;
        SetChangedText(label, hasDestination && captionTime >= 3.f ? destination.c_str() : loadingCaption.c_str());
        const float distance = _min(captionTime, _min(std::abs(captionTime - 3.f), 6.f - captionTime));
        const float captionAlpha = elapsed < .32f || !hasDestination ? 1.f : SmoothStep(distance / .32f);
        label->SetTextColor(color_rgba(227, 234, 240, u32(captionAlpha * 255.f + .5f)));
        for (size_t i = 0; i < dots.size(); ++i)
        {
            // CSS delays leave declared opacity unchanged until the first
            // cycle; subsequent cycles are linear triangles.
            const float dotTime = elapsed - float(i) * .2f;
            const float position = std::fmod(_max(0.f, dotTime), 1.5f) / 1.5f;
            const float alpha = dotTime < 0.f ? 1.f : .35f + .65f * (1.f - std::abs(position * 2.f - 1.f));
            dots[i]->SetTextureColor(color_rgba(105, 181, 232, u32(alpha * 255.f + .5f)));
        }
    }
}
