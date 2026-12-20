#include "pch.hpp"

#include "xrCore/Profiling/PerfMetrics.hpp"

#include "UIWindow.h"
#include "UITheme.h"
#include "EditBox/UICustomEdit.h"
#include "EditBox/UIMultiLineEdit.h"

#include <algorithm>

#include "Cursor/UICursor.h"
#include "xrEngine/editor_helper.h"

// Removing a live panel must also stop its editor's text input. A normal
// lost-focus message can commit the value and re-enter the child list.
static void CancelEditorCapture(CUIWindow* current)
{
    while (current->GetKeyboardCapturer())
        current = current->GetKeyboardCapturer();
    if (auto* edit = smart_cast<CUICustomEdit*>(current))
        edit->CaptureFocus(false);
    else if (auto* multi = smart_cast<CUIMultiLineEdit*>(current))
        multi->CaptureFocus(false);
}

void CUIWindow::DetachChildImpl(CUIWindow* self, CUIWindow* pChild)
{
    GW_OVERLAP_HAZARD("CUIWindow::DetachChildImpl");
    R_ASSERT(self);
    R_ASSERT(pChild);
    if (!pChild)
        return;

    if (self->m_pMouseCapturer == pChild)
        self->SetCapture(pChild, false);

    // DetachAll takes the children from the back: look there first. A walk from the front for each child made it
    // O(n^2) (the minimap detaches all its spots every frame, ui/minimap/detach). The same answer: AttachChild
    // refuses a child that is already in the list, so it is there once
    WINDOW_LIST& list = self->m_ChildWndList;
    auto it = (!list.empty() && list.back() == pChild) ? list.end() - 1 : std::find(list.begin(), list.end(), pChild);
    if (it == self->m_ChildWndList.end())
    {
        Msg("! CUIWindow::DetachChild: child is not attached [parent:%s child:%s]",
            self->m_windowName.c_str(), pChild->WindowName().c_str());
        if (pChild->GetParent() == self)
            pChild->SetParent(nullptr);
        return;
    }
    if (self->m_pKeyboardCapturer == pChild)
    {
        if (pChild->GetParent() == self)
            CancelEditorCapture(pChild);
        if (self->m_pKeyboardCapturer == pChild)
            self->SetKeyboardCapture(pChild, false);
    }
    self->m_ChildWndList.erase(it);

    // A deferred detach whose child was attached elsewhere meanwhile (moved between lists during the walk): the
    // new parent owns it now - neither unparent nor delete it
    if (pChild->GetParent() != self)
        return;

    if (pChild->themeBinding)
        UITheme::Detach(*pChild);

    pChild->SetParent(NULL);

    if (pChild->IsAutoDelete())
        xr_delete(pChild);
}

CUIWindow::CUIWindow(pcstr window_name) : m_windowName(window_name)
{
    Show(true);
    Enable(true);
}

namespace
{
CUIWindow::DestroyHook s_destroy_hook = nullptr;
}

void CUIWindow::SetDestroyHook(DestroyHook hook) { s_destroy_hook = hook; }

CUIWindow::~CUIWindow()
{
    if (themeBinding)
        UITheme::Forget(*this);
    if (s_destroy_hook)
        s_destroy_hook(this);

    VERIFY(!(GetParent() && IsAutoDelete()));

    CUIWindow* parent = GetParent();
    bool ad = IsAutoDelete();
    if (parent && !ad)
    {
        // The parent walks its children right now (e.g. a cell removed from a drag-drop list and deleted inside
        // the list's Update): DetachChild would only defer, leaving this dead pointer in the parent's list
        if (parent->m_iterating_depth > 0)
            parent->ForgetDestroyedChild(this);
        else
            parent->CUIWindow::DetachChild(this);
    }

    DetachAll();
}

void CUIWindow::ForgetDestroyedChild(CUIWindow* child)
{
    if (m_pKeyboardCapturer == child)
        SetKeyboardCapture(child, false);
    if (m_pMouseCapturer == child)
        SetCapture(child, false);

    auto it = std::find(m_ChildWndList.begin(), m_ChildWndList.end(), child);
    if (it != m_ChildWndList.end())
    {
        *it = nullptr; // no erase: the walk in progress iterates this vector
        m_has_dead_children = true;
    }
    m_deferred_detach.erase(std::remove(m_deferred_detach.begin(), m_deferred_detach.end(), child),
        m_deferred_detach.end());
}

void CUIWindow::FinishChildWalk()
{
    for (CUIWindow* child : m_deferred_detach)
        DetachChildImpl(this, child);
    m_deferred_detach.clear();

    if (m_has_dead_children)
    {
        m_ChildWndList.erase(std::remove(m_ChildWndList.begin(), m_ChildWndList.end(), nullptr),
            m_ChildWndList.end());
        m_has_dead_children = false;
    }
}

void CUIWindow::Draw()
{
    ++m_iterating_depth;
    for (CUIWindow* child : m_ChildWndList)
    {
        if (!child || !child->IsShown() || child->GetCustomDraw())
            continue;
        child->Draw();
    }
    if (--m_iterating_depth == 0)
        FinishChildWalk();
}

void CUIWindow::Draw(float x, float y)
{
    SetWndPos(Fvector2().set(x, y));
    Draw();
}

void CUIWindow::Update()
{
    bool cursor_on_window = false;
    if (GetUICursor().IsVisible())
    {
        Fvector2 temp = GetUICursor().GetCursorPosition();
        Frect r;
        GetAbsoluteRect(r);
        cursor_on_window = !!r.in(temp);
    }
    // RECEIVE and LOST focus
    if (m_bCursorOverWindow != cursor_on_window)
    {
        if (cursor_on_window)
            OnFocusReceive();
        else
            OnFocusLost();
    }

    if (themeBinding)
        UITheme::Update(*themeBinding);

    ++m_iterating_depth;
    for (CUIWindow* child : m_ChildWndList)
    {
        if (!child || !child->IsShown())
            continue;
        child->Update();
    }
    if (--m_iterating_depth == 0)
        FinishChildWalk();
}

void CUIWindow::AttachChild(CUIWindow* pChild)
{
    GW_OVERLAP_HAZARD("CUIWindow::AttachChild");
    R_ASSERT(pChild);
    if (!pChild)
        return;

    R_ASSERT(!IsChild(pChild));
    pChild->SetParent(this);
    m_ChildWndList.push_back(pChild);
}

void CUIWindow::DetachChild(CUIWindow* pChild)
{
    R_ASSERT(pChild);
    if (!pChild)
        return;

    if (m_iterating_depth > 0)
    {
        m_deferred_detach.push_back(pChild);
        return;
    }
    DetachChildImpl(this, pChild);
}

void CUIWindow::DetachAll()
{
    // Process any deferred detaches first to avoid double-free, and drop the slots of children destroyed
    // during a walk (nullptr)
    FinishChildWalk();

    while (!m_ChildWndList.empty())
        DetachChildImpl(this, m_ChildWndList.back());
}

void CUIWindow::GetAbsoluteRect(Frect& r) const
{
    auto parent = GetParent();
    if (parent == nullptr)
    {
        GetWndRect(r);
        return;
    }
    parent->GetAbsoluteRect(r);

    Frect rr;
    GetWndRect(rr);
    r.left += rr.left;
    r.top += rr.top;
    r.right = r.left + GetWidth();
    r.bottom = r.top + GetHeight();
}

//реакция на мышь
//координаты курсора всегда, кроме начального вызова
//задаются относительно текущего окна

#define DOUBLE_CLICK_TIME 250

bool CUIWindow::OnMouseAction(float x, float y, EUIMessages mouse_action)
{
    cursor_pos.x = x;
    cursor_pos.y = y;

    if (WINDOW_LBUTTON_DOWN == mouse_action)
    {
        static u32 _last_db_click_frame = 0;
        const u32 dwCurTime = Device.dwTimeContinual;

        if ((_last_db_click_frame != Device.dwFrame) && (dwCurTime - m_dwLastClickTime < DOUBLE_CLICK_TIME))
        {
            mouse_action = WINDOW_LBUTTON_DB_CLICK;
            _last_db_click_frame = Device.dwFrame;
        }

        m_dwLastClickTime = dwCurTime;
    }

    if (GetParent() == NULL)
    {
        const Frect& wndRect = GetWndRect();
        if (!wndRect.in(cursor_pos))
            return false;
        //получить координаты относительно окна
        cursor_pos.x -= wndRect.left;
        cursor_pos.y -= wndRect.top;

        // Снять фокус с input-поля при клике в любом месте диалога.
        // Если клик попал на edit box — он восстановит фокус сам через CaptureFocus(true).
        if ((mouse_action == WINDOW_LBUTTON_DOWN || mouse_action == WINDOW_LBUTTON_DB_CLICK) && m_pKeyboardCapturer)
            ReleaseFocusCapture();
    }

    //если есть дочернее окно,захватившее мышь, то
    //сообщение направляем ему сразу
    if (m_pMouseCapturer)
    {
        m_pMouseCapturer->OnMouseAction(cursor_pos.x - m_pMouseCapturer->GetWndRect().left,
            cursor_pos.y - m_pMouseCapturer->GetWndRect().top, mouse_action);
        return true;
    }

    // handle any action
    switch (mouse_action)
    {
    case WINDOW_MOUSE_MOVE: OnMouseMove(); break;
    case WINDOW_MOUSE_WHEEL_DOWN: OnMouseScroll(WINDOW_MOUSE_WHEEL_DOWN); break;
    case WINDOW_MOUSE_WHEEL_UP: OnMouseScroll(WINDOW_MOUSE_WHEEL_UP); break;
    case WINDOW_MOUSE_WHEEL_LEFT: OnMouseScroll(WINDOW_MOUSE_WHEEL_LEFT); break;
    case WINDOW_MOUSE_WHEEL_RIGHT: OnMouseScroll(WINDOW_MOUSE_WHEEL_RIGHT); break;
    case WINDOW_LBUTTON_DOWN:
        if (OnMouseDown(MOUSE_1))
            return true;
        break;
    case WINDOW_RBUTTON_DOWN:
        if (OnMouseDown(MOUSE_2))
            return true;
        break;
    case WINDOW_CBUTTON_DOWN:
        if (OnMouseDown(MOUSE_3))
            return true;
        break;
    case WINDOW_LBUTTON_DB_CLICK:
        if (OnDbClick())
            return true;
        break;
    default: break;
    }

    //Проверка на попадание мыши в окно,
    //происходит в обратном порядке, чем рисование окон
    //(последние в списке имеют высший приоритет)
    //
    // Snapshot the child list before iterating.  A child's OnMouseAction may
    // trigger a Lua callback that adds or removes children from m_ChildWndList
    // (e.g. faction editor's ShowLeaderWarningsForFactions calls InitStatic),
    // which invalidates the iterator and causes a use-after-free crash.
    WINDOW_LIST children_snapshot(m_ChildWndList);
    WINDOW_LIST::reverse_iterator it = children_snapshot.rbegin();

    for (; it != children_snapshot.rend(); ++it)
    {
        CUIWindow* w = (*it);
        if (!w)
            continue; // destroyed during a walk (ForgetDestroyedChild)
        const Frect& wndRect = w->GetWndRect();
        if (wndRect.in(cursor_pos))
        {
            if (w->IsEnabled())
            {
                if (w->OnMouseAction(
                        cursor_pos.x - w->GetWndRect().left, cursor_pos.y - w->GetWndRect().top, mouse_action))
                    return true;
            }
        }
        else if (w->IsEnabled() && w->CursorOverWindow())
        {
            if (w->OnMouseAction(cursor_pos.x - w->GetWndRect().left, cursor_pos.y - w->GetWndRect().top, mouse_action))
                return true;
        }
    }

    return false;
}

void CUIWindow::OnMouseMove() {}
void CUIWindow::OnMouseScroll(float iDirection) {}
bool CUIWindow::OnDbClick()
{
    if (GetMessageTarget())
        GetMessageTarget()->SendMessage(this, WINDOW_LBUTTON_DB_CLICK);
    return false;
}

bool CUIWindow::OnMouseDown(int mouse_btn) { return false; }
void CUIWindow::OnMouseUp(int mouse_btn) {}
void CUIWindow::OnFocusReceive()
{
    m_dwFocusReceiveTime = Device.dwTimeGlobal;
    m_bCursorOverWindow = true;

    if (GetMessageTarget())
        GetMessageTarget()->SendMessage(this, WINDOW_FOCUS_RECEIVED, NULL);
}

void CUIWindow::OnFocusLost()
{
    m_dwFocusReceiveTime = 0;
    m_bCursorOverWindow = false;

    if (GetMessageTarget())
        GetMessageTarget()->SendMessage(this, WINDOW_FOCUS_LOST, NULL);
}

//Сообщение, посылаемое дочерним окном,
//о том, что окно хочет захватить мышь,
//все сообщения от нее будут направляться только
//ему в независимости от того где мышь
void CUIWindow::SetCapture(CUIWindow* pChildWindow, bool capture_status)
{
    if (GetParent())
    {
        GetParent()->SetCapture(this, capture_status);
    }

    if (capture_status)
    {
        //оповестить дочернее окно о потере фокуса мыши
        if (NULL != m_pMouseCapturer)
            m_pMouseCapturer->SendMessage(this, WINDOW_MOUSE_CAPTURE_LOST);

        m_pMouseCapturer = pChildWindow;
    }
    else
    {
        m_pMouseCapturer = NULL;
    }
}

void CUIWindow::ReleaseMouseCaptureTree()
{
    // down the chain first: every capturer forgets its own capturer, no messages (the windows are being hidden)
    CUIWindow* capturer = m_pMouseCapturer;
    m_pMouseCapturer = nullptr;
    if (capturer)
        capturer->ReleaseMouseCaptureTree();
}

//реакция на клавиатуру
bool CUIWindow::OnKeyboardAction(int dik, EUIMessages keyboard_action)
{
    bool result;

    //если есть дочернее окно,захватившее клавиатуру, то
    //сообщение направляем ему сразу
    if (NULL != m_pKeyboardCapturer)
    {
        result = m_pKeyboardCapturer->OnKeyboardAction(dik, keyboard_action);

        if (result)
            return true;
    }

    WINDOW_LIST::reverse_iterator it = m_ChildWndList.rbegin();

    for (; it != m_ChildWndList.rend(); ++it)
    {
        if (*it && (*it)->IsEnabled())
        {
            result = (*it)->OnKeyboardAction(dik, keyboard_action);

            if (result)
                return true;
        }
    }
    return false;
}

//реакция на геймпад
bool CUIWindow::OnControllerAction(int axis, const ControllerAxisState& state, EUIMessages controller_action)
{
    bool result;

    //если есть дочернее окно,захватившее клавиатуру, то
    //сообщение направляем ему сразу
    // XXX: introduce m_pControllerCapturer?
    if (NULL != m_pKeyboardCapturer)
    {
        result = m_pKeyboardCapturer->OnControllerAction(axis, state, controller_action);

        if (result)
            return true;
    }

    WINDOW_LIST::reverse_iterator it = m_ChildWndList.rbegin();

    for (; it != m_ChildWndList.rend(); ++it)
    {
        if (*it && (*it)->IsEnabled())
        {
            result = (*it)->OnControllerAction(axis, state, controller_action);

            if (result)
                return true;
        }
    }
    return false;
}

bool CUIWindow::OnTextInput(pcstr text)
{
    bool result;

    // если есть дочернее окно,захватившее клавиатуру,
    // то сообщение направляем сразу ему
    if (nullptr != m_pKeyboardCapturer)
    {
        result = m_pKeyboardCapturer->OnTextInput(text);

        if (result)
            return true;
    }

    WINDOW_LIST::reverse_iterator it = m_ChildWndList.rbegin();

    for (; it != m_ChildWndList.rend(); ++it)
    {
        if (*it && (*it)->IsEnabled())
        {
            result = (*it)->OnTextInput(text);

            if (result)
                return true;
        }
    }
    return false;
}

void CUIWindow::SetKeyboardCapture(CUIWindow* pChildWindow, bool capture_status)
{
    if (!capture_status && m_pKeyboardCapturer != pChildWindow)
        return;
    if (GetParent() && (capture_status || GetParent()->GetKeyboardCapturer() == this))
        GetParent()->SetKeyboardCapture(this, capture_status);

    if (capture_status)
    {
        if (m_pKeyboardCapturer != pChildWindow)
        {
            // The old editor may release capture from its lost-focus callback.
            // Publish the new receiver first so that callback cannot clear its path.
            auto* previous = m_pKeyboardCapturer;
            m_pKeyboardCapturer = pChildWindow;
            if (previous && previous->GetKeyboardCapturer())
                previous->ReleaseFocusCapture();
            else if (previous)
                previous->SendMessage(this, WINDOW_KEYBOARD_CAPTURE_LOST);
        }
    }
    else
        m_pKeyboardCapturer = NULL;
}

// Рекурсивно идёт вниз по цепочке m_pKeyboardCapturer и отправляет
// WINDOW_KEYBOARD_CAPTURE_LOST конечному узлу (CUICustomEdit), минуя
// переопределения SendMessage в промежуточных окнах (например CUIScrollView).
void CUIWindow::ReleaseFocusCapture()
{
    if (!m_pKeyboardCapturer)
        return;
    auto* previous = m_pKeyboardCapturer;
    m_pKeyboardCapturer = nullptr;
    if (previous->GetKeyboardCapturer())
        previous->ReleaseFocusCapture();
    else
        previous->SendMessage(this, WINDOW_KEYBOARD_CAPTURE_LOST);
}

//обработка сообщений
void CUIWindow::SendMessage(CUIWindow* pWnd, s16 msg, void* pData)
{
    //оповестить дочерние окна
    for (auto it = m_ChildWndList.begin(); m_ChildWndList.end() != it; ++it)
    {
        if (*it && (*it)->IsEnabled())
            (*it)->SendMessage(pWnd, msg, pData);
    }
}

CUIWindow* CUIWindow::GetCurrentMouseHandler() { return GetTop()->GetChildMouseHandler(); }
CUIWindow* CUIWindow::GetChildMouseHandler()
{
    CUIWindow* pWndResult;
    WINDOW_LIST::reverse_iterator it = m_ChildWndList.rbegin();

    for (; it != m_ChildWndList.rend(); ++it)
    {
        if (!*it)
            continue;
        Frect wndRect = (*it)->GetWndRect();
        // very strange code.... i can't understand difference between
        // first and second condition. I Got It from OnMouseAction() method;
        if (wndRect.in(cursor_pos))
        {
            if ((*it)->IsEnabled())
            {
                return pWndResult = (*it)->GetChildMouseHandler();
            }
        }
        else if ((*it)->IsEnabled() && (*it)->CursorOverWindow())
        {
            return pWndResult = (*it)->GetChildMouseHandler();
        }
    }

    return this;
}

//для перевода окна и потомков в исходное состояние
void CUIWindow::Reset()
{
    if (m_pKeyboardCapturer)
        CancelEditorCapture(m_pKeyboardCapturer);
    m_pMouseCapturer    = nullptr;
    m_pKeyboardCapturer = nullptr;
}

void CUIWindow::ResetAll()
{
    for (auto it = m_ChildWndList.begin(); m_ChildWndList.end() != it; ++it)
    {
        if (*it)
            (*it)->Reset();
    }
}

CUIWindow* CUIWindow::GetMessageTarget() { return m_pMessageTarget ? m_pMessageTarget : GetParent(); }

void CUIWindow::NotifyParentScrollViewsAboutChildSizeChanged()
{
    for (CUIWindow* parent = GetParent(); parent; parent = parent->GetParent())
    {
        if (parent->IsScrollView())
            parent->SendMessage(this, CHILD_CHANGED_SIZE, nullptr);
    }
}

bool CUIWindow::IsChild(CUIWindow* pPossibleChild) const
{
    WINDOW_LIST::const_iterator it = std::find(m_ChildWndList.begin(), m_ChildWndList.end(), pPossibleChild);
    return it != m_ChildWndList.end();
}

CUIWindow* CUIWindow::FindChild(const shared_str name)
{
    if (WindowName() == name)
        return this;

    WINDOW_LIST::const_iterator it = m_ChildWndList.begin();
    WINDOW_LIST::const_iterator it_e = m_ChildWndList.end();
    for (; it != it_e; ++it)
    {
        if (!*it)
            continue;
        CUIWindow* pRes = (*it)->FindChild(name);
        if (pRes != NULL)
            return pRes;
    }
    return NULL;
}

void CUIWindow::SetParent(CUIWindow* pNewParent)
{
    R_ASSERT(!(m_pParentWnd && m_pParentWnd->IsChild(this)));

    m_pParentWnd = pNewParent;
}

void CUIWindow::ShowChildren(bool show)
{
    for (auto it = m_ChildWndList.begin(); m_ChildWndList.end() != it; ++it)
        if (*it)
            (*it)->Show(show);
}

static bool is_in(Frect const& a, Frect const& b) // b in a
{
    return (a.x1 < b.x1) && (a.x2 > b.x2) && (a.y1 < b.y1) && (a.y2 > b.y2);
}

bool fit_in_rect(CUIWindow* w, Frect const& vis_rect, float border, float dx16pos) // this = hint wnd
{
    float const cursor_height = 43.0f;
    Fvector2 cursor_pos = GetUICursor().GetCursorPosition();
    if (UI().is_widescreen())
    {
        cursor_pos.x -= dx16pos;
    }

    if (!vis_rect.in(cursor_pos))
    {
        return false;
    }

    Frect rect;
    rect.set(-border, -border, w->GetWidth() - 2.0f * border, w->GetHeight() - 2.0f * border);
    rect.add(cursor_pos.x, cursor_pos.y);

    rect.sub(0.0f, rect.height() - border);
    if (!is_in(vis_rect, rect))
    {
        rect.sub(rect.width() - border, 0.0f);
    }
    if (!is_in(vis_rect, rect))
    {
        rect.add(0.0f, rect.height() - border);
    }
    if (!is_in(vis_rect, rect))
    {
        rect.add(rect.width() - border, cursor_height);
    }

    float yn = rect.top - vis_rect.height() + rect.height() - border + cursor_height;
    if (!is_in(vis_rect, rect))
    {
        rect.sub(0.0f, yn);
    }
    if (!is_in(vis_rect, rect))
    {
        rect.sub(rect.width() - border, 0.0f);
    }

    w->SetWndPos(rect.lt);
    return true;
}

bool CUIWindow::FillDebugTree(const CUIDebugState& debugState)
{
    if (!UiDebuggerEnabled)
    {
        UNUSED(debugState);
        return false;
    }

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_OpenOnArrow;
    if (debugState.selected == this)
        flags |= ImGuiTreeNodeFlags_Selected;
    if (m_ChildWndList.empty())
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_Bullet;

    const bool open = ImGui::TreeNodeEx(this, flags, "%s (%s)", WindowName().c_str(), GetDebugType());

    const bool examined = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    if (examined)
        debugState.examined = this;
    if (ImGui::IsItemClicked())
        debugState.select(this);

    if (debugState.settings.drawWndRects && (IsShown() || examined))
    {
        const auto& focus = UI().Focus();
        auto& colors = debugState.settings.colors;

        Frect rect;
        GetAbsoluteRect(rect);
        UI().ClientToScreenScaled(rect.lt, rect.lt.x, rect.lt.y);
        UI().ClientToScreenScaled(rect.rb, rect.rb.x, rect.rb.y);

        Fcolor color;
        const bool hovered = CursorOverWindow();

        if (examined)
            color = colors.examined;
        else if (focus.GetFocused() == this)
            color = colors.focused;
        else if (debugState.settings.coloredRects)
        {
            const u32 alpha = hovered ? 255 : 200;
            // This is pseudo RNG, so when we are seeding it with 'this' pointer
            // we can expect predictable and stable values (no *blinking* at all)
            CRandom rnd;
            rnd.seed((s32)(intptr_t)this);
            color = color_rgba(rnd.randI(255), rnd.randI(255), rnd.randI(255), alpha);
        }
        else if (focus.IsValuable(this))
            color = hovered ? colors.focusableValuableHovered : colors.focusableValuable;
        else if (focus.IsNonValuable(this))
            color = hovered ? colors.focusableNonValuableHovered : colors.focusableNonValuable;
        else
            color = hovered ? colors.normalHovered : colors.normal;

        const auto mainVP = ImGui::GetMainViewport();
        const auto draw_list = examined ? ImGui::GetForegroundDrawList(mainVP) : ImGui::GetBackgroundDrawList(mainVP);
        draw_list->AddRect((const ImVec2&)rect.lt, (const ImVec2&)rect.rb, color.get_windows());
    }

    if (open)
    {
        for (const auto& child : m_ChildWndList)
        {
            if (child)
                child->FillDebugTree(debugState);
        }
        if (!m_ChildWndList.empty())
            ImGui::TreePop();
    }

    return open;
}

void CUIWindow::FillDebugInfo()
{
    if (!UiDebuggerEnabled)
        return;
    if (!ImGui::CollapsingHeader(CUIWindow::GetDebugType()))
        return;

    ImGui::DragFloat2("Position", (float*)&m_wndPos);
    ImGui::DragFloat2("Size", (float*)&m_wndSize);

    bool v = m_bShowMe;
    if (ImGui::Checkbox("Visible", &v))
        m_bShowMe = v;

    v = m_bIsEnabled;
    if (ImGui::Checkbox("Enabled", &v))
        m_bIsEnabled = v;

    ImGui::Separator();
    ImGui::BeginDisabled();

    v = m_bAutoDelete;
    if (ImGui::Checkbox("Auto delete", &v))
        m_bAutoDelete = v;

    v = m_bCursorOverWindow;
    if (ImGui::Checkbox("Cursor over window", &v))
        m_bCursorOverWindow = v;

    v = m_bCustomDraw;
    if (ImGui::Checkbox("Custom draw", &v))
        v = m_bCustomDraw;

    ImGui::DragFloat2("Last cursor position", (float*)&cursor_pos);
    ImGui::DragScalar("Last click time", ImGuiDataType_U32, &m_dwLastClickTime);
    ImGui::DragScalar("Focus receive time", ImGuiDataType_U32, &m_dwFocusReceiveTime);
    ImGui::EndDisabled();

    ImGui::Separator();
    ImGui::LabelText("Parent", "%s", m_pParentWnd ? m_pParentWnd->WindowName().c_str() : "none");
    ImGui::LabelText("Mouse capturer", "%s", m_pMouseCapturer ? m_pMouseCapturer->WindowName().c_str() : "none");
    ImGui::LabelText("Keyboard capturer", "%s", m_pKeyboardCapturer ? m_pKeyboardCapturer->WindowName().c_str() : "none");
    ImGui::LabelText("Message target", "%s", m_pMessageTarget ? m_pMessageTarget->WindowName().c_str() : "none");
}
