#include "pch_script.h"

#include "UIItemIconGridWnd.h"
#include "xrScriptEngine/ScriptExporter.hpp"

void CUIItemIconGridWnd::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<CUIItemIconGridWnd, CUIWindow>("CUIItemIconGridWnd")
            .def(constructor<>())
            .def("SetSections", +[](CUIItemIconGridWnd* self, luabind::object sections)
            {
                CUIItemIconGridWnd::TSectionList list;

                for (luabind::iterator I(sections), E; I != E; ++I)
                {
                    luabind::object value = *I;
                    if (luabind::type(value) != LUA_TSTRING)
                        continue;

                    list.push_back(shared_str(luabind::object_cast<pcstr>(value)));
                }

                self->SetSections(list);
            })
            .def("ClearList", &CUIItemIconGridWnd::ClearList)
            .def("ItemCount", &CUIItemIconGridWnd::ItemCount)
            .def("GetSelected", &CUIItemIconGridWnd::GetSelected)
            .def("SelectOne", &CUIItemIconGridWnd::SelectOne)
            .def("SetDraggingEnabled", &CUIItemIconGridWnd::SetDraggingEnabled)
            .def("AddItemLbuttonClickCallback",
                +[](CUIItemIconGridWnd* self, const luabind::functor<void>& functor, const luabind::object& context)
                {
                    self->SetLbuttonCallback(functor, context);
                })
    ];
}
