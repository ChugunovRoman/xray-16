#include "StdAfx.h"
#include "xrUICore/Lines/UILines.h"
#include "xrUICore/UITheme.h"
#include "UITalkDialogWnd.h"
#include "GWAppearance.h"

#include "xrUICore/XML/xrUIXmlParser.h"
#include "UIXmlInit.h"
#include "xrUICore/ScrollView/UIScrollView.h"
#include "xrUICore/Buttons/UI3tButton.h"
#include "UITalkWnd.h"
#include "UIInventoryUtilities.h"
#include "xrUICore/Buttons/UIBtnHint.h"

#include "game_news.h"
#include "Level.h"
#include "Actor.h"
#include "alife_registry_wrappers.h"
#include "UIHelper.h"

CUITalkDialogWnd::CUITalkDialogWnd()
    : CUIWindow("CUITalkDialogWnd"),
      m_uiXml(nullptr),
      m_pParent(nullptr),
      mechanic_mode(false),
      m_ClickedQuestionID(""),
      m_btn_pos(),
      m_btn_upgrade_pos(),
      m_btn_single_pos(),
      UIToUpgradeButton(nullptr),
      UIToExitButton(nullptr),
      UIOurIcon(nullptr),
      UIOthersIcon(nullptr),
      UIQuestionsList(nullptr),
      UIAnswersList(nullptr),
      m_pNameTextFont(nullptr),
      m_iNameTextColor(0),
      m_uOurReplicsColor(0) {}

CUITalkDialogWnd::~CUITalkDialogWnd() { xr_delete(m_uiXml); }

void CUITalkDialogWnd::InitTalkDialogWnd()
{
    const bool modern = gw::appearance::Talk();
    const pcstr TALK_XML = modern ? "myers47_talk.xml" : "talk.xml";
    static constexpr pcstr TALK_CHARACTER_XML = "talk_character.xml";
    static constexpr cpcstr TRADE_CHARACTER_XML = "trade_character.xml";

    m_uiXml = xr_new<CUIXml>();
    m_uiXml->Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, TALK_XML);

    if (!CUIXmlInit::InitWindow(*m_uiXml, "main", 0, this, false))
        SetWndRect({ 0, 0, UI_BASE_WIDTH, UI_BASE_HEIGHT });

    const auto bind = [](CUIWindow* node, pcstr id)
    {
        if (node)
            UITheme::Bind(*node, "talk", "", id);
    };
    for (pcstr id : { "top_background", "bottom_background" })
        bind(UIHelper::CreateStatic(*m_uiXml, id, this, false), id);

    pcstr ourTag = "right_character_icon";
    pcstr othersTag = "left_character_icon";
    if (ShadowOfChernobylMode)
        std::swap(ourTag, othersTag);

    UIOurIcon = UIHelper::CreateStatic(*m_uiXml, ourTag, this, false);
    if (UIOurIcon)
    {
        UIOurIcon->AttachChild(&UICharacterInfoLeft);
        UICharacterInfoLeft.InitCharacterInfo(Fvector2().set(0, 0), UIOurIcon->GetWndSize(),
            TALK_CHARACTER_XML, TRADE_CHARACTER_XML);
    }

    UIOthersIcon = UIHelper::CreateStatic(*m_uiXml, othersTag, this, false);
    if (UIOthersIcon)
    {
        UIOthersIcon->AttachChild(&UICharacterInfoRight);
        UICharacterInfoRight.InitCharacterInfo(Fvector2().set(0, 0), UIOthersIcon->GetWndSize(),
            TALK_CHARACTER_XML, TRADE_CHARACTER_XML);
    }

    // CS/COP order:
    // 1. Our phrases frame
    // 2. Main dialog frame
    UIDialogFrameBottom = UIHelper::CreateStatic(*m_uiXml, "frame_bottom", this, false);
    UIDialogFrameTop = UIHelper::CreateStatic(*m_uiXml, "frame_top", this, false);

    // SOC order:
    // 1. Main dialog frame
    // 2. Our phrases frame
    if (!UIDialogFrameTop)
        UIDialogFrameTop = UIHelper::CreateFrameLine(*m_uiXml, "frame_line_window", 0, this, false);
    if (!UIDialogFrameBottom)
        UIDialogFrameBottom = UIHelper::CreateFrameLine(*m_uiXml, "frame_line_window", 1, this, false);

    // Answers
    UIAnswersList = UIHelper::CreateScrollView(*m_uiXml, "answers_list", UIDialogFrameTop ? UIDialogFrameTop : this);
    UIAnswersList->SetWindowName("---UIAnswersList");

    // Questions
    UIQuestionsList = UIHelper::CreateScrollView(*m_uiXml, "questions_list", UIDialogFrameBottom ? UIDialogFrameBottom : this);
    UIQuestionsList->SetWindowName("---UIQuestionsList");

    //кнопка перехода в режим торговли
    if (m_uiXml->NavigateToNode("reply_counter", 0))
    {
        auto counter = UIHelper::CreateStatic(*m_uiXml, "reply_counter", this);
        counter->SetWindowName("reply_counter");
        counter->Enable(false);
    }
    AttachChild(&UIToTradeButton);
    CUIXmlInit::Init3tButton(*m_uiXml, "button", 0, &UIToTradeButton);

    m_btn_pos[0] = UIToTradeButton.GetWndPos();

    //отдельная кнопка ремонта/модификации (необязательный узел, см. UIToUpgradeButton)
    UIToUpgradeButton = UIHelper::Create3tButton(*m_uiXml, "button_upgrade", this, false);
    if (UIToUpgradeButton)
    {
        m_btn_upgrade_pos = UIToUpgradeButton->GetWndPos();
        // The new footer keeps the left side for the counter. Classic centers a single action.
        if (modern)
            m_btn_single_pos = m_btn_upgrade_pos;
        else
            m_btn_single_pos.set((m_btn_pos[0].x + m_btn_upgrade_pos.x) / 2.0f, m_btn_pos[0].y);
    }
    else
    {
        m_btn_upgrade_pos = m_btn_pos[0];
        m_btn_single_pos = m_btn_pos[0];
    }

    UIToExitButton = UIHelper::Create3tButton(*m_uiXml, "button_exit", this, false);
    if (UIToExitButton)
    {
        m_btn_pos[1] = UIToExitButton->GetWndPos();
        m_btn_pos[2].x = (m_btn_pos[0].x + m_btn_pos[1].x) / 2.0f;
        m_btn_pos[2].y = m_btn_pos[0].y;
    }
    else
    {
        m_btn_pos[1] = m_btn_pos[0];
        m_btn_pos[2] = m_btn_pos[0];
    }

    // шрифт для индикации имени персонажа в окне разговора
    CUIXmlInit::InitFont(*m_uiXml, "font", 0, m_iNameTextColor, m_pNameTextFont);

    CGameFont* pFont = nullptr;
    CUIXmlInit::InitFont(*m_uiXml, "font", 1, m_uOurReplicsColor, pFont);

    bind(UIDialogFrameTop, "frame_top");
    bind(UIDialogFrameBottom, "frame_bottom");
    bind(UIAnswersList, "answers_list");
    bind(UIQuestionsList, "questions_list");
    bind(&UIToTradeButton, "button");
    bind(UIToUpgradeButton, "button_upgrade");
    bind(UIToExitButton, "button_exit");

    Register(&UIToTradeButton);
    AddCallbackStr("question_item", LIST_ITEM_CLICKED, CUIWndCallback::void_function(this, &CUITalkDialogWnd::OnQuestionClicked));

    AddCallback(&UIToTradeButton, BUTTON_CLICKED, CUIWndCallback::void_function(this, &CUITalkDialogWnd::OnTradeClicked));

    if (UIToUpgradeButton)
    {
        Register(UIToUpgradeButton);
        AddCallback(UIToUpgradeButton, BUTTON_CLICKED, CUIWndCallback::void_function(this, &CUITalkDialogWnd::OnUpgradeClicked));
    }

    if (UIToExitButton)
    {
        AddCallback(UIToExitButton, BUTTON_CLICKED, CUIWndCallback::void_function(this, &CUITalkDialogWnd::OnExitClicked));
    }
}

void CUITalkDialogWnd::Show()
{
    InventoryUtilities::SendInfoToActor("ui_talk_show");
    inherited::Show(true);
    inherited::Enable(true);

    ResetAll();

    UI().Focus().LockToWindow(UIQuestionsList);
}

void CUITalkDialogWnd::Hide()
{
    if (UI().Focus().GetLocker() == UIQuestionsList)
        UI().Focus().Unlock();
    InventoryUtilities::SendInfoToActor("ui_talk_hide");
    inherited::Show(false);
    inherited::Enable(false);
    g_btnHint->Discard();
}

void CUITalkDialogWnd::OnQuestionClicked(CUIWindow* w, void*)
{
    UIAnswersList->ScrollToEnd();
    m_ClickedQuestionID = ((CUIQuestionItem*)w)->m_s_value;
    GetMessageTarget()->SendMessage(this, TALK_DIALOG_QUESTION_CLICKED);
}

void CUITalkDialogWnd::OnExitClicked(CUIWindow* w, void*) { m_pParent->StopTalk(); }
void CUITalkDialogWnd::OnTradeClicked(CUIWindow* w, void*)
{
    // With a separate upgrade button this one always opens trade;
    // without it the old behaviour stands: for a mechanic it opens the upgrade window instead.
    if (mechanic_mode && !UIToUpgradeButton)
    {
        GetTop()->SendMessage(this, TALK_DIALOG_UPGRADE_BUTTON_CLICKED);
    }
    else
    {
        GetTop()->SendMessage(this, TALK_DIALOG_TRADE_BUTTON_CLICKED);
    }
}

void CUITalkDialogWnd::OnUpgradeClicked(CUIWindow* w, void*)
{
    GetTop()->SendMessage(this, TALK_DIALOG_UPGRADE_BUTTON_CLICKED);
}

void CUITalkDialogWnd::SetTradeMode() { OnTradeClicked(&UIToTradeButton, 0); }
//пересылаем сообщение родительскому окну для обработки
//и фильтруем если оно пришло от нашего дочернего окна
void CUITalkDialogWnd::SendMessage(CUIWindow* pWnd, s16 msg, void* pData) { CUIWndCallback::OnEvent(pWnd, msg, pData); }
void CUITalkDialogWnd::ClearAll()
{
    UIAnswersList->Clear();
    ClearQuestions();
}

void CUITalkDialogWnd::ClearQuestions() { UIQuestionsList->Clear(); }

void CUITalkDialogWnd::SetOurName(pcstr name)
{
    const auto frameline = smart_cast<CUIFrameLineWnd*>(UIDialogFrameBottom);
    if (!frameline)
        return;
    if (const auto title = frameline->GetTitleText())
        title->SetText(name);
}

void CUITalkDialogWnd::SetOthersName(pcstr name)
{
    const auto frameline = smart_cast<CUIFrameLineWnd*>(UIDialogFrameTop);
    if (!frameline)
        return;
    if (const auto title = frameline->GetTitleText())
        title->SetText(name);
}

void CUITalkDialogWnd::AddQuestion(LPCSTR str, LPCSTR value, int number, bool b_finalizer)
{
    CUIQuestionItem* itm = xr_new<CUIQuestionItem>(m_uiXml, "question_item");
    itm->Init(value, str);
    auto selection = itm->FindChild("answer_selection");
    if (selection)
        selection->Show(number == 0);
    ++number; // zero-based index
    if (selection || number <= 10)
    {
        if (itm->m_num_text)
        {
            string16 buff;
            xr_sprintf(buff, "%d.", !selection && number == 10 ? 0 : number);
            itm->m_num_text->SetText(buff);
        }
        if (number <= 9 || (!selection && number == 10))
            itm->m_text->SetAccelerator(SDL_SCANCODE_1 - 1 + number, true, 0);
    }
    if (b_finalizer)
    {
        itm->m_text->SetAccelerator(kUI_BACK, false, 2);
        itm->m_text->SetAccelerator(kUSE, false, 3);
    }

    itm->SetWindowName("question_item");
    UIQuestionsList->AddWindow(itm, true);
    Register(itm);
}

void CUITalkDialogWnd::AddAnswer(LPCSTR SpeakerName, LPCSTR str, bool bActor)
{
    CUIAnswerItem* itm = xr_new<CUIAnswerItem>(m_uiXml, bActor ? "actor_answer_item" : "other_answer_item");
    itm->Init(str, SpeakerName);
    const bool follow = UIAnswersList->GetCurrentScrollPos() + UIAnswersList->GetHeight() + 2.f >=
        UIAnswersList->GetPadSize().y;
    UIAnswersList->AddWindow(itm, true);
    if (follow)
        UIAnswersList->ScrollToEnd();

    GAME_NEWS_DATA news_data;
    news_data.news_caption = SpeakerName;

    xr_string res = "%c[250,255,232,208]";
    res += str;
    news_data.news_text = res.c_str();

    news_data.m_type = GAME_NEWS_DATA::eTalk;
    CUICharacterInfo& ci = bActor ? UICharacterInfoLeft : UICharacterInfoRight;

    news_data.texture_name = ci.IconName();
    news_data.receive_time = Level().GetGameTime();

    Actor()->game_news_registry->registry().objects().emplace_back(std::move(news_data));
}

void CUITalkDialogWnd::AddIconedAnswer(LPCSTR caption, LPCSTR text, LPCSTR texture_name, LPCSTR templ_name)
{
    CUIAnswerItemIconed* itm = xr_new<CUIAnswerItemIconed>(m_uiXml, templ_name);
    itm->Init(text, caption, texture_name);
    const bool follow = UIAnswersList->GetCurrentScrollPos() + UIAnswersList->GetHeight() + 2.f >=
        UIAnswersList->GetPadSize().y;
    UIAnswersList->AddWindow(itm, true);
    if (follow)
        UIAnswersList->ScrollToEnd();

    GAME_NEWS_DATA news_data;
    news_data.news_caption = caption;
    news_data.news_text._set(text);

    news_data.m_type = GAME_NEWS_DATA::eTalk;
    news_data.texture_name = texture_name;
    news_data.receive_time = Level().GetGameTime();

    Actor()->game_news_registry->registry().objects().emplace_back(std::move(news_data));
}

void CUITalkDialogWnd::AddIconedAnswer(pcstr text, pcstr texture_name, Frect texture_rect, pcstr templ_name)
{
    CUIAnswerItemIconed* itm = xr_new<CUIAnswerItemIconed>(m_uiXml, templ_name);
    itm->Init(text, texture_name, texture_rect);
    const bool follow = UIAnswersList->GetCurrentScrollPos() + UIAnswersList->GetHeight() + 2.f >=
        UIAnswersList->GetPadSize().y;
    UIAnswersList->AddWindow(itm, true);
    if (follow)
        UIAnswersList->ScrollToEnd();

    GAME_NEWS_DATA news_data;
    news_data.news_caption = text;
    news_data.news_text = "";

    news_data.m_type = GAME_NEWS_DATA::eTalk;
    news_data.texture_name = texture_name;
    news_data.receive_time = Level().GetGameTime();

    Actor()->game_news_registry->registry().objects().emplace_back(std::move(news_data));
}

void CUITalkDialogWnd::SetOsoznanieMode(bool b)
{
    if (UIOurIcon)
        UIOurIcon->Show(!b);

    if (UIOthersIcon)
        UIOthersIcon->Show(!b);

    UIAnswersList->Show(!b);

    if (UIDialogFrameTop)
        UIDialogFrameTop->Show(!b);

    UIToTradeButton.Show(!b);

    if (UIToUpgradeButton)
    {
        // Separate buttons: the trade button keeps its own caption for everyone,
        // the upgrade one takes its caption and hint from the xml node.
        // The hotkey belongs to repair here, so the trade hint must not advertise it.
        UIToUpgradeButton->Show(!b && mechanic_mode);

        if (StringTable().has_translation("ui_st_talk_trade_btn_hint"))
            UIToTradeButton.m_hint_text = "ui_st_talk_trade_btn_hint";
        else if (StringTable().has_translation("ui_st_trade_hint"))
            UIToTradeButton.m_hint_text = "ui_st_trade_hint";
        UIToTradeButton.TextItemControl()->SetTextST(
            StringTable().has_translation("ui_st_talk_trade_btn") ? "ui_st_talk_trade_btn" : "ui_st_trade");
    }
    else if (mechanic_mode)
    {
        if (StringTable().has_translation("ui_st_upgrade_hint"))
            UIToTradeButton.m_hint_text = "ui_st_upgrade_hint";
        UIToTradeButton.TextItemControl()->SetTextST("ui_st_upgrade");
    }
    else
    {
        if (StringTable().has_translation("ui_st_trade_hint"))
            UIToTradeButton.m_hint_text = "ui_st_trade_hint";
        UIToTradeButton.TextItemControl()->SetTextST("ui_st_trade");
    }
}

void CUITalkDialogWnd::UpdateButtonsLayout(bool b_disable_break, bool trade_enabled, bool upgrade_enabled)
{
    UIToTradeButton.Show(trade_enabled);

    if (UIToUpgradeButton)
    {
        UIToUpgradeButton->Show(upgrade_enabled);

        if (UIToExitButton)
            UIToExitButton->Show(!b_disable_break);

        if (auto counter = smart_cast<CUIStatic*>(FindChild("reply_counter")))
        {
            const float height = m_uiXml->ReadAttribFlt("questions_list", 0, "height", 166.f) +
                ((!trade_enabled && !upgrade_enabled && !UIToExitButton) ? 38.f : 0.f);
            if (!fsimilar(height, UIQuestionsList->GetHeight()))
                UIQuestionsList->SetHeight(height);
            counter->Show(trade_enabled || upgrade_enabled);
            const auto& rows = UIQuestionsList->Items();
            u32 index = 0, current = 0;
            for (auto window : rows)
            {
                ++index;
                auto row = smart_cast<CUIQuestionItem*>(window);
                if (row && (row->CursorOverWindow() || UI().Focus().GetFocused() == row->m_text))
                    current = index;
            }
            string64 count;
            xr_sprintf(count, "%u / %u", current ? current : (index ? 1u : 0u), index);
            counter->SetText(count);
            UIToTradeButton.TextItemControl()->SetText(StringTable().translate("ui_st_talk_trade_btn").c_str());
            UIToUpgradeButton->TextItemControl()->SetText(StringTable().translate("ui_st_talk_upgrade_btn").c_str());
        }
        if (trade_enabled && upgrade_enabled)
        {
            UIToTradeButton.SetWndPos(m_btn_pos[0]);
            UIToUpgradeButton->SetWndPos(m_btn_upgrade_pos);
        }
        else if (trade_enabled)
        {
            UIToTradeButton.SetWndPos(m_btn_single_pos);
        }
        else if (upgrade_enabled)
        {
            UIToUpgradeButton->SetWndPos(m_btn_single_pos);
        }

        return;
    }

    if (UIToExitButton)
    {
        UIToExitButton->Show(!b_disable_break);

        if (UIToExitButton->IsShown() && UIToTradeButton.IsShown())
        {
            UIToTradeButton.SetWndPos(m_btn_pos[0]);
            UIToExitButton->SetWndPos(m_btn_pos[1]);
        }
        else if (UIToExitButton->IsShown())
        {
            UIToExitButton->SetWndPos(m_btn_pos[2]);
        }
        else if (UIToTradeButton.IsShown())
        {
            UIToTradeButton.SetWndPos(m_btn_pos[2]);
        }
    }
}

void CUITalkDialogWnd::TryScrollAnswersList(bool down)
{
    if (down)
        UIAnswersList->ScrollBar()->TryScrollInc();
    else
        UIAnswersList->ScrollBar()->TryScrollDec();
}

// The global focus can clear while the pointer is still on the highlighted reply.
static CUIQuestionItem* CurrentReply(CUIScrollView* list)
{
    const auto focused = UI().Focus().GetFocused();
    CUIQuestionItem* hovered = nullptr;
    for (auto item : list->Items())
    {
        auto row = dynamic_cast<CUIQuestionItem*>(item);
        if (!row)
            continue;
        if (focused && focused->GetParent() == row)
            return row;
        if (row->CursorOverWindow() && list->CursorOverWindow())
            hovered = row;
    }
    return hovered;
}

void CUITalkDialogWnd::FocusOnNextQuestion(bool next, bool loop) const
{
    // Walk the actual answer order, including rows outside the visible scroll area.
    auto& focus = UI().Focus();
    const auto& items = UIQuestionsList->Items();
    auto current = CurrentReply(UIQuestionsList);
    auto it = std::find(items.begin(), items.end(), current);
    if (it == items.end())
    {
        if (next)
            FocusOnFirstQuestion();
        else
            FocusOnLastQuestion();
        return;
    }

    if (next)
    {
        if (++it == items.end())
        {
            if (loop)
                FocusOnFirstQuestion();
            return;
        }
    }
    else
    {
        if (it == items.begin())
        {
            if (loop)
                FocusOnLastQuestion();
            return;
        }
        --it;
    }

    if (auto row = dynamic_cast<CUIQuestionItem*>(*it))
    {
        UIQuestionsList->ScrollToWindow(row, .5f);
        focus.SetFocused(row->m_text);
    }
}

void CUITalkDialogWnd::FocusOnFirstQuestion() const
{
    const auto questions = UIQuestionsList->Items();
    if (questions.empty())
        return;

    const auto questionItem = dynamic_cast<CUIQuestionItem*>(questions.front());
    if (!questionItem)
        return;

    UIQuestionsList->ScrollToWindow(questionItem, 0.f);
    UI().Focus().SetFocused(questionItem->m_text);
}

void CUITalkDialogWnd::FocusOnLastQuestion() const
{
    const auto questions = UIQuestionsList->Items();
    if (questions.empty())
        return;

    const auto questionItem = dynamic_cast<CUIQuestionItem*>(questions.back());
    if (!questionItem)
        return;

    UIQuestionsList->ScrollToWindow(questionItem, 0.f);
    UI().Focus().SetFocused(questionItem->m_text);
}

bool CUITalkDialogWnd::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    if (keyboard_action == WINDOW_KEY_PRESSED)
    {
        if (IsBinded(kUI_ACCEPT, dik, EKeyContext::UI))
        {
            if (const auto questionItem = CurrentReply(UIQuestionsList))
            {
                questionItem->OnTextClicked(nullptr, nullptr);
                return true;
            }
        }
    }
    return CUIWindow::OnKeyboardAction(dik, keyboard_action);
}

void CUIQuestionItem::SendMessage(CUIWindow* pWnd, s16 msg, void* pData) { CUIWndCallback::OnEvent(pWnd, msg, pData); }
CUIQuestionItem::CUIQuestionItem(CUIXml* xml_doc, LPCSTR path)
    : CUIWindow("CUIQuestionItem")
{
    CUIXmlInit::InitWindow(*xml_doc, path, 0, this);

    m_min_height = xml_doc->ReadAttribFlt(path, 0, "min_height", 15.0f);

    string512 str;

    strconcat(sizeof(str), str, path, ":content_text");
    if (gw::appearance::Talk())
    {
        auto selection = xr_new<CUIStatic>("answer_selection");
        selection->SetWindowName("answer_selection");
        selection->SetAutoDelete(true);
        selection->SetStretchTexture(true);
        selection->InitTexture("gw_reflex_row");
        selection->Show(false);
        selection->Enable(false);
        AttachChild(selection);
    }
    m_text = UIHelper::Create3tButton(*xml_doc, str, this);

    Register(m_text);
    AddCallback(m_text, BUTTON_CLICKED, CUIWndCallback::void_function(this, &CUIQuestionItem::OnTextClicked));

    strconcat(sizeof(str), str, path, ":num_text");
    m_num_text = UIHelper::CreateStatic(*xml_doc, str, this, false);
    UITheme::Bind(*m_text, "talk", path, "question");
    if (m_num_text)
        UITheme::Bind(*m_num_text, "talk", path, "num_text");
}

void CUIQuestionItem::Init(LPCSTR val, LPCSTR text)
{
    m_s_value = val;
    m_text->TextItemControl()->SetText(text);
    m_text->AdjustHeightToText();
    float new_h = _max(m_min_height, m_text->GetWndPos().y + m_text->GetHeight());
    if (auto selection = FindChild("answer_selection"))
    {
        new_h += 4.f;
        m_text->SetHeight(new_h - m_text->GetWndPos().y);
        selection->SetWndSize({GetWidth(), new_h});
        new_h += 3.f;
    }
    SetHeight(new_h);
}

void CUIQuestionItem::Update()
{
    inherited::Update();
    if (auto selection = static_cast<CUIStatic*>(FindChild("answer_selection")))
    {
        const bool focused = UI().Focus().GetFocused() == m_text;
        selection->Show(focused || CursorOverWindow());
        selection->SetTextureColor(focused ? 0xffffffff : 0x99ffffff);
    }
    // The scroll pad observes the row, while state fonts resize its button.
    SetHeight(_max(m_min_height, m_text->GetWndPos().y + m_text->GetHeight()));
}

void CUIQuestionItem::OnTextClicked(CUIWindow* w, void*)
{
    GetMessageTarget()->SendMessage(this, LIST_ITEM_CLICKED, (void*)this);
}

CUIAnswerItem::CUIAnswerItem(CUIXml* xml_doc, LPCSTR path)
    : CUIWindow("CUIAnswerItem")
{
    CUIXmlInit::InitWindow(*xml_doc, path, 0, this);

    m_min_height = xml_doc->ReadAttribFlt(path, 0, "min_height", 15.0f);
    m_bottom_footer = xml_doc->ReadAttribFlt(path, 0, "bottom_footer", 0.0f);

    string512 str;

    strconcat(sizeof(str), str, path, ":content_text");
    if (xr_strcmp(path, "actor_answer_item") == 0 && xml_doc->NavigateToNode("actor_answer_item:rule", 0))
        UIHelper::CreateStatic(*xml_doc, "actor_answer_item:rule", this)->Enable(false);
    m_text = UIHelper::CreateStatic(*xml_doc, str, this);

    strconcat(sizeof(str), str, path, ":name_caption");
    m_name = UIHelper::CreateStatic(*xml_doc, str, this);
    m_text->TextItemControl()->SetThemeColorAlias(color_argb(250, 255, 232, 208));
    UITheme::Bind(*m_text, "talk", path, "content_text");
    UITheme::Bind(*m_name, "talk", path, "name_caption");

    SetAutoDelete(true);
}

void CUIAnswerItem::Init(LPCSTR text, LPCSTR name)
{
    m_name->SetText(name);
    m_text->SetText(text);
    m_text->AdjustHeightToText();
    float new_h = _max(m_min_height, m_text->GetWndPos().y + m_text->GetHeight());
    if (auto rule = FindChild("speaker_rule"))
        rule->SetHeight(new_h);
    new_h += m_bottom_footer;
    SetHeight(new_h);
}

void CUIAnswerItem::Update()
{
    inherited::Update();
    SetHeight(_max(m_min_height, m_text->GetWndPos().y + m_text->GetHeight()) + m_bottom_footer);
}

CUIAnswerItemIconed::CUIAnswerItemIconed(CUIXml* xml_doc, LPCSTR path) : CUIAnswerItem(xml_doc, path)
{
    m_icon = xr_new<CUIStatic>("Icon");
    m_icon->SetAutoDelete(true);
    CUIWindow::AttachChild(m_icon);

    string512 str;
    strconcat(sizeof(str), str, path, ":msg_icon");

    CUIXmlInit::InitStatic(*xml_doc, str, 0, m_icon);
}

void CUIAnswerItemIconed::Init(LPCSTR text, LPCSTR name, LPCSTR texture_name)
{
    xr_string res;
    res += name;
    res += "\\n %c[250,255,232,208]";
    res += text;

    inherited::Init(res.c_str(), "");
    m_icon->InitTexture(texture_name);
    m_icon->TextureOn();
    m_icon->SetStretchTexture(true);
}

void CUIAnswerItemIconed::Init(pcstr text, pcstr texture_name, Frect texture_rect)
{
    inherited::Init(text, "");
    m_icon->InitTexture(texture_name);
    m_icon->SetTextureRect(texture_rect);
    m_icon->TextureOn();
    m_icon->SetStretchTexture(true);
}
