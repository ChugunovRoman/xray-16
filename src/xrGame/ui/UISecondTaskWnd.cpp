////////////////////////////////////////////////////////////////////////////
//	Module 		: UISecondTaskWnd.cpp
//	Created 	: 30.05.2008
//	Author		: Evgeniy Sokolov
//	Description : UI Secondary Task Wnd class impl
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "GWAppearance.h"
#include "UIThemeBridge.h"
#include "xrUICore/UITheme.h"
#include "UISecondTaskWnd.h"
#include "xrUICore/XML/xrUIXmlParser.h"
#include "UIXmlInit.h"
#include "UIHelper.h"
#include "xrUICore/Windows/UIFrameWindow.h"
#include "xrUICore/ScrollView/UIScrollView.h"
#include "xrUICore/Static/UIStatic.h"
#include "xrUICore/Buttons/UI3tButton.h"
#include "xrUICore/Buttons/UICheckButton.h"
#include "xrUICore/Windows/UIFrameLineWnd.h"
#include "xrUICore/ScrollBar/UIFixedScrollBar.h"
#include "xrUICore/Hint/UIHint.h"
#include "GameTaskDefs.h"
#include "GameTask.h"
#include "map_location.h"
#include "UIInventoryUtilities.h"
#include "Level.h"
#include "GametaskManager.h"
#include "Actor.h"

UITaskListWnd::UITaskListWnd() : CUIWindow("UITaskListWnd") {}

void UITaskListWnd::init_from_xml(CUIXml& xml, LPCSTR path)
{
    VERIFY(hint_wnd);
    CUIXmlInit::InitWindow(xml, path, 0, this);

    const XML_NODE stored_root = xml.GetLocalRoot();
    const XML_NODE tmpl_root = xml.NavigateToNode(path, 0);
    xml.SetLocalRoot(tmpl_root);

    m_background = UITheme::Named(UIHelper::CreateFrameWindow(xml, "background_frame", this), "pda_tasks", "background_frame", "second_task_wnd");
    UITheme::Named(gw::native_ui::Decoration(m_background, "auto_static_0"), "pda_tasks", "task_rule", "second_task_wnd");
    m_caption = UITheme::Named(UIHelper::CreateStatic(xml, "t_caption", this), "pda_tasks", "t_caption", "second_task_wnd");
    //	m_counter    = UIHelper::CreateStatic( xml, "t_counter", this );

    m_bt_close = UITheme::Named(UIHelper::Create3tButton(xml, "btn_close", this), "pda_tasks", "btn_close", "second_task_wnd");
    m_bt_close->SetAccelerator(kUI_BACK, false, 2);

    Register(m_bt_close);
    AddCallback(m_bt_close, BUTTON_CLICKED, CUIWndCallback::void_function(this, &UITaskListWnd::OnBtnClose));
    UI().Focus().UnregisterFocusable(m_bt_close);

    m_list = xr_new<CUIScrollView>();
    m_list->SetAutoDelete(true);
    AttachChild(m_list);
    CUIXmlInit::InitScrollView(xml, "task_list", 0, m_list);
    UITheme::Bind(*m_list, "pda_tasks", "second_task_wnd", "task_list");
    if (gw::appearance::ClassicPda("ui.pda_map") && !gw::appearance::ClassicPda("ui.pda_tasks"))
    {
        const float available = 523.f; // inner height of the classic map in both layouts
        const float excess = _max(0.f, GetHeight() - available);
        SetHeight(GetHeight() - excess);
        m_background->SetHeight(m_background->GetHeight() - excess);
        m_list->SetHeight(m_list->GetHeight() - excess);
    }
    m_orig_h = GetHeight();

    m_list->SetWindowName("---second_task_list");
    m_list->m_sort_function = +[](CUIWindow* left, CUIWindow* right) -> bool
    {
        const auto* lpi = smart_cast<UITaskListWndItem*>(left);
        const auto* rpi = smart_cast<UITaskListWndItem*>(right);
        VERIFY(lpi && rpi);
        return lpi->get_priority_task() > rpi->get_priority_task();
    };

    xml.SetLocalRoot(stored_root);
}

bool UITaskListWnd::OnMouseAction(float x, float y, EUIMessages mouse_action)
{
    if (inherited::OnMouseAction(x, y, mouse_action))
    {
        return true;
    }
    return true;
}

void UITaskListWnd::OnMouseScroll(float iDirection)
{
    if (int(iDirection) == WINDOW_MOUSE_WHEEL_UP)
        m_list->ScrollBar()->TryScrollDec();
    else if (int(iDirection) == WINDOW_MOUSE_WHEEL_DOWN)
        m_list->ScrollBar()->TryScrollInc();
}

void UITaskListWnd::Show(bool status)
{
    inherited::Show(status);

    auto& focus = UI().Focus();

    if (status)
    {
        UpdateList();
        GetMessageTarget()->SetKeyboardCapture(this, true);
        focus.LockToWindow(this);

        if (pInput->IsCurrentInputTypeController())
        {
            if (m_list->Empty())
            {
                focus.SetFocused(nullptr);
                UI().GetUICursor().WarpToWindow(m_list, true);
            }
            else
            {
                const auto item = static_cast<UITaskListWndItem*>(m_list->Items()[0]);
                item->Focus();
            }
        }
    }
    else
    {
        if (GetMessageTarget()->GetKeyboardCapturer() == this)
            GetMessageTarget()->SetKeyboardCapture(nullptr, true);
        if (focus.GetLocker() == this)
            focus.Unlock();
        GetMessageTarget()->SendMessage(GetMessageTarget(), WINDOW_KEYBOARD_CAPTURE_LOST, this);
    }

    GetMessageTarget()->SendMessage(this, PDA_TASK_HIDE_HINT, nullptr);
    Enable(status); // hack to prevent m_bt_close intercepting quit from PDA itself
}

void UITaskListWnd::OnFocusReceive()
{
    inherited::OnFocusReceive();
    GetMessageTarget()->SendMessage(this, PDA_TASK_HIDE_HINT, nullptr);
}

void UITaskListWnd::OnFocusLost()
{
    inherited::OnFocusLost();
    GetMessageTarget()->SendMessage(this, PDA_TASK_HIDE_HINT, nullptr);
}

void UITaskListWnd::Update()
{
    inherited::Update();
    //	UpdateCounter();
}

void UITaskListWnd::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    GetMessageTarget()->SendMessage(pWnd, msg, pData);
    inherited::SendMessage(pWnd, msg, pData);
    CUIWndCallback::OnEvent(pWnd, msg, pData);
}

void UITaskListWnd::OnBtnClose(CUIWindow* w, void* d)
{
    Show(false);
    m_bt_close->SetButtonState(CUIButton::BUTTON_NORMAL);
}

void UITaskListWnd::UpdateList()
{
    const int prev_scroll_pos = m_list->GetCurrentScrollPos();

    // Previous tasks may already have expired. Read only the IDs cached on the rows.
    TASK_ID_VECTOR expanded;
    for (auto* row : m_list->Items())
    {
        const auto& id = static_cast<UITaskListWndItem*>(row)->ExpandedTaskId();
        if (!id.empty())
            expanded.push_back(id);
    }
    m_list->Clear();

    u32 count_for_check = 0;
    const vGameTasks& tasks = Level().GameTaskManager().GetGameTasks();

    for (const auto& key : tasks)
    {
        CGameTask* task = key.game_task;

        if (!task || task->GetTaskState() != eTaskStateInProgress)
            continue;
        if (m_show_only_secondary_tasks && task->GetTaskType() == eTaskTypeStoryline)
            continue;

        auto* item = xr_new<UITaskListWndItem>();
        if (item->init_task(task, this, m_list))
        {
            if (std::find(expanded.begin(), expanded.end(), task->m_ID) != expanded.end())
                item->RestoreExpansion();
            m_list->AddWindow(item, true);
            ++count_for_check;
        }
    } // for
    m_list->SetScrollPos(prev_scroll_pos);
}

/*
void UITaskListWnd::UpdateCounter()
{
    u32  m_progress_task_count = Level().GameTaskManager().GetTaskCount( eTaskStateInProgress );
    CGameTask* act_task = Level().GameTaskManager().ActiveTask();
    u32 task2_index     = Level().GameTaskManager().GetTaskIndex( act_task, eTaskStateInProgress );

    string32 buf;
    xr_sprintf( buf, sizeof(buf), "%d / %d", task2_index, m_progress_task_count );
    m_counter->SetText( buf );
}
*/
// - -----------------------------------------------------------------------------------------------

UITaskListWndItem::UITaskListWndItem() : CUIWindow("UITaskListWndItem")
{
     m_color_states[0] = u32(-1);
     m_color_states[1] = u32(-1);
     m_color_states[2] = u32(-1);
}

IC u32 UITaskListWndItem::get_priority_task() const
{
    VERIFY(m_task);
    return m_task->m_priority;
}

bool UITaskListWndItem::init_task(CGameTask* task, UITaskListWnd* parent, CUIScrollView* list)
{
    VERIFY(task);
    if (!task)
    {
        return false;
    }
    m_task = task;
    SetMessageTarget(parent);

    CUIXml xml;
    xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, gw::appearance::ClassicPda("ui.pda_tasks") ? "classic_pda_tasks.xml" : PDA_TASK_XML);

    CUIXmlInit::InitWindow(xml, "second_task_wnd:task_item", 0, this);

    m_name = UITheme::Named(UIHelper::Create3tButton(xml, "second_task_wnd:task_item:name", this), "pda_tasks", "name", "second_task_wnd");
    m_bt_view = UITheme::Named(UIHelper::CreateCheck(xml, "second_task_wnd:task_item:btn_view", this, false), "pda_tasks", "btn_view", "second_task_wnd");
    m_st_story = UIHelper::CreateStatic(xml, "second_task_wnd:task_item:st_story", this, false);
    m_bt_focus = UITheme::Named(UIHelper::Create3tButton(xml, "second_task_wnd:task_item:btn_focus", this), "pda_tasks", "btn_focus", "second_task_wnd");

    m_minHeight = GetHeight();
    m_list = list;
    if (xml.NavigateToNode("second_task_wnd:task_item:expand"))
    {
        m_expand = UITheme::Named(UIHelper::Create3tButton(xml, "second_task_wnd:task_item:expand", this), "pda_tasks", "expand", "second_task_wnd");
        m_detailIcon = UIHelper::CreateStatic(xml, "second_task_wnd:task_item:detail_icon", this);
        m_detailTime = UITheme::Named(UIHelper::CreateStatic(xml, "second_task_wnd:task_item:detail_time", this), "pda_tasks", "detail_time", "second_task_wnd");
        m_detailText = UITheme::Named(UIHelper::CreateStatic(xml, "second_task_wnd:task_item:detail_text", this), "pda_tasks", "detail_text", "second_task_wnd");
        m_detailIcon->Show(false);
        m_detailTime->Show(false);
        m_detailText->Show(false);
        UI().Focus().UnregisterFocusable(m_expand);
    }
    if (m_st_story)
        m_st_story->InitTexture(task->GetTaskType() == eTaskTypeStoryline
            ? "ui_inGame2_PDA_icon_Primary_mission" : "ui_inGame2_PDA_icon_Secondary_mission");

    m_color_states[stt_activ] = CUIXmlInit::GetColor(xml, "second_task_wnd:task_item:activ", 0, u32(-1));
    m_color_states[stt_unread] = CUIXmlInit::GetColor(xml, "second_task_wnd:task_item:unread", 0, u32(-1));
    m_color_states[stt_read] = CUIXmlInit::GetColor(xml, "second_task_wnd:task_item:read", 0, u32(-1));
    update_view();

    if (m_bt_view)
        UI().Focus().UnregisterFocusable(m_bt_view);
    UI().Focus().UnregisterFocusable(m_bt_focus);
    return true;
}

void UITaskListWndItem::hide_hint()
{
    show_hint_can = false;
    show_hint = false;
    GetMessageTarget()->SendMessage(this, PDA_TASK_HIDE_HINT, nullptr);
}

void UITaskListWndItem::Update()
{
    inherited::Update();
    update_view();

    if (!m_expanded && m_task && m_name->CursorOverWindow() && show_hint_can)
    {
        if (Device.dwTimeGlobal > (m_name->FocusReceiveTime() + 700 * Device.time_factor()))
        {
            show_hint = true;
            GetMessageTarget()->SendMessage(this, PDA_TASK_SHOW_HINT, (void*)m_task);
            return;
        }
    }
}

void UITaskListWndItem::update_view()
{
    VERIFY(m_task);
    CMapLocation* ml = m_task->LinkedMapLocation();

    if (m_bt_view)
        m_bt_view->SetCheck(!ml || !ml->SpotEnabled());
    else if (m_expand)
    {
        // A hidden spot can be enabled by the focus action. Only a missing target disables it.
        if (m_bt_focus->IsEnabled() != (ml != nullptr))
            m_bt_focus->Enable(ml != nullptr);
    }
    else
        m_bt_focus->Show(ml && ml->SpotEnabled());

    m_name->TextItemControl()->SetTextST(m_task->m_Title.c_str());
    m_name->AdjustHeightToText();
    const float top = _max(m_minHeight, m_name->GetWndPos().y + m_name->GetHeight() + 10.0f);
    if (m_expanded)
        layout_details(top);
    else if (GetHeight() != top)
    {
        SetHeight(top);
        m_list->ForceUpdate();
    }

    const CGameTask* storyTask = Level().GameTaskManager().ActiveTask(eTaskTypeStoryline);
    const CGameTask* additionalTask = Level().GameTaskManager().ActiveTask(eTaskTypeAdditional);

    const bool active = m_task == storyTask || m_task == additionalTask;
    UITheme::Select(*m_name, active);
    if (active)
    {
        m_name->SetStateTextColor(m_color_states[stt_activ], S_Enabled);
    }
    else if (m_task->m_read)
    {
        m_name->SetStateTextColor(m_color_states[stt_read], S_Enabled);
    }
    else
    {
        m_name->SetStateTextColor(m_color_states[stt_unread], S_Enabled);
    }
}

void UITaskListWndItem::RestoreExpansion()
{
    if (m_expand && !m_expanded)
        toggle_details();
}

void UITaskListWndItem::toggle_details()
{
    hide_hint();
    m_expanded = !m_expanded;
    UITheme::Select(*m_expand, m_expanded);
    m_expandedId = m_expanded ? m_task->m_ID : shared_str{};
    m_expand->InitTexture(m_expanded ? "gw_pda_nav1" : "gw_pda_nav7");
    m_detailTime->Show(m_expanded);
    m_detailText->Show(m_expanded);
    m_detailIcon->Show(m_expanded && !m_task->m_icon_texture_name.empty());
    if (m_detailIcon->IsShown())
        m_detailIcon->InitTexture(m_task->m_icon_texture_name.c_str());
    m_timeMinute = u64(-1);
    update_view();
}

void UITaskListWndItem::layout_details(float top)
{
    const auto now = Level().GetGameTime();
    if (m_timeMinute != now / 60000 || m_description != m_task->m_Description)
    {
        m_timeMinute = now / 60000;
        m_description = m_task->m_Description;
        m_detailText->SetTextST(m_description.empty() ? "" : m_description.c_str());
        m_detailText->AdjustHeightToText();

        xr_string time = InventoryUtilities::GetTimeAndDateAsString(m_task->m_ReceiveTime).c_str();
        if (m_task->m_TimeToComplete > m_task->m_ReceiveTime)
        {
            string512 remaining;
            InventoryUtilities::GetTimePeriodAsString(remaining, sizeof(remaining), now,
                _max(now, m_task->m_TimeToComplete));
            time += "\n";
            time += StringTable().translate("ui_st_time_remains").c_str();
            time += " ";
            time += remaining;
        }
        m_detailTime->SetText(time.c_str());
        m_detailTime->AdjustHeightToText();
    }

    m_detailIcon->SetWndPos(Fvector2().set(m_detailIcon->GetWndPos().x, top));
    m_detailTime->SetWndPos(Fvector2().set(m_detailTime->GetWndPos().x, top));
    const float body = top + _max(m_detailIcon->GetHeight(), m_detailTime->GetHeight()) + 6.0f;
    m_detailText->SetWndPos(Fvector2().set(m_detailText->GetWndPos().x, body));
    const float height = body + m_detailText->GetHeight() + 14.0f;
    if (GetHeight() != height)
    {
        SetHeight(height);
        m_list->ForceUpdate();
    }
}

void UITaskListWndItem::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    if (m_expand && pWnd == m_expand && msg == BUTTON_CLICKED)
    {
        toggle_details();
        return;
    }
    if (pWnd == m_bt_focus)
    {
        if (msg == BUTTON_DOWN)
        {
            GetMessageTarget()->SendMessage(this, PDA_TASK_SET_TARGET_MAP, (void*)m_task);
        }
    }
    if (pWnd == m_bt_view && m_bt_view)
    {
        if (m_bt_view->GetCheck() && msg == BUTTON_CLICKED)
        {
            GetMessageTarget()->SendMessage(this, PDA_TASK_HIDE_MAP_SPOT, (void*)m_task);
            return;
        }
        if (!m_bt_view->GetCheck() && msg == BUTTON_CLICKED)
        {
            GetMessageTarget()->SendMessage(this, PDA_TASK_SHOW_MAP_SPOT, (void*)m_task);
            return;
        }
    }

    if (pWnd == m_name)
    {
        if (msg == BUTTON_DOWN)
        {
            Level().GameTaskManager().SetActiveTask(m_task);
            return;
        }

        if (msg == WINDOW_LBUTTON_DB_CLICK)
        {
            GetMessageTarget()->SendMessage(this, PDA_TASK_SET_TARGET_MAP, (void*)m_task);
        }
    }

    inherited::SendMessage(pWnd, msg, pData);
}

bool UITaskListWndItem::OnMouseAction(float x, float y, EUIMessages mouse_action)
{
    // Handle the row before its buttons so one press cannot trigger two actions.
    if (m_expand && (mouse_action == WINDOW_LBUTTON_DOWN || mouse_action == WINDOW_LBUTTON_DB_CLICK))
    {
        if (x < 0 || y < 0 || x >= GetWidth() || y >= GetHeight())
            return false;

        if ((m_st_story && m_st_story->GetWndRect().in(x, y)) ||
            (m_bt_focus->IsShown() && m_bt_focus->GetWndRect().in(x, y)))
        {
            hide_hint();
            GetMessageTarget()->SendMessage(this, PDA_TASK_SET_TARGET_MAP, m_task);
        }
        else if (m_bt_view && m_bt_view->GetWndRect().in(x, y))
            return inherited::OnMouseAction(x, y, mouse_action);
        else
        {
            if (!m_expanded)
                Level().GameTaskManager().SetActiveTask(m_task);
            toggle_details();
        }
        return true;
    }

    inherited::OnMouseAction(x, y, mouse_action);

    switch (mouse_action)
    {
    case WINDOW_LBUTTON_DOWN:
    case WINDOW_RBUTTON_DOWN:
    case BUTTON_DOWN:
    {
        hide_hint();
        break;
    }
    } // switch

    return true;
}

bool UITaskListWndItem::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    if (inherited::OnKeyboardAction(dik, keyboard_action))
        return true;

    if (CursorOverWindow())
    {
        const auto [x, y] = UI().GetUICursor().GetCursorPosition();

        switch (GetBindedAction(dik, EKeyContext::UI))
        {
        case kUI_ACCEPT:
            m_name->OnMouseAction(x, y, WINDOW_LBUTTON_DOWN);
            return true;
        case kUI_ACTION_1:
            m_bt_focus->OnMouseAction(x, y, WINDOW_LBUTTON_DOWN);
            return true;
        case kUI_ACTION_2:
            if (m_bt_view)
                m_bt_view->OnMouseAction(x, y, WINDOW_LBUTTON_DOWN);
            else if (m_expand)
                toggle_details();
            return true;
        }
    }

    return false;
}

void UITaskListWndItem::Focus() const
{
    UI().Focus().SetFocused(m_name);
}

void UITaskListWndItem::OnFocusReceive()
{
    inherited::OnFocusReceive();
    hide_hint();
    show_hint_can = true;
}

void UITaskListWndItem::OnFocusLost()
{
    inherited::OnFocusLost();
    hide_hint();
}
