#include "pch_script.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

#include "UIScriptWnd.h"
#include "xrScriptEngine/script_callback_ex.h"

#include "xrUICore/ListWnd/UIListWnd.h"
#include "xrUICore/TabControl/UITabControl.h"
#include "xrUICore/Buttons/UICheckButton.h"
#include "xrUICore/Buttons/UIRadioButton.h"
#include "xrUICore/MessageBox/UIMessageBox.h"
#include "xrUICore/PropertiesBox/UIPropertiesBox.h"

#if LUA_VERSION_NUM < 502
#   define lua_getuservalue lua_getfenv
#   define lua_setuservalue lua_setfenv
#endif

//UI-controls
class CUIStatic;
class CUIEditBox;
class CUIDialogWnd;
class CUIFrameWindow;
class CUIFrameLineWnd;
class CUIProgressBar;
class CUITabControl;
class CUIListWnd;
class CUIListBox;

template <typename T>
T* CUIDialogWndEx::GetControl(pcstr name)
{
    shared_str n = name;
    CUIWindow* pWnd = FindChild(n);
    if (pWnd == nullptr)
        return nullptr;

    return smart_cast<T*>(pWnd);
}

struct CUIDialogWndExWrapperBase final : public CUIDialogWndEx, public luabind::wrap_base
{
    typedef CUIDialogWndEx inherited;
    typedef CUIDialogWndExWrapperBase self_type;

    // A window that outlived its Lua state (CUIDialogWndEx::LuaStateAlive: the engine kept a window it adopted, e.g. the
    // PDA tab pager of gw_registry, after a restart of the scripts) no longer calls Lua and drops its luabind references
    // without touching Lua: their release crashed in luaL_unref of the closed lua_State when the PDA was destroyed
    bool LuaAlive() const { return LuaStateAlive(); }

    ~CUIDialogWndExWrapperBase() override
    {
        if (LuaAlive())
            return; // luabind releases its references into the living state as usual

        Msg("! CUIScriptWnd [%s] outlived its Lua state: its Lua references are dropped without a release",
            WindowName().c_str());
        // Releasing the references would read the closed lua_State: their small records are leaked on purpose. The
        // swaps leave the members of wrap_base empty (LUA_NOREF, no impl), so its destructor does not touch Lua
        auto& self = luabind::detail::wrap_access::ref(*this);
        auto* strong = new luabind::detail::lua_reference(self.m_strong_ref.state());
        strong->swap(self.m_strong_ref);
        auto* weak = new luabind::weak_ref();
        weak->swap(self);
    }

    bool OnKeyboardAction(int dik, EUIMessages keyboard_action) override
    {
        if (!LuaAlive())
            return inherited::OnKeyboardAction(dik, keyboard_action);
        try
        {
            try
            {
                return luabind::call_member<bool>(this, "OnKeyboard", dik, keyboard_action);
            }
            process_error catch (const std::exception&)
            {
                GEnv.ScriptEngine->print_output(GEnv.ScriptEngine->lua(), "", 1);
            }
        }
        catch (...) {}
        return inherited::OnKeyboardAction(dik, keyboard_action);
    }

    static bool OnKeyboard_static(inherited* ptr, int dik, EUIMessages keyboard_action)
    {
        return ptr->self_type::inherited::OnKeyboardAction(dik, keyboard_action);
    }

    void Update() override
    {
        PERF_INC(ui_script_wnd_calls);
        PERF_SCOPE(ui_script_wnd);
        if (!LuaAlive())
        {
            inherited::Update();
            return;
        }
        try
        {
            try
            {
                luabind::call_member<void>(this, "Update");
                return;
            }
            process_error catch (const std::exception&)
            {
                PERF_INC(ui_script_wnd_ex);
                GEnv.ScriptEngine->print_output(GEnv.ScriptEngine->lua(), "", 1);
            }
        }
        catch (...)
        {
            PERF_INC(ui_script_wnd_ex);
        }
        inherited::Update();
    }

    static void Update_static(inherited* ptr)
    {
        ptr->self_type::inherited::Update();
    }

    bool Dispatch(int cmd, int param) override
    {
        if (!LuaAlive())
            return inherited::Dispatch(cmd, param);
        try
        {
            try
            {
                return luabind::call_member<bool>(this, "Dispatch", cmd, param);
            }
            process_error catch (const std::exception&)
            {
                GEnv.ScriptEngine->print_output(GEnv.ScriptEngine->lua(), "", 1);
            }
        }
        catch (...) {}
        return inherited::Dispatch(cmd, param);
    }

    static bool Dispatch_static(inherited* ptr, int cmd, int param)
    {
        return ptr->self_type::inherited::Dispatch(cmd, param);
    }

    bool NeedCursor() const override
    {
        if (!LuaAlive())
            return inherited::NeedCursor();
        try
        {
            try
            {
                if (luabind::call_member<bool>(this, "NeedCursor"))
                    return true;
            }
            process_error catch (const std::exception&)
            {
                GEnv.ScriptEngine->print_output(GEnv.ScriptEngine->lua(), "", 1);
            }
        }
        catch (...) {}
        return inherited::NeedCursor();
    }

    static bool NeedCursor_static(inherited* ptr)
    {
        return ptr->self_type::inherited::NeedCursor();
    }

    pcstr GetDebugType() override { return "CUIScriptWnd"; }

    bool FillDebugTree(const CUIDebugState& debugState) override
    {
        if (!LuaAlive())
            return inherited::FillDebugTree(debugState);
        if (UiDebuggerEnabled)
        {
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_OpenOnArrow;
            if (debugState.selected == this)
                flags |= ImGuiTreeNodeFlags_Selected;

            inherited::FillDebugTree(debugState);

            const auto& wrap_ref = luabind::detail::wrap_access::ref(*this);

            lua_State* ls = wrap_ref.state();
            const int prev = lua_gettop(ls);
            {
                wrap_ref.get(ls);
                luabind::detail::stack_pop pop{ ls, 1 };

                const auto* obj = static_cast<luabind::detail::object_rep*>(lua_touserdata(ls, -1));

                ImGui::PushID(obj->crep()->name());
                const bool open = ImGui::TreeNodeEx(this, flags, "%s * LUA", obj->crep()->name());
                if (ImGui::IsItemClicked())
                    debugState.select(this);

                if (open)
                {
                    lua_getuservalue(ls, -1);
                    luabind::detail::stack_pop pop2{ ls, 1 };

                    luabind::table members(luabind::from_stack(ls, -1));
                    for (luabind::iterator it(members), end; it != end; ++it)
                    {
                        auto proxy = *it;
                        proxy.push(ls);
                        luabind::detail::stack_pop pop3{ ls, 1 };

                        if (luabind::type(proxy) == LUA_TUSERDATA)
                        {
                            const auto ptr = luabind::detail::get_instance(ls, -1);
                            if (!ptr)
                                continue;

                            const auto inst = ptr->get_instance(luabind::detail::registered_class<CUIWindow>::id).first;
                            if (!inst)
                                continue;

                            ((CUIWindow*)inst)->FillDebugTree(debugState);
                        }
                    }

                    ImGui::TreePop();
                } // if (open)
                ImGui::PopID();
            }
            R_ASSERT(lua_gettop(ls) == prev);

            return true;
        }
        else
        {
            UNUSED(debugState);
            return false;
        }
    }

    void FillDebugInfo() override
    {
        inherited::FillDebugInfo();
        if (!LuaAlive())
            return;

        const auto& wrap_ref = luabind::detail::wrap_access::ref(*this);

        lua_State* ls = wrap_ref.state();
        const int prev = lua_gettop(ls);
        {
            wrap_ref.get(ls);
            luabind::detail::stack_pop pop{ ls, 1 };
            const auto* obj = static_cast<luabind::detail::object_rep*>(lua_touserdata(ls, -1));

            if (ImGui::CollapsingHeader(obj->crep()->name()))
            {
                ImGui::BeginDisabled();

                lua_getuservalue(ls, -1);
                luabind::detail::stack_pop pop2{ ls, 1 };

                luabind::table members(luabind::from_stack(ls, -1));
                for (luabind::iterator it(members), end; it != end; ++it)
                {
                    auto proxy = *it;
                    proxy.push(ls);
                    luabind::detail::stack_pop pop3{ ls, 1 };

                    auto str = luabind::detail::stack_content_by_name(ls, prev);
                    cpcstr name = lua_tostring(ls, -2);
                    if (!name)
                        continue;

                    switch (luabind::type(proxy))
                    {
                    case LUA_TBOOLEAN:
                    {
                        bool boolean = lua_toboolean(ls, -1);
                        ImGui::Checkbox(name, &boolean);
                        break;
                    }
                    case LUA_TNUMBER:
                    {
                        lua_Number number = lua_tonumber(ls, -1);
                        ImGui::DragScalar(name, ImGuiDataType_Double, &number);
                        break;
                    }
                    case LUA_TSTRING:
                    {
                        cpcstr string = lua_tostring(ls, -1);
                        ImGui::Text("%s", string);
                        break;
                    }
                    } // switch (luabind::type(proxy))
                }
                ImGui::EndDisabled();
            }
        }
        R_ASSERT(lua_gettop(ls) == prev);
    }
};

void CUIDialogWndEx::script_register(lua_State* luaState)
{
    using namespace luabind;
    using BaseType = CUIDialogWndEx;
    using WrapType = CUIDialogWndExWrapperBase;

    module(luaState)
    [
        class_<CUIDialogWndEx, luabind::bases<CUIDialogWnd, IFactoryObject>, luabind::default_holder, WrapType>("CUIScriptWnd")
            .def(constructor<>())

            .def("AddCallback",     (void(BaseType::*)(pcstr, s16, const luabind::functor<void>&)) &BaseType::AddCallback)
            .def("AddCallback",     (void(BaseType::*)(pcstr, s16, const luabind::functor<void>&, const luabind::object&)) &BaseType::AddCallback)

            .def("Register",        (void (BaseType::*)(CUIWindow*)) &BaseType::Register)
            .def("Register",        (void (BaseType::*)(CUIWindow*, pcstr)) &BaseType::Register)

            .def("OnKeyboard",      &BaseType::OnKeyboardAction, &WrapType::OnKeyboard_static)
            .def("Update",          &BaseType::Update, &WrapType::Update_static)
            .def("Dispatch",        &BaseType::Dispatch, &WrapType::Dispatch_static)
            .def("Load",            &BaseType::Load)

            .def("NeedCursor",      &BaseType::NeedCursor, &WrapType::NeedCursor_static)

            .def("GetButton",       &BaseType::GetControl<CUIButton>)
            .def("GetMessageBox",   &BaseType::GetControl<CUIMessageBox>)
            .def("GetPropertiesBox",&BaseType::GetControl<CUIPropertiesBox>)
            .def("GetCheckButton",  &BaseType::GetControl<CUICheckButton>)
            .def("GetRadioButton",  &BaseType::GetControl<CUIRadioButton>)
            // .def("GetRadioGroup",   &BaseType::GetControl<CUIRadioGroup>)
            .def("GetStatic",       &BaseType::GetControl<CUIStatic>)
            .def("GetEditBox",      &BaseType::GetControl<CUIEditBox>)
            .def("GetDialogWnd",    &BaseType::GetControl<CUIDialogWnd>)
            .def("GetFrameWindow",  &BaseType::GetControl<CUIFrameWindow>)
            .def("GetFrameLineWnd", &BaseType::GetControl<CUIFrameLineWnd>)
            .def("GetProgressBar",  &BaseType::GetControl<CUIProgressBar>)
            .def("GetTabControl",   &BaseType::GetControl<CUITabControl>)
            .def("GetListBox",      &BaseType::GetControl<CUIListBox>)
            .def("GetListWnd",      &BaseType::GetControl<CUIListWnd>)
    ];
}
