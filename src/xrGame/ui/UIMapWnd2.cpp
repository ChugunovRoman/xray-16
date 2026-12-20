#include "StdAfx.h"
#include "UIThemeBridge.h"
#include "xrUICore/Static/UIStatic.h"
#include "xrUICore/UITheme.h"
#include "UIMapWnd.h"
#include "UIMap.h"
#include "UIXmlInit.h"
#include "xrUICore/Buttons/UI3tButton.h"
#include "UIHelper.h"
#include "UITaskWnd.h"

namespace
{
bool make_parent_path(pcstr path, string512& out)
{
    if (!path || !path[0])
        return false;

    xr_strcpy(out, sizeof(out), path);
    pstr separator = strrchr(out, ':');
    if (!separator)
        return false;

    *separator = 0;
    return out[0] != 0;
}
} // namespace

void CUIMapWnd::init_xml_nav(CUIXml& xml, pcstr start_from, bool critical)
{
    const bool allow_root_fallback = strchr(start_from, ':') == nullptr;

    string512 nested_parent_path;
    strconcat(sizeof(nested_parent_path), nested_parent_path, start_from, ":btn_nav_parent");
    m_btn_nav_parent = UIHelper::CreateStatic(xml, nested_parent_path, this, false);

    if (!m_btn_nav_parent)
    {
        string512 owner_path;
        if (make_parent_path(start_from, owner_path))
        {
            string512 sibling_parent_path;
            strconcat(sizeof(sibling_parent_path), sibling_parent_path, owner_path, ":btn_nav_parent");
            m_btn_nav_parent = UIHelper::CreateStatic(xml, sibling_parent_path, this, false);
            if (m_btn_nav_parent)
                xr_strcpy(nested_parent_path, sizeof(nested_parent_path), sibling_parent_path);
        }
    }

    if (!m_btn_nav_parent && allow_root_fallback)
        m_btn_nav_parent = UIHelper::CreateStatic(xml, "btn_nav_parent", this, critical);

    if (m_btn_nav_parent)
    {
        // Draw once above map layers, including translucent buttons and shadows.
        m_btn_nav_parent->SetCustomDraw(true);
        for (u8 i = 0; i < max_btn_nav; ++i)
        {
            string128 buf;
            xr_sprintf(buf, "btn_nav_parent:btn_nav_%d", i);
            string128 nested_buf;
            xr_sprintf(nested_buf, "%s:btn_nav_%d", nested_parent_path, i);

            m_btn_nav[i] = UIHelper::Create3tButton(xml, nested_buf, m_btn_nav_parent, false);
            if (!m_btn_nav[i] && allow_root_fallback)
                m_btn_nav[i] = UIHelper::Create3tButton(xml, buf, m_btn_nav_parent, false);
            if (m_btn_nav[i])
                Register(m_btn_nav[i]);
            //.		m_btn_nav[i]->set_hint_wnd( hint_wnd );
        }
    }
    else // Shadow of Chernobyl
    {
        string512 pth;
        strconcat(pth, start_from, ":main_wnd:map_header_frame_line:tool_bar");

        string512 temp;
        m_btn_nav[btn_zoom_reset] = UIHelper::Create3tButton(xml, strconcat(temp, pth, ":global_map_btn"), m_UIMainMapHeader, false);
        m_btn_nav[btn_actor]      = UIHelper::Create3tButton(xml, strconcat(temp, pth, ":actor_btn"     ), m_UIMainMapHeader, false);
        m_btn_nav[btn_zoom_more]  = UIHelper::Create3tButton(xml, strconcat(temp, pth, ":zoom_in_btn"   ), m_UIMainMapHeader, false);
        m_btn_nav[btn_zoom_less]  = UIHelper::Create3tButton(xml, strconcat(temp, pth, ":zoom_out_btn"  ), m_UIMainMapHeader, false);
    }

    static constexpr pcstr navNames[] = {
        "btn_legend", "btn_up", "btn_zoom_more", "btn_left", "btn_actor", "btn_right", "btn_zoom_less",
        "btn_down", "btn_zoom_reset"
    };
    static_assert(std::size(navNames) == max_btn_nav);
    BindTheme(m_btn_nav_parent, "btn_nav_parent");
    BindTheme(gw::native_ui::Decoration(m_btn_nav_parent, "auto_static_0"), "nav_shadow");
    for (u8 i = 0; i < max_btn_nav; ++i)
        BindTheme(m_btn_nav[i], navNames[i]);

    if (m_btn_nav[btn_legend])
        AddCallback(m_btn_nav[btn_legend], BUTTON_DOWN, CUIWndCallback::void_function(this, &CUIMapWnd::OnBtnLegend_Push));
    //	AddCallback( m_btn_nav[btn_up]->WindowName(),			BUTTON_DOWN, CUIWndCallback::void_function( this,
    //&CUIMapWnd::OnBtnUp_Push		) );
    if (m_btn_nav[btn_zoom_more])
        AddCallback(
            m_btn_nav[btn_zoom_more], BUTTON_DOWN, CUIWndCallback::void_function(this, &CUIMapWnd::OnBtnZoomMore_Push));

    //	AddCallback( m_btn_nav[btn_left]->WindowName(),			BUTTON_DOWN, CUIWndCallback::void_function( this,
    //&CUIMapWnd::OnBtnLeft_Push	) );
    if (m_btn_nav[btn_actor])
        AddCallback(m_btn_nav[btn_actor], BUTTON_DOWN, CUIWndCallback::void_function(this, &CUIMapWnd::OnBtnActor_Push));
    //	AddCallback( m_btn_nav[btn_right]->WindowName(),		BUTTON_DOWN, CUIWndCallback::void_function( this,
    //&CUIMapWnd::OnBtnRight_Push	) );

    if (m_btn_nav[btn_zoom_less])
        AddCallback(
            m_btn_nav[btn_zoom_less], BUTTON_DOWN, CUIWndCallback::void_function(this, &CUIMapWnd::OnBtnZoomLess_Push));
    //	AddCallback( m_btn_nav[btn_down]->WindowName(),			BUTTON_DOWN, CUIWndCallback::void_function( this,
    //&CUIMapWnd::OnBtnDown_Push	) );
    if (m_btn_nav[btn_zoom_reset])
        AddCallback(
            m_btn_nav[btn_zoom_reset], BUTTON_DOWN, CUIWndCallback::void_function(this, &CUIMapWnd::OnBtnZoomReset_Push));
}

void CUIMapWnd::init_xml_layer_switcher(CUIXml& xml, pcstr start_from, bool)
{
    if (!m_btn_nav_parent)
        return;

    const bool allow_root_fallback = strchr(start_from, ':') == nullptr;

    string512 nested_parent_path;
    strconcat(sizeof(nested_parent_path), nested_parent_path, start_from, ":btn_nav_parent");

    if (!xml.NavigateToNode(nested_parent_path, 0))
    {
        string512 owner_path;
        if (make_parent_path(start_from, owner_path))
            strconcat(sizeof(nested_parent_path), nested_parent_path, owner_path, ":btn_nav_parent");
    }

    string128 nested_surface_path;
    xr_sprintf(nested_surface_path, "%s:btn_layer_surface", nested_parent_path);
    string128 nested_underground_path;
    xr_sprintf(nested_underground_path, "%s:btn_layer_underground", nested_parent_path);

    m_btn_layer_surface = UIHelper::Create3tButton(xml, nested_surface_path, m_btn_nav_parent, false);
    if (!m_btn_layer_surface && allow_root_fallback)
        m_btn_layer_surface = UIHelper::Create3tButton(xml, "btn_nav_parent:btn_layer_surface", m_btn_nav_parent, false);

    m_btn_layer_underground = UIHelper::Create3tButton(xml, nested_underground_path, m_btn_nav_parent, false);
    if (!m_btn_layer_underground && allow_root_fallback)
    {
        m_btn_layer_underground =
            UIHelper::Create3tButton(xml, "btn_nav_parent:btn_layer_underground", m_btn_nav_parent, false);
    }

    if (m_btn_layer_surface)
    {
        Register(m_btn_layer_surface);
        BindTheme(m_btn_layer_surface, "btn_layer_surface");
        AddCallback(
            m_btn_layer_surface, BUTTON_DOWN, CUIWndCallback::void_function(this, &CUIMapWnd::OnBtnLayerSurface_Push));
    }

    if (m_btn_layer_underground)
    {
        Register(m_btn_layer_underground);
        BindTheme(m_btn_layer_underground, "btn_layer_underground");
        AddCallback(m_btn_layer_underground, BUTTON_DOWN,
            CUIWndCallback::void_function(this, &CUIMapWnd::OnBtnLayerUnderground_Push));
    }

    UpdateLayerSwitcherState();
}

void CUIMapWnd::UpdateNav()
{
    if (Device.dwTimeGlobal - m_nav_timing < 10)
    {
        return;
    }
    m_nav_timing = Device.dwTimeGlobal;

    if (m_btn_nav[btn_up] && m_btn_nav[btn_up]->CursorOverWindow() &&
        m_btn_nav[btn_up]->GetButtonState() == CUIButton::BUTTON_PUSHED)
    {
        MoveMap(Fvector2().set(0.0f, m_map_move_step));
    }
    else if (m_btn_nav[btn_left] && m_btn_nav[btn_left]->CursorOverWindow() &&
        m_btn_nav[btn_left]->GetButtonState() == CUIButton::BUTTON_PUSHED)
    {
        MoveMap(Fvector2().set(m_map_move_step, 0.0f));
    }
    else if (m_btn_nav[btn_right] && m_btn_nav[btn_right]->CursorOverWindow() &&
        m_btn_nav[btn_right]->GetButtonState() == CUIButton::BUTTON_PUSHED)
    {
        MoveMap(Fvector2().set(-m_map_move_step, 0.0f));
    }
    else if (m_btn_nav[btn_down] && m_btn_nav[btn_down]->CursorOverWindow() &&
        m_btn_nav[btn_down]->GetButtonState() == CUIButton::BUTTON_PUSHED)
    {
        MoveMap(Fvector2().set(0.0f, -m_map_move_step));
    }
}

void CUIMapWnd::UpdateLayerSwitcherState()
{
    if (!m_btn_layer_surface && !m_btn_layer_underground)
        return;

    const u32 surfaceMaps = static_cast<u32>(GetGameMaps(EPdaMapLayer::Surface).size());
    const u32 undergroundMaps = static_cast<u32>(GetGameMaps(EPdaMapLayer::Underground).size());
    const bool hasUndergroundMaps = undergroundMaps != 0;

    // Once per change: the layers this window ended up with (an empty underground set hides its button)
    if (!m_layer_switcher_known || m_layer_switcher_surface != surfaceMaps ||
        m_layer_switcher_underground != undergroundMaps)
    {
        m_layer_switcher_known = true;
        m_layer_switcher_surface = surfaceMaps;
        m_layer_switcher_underground = undergroundMaps;
        Msg("[fe_map] layers: surface %u, underground %u", surfaceMaps, undergroundMaps);
    }

    // The switcher stays on the screen whatever the pack has: only the underground button needs underground maps
    // (a pack with one layer used to hide both of them)
    if (m_btn_layer_surface)
    {
        m_btn_layer_surface->Show(true);
        m_btn_layer_surface->Enable(hasUndergroundMaps && m_activeLayer != EPdaMapLayer::Surface);
        UITheme::Select(*m_btn_layer_surface, m_activeLayer == EPdaMapLayer::Surface);
    }
    if (m_btn_layer_underground)
    {
        m_btn_layer_underground->Show(hasUndergroundMaps);
        m_btn_layer_underground->Enable(hasUndergroundMaps && m_activeLayer != EPdaMapLayer::Underground);
        UITheme::Select(*m_btn_layer_underground, m_activeLayer == EPdaMapLayer::Underground);
    }
}

void CUIMapWnd::OnBtnLegend_Push(CUIWindow*, void*)
{
    CUITaskWnd* parent_wnd = smart_cast<CUITaskWnd*>(m_pParentWnd);
    if (parent_wnd)
    {
        parent_wnd->Switch_ShowMapLegend();
    }
}
// void CUIMapWnd::OnBtnUp_Push(   CUIWindow*, void*) { MoveMap( Fvector2().set( 0.0f, m_map_move_step ) ); }
// void CUIMapWnd::OnBtnLeft_Push( CUIWindow*, void*) { MoveMap( Fvector2().set( m_map_move_step, 0.0f ) ); }
// void CUIMapWnd::OnBtnRight_Push(CUIWindow*, void*) { MoveMap( Fvector2().set( -m_map_move_step, 0.0f ) ); }
// void CUIMapWnd::OnBtnDown_Push( CUIWindow*, void*) { MoveMap( Fvector2().set( 0.0f, -m_map_move_step ) ); }

void CUIMapWnd::OnBtnZoomMore_Push(CUIWindow*, void*) { ViewZoomIn(); }
void CUIMapWnd::OnBtnActor_Push(CUIWindow*, void*) { ViewActor(); }
void CUIMapWnd::OnBtnZoomLess_Push(CUIWindow*, void*) { ViewZoomOut(); }
void CUIMapWnd::OnBtnZoomReset_Push(CUIWindow*, void*) { ViewGlobalMap(); }
void CUIMapWnd::OnBtnLayerSurface_Push(CUIWindow*, void*)
{
    SetActiveLayer(EPdaMapLayer::Surface);
}
void CUIMapWnd::OnBtnLayerUnderground_Push(CUIWindow*, void*)
{
    SetActiveLayer(EPdaMapLayer::Underground);
}
