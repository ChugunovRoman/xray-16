////////////////////////////////////////////////////////////////////////////
//	Module 		: script_ini_file_script.cpp
//	Created 	: 25.06.2004
//  Modified 	: 25.06.2004
//	Author		: Dmitriy Iassenev
//	Description : Script ini file class export
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"

#include "script_ini_file.h"
#include "addon_api_ini.h"
#include "xrScriptEngine/Functor.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrScriptEngine/script_wrapper_cache.hpp"

bool r_line(const CScriptIniFile* self, pcstr S, int L, luabind::string& N, luabind::string& V)
{
    THROW3(self->section_exist(S), "Cannot find section", S);

    N = "";
    V = "";

    pcstr n, v;
    bool result = self->r_line(S, L, &n, &v);
    if (!result)
        return false;

    N = n;
    if (v)
        V = v;
    return true;
}

bool r_line2(CScriptIniFile* self, pcstr S, pcstr L, luabind::string& N, luabind::string& V)
{
    VERIFY3(self->section_exist(S), "Cannot find section", S);

    N = "";
    V = "";

    cpcstr v = READ_IF_EXISTS(self, r_string, S, L, nullptr);
    if (!v)
        return false;

    N = S;
    V = v;
    return true;
}

#pragma warning(push)
#pragma warning(disable : 4238)
CScriptIniFile* create_ini_file(lua_State* L, pcstr ini_string)
{
    IReader reader((void*)ini_string, xr_strlen(ini_string));
    // P20 (plans/optimization_mt/15-ini-cache.md): the parse is tagged with the Lua call site
    CScriptIniFile::BeginLuaSource(L, true, nullptr);
    CScriptIniFile* const result = (CScriptIniFile*)xr_new<CInifile>(&reader, FS.get_path("$game_config$")->m_Path);
    CScriptIniFile::EndLuaSource();
    return result;
}
#pragma warning(pop)

//Alundaio: The extended ability to reload system ini after application launch
// The Lua wrapper cache (script_ini_file.h): the wrapper of the system ini. The slot remembers pSettings: a new one
// (reload_system_ini) gets a new wrapper. CScriptIniFile has no luabind::wrap_base class, the generic
// get_back_reference never finds anything for it: any other ini - false, the old path.
static xray::script_wrapper_cache::ObjectSlot s_system_ini_lua_wrapper;

namespace luabind
{
template <>
bool get_back_reference<CScriptIniFile*>(lua_State* L, CScriptIniFile* const& x)
{
    using namespace xray::script_wrapper_cache;
    if (static_cast<const CInifile*>(x) != pSettings)
        return false;
    if (Push(L, s_system_ini_lua_wrapper, x))
        return true;
    luabind::detail::make_pointer_instance(L, x);
    Store(L, s_system_ini_lua_wrapper);
    return true;
}
} // namespace luabind

CScriptIniFile* reload_system_ini()
{
    // The Lua wrapper cache: the wrapper of the old system ini leaves the slot even if the new one lands at its address
    xray::script_wrapper_cache::Release(s_system_ini_lua_wrapper.slot);
    pSettings->Destroy(const_cast<CInifile*>(pSettings));
    string_path fname;
    FS.update_path(fname, "$game_config$", "system.ltx");
    pSettings = xr_new<CInifile>(fname);
    Dbg.InitSectionLists();
    gw::addons::ini::OnConfigsReloaded(); // section handles of plugins point into the destroyed CInifile
    if (g_pGamePersistent)
        g_pGamePersistent->OnSystemIniReloaded();
    return (CScriptIniFile*)pSettings;
}
CScriptIniFile* reload_faction_editor_config()
{
    pSettingsFE->Destroy(const_cast<CInifile*>(pSettingsFE));
    string_path fname;
    FS.update_path(fname, "$game_config$", "faction_editor_config.ltx");
    pSettingsFE = xr_new<CInifile>(fname);
    return (CScriptIniFile*)pSettingsFE;
}

void section_for_each(CScriptIniFile* self, const luabind::functor<void>& functor)
{
    using sections_type = CInifile::Root;
    sections_type& sections = self->sections();

    for (auto& section : sections)
    {
        functor(section->Name.c_str());
    }
}
//Alundaio: END

void CScriptIniFile::script_register(lua_State* luaState)
{
    using namespace luabind;
    using namespace luabind::policy;

    module(luaState)
    [
        class_<CScriptIniFile>("ini_file")
            // lua_State*: the calling Lua thread, takes no Lua argument (P20: the call site of the parse)
            .def(constructor<lua_State*, pcstr>())
            .def(constructor<lua_State*, pcstr, pcstr>())
            //Alundaio: Extend script ini file
            .def("w_bool", &CScriptIniFile::w_bool)
            .def("w_color", &CScriptIniFile::w_color)
            .def("w_fcolor", &CScriptIniFile::w_fcolor)
            .def("w_float", &CScriptIniFile::w_float)
            .def("w_fvector2", &CScriptIniFile::w_fvector2)
            .def("w_fvector3", &CScriptIniFile::w_fvector3)
            .def("w_fvector4", &CScriptIniFile::w_fvector4)
            .def("w_s16", &CScriptIniFile::w_s16)
            .def("w_s32", &CScriptIniFile::w_s32)
            .def("w_s64", &CScriptIniFile::w_s64)
            .def("w_s8", &CScriptIniFile::w_s8)
            .def("w_string", &CScriptIniFile::w_string)
            .def("w_u16", &CScriptIniFile::w_u16)
            .def("w_u32", &CScriptIniFile::w_u32)
            .def("w_u64", &CScriptIniFile::w_u64)
            .def("w_u8", &CScriptIniFile::w_u8)
            .def("save_as", &CScriptIniFile::save_as)
            .def("save_as_direct", &CScriptIniFile::save_as_direct)
            .def("save_at_end", +[](CScriptIniFile* self, bool value) { self->save_at_end(value); })
            .def("remove_line", &CScriptIniFile::remove_line)
            .def("truncate", &CScriptIniFile::truncate)
            .def("set_override_names", +[](CScriptIniFile* self, bool value) { self->set_override_names(value); })
            .def("section_count", &CScriptIniFile::section_count)
            .def("section_for_each", +[](CScriptIniFile* self, const luabind::functor<void>& functor)
            {
                using sections_type = CInifile::Root;
                const sections_type& sections = self->sections();

                for (auto& section : sections)
                {
                    functor(section->Name.c_str());
                }
            })
            .def("set_readonly", +[](CScriptIniFile* self, bool value) { self->set_readonly(value); })
            //Alundaio: END
            .def("fname", +[](const CScriptIniFile* self) { return self->fname(); })
            .def("section_exist", (bool (CScriptIniFile::*)(pcstr) const)&CScriptIniFile::section_exist)
            .def("line_exist", (bool (CScriptIniFile::*)(pcstr, pcstr) const)&CScriptIniFile::line_exist)
            .def("r_clsid", &CScriptIniFile::r_clsid)
            .def("r_bool", (bool (CScriptIniFile::*)(pcstr, pcstr) const)&CScriptIniFile::r_bool)
            .def("r_token", &CScriptIniFile::r_token)
            .def("r_string_wq", +[](CScriptIniFile* self, pcstr S, pcstr L)
            {
                return self->r_string_wb(S, L).c_str();
            })
            .def("r_string_wb", +[](CScriptIniFile* self, pcstr S, pcstr L)
            {
                return self->r_string_wb(S, L).c_str();
            })
            .def("line_count", &CScriptIniFile::line_count)
            .def("r_string", &CScriptIniFile::r_string)
            .def("r_u32", &CScriptIniFile::r_u32)
            .def("r_s32", &CScriptIniFile::r_s32)
            .def("r_float", &CScriptIniFile::r_float)
            .def("r_vector", &CScriptIniFile::r_fvector3)
            .def("r_line", &::r_line, policy_list<out_value<4>, out_value<5>>())
            // XXX: uncomment after we check that out_value policy is working
            //.def("r_line", &::r_line2, policy_list<out_value<4>, out_value<5>>())
            ,

            def("system_ini", +[]()
            {
                return (CScriptIniFile*)pSettings;
            }),
            def("game_ini", +[]()
            {
                return (CScriptIniFile*)pGameIni;
            }),
            def("openxray_ini", +[]()
            {
                return (CScriptIniFile*)pSettingsOpenXRay;
            }),

            def("reload_system_ini", &reload_system_ini),
            def("reload_faction_editor_config", &reload_faction_editor_config),
            def("get_platform", +[]()
            {
#if defined(XR_PLATFORM_WINDOWS)
                return "windows";
#elif defined(XR_PLATFORM_LINUX)
                return "linux";
#elif defined(XR_PLATFORM_FREEBSD)
                return "freebsd";
#elif defined(XR_PLATFORM_APPLE)
                return "macos";
#endif
            }),
            def("get_path_separator", +[]()
            {
#if defined(XR_PLATFORM_WINDOWS)
                return "\\";
#elif defined(XR_PLATFORM_LINUX) || defined(XR_PLATFORM_FREEBSD) || defined(XR_PLATFORM_APPLE)
                return "/";
#endif
            }),
            //Alundaio:: END
            def("create_ini_file", &create_ini_file, adopt<0>()),
            // P20 (plans/optimization_mt/15-ini-cache.md): utils.ini_cached answered from its cache -
            // perf_metrics counter ini/lua_cache_hit (nothing in a build without XR_PERF_METRICS)
            def("perf_count_ini_cache_hit", +[]()
            {
                PERF_INC(ini_lua_cache_hit);
            })
    ];
}
