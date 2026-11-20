#pragma once

#include "UIDialogWnd.h"
#include "xrScriptEngine/script_space_forward.hpp"

struct SCallbackInfo;

class CUIDialogWndEx : public CUIDialogWnd, public FactoryObjectBase
{
    typedef CUIDialogWnd inherited;
    typedef xr_vector<SCallbackInfo*> CALLBACKS;
    typedef CALLBACKS::iterator CALLBACK_IT;

private:
    CALLBACKS m_callbacks;
    // The generation of the Lua state this window was made in (CScriptEngine::LuaStateGeneration). The engine may keep
    // a window it adopted (AttachChild) longer than that state lives - e.g. the PDA tab pager of gw_registry: then its
    // Lua references (the callbacks here, the luabind wrapper) point into a closed lua_State and must not be touched
    const u32 m_lua_generation;
    void SendMessage(CUIWindow* pWnd, s16 msg, void* pData = nullptr) override;
    SCallbackInfo* NewCallback();

public:
    // false - the Lua state of this window is closed: no call into Lua, the Lua references are dropped without a release
    bool LuaStateAlive() const;
    bool Load(pcstr xml_name);
    void Register(CUIWindow* pChild);
    void Register(CUIWindow* pChild, pcstr name);

    CUIDialogWndEx();
    ~CUIDialogWndEx() override;

    void AddCallback(pcstr control_id, s16 event, const luabind::functor<void>& lua_function);
    void AddCallback(pcstr control_id, s16 event, const luabind::functor<void>& functor, const luabind::object& object);

    template <typename T>
    T* GetControl(pcstr name);

    pcstr GetDebugType() override { return "CUIDialogWndEx"; }

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CUIDialogWnd, CGameObject);
};
