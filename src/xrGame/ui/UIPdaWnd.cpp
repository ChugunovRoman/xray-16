#include "StdAfx.h"
#include "GWAppearance.h"
#include "UIThemeBridge.h"
#include "xrUICore/Buttons/UI3tButton.h"
#include "xrUICore/UITheme.h"
#include "UIPdaWnd.h"
#include "PDA.h"

#include "xrUICore/XML/xrUIXmlParser.h"
#include "UIXmlInit.h"
#include "UIInventoryUtilities.h"

#include "Level.h"
#include "UIGameCustom.h"

#include "xrUICore/Static/UIStatic.h"
#include "xrUICore/Windows/UIFrameWindow.h"
#include "xrUICore/TabControl/UITabControl.h"
#include "UIMapWnd.h"
#include "xrUICore/Windows/UIFrameLineWnd.h"
#include "Common/object_broker.h"
#include "UIMessagesWindow.h"
#include "UIMainIngameWnd.h"
#include "xrUICore/TabControl/UITabButton.h"
#include "xrUICore/Static/UIAnimatedStatic.h"

#include "UIHelper.h"
#include "xrUICore/Hint/UIHint.h"
#include "xrUICore/Buttons/UIBtnHint.h"
#include "UITaskWnd.h"
#include "UIFactionWarWnd.h"
#include "UIActorInfo.h"
#include "UIRankingWnd.h"
#include "UILogsWnd.h"
#include "UIScriptWnd.h"

#define PDA_XML "pda.xml"

u32 g_pda_info_state = 0;

void RearrangeTabButtons(CUITabControl* pTab);
CDialogHolder* CurrentDialogHolder();

CUIPdaWnd::CUIPdaWnd() : CUIDialogWnd(CUIPdaWnd::GetDebugType())
{
    pUIMapWnd = nullptr;
    pUITaskWnd = nullptr;
    pUIFactionWarWnd = nullptr;
    pUIActorInfo = nullptr;
    pUIRankingWnd = nullptr;
    pUILogsWnd = nullptr;
    m_hint_wnd = nullptr;
    Init();
}

CUIPdaWnd::~CUIPdaWnd()
{
    if (pUIMapWnd)
        delete_data(pUIMapWnd);
    if (pUITaskWnd)
        delete_data(pUITaskWnd);
    if (pUIFactionWarWnd)
        delete_data(pUIFactionWarWnd);
    if (pUIActorInfo)
        delete_data(pUIActorInfo);
    if (pUIRankingWnd)
        delete_data(pUIRankingWnd);
    if (pUILogsWnd)
        delete_data(pUILogsWnd);
    delete_data(m_hint_wnd);
    if (UINoice)
        delete_data(UINoice);
}

void CUIPdaWnd::Init()
{
    CUIXml uiXml;
    uiXml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, gw::appearance::ClassicPda() ? "classic_pda.xml" : PDA_XML);

    m_pActiveDialog = NULL;
    m_sActiveSection = "";

    CUIXmlInit::InitWindow(uiXml, "main", 0, this);

    UIMainPdaFrame = UIHelper::CreateStatic(uiXml, "background_static", this);
    // The stock frame carries its screen texture on the first auto static.
    auto* screen = gw::native_ui::Decoration(UIMainPdaFrame, "auto_static_0");
    UITheme::Named(screen ? screen : UIMainPdaFrame, "pda", "background_static");
    UITheme::Named(gw::native_ui::Decoration(UIMainPdaFrame, "auto_static_1"), "pda", "background_rule");
    // Keep the original frame coordinates for scripted tabs and the special mode shells.
    taskHost = gw::appearance::ClassicPda("ui.pda_map") ? nullptr : UITheme::Named(UIHelper::CreateStatic(uiXml, "task_host", this, false), "pda", "task_host");
    if (taskHost)
        taskHost->Show(false);

    CUIXmlInit::InitAutoStaticGroup(uiXml, "", 0, this);

    m_caption = UITheme::Named(UIHelper::CreateStatic(uiXml, "caption_static", this, false), "pda", "caption_static");
    m_caption_const = m_caption ? m_caption->GetText() : "";

    // Main buttons background
    CUIWindow* buttons_background = this;
    if (UITheme::Named(UIHelper::CreateFrameLine(uiXml, "mbbackground_frame_line", UIMainPdaFrame, false), "pda", "mbbackground_frame_line"))
        buttons_background = UIMainPdaFrame; // SOC

    // Timer background
    m_clock = UIHelper::CreateStatic(uiXml, "clock_wnd", this, false);
    if (!m_clock)
    {
        const auto timer = UITheme::Named(UIHelper::CreateFrameLine(uiXml, "timer_frame_line", UIMainPdaFrame, false), "pda", "timer_frame_line");
        if (timer && timer->GetTitleText())
            m_clock = timer->GetTitleText(); // SOC
    }

    UITheme::Named(m_clock, "pda", "clock_wnd");
    if (uiXml.NavigateToNode("anim_static")) // XXX: Replace with UIHelper
    {
        auto* anim_static = xr_new<CUIAnimatedStatic>();
        AttachChild(anim_static);
        anim_static->SetAutoDelete(true);
        CUIXmlInit::InitAnimatedStatic(uiXml, "anim_static", 0, anim_static);
    }

    m_btn_close = UITheme::Named(UIHelper::Create3tButton(uiXml, "close_button", this, false), "pda", "close_button");
    if (m_btn_close)
    {
        m_btn_close->SetAccelerator(kUI_BACK, false, 2);
        UI().Focus().UnregisterFocusable(m_btn_close);
    }

    m_hint_wnd = UIHelper::CreateHint(uiXml, "hint_wnd", false);

    if (IsGameTypeSingle())
    {
        pUIMapWnd = xr_new<CUIMapWnd>(m_hint_wnd);
        if (!pUIMapWnd->Init("pda_map.xml", "map_wnd", false))
            xr_delete(pUIMapWnd);

        pUITaskWnd = xr_new<CUITaskWnd>(m_hint_wnd);
        if (!pUITaskWnd->Init())
            xr_delete(pUITaskWnd);

        pUIFactionWarWnd = xr_new<CUIFactionWarWnd>(m_hint_wnd);
        if (!pUIFactionWarWnd->Init())
            xr_delete(pUIFactionWarWnd);

        pUIActorInfo = xr_new<CUIActorInfoWnd>();
        if (!pUIActorInfo->Init())
            xr_delete(pUIActorInfo);

        pUIRankingWnd = xr_new<CUIRankingWnd>();
        if (!pUIRankingWnd->Init())
            xr_delete(pUIRankingWnd);

        pUILogsWnd = xr_new<CUILogsWnd>();
        if (!pUILogsWnd->Init())
            xr_delete(pUILogsWnd);
    }

    UITabControl = xr_new<CUITabControl>();
    UITabControl->SetAutoDelete(true);
    buttons_background->AttachChild(UITabControl);
    CUIXmlInit::InitTabControl(uiXml, "tab", 0, UITabControl, true, ShadowOfChernobylMode);
    if (taskHost && gw::appearance::ClassicPda())
        UITabControl->SetWndPos(Fvector2().set(UITabControl->GetWndPos().x, 20.f));
    UITabControl->SetMessageTarget(this);
    UITabControl->SetAcceleratorsMode(true);

    constexpr std::tuple<pcstr, pcstr> known_soc_tab_ids[] =
    {
        {"0", "eptTasks"},
        {"1", "eptMap"},
        {"2", "eptDiary"},
        {"3", "eptContacts"},
        {"4", "eptStalkersRanking"},
        {"5", "eptStatistics"},
        {"6", "eptEncyclopedia"},
    };

    for (u32 i = 0; i < UITabControl->GetTabsCount(); i++)
    {
        CUITabButton* btn = UITabControl->GetButtonByIndex(i);
        if (!btn || !btn->IsIdDefaultAssigned())
            continue;

        for (const auto& [id, replace] : known_soc_tab_ids)
        {
            if (btn->m_btn_id == id)
            {
                btn->m_btn_id = replace;
                break;
            }
        }
    }

    UITabControl->SetThemeWindow("pda");
    UINoice = xr_new<CUIStatic>("Noise");
    UINoice->SetAutoDelete(true);
    if (!CUIXmlInit::InitStatic(uiXml, "noice_static", 0, UINoice, false))
        xr_delete(UINoice);
    UITheme::Named(UINoice, "pda", "noice_static");

    // XXX: dynamically determine if we need to rearrange the tabs
    if (ClearSkyMode)
        RearrangeTabButtons(UITabControl);
}

void CUIPdaWnd::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    switch (msg)
    {
    case TAB_CHANGED:
    {
        if (pWnd == UITabControl)
        {
            const auto& id = UITabControl->GetActiveId();
            SetActiveSubdialog(id);
        }
        break;
    }
    case BUTTON_CLICKED:
    {
        if (m_btn_close && pWnd == m_btn_close)
        {
            HideDialog();
        }
        break;
    }
    default:
    {
        if (m_pActiveDialog)
            m_pActiveDialog->SendMessage(pWnd, msg, pData);
    }
    };
}

void CUIPdaWnd::Show(bool status)
{
    inherited::Show(status);
    if (status)
    {
        InventoryUtilities::SendInfoToActor("ui_pda");

        if (m_sActiveSection == "eptTasks" && UITabControl->IsShown() &&
            UITabControl->GetActiveId() != m_sActiveSection)
            UITabControl->SetActiveTab(m_sActiveSection);
        else if (!m_sActiveSection.empty())
            SetActiveSubdialog(m_sActiveSection);
        else
        {
            cpcstr subdialog = pUIMapWnd && !pUITaskWnd ? "eptMap" : "eptTasks";
            SetActiveSubdialog(subdialog);
            UITabControl->SetActiveTab(subdialog);
        }
        if (m_pActiveDialog)
            m_pActiveDialog->Show(true);
    }
    else
    {
        InventoryUtilities::SendInfoToActor("ui_pda_hide");
        CurrentGameUI()->UIMainIngameWnd->SetFlashIconState_(CUIMainIngameWnd::efiPdaTask, false);
        if (m_pActiveDialog)
        {
            m_pActiveDialog->Show(false);
            m_pActiveDialog = pUITaskWnd; //hack for script window
        }
        g_btnHint->Discard();
        g_statHint->Discard();
    }
}

void CUIPdaWnd::Update()
{
    inherited::Update();

    if (m_pActiveDialog)
        m_pActiveDialog->Update();

    if (m_clock)
    {
        auto time = GetGameTimeAsString(InventoryUtilities::etpTimeToMinutes);
        if (m_clock->GetParent() != this) // SOC
        {
            const auto date = GetGameDateAsString(InventoryUtilities::edpDateToDay, '/', true);
            xr_sprintf(time, "%s %s", time.c_str(), date.c_str());
        }
        m_clock->SetText(time.c_str());
    }
    if (pUILogsWnd)
    {
        if (GEnv.Render->GetBackendAPI() == IRender::BackendAPI::OpenGL)
            pUILogsWnd->PerformWork();
        else
            Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(pUILogsWnd, &CUILogsWnd::PerformWork));
    }
}

void CUIPdaWnd::SetActiveSubdialog(const shared_str& section)
{
    //if (m_sActiveSection == section)
    //    return;

    if (m_pActiveDialog)
    {
        auto* host = taskHost && taskHost->IsChild(m_pActiveDialog) ? taskHost : UIMainPdaFrame;
        if (host->IsChild(m_pActiveDialog))
            host->DetachChild(m_pActiveDialog);
        host->SetKeyboardCapture(nullptr, true);
        if (taskHost)
            taskHost->Show(false);
        m_pActiveDialog->Show(false);
    }

    const std::tuple<shared_str, pcstr, CUIWindow*> availableWindowsList[] =
    {
        { "eptMap",         nullptr, pUIMapWnd },
        { "eptTasks",       nullptr, pUITaskWnd },
        { "eptFractionWar", nullptr, pUIFactionWarWnd },
        { "eptStatistics",  "ui_pda_actor_info", pUIActorInfo },
        { "eptRanking",     nullptr, pUIRankingWnd },
        { "eptLogs",        nullptr, pUILogsWnd },
    };

    pcstr soc_infoportion{};
    for (const auto& [id, info, wnd] : availableWindowsList)
    {
        if (section == id && wnd)
        {
            m_pActiveDialog = wnd;
            soc_infoportion = info;
            break;
        }
    }

    luabind::functor<CUIDialogWndEx*> functor;
    if (GEnv.ScriptEngine->functor("pda.set_active_subdialog", functor))
    {
        if (CUIDialogWndEx* scriptWnd = functor(section.c_str()))
        {
            scriptWnd->SetHolder(CurrentDialogHolder());
            m_pActiveDialog = scriptWnd;
        }
    }

    if (m_pActiveDialog)
    {
        InventoryUtilities::SendInfoToActor(section.c_str()); // X-Ray extensions
        if (soc_infoportion)
            InventoryUtilities::SendInfoToActor(soc_infoportion); // SOC

        auto* host = taskHost && m_pActiveDialog == pUITaskWnd ? taskHost : UIMainPdaFrame;
        if (host == taskHost)
            host->Show(true);
        if (!host->IsChild(m_pActiveDialog))
            host->AttachChild(m_pActiveDialog);
        host->SetKeyboardCapture(m_pActiveDialog, true);
        m_pActiveDialog->Show(true);
        m_sActiveSection = section;
        SetActiveCaption();
    }
    else
    {
        m_sActiveSection = "";
    }
}

void CUIPdaWnd::SetActiveCaption()
{
    if (!m_caption)
        return;

    TABS_VECTOR* btn_vec = UITabControl->GetButtonsVector();
    TABS_VECTOR::iterator it_b = btn_vec->begin();
    TABS_VECTOR::iterator it_e = btn_vec->end();
    for (; it_b != it_e; ++it_b)
    {
        if ((*it_b)->m_btn_id == m_sActiveSection)
        {
            LPCSTR cur = (*it_b)->TextItemControl()->GetText();
            string256 buf;
            strconcat(sizeof(buf), buf, m_caption_const.c_str(), cur);
            SetCaption(buf);
            return;
        }
    }
}

void CUIPdaWnd::Show_SecondTaskWnd(bool status)
{
    if (pUITaskWnd)
    {
        if (status)
        {
            SetActiveSubdialog("eptTasks");
        }
        pUITaskWnd->Show_TaskListWnd(status);
    }
}

void CUIPdaWnd::Show_MapWnd(bool status)
{
    const bool fullscreen = pUITaskWnd && UITabControl->IsShown();
    if (!status || (!fullscreen && !pUIMapWnd))
        return;

    const shared_str section = fullscreen ? "eptTasks" : "eptMap";
    if (IsShown())
    {
        if (fullscreen && UITabControl->GetActiveId() != section)
            UITabControl->SetActiveTab(section);
        else
            SetActiveSubdialog(section);
    }
    else
        m_sActiveSection = section;
}

void CUIPdaWnd::Show_ContactsWnd(bool status)
{
    if (!status)
        return;

    if (IsShown())
        SetActiveSubdialog("eptContacts");
    else
        m_sActiveSection = "eptContacts";
}

void CUIPdaWnd::Draw()
{
    inherited::Draw();
    //.	DrawUpdatedSections();
    DrawHint();
    if (UINoice)
        UINoice->Draw(); // over all
}

void CUIPdaWnd::DrawHint()
{
    if (m_pActiveDialog == pUITaskWnd && pUITaskWnd)
        pUITaskWnd->DrawHint();
    else if (m_pActiveDialog == pUIMapWnd && pUIMapWnd)
        pUIMapWnd->DrawHint();
    else if (m_pActiveDialog == pUIRankingWnd && pUIRankingWnd)
        pUIRankingWnd->DrawHint();

    if (m_hint_wnd)
        m_hint_wnd->Draw();
}

bool CUIPdaWnd::NeedCursor() const
{
    if (m_pActiveDialog && m_pActiveDialog->IsUsingCursorRightNow())
       return true;

    return CUIDialogWnd::NeedCursor();
}

void CUIPdaWnd::UpdatePda()
{
    if (pUILogsWnd)
        pUILogsWnd->UpdateNews();

    if (m_pActiveDialog == pUITaskWnd && pUITaskWnd)
    {
        pUITaskWnd->ReloadTaskInfo();
    }
}

void CUIPdaWnd::UpdateRankingWnd()
{
    if (pUIRankingWnd && pUIRankingWnd->IsShown())
        pUIRankingWnd->Update();
}

void CUIPdaWnd::Reset()
{
    inherited::ResetAll();

    if (pUIMapWnd)
        pUIMapWnd->Reset();
    if (pUITaskWnd)
        pUITaskWnd->ResetAll();
    if (pUIFactionWarWnd)
        pUIFactionWarWnd->ResetAll();
    if (pUIActorInfo)
        pUIActorInfo->ResetAll();
    if (pUIRankingWnd)
        pUIRankingWnd->ResetAll();
    if (pUILogsWnd)
        pUILogsWnd->ResetAll();
}

void CUIPdaWnd::SetCaption(pcstr text)
{
    if (m_caption)
        m_caption->SetText(text);
}

void RearrangeTabButtons(CUITabControl* pTab)
{
    const auto& buttons = *pTab->GetButtonsVector();

    Fvector2 pos;
    pos.set(buttons.front()->GetWndPos());

    for (const auto& btn : buttons)
    {
        btn->SetWndPos(pos);
        btn->AdjustWidthToText();
        const float size_x = btn->GetWidth() + 30.0f;
        btn->SetWidth(size_x);
        pos.x += size_x - 6.0f;
    }

    pTab->SetWidth(pos.x + 5.0f);
    pos.x = pTab->GetWndPos().x - pos.x;
    pos.y = pTab->GetWndPos().y;
    pTab->SetWndPos(pos);
}

bool CUIPdaWnd::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    const bool cycleTabs = UITabControl->IsShown() && keyboard_action == WINDOW_KEY_PRESSED;
    const bool next = cycleTabs && (dik == SDL_SCANCODE_E || GetBindedAction(dik, EKeyContext::UI) == kUI_TAB_NEXT);
    if (cycleTabs && (next || dik == SDL_SCANCODE_Q || GetBindedAction(dik, EKeyContext::UI) == kUI_TAB_PREV))
    {
        // Registry slots can be hidden or inserted between native tabs.
        xr_vector<CUITabButton*> visible;
        for (auto* button : *UITabControl->GetButtonsVector())
            if (button->IsShown() && button->IsEnabled())
                visible.push_back(button);
        std::sort(visible.begin(), visible.end(), [](const auto* a, const auto* b)
        {
            return a->GetWndPos().x < b->GetWndPos().x;
        });
        auto* current = UITabControl->GetButtonById(UITabControl->GetActiveId());
        const auto it = std::find(visible.begin(), visible.end(), current);
        if (!visible.empty())
        {
            const size_t count = visible.size();
            const size_t step = next ? 1 : count - 1;
            const size_t index = it == visible.end() ? (next ? 0 : count - 1) : (size_t(it - visible.begin()) + step) % count;
            UITabControl->SetActiveTab(visible[index]->m_btn_id);
            return true;
        }
    }
    if (inherited::OnKeyboardAction(dik, keyboard_action))
        return true;
    if (!UITabControl->IsShown())
    {
        // The tabs are hidden by the shell of the special modes (gw_meat_pda.script), the PDA keeps every key then.
        // So the key of the PDA does not reach CUIGameSP::IR_UIOnKeyboardPress, which closes the normal PDA
        // (kACTIVE_JOBS -> ShowPdaMenu): close it here, as the close button of the shell does.
        if (WINDOW_KEY_PRESSED == keyboard_action && IsBinded(kACTIVE_JOBS, dik))
            HideDialog();
        return true;
    }

    return false;
}

bool CUIPdaWnd::OnControllerAction(int axis, const ControllerAxisState& state, EUIMessages controller_action)
{
    if (inherited::OnControllerAction(axis, state, controller_action))
        return true;

    return false;
}
