#pragma once
#include "xrScriptEngine/script_space.hpp"

class CUIWindow;
namespace gw::native_ui
{
void Publish();
CUIWindow* Decoration(CUIWindow* parent, pcstr name);
bool SetLocal(CUIWindow* node, const luabind::object& rows);
}
