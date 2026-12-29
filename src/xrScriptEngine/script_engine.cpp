////////////////////////////////////////////////////////////////////////////
//  Module      : script_engine.cpp
//  Created     : 01.04.2004
//  Modified    : 01.04.2004
//  Author      : Dmitriy Iassenev
//  Description : XRay Script Engine
////////////////////////////////////////////////////////////////////////////

#include "pch.hpp"

#include "Common/Noncopyable.hpp"
#include "xrCore/ModuleLookup.hpp"
#include "xrCore/Debug/xrSentry.hpp"

#include "script_engine.hpp"
#include "script_process.hpp"
#include "script_profiler.hpp"
#include "script_thread.hpp"
#include "BindingsDumper.hpp"
#include "script_wrapper_cache.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrCore/Threading/ScopeLock.hpp"
#ifdef USE_DEBUGGER
#include "script_debugger.hpp"
#endif
#ifdef DEBUG
#include "script_thread.hpp"
#endif

#include "xrLuaFix/xrLuaFix.h"

#include <tracy/TracyLua.hpp>

#include <luabind/class_info.hpp>

#include <stdarg.h>
#include <atomic>

Flags32 g_LuaDebug;
int g_LuaDumpDepth = 0;

#define SCRIPT_GLOBAL_NAMESPACE "_G"

namespace
{
// Lua 5.1 / LuaJIT: runtime errors may leave a non-string on the stack; lua_tostring then yields nullptr.
// GW workaround: never re-enter Lua from here. This helper also runs from the Sentry hook on xrDebug::Fail(),
// where the stack top is not an error object at all but whatever the currently running C function was called
// with. Calling tostring() on such a value can raise from luabind (dispatch_operator: "No such operator
// defined"), turning a recoverable assertion dialog into a hard crash. Report the type instead.
pcstr stringify_lua_top_for_log(lua_State* L, xr_string& storage)
{
    const int err_idx = lua_gettop(L);
    if (err_idx < 1)
        return nullptr;

    // lua_isstring() also accepts numbers, and converting either of them triggers no metamethods.
    if (lua_isstring(L, err_idx))
        return lua_tostring(L, err_idx);

    storage.clear();
    storage += '<';
    storage += lua_typename(L, lua_type(L, err_idx));
    storage += '>';
    return storage.c_str();
}

// 09-content-addons-vfs.md section 6 (C5): a package.loaders entry that finds the `require`d module in the game file
// system - the layers of the addons and the archives the physical package.path does not see. A module name is a path
// with dots for the folder separators, as in package.path; looked up (the first found wins):
//   $game_data$\<name>.script     require("scripts.gw_x.util") -> gamedata\scripts\gw_x\util.script (the old meaning)
//   $game_scripts$\<name>.script  require("gw_x.util")         -> gamedata\scripts\gw_x\util.script
//   the same two with .lua
// The chunk is loaded as is - without file_header (no namespace table, no setfenv): a module runs in the globals of the
// state and gives its table by `return`, exactly as with the physical loader of package.path before; only the UTF-8 BOM
// is stripped (as CScriptEngine::load_buffer does). Chunk name "@<full path>" (as do_file). Errors follow the loaders of
// Lua 5.1: not found - a "\n\tno file" string, a syntax error - an error to the caller of require
int gw_vfs_require_loader(lua_State* L)
{
    pcstr module_name = luaL_checkstring(L, 1);
    const size_t length = xr_strlen(module_name);
    string_path relative;
    // a module name is a dotted name, not a path: what holds a separator is left to the other loaders
    if (!length || length + 8 >= sizeof(relative) || strpbrk(module_name, "/\\:"))
    {
        lua_pushfstring(L, "\n\tno game file system file for module '%s'", module_name);
        return 1;
    }

    xr_strcpy(relative, module_name);
    for (pstr c = relative; *c; ++c)
    {
        if (*c == '.')
            *c = _DELIMITER;
    }

    struct Candidate
    {
        pcstr alias;
        pcstr extension;
    };
    static constexpr Candidate candidates[] = {
        {"$game_data$", ".script"},
        {"$game_scripts$", ".script"},
        {"$game_data$", ".lua"},
        {"$game_scripts$", ".lua"},
    };

    for (const Candidate& candidate : candidates)
    {
        string_path file_name;
        if (!FS.exist(file_name, candidate.alias, relative, candidate.extension))
            continue;

        IReader* reader = FS.r_open(file_name);
        if (!reader)
            continue;

#ifndef MASTER_GOLD
        Msg("* Loading module: %s", file_name);
#endif
        pcstr buffer = static_cast<pcstr>(reader->pointer());
        size_t size = reader->length();
        if (size >= 3 && static_cast<u8>(buffer[0]) == 0xEF && static_cast<u8>(buffer[1]) == 0xBB &&
            static_cast<u8>(buffer[2]) == 0xBF)
        {
            buffer += 3;
            size -= 3;
        }

        string_path chunk_name;
        strconcat(sizeof(chunk_name), chunk_name, "@", file_name);
        const int error = luaL_loadbuffer(L, buffer, size, chunk_name);
        FS.r_close(reader);
        if (error)
        {
            pcstr message = lua_tostring(L, -1);
            return luaL_error(L, "error loading module '%s' from file '%s':\n\t%s", module_name, file_name,
                message ? message : "<no error message>");
        }
        return 1;
    }

    lua_pushfstring(L, "\n\tno file '%s.script' / '%s.lua' in the game file system ($game_data$, $game_scripts$)",
        relative, relative);
    return 1;
}
} // namespace

static const char* file_header_old =
    "local function script_name() \
return \"%s\" \
end \
local this = {} \
%s this %s \
setmetatable(this, {__index = " SCRIPT_GLOBAL_NAMESPACE
    "}) \
setfenv(1, this) ";

static const char* file_header_new =
    "local function script_name() \
return \"%s\" \
end \
local this = {} \
this." SCRIPT_GLOBAL_NAMESPACE " = " SCRIPT_GLOBAL_NAMESPACE
    " \
%s this %s \
setfenv(1, this) ";

static const char* file_header = nullptr;

static void* lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    (void)ud;
    (void)osize;
    if (nsize == 0)
    {
        xr_free(ptr);
        return nullptr;
    }
    return xr_realloc(ptr, nsize);
}

static void* __cdecl luabind_allocator(void* context, const void* pointer, size_t const size)
{
    if (!size)
    {
        void* non_const_pointer = const_cast<LPVOID>(pointer);
        xr_free(non_const_pointer);
        return nullptr;
    }
    if (!pointer)
    {
        return xr_malloc(size);
    }
    void* non_const_pointer = const_cast<LPVOID>(pointer);
    return xr_realloc(non_const_pointer, size);
}

namespace
{
void LuaJITLogError(lua_State* ls, const char* msg)
{
    const char* info = nullptr;
    if (!lua_isnil(ls, -1))
    {
        info = lua_tostring(ls, -1);
        lua_pop(ls, 1);
    }
    Msg("! LuaJIT: %s (%s)", msg, info ? info : "no info");
}
// tries to execute 'jit'+command
bool RunJITCommand(lua_State* ls, const char* command)
{
    string128 buf;
    xr_strcpy(buf, "jit.");
    xr_strcat(buf, command);
    if (luaL_dostring(ls, buf))
    {
        LuaJITLogError(ls, "Unrecognized command");
        return false;
    }
    return true;
}
} // namespace

static void xrSentry_AppendLuaStackFromGEnv(xr_string& out)
{
    if (GEnv.ScriptEngine)
        GEnv.ScriptEngine->format_lua_stack(nullptr, out);
}

const char* const CScriptEngine::GlobalNamespace = SCRIPT_GLOBAL_NAMESPACE;
Lock CScriptEngine::stateMapLock;
u32 CScriptEngine::s_lua_state_generation = 0;

u32 CScriptEngine::LuaStateGeneration() { return s_lua_state_generation; }
xr_unordered_map<lua_State*, CScriptEngine*> CScriptEngine::stateMap;

string4096 CScriptEngine::g_ca_stdout;

void CScriptEngine::reinit()
{
    ZoneScoped;
    stateMapLock.Enter();
    stateMap.reserve(32); // 32 lua states should be enough
    stateMapLock.Leave();
    if (m_virtual_machine)
    {
        if (m_profiler)
            m_profiler->OnDispose(m_virtual_machine);

        // The Lua wrapper cache: the cached wrappers die with this state
        xray::script_wrapper_cache::OnStateReset();
        lua_close(m_virtual_machine);
        UnregisterState(m_virtual_machine);
    }
    m_virtual_machine = lua_newstate(lua_alloc, nullptr);
    ++s_lua_state_generation; // the objects made in the previous state (if any) are stale from now on
    if (!m_virtual_machine)
    {
        Log("! ERROR : Cannot initialize script virtual machine!");
        return;
    }
    RegisterState(m_virtual_machine, this);
#ifdef LUAJIT_GW_FINOBJ
    // 35-lua-gc-finobj.md: the userdata with __gc in a list of their own, the atomic phase of the GC walks only it.
    // Switched on while the state is empty, so no walk of the existing userdata
    luaJIT_gw_finobj(m_virtual_machine, 1);
#endif
#ifdef LUAJIT_GW_PREWALK
    // 42-lua-gc-prewalk.md: the live userdata with __gc checked and grayagain drained in the GC steps, so the atomic
    // phase walks only the dead userdata and the tables written since (always on since 2026-10-18, see plan 41)
    luaJIT_gw_prewalk(m_virtual_machine, LUAJIT_GW_PREWALK_UDATA | LUAJIT_GW_PREWALK_GRAYAGAIN);
#endif
    if (strstr(Core.Params, "-_g"))
        file_header = file_header_new;
    else
        file_header = file_header_old;
    // 50c-commit-growth-analysis.md (plans/optimization_mt): allocated once - reinit runs on every load (a new
    // CALifeSimulator restarts the script engine) and leaked the previous buffer (1 MB or more, load_buffer grows it)
    if (!scriptBuffer)
    {
        scriptBufferSize = 1024 * 1024;
        scriptBuffer = xr_alloc<char>(scriptBufferSize);
    }

    if (m_profiler)
        m_profiler->OnReinit(m_virtual_machine);
}

void CScriptEngine::print_stack(lua_State* L)
{
    if (L == nullptr)
        L = lua();

    xr_string err_buf;
    if (lua_gettop(L) >= 1)
    {
        pcstr err = stringify_lua_top_for_log(L, err_buf);
        if (err && *err)
            script_log(LuaMessageType::Error, "%s", err);
    }

    lua_Debug l_tDebugInfo;
    for (int i = 0; lua_getstack(L, i, &l_tDebugInfo); i++)
    {
        lua_getinfo(L, "nSlu", &l_tDebugInfo);

        if (!xr_strcmp(l_tDebugInfo.what, "C"))
        {
            script_log(LuaMessageType::Error, "%2d : [C  ] %s", i, l_tDebugInfo.name ? l_tDebugInfo.name : "");
        }
        else
        {
            string_path temp;
            if (l_tDebugInfo.name)
                xr_sprintf(temp, "%s(%d)", l_tDebugInfo.name, l_tDebugInfo.linedefined);
            else
                xr_sprintf(temp, "function <%s:%d>", l_tDebugInfo.short_src, l_tDebugInfo.linedefined);

            script_log(LuaMessageType::Error, "%2d : [%3s] %s(%d) : %s", i, l_tDebugInfo.what,
                l_tDebugInfo.short_src, l_tDebugInfo.currentline, temp);
        }

        // Giperion: verbose log
        if (g_LuaDumpDepth > 0)
        {
            script_log(LuaMessageType::Error, "\t Locals: ");
            int VarID = 1;
            pcstr name;

            while ((name = lua_getlocal(L, &l_tDebugInfo, VarID++)) != nullptr)
            {
                luabind::detail::stack_pop pop{ L, 1 };
                log_value(L, name, 1);
            }
        }
        // -Giperion
    }
}

void CScriptEngine::format_lua_stack(lua_State* L, xr_string& out)
{
    if (L == nullptr)
        L = lua();

    out.clear();
    xr_string err_buf;
    if (lua_gettop(L) >= 1)
    {
        pcstr err = stringify_lua_top_for_log(L, err_buf);
        if (err && *err)
        {
            out += "lua_err_at_tos: ";
            out += err;
            out += "\n";
        }
    }

    lua_Debug l_tDebugInfo{};
    for (int i = 0; lua_getstack(L, i, &l_tDebugInfo); i++)
    {
        lua_getinfo(L, "nSlu", &l_tDebugInfo);
        string_path line{};
        if (!xr_strcmp(l_tDebugInfo.what, "C"))
        {
            xr_sprintf(line, "%2d : [C  ] %s\n", i, l_tDebugInfo.name ? l_tDebugInfo.name : "");
        }
        else
        {
            string_path temp;
            if (l_tDebugInfo.name)
                xr_sprintf(temp, "%s(%d)", l_tDebugInfo.name, l_tDebugInfo.linedefined);
            else
                xr_sprintf(temp, "function <%s:%d>", l_tDebugInfo.short_src, l_tDebugInfo.linedefined);
            xr_sprintf(line, "%2d : [%3s] %s(%d) : %s\n", i, l_tDebugInfo.what, l_tDebugInfo.short_src,
                l_tDebugInfo.currentline, temp);
        }
        out += line;
    }
}

void CScriptEngine::log_value(lua_State* L, pcstr name, int depth)
{
    using namespace luabind::detail;

    string32 tab_buffer{};
    FillMemory(tab_buffer, std::min(int(sizeof(tab_buffer) - 1), depth), '\t');

    string256 value{};
    char colon{ ':' };
    bool log_table{};

    const int ntype = lua_type(L, -1);
    pcstr type = lua_typename(L, ntype);

    switch (ntype)
    {
    case LUA_TNIL:
    case LUA_TFUNCTION:
    case LUA_TTHREAD:
        colon = '\0';
        break;

    case LUA_TNUMBER:
        xr_sprintf(value, "%f", lua_tonumber(L, -1));
        break;

    case LUA_TBOOLEAN:
        xr_sprintf(value, "%s", lua_toboolean(L, -1) ? "true" : "false");
        break;

    case LUA_TSTRING:
        xr_sprintf(value, "%.255s", lua_tostring(L, -1));
        break;

    case LUA_TTABLE:
        if (depth <= g_LuaDumpDepth)
            log_table = true;
        else
            xr_sprintf(value, "[...]");
        break;

    case LUA_TUSERDATA:
        if (const auto* object = get_instance(L, -1))
        {
            if (const auto* rep = object->crep())
            {
                type = rep->name();
                if (depth <= g_LuaDumpDepth)
                {
                    lua_getfenv(L, -1);
                    log_table = true;
                }
                else
                    xr_sprintf(value, "[...]");
                break;
            }
        }
        [[fallthrough]];

    default: xr_strcpy(value, "[not available]"); break;
    }

    script_log(LuaMessageType::Error, "%s %s %s %c %s", tab_buffer, type, name, colon, value);
    if (log_table)
    {
        luabind::table members(luabind::from_stack(L, -1));
        for (luabind::iterator it(members), end; it != end; ++it)
        {
            auto proxy = *it;
            proxy.push(L);
            stack_pop pop{ L, 1 };
            if (lua_iscfunction(L, -1))
                continue;
            log_value(L, lua_tostring(L, -2), depth + 1);
        }

        if (ntype == LUA_TUSERDATA)
            lua_pop(L, 1);
    }
}

bool CScriptEngine::parse_namespace(pcstr caNamespaceName, pstr b, size_t b_size, pstr c, size_t c_size)
{
    *b = 0;
    *c = 0;
    pstr S2;
    STRCONCAT(S2, caNamespaceName);
    pstr S = S2;
    for (int i = 0;; i++)
    {
        if (!xr_strlen(S))
        {
            script_log(LuaMessageType::Error, "the namespace name %s is incorrect!", caNamespaceName);
            return false;
        }
        pstr S1 = strchr(S, '.');
        if (S1)
            *S1 = 0;
        if (i)
            xr_strcat(b, b_size, "{");
        xr_strcat(b, b_size, S);
        xr_strcat(b, b_size, "=");
        if (i)
            xr_strcat(c, c_size, "}");
        if (S1)
            S = ++S1;
        else
            break;
    }
    return true;
}

bool CScriptEngine::load_buffer(
    lua_State* L, LPCSTR caBuffer, size_t tSize, LPCSTR caScriptName, LPCSTR caNameSpaceName)
{
    // Strip UTF-8 BOM if present
    if (tSize >= 3 &&
        static_cast<u8>(caBuffer[0]) == 0xEF &&
        static_cast<u8>(caBuffer[1]) == 0xBB &&
        static_cast<u8>(caBuffer[2]) == 0xBF)
    {
        caBuffer += 3;
        tSize -= 3;
    }

    int l_iErrorCode;
    if (caNameSpaceName && xr_strcmp(GlobalNamespace, caNameSpaceName))
    {
        string512 insert, a, b;
        LPCSTR header = file_header;
        if (!parse_namespace(caNameSpaceName, a, sizeof(a), b, sizeof(b)))
            return false;
        xr_sprintf(insert, header, caNameSpaceName, a, b);
        const size_t str_len = xr_strlen(insert);
        const size_t total_size = str_len + tSize;
        if (total_size >= scriptBufferSize)
        {
            scriptBufferSize = total_size;
            scriptBuffer = (char*)xr_realloc(scriptBuffer, scriptBufferSize);
        }
        xr_strcpy(scriptBuffer, total_size, insert);
        CopyMemory(scriptBuffer + str_len, caBuffer, tSize);
        l_iErrorCode = luaL_loadbuffer(L, scriptBuffer, tSize + str_len, caScriptName);
    }
    else
        l_iErrorCode = luaL_loadbuffer(L, caBuffer, tSize, caScriptName);
    if (l_iErrorCode)
    {
        print_output(L, caScriptName, l_iErrorCode);
        on_error(L);
        return false;
    }
    return true;
}

bool CScriptEngine::do_file(LPCSTR caScriptName, LPCSTR caNameSpaceName)
{
    int start = lua_gettop(lua());
    string_path l_caLuaFileName;
    IReader* l_tpFileReader = FS.r_open(caScriptName);
    if (!l_tpFileReader)
    {
        script_log(LuaMessageType::Error, "Cannot open file \"%s\"", caScriptName);
        return false;
    }
    strconcat(sizeof(l_caLuaFileName), l_caLuaFileName, "@", caScriptName);
    if (!load_buffer(lua(), static_cast<LPCSTR>(l_tpFileReader->pointer()), l_tpFileReader->length(), l_caLuaFileName,
            caNameSpaceName))
    {
        // VERIFY(lua_gettop(lua())>=4);
        // lua_pop(lua(), 4);
        // VERIFY(lua_gettop(lua())==start-3);
        lua_settop(lua(), start);
        FS.r_close(l_tpFileReader);
        return false;
    }
    FS.r_close(l_tpFileReader);
    int errFuncId = -1;
#ifdef USE_DEBUGGER
    if (debugger())
        errFuncId = debugger()->PrepareLua(lua());
#endif
    if (0) //.
    {
        for (int i = 0; lua_type(lua(), -i - 1); i++)
            Msg("%2d : %s", -i - 1, lua_typename(lua(), lua_type(lua(), -i - 1)));
    }
    // because that's the first and the only call of the main chunk - there is no point to compile it
    // luaJIT_setmode(lua(), 0, LUAJIT_MODE_ENGINE|LUAJIT_MODE_OFF); // Oles
    int l_iErrorCode = lua_pcall(lua(), 0, 0, (-1 == errFuncId) ? 0 : errFuncId); // new_Andy
// luaJIT_setmode(lua(), 0, LUAJIT_MODE_ENGINE|LUAJIT_MODE_ON); // Oles
#ifdef USE_DEBUGGER
    if (debugger())
        debugger()->UnPrepareLua(lua(), errFuncId);
#endif
    if (l_iErrorCode)
    {
        print_output(lua(), caScriptName, l_iErrorCode);
        on_error(lua());
        lua_settop(lua(), start);
        return false;
    }
    return true;
}

bool CScriptEngine::load_file_into_namespace(LPCSTR caScriptName, LPCSTR caNamespaceName)
{
    int start = lua_gettop(lua());
    if (!do_file(caScriptName, caNamespaceName))
    {
        lua_settop(lua(), start);
        return false;
    }
    VERIFY(lua_gettop(lua()) == start);
    return true;
}

bool CScriptEngine::namespace_loaded(LPCSTR name, bool remove_from_stack)
{
    [[maybe_unused]] int start = lua_gettop(lua());

    lua_pushstring(lua(), GlobalNamespace);
    lua_rawget(lua(), LUA_GLOBALSINDEX);
    string256 S2 = {0};
    xr_strcpy(S2, name);
    pstr S = S2;
    for (;;)
    {
        if (!xr_strlen(S))
        {
            VERIFY(lua_gettop(lua()) >= 1);
            lua_pop(lua(), 1);
            VERIFY(start == lua_gettop(lua()));
            return false;
        }
        pstr S1 = strchr(S, '.');
        if (S1)
            *S1 = 0;
        lua_pushstring(lua(), S);
        lua_rawget(lua(), -2);
        if (lua_isnil(lua(), -1))
        {
            // lua_settop(lua(), 0);
            VERIFY(lua_gettop(lua()) >= 2);
            lua_pop(lua(), 2);
            VERIFY(start == lua_gettop(lua()));
            return false; // there is no namespace!
        }
        else if (!lua_istable(lua(), -1))
        {
            // lua_settop(lua(), 0);
            VERIFY(lua_gettop(lua()) >= 1);
            lua_pop(lua(), 1);
            VERIFY(start == lua_gettop(lua()));
            FATAL(" Error : the namespace name is already being used by the non-table object!\n");
            return false;
        }
        lua_remove(lua(), -2);
        if (S1)
            S = ++S1;
        else
            break;
    }
    if (!remove_from_stack)
        VERIFY(lua_gettop(lua()) == start + 1);
    else
    {
        VERIFY(lua_gettop(lua()) >= 1);
        lua_pop(lua(), 1);
        VERIFY(lua_gettop(lua()) == start);
    }
    return true;
}

bool CScriptEngine::object(LPCSTR identifier, int type)
{
    [[maybe_unused]] int start = lua_gettop(lua());

    lua_pushnil(lua());
    while (lua_next(lua(), -2))
    {
        if (lua_type(lua(), -1) == type && !xr_strcmp(identifier, lua_tostring(lua(), -2)))
        {
            VERIFY(lua_gettop(lua()) >= 3);
            lua_pop(lua(), 3);
            VERIFY(lua_gettop(lua()) == start - 1);
            return true;
        }
        lua_pop(lua(), 1);
    }
    VERIFY(lua_gettop(lua()) >= 1);
    lua_pop(lua(), 1);
    VERIFY(lua_gettop(lua()) == start - 1);
    return false;
}

bool CScriptEngine::object(LPCSTR namespace_name, LPCSTR identifier, int type)
{
    [[maybe_unused]] int start = lua_gettop(lua());

    if (xr_strlen(namespace_name) && !namespace_loaded(namespace_name, false))
    {
        VERIFY(lua_gettop(lua()) == start);
        return false;
    }
    bool result = object(identifier, type);
    VERIFY(lua_gettop(lua()) == start);
    return result;
}

luabind::object CScriptEngine::name_space(LPCSTR namespace_name)
{
    string256 S1 = {0};
    xr_strcpy(S1, namespace_name);
    pstr S = S1;
    luabind::object lua_namespace = luabind::globals(lua());
    for (;;)
    {
        if (!xr_strlen(S))
            return lua_namespace;
        pstr I = strchr(S, '.');
        if (!I)
            return lua_namespace[(const char*)S];
        *I = 0;
        lua_namespace = lua_namespace[(const char*)S];
        S = I + 1;
    }
}

namespace
{
CScriptEngine::ErrorMessageHook g_error_message_hook = nullptr;
} // namespace

void CScriptEngine::SetErrorMessageHook(ErrorMessageHook hook) { g_error_message_hook = hook; }

bool CScriptEngine::print_output(lua_State* L, pcstr caScriptFileName, int errorCode, pcstr caErrorText)
{
    CScriptEngine* scriptEngine = GetInstance(L);
    VERIFY(scriptEngine);

    if (caErrorText)
    {
        const auto [logHeader, luaLogHeader] = get_message_headers(LuaMessageType::Error);
        Msg("%sSCRIPT ERROR: %s\n", logHeader, caErrorText);
    }

    if (errorCode)
        print_error(L, errorCode, caScriptFileName);

    xr_string messageBuf;
    pcstr S = nullptr;
    if (lua_gettop(L) >= 1)
    {
        S = stringify_lua_top_for_log(L, messageBuf);
        if (S && *S && errorCode)
        {
            scriptEngine->script_log(LuaMessageType::Error, "[LUA] %s", S);
            if (g_error_message_hook)
                g_error_message_hook(S);
        }
        else if (errorCode)
            scriptEngine->script_log(LuaMessageType::Error,
                "[LUA] Runtime error with non-printable object (type=%s); trace follows.",
                lua_typename(L, lua_type(L, -1)));
    }

    if (!S || !*S)
    {
        if (errorCode)
            scriptEngine->print_stack(L);
        return false;
    }

    if (!xr_strcmp(S, "cannot resume dead coroutine"))
    {
        VERIFY2("Please do not return any values from main!!!", caScriptFileName);
#if defined(USE_DEBUGGER)
        if (scriptEngine->debugger() && scriptEngine->debugger()->Active())
        {
            scriptEngine->debugger()->Write(S);
            scriptEngine->debugger()->ErrorBreak();
        }
#endif
    }
    else
    {
        if (!errorCode)
            scriptEngine->script_log(LuaMessageType::Info, "Output from %s", caScriptFileName);
#if defined(USE_DEBUGGER)
        if (scriptEngine->debugger() && scriptEngine->debugger()->Active())
        {
            scriptEngine->debugger()->Write(S);
            scriptEngine->debugger()->ErrorBreak();
        }
#endif
    }

    return true;
}

void CScriptEngine::print_error(lua_State* L, int iErrorCode, pcstr caScriptFileName)
{
    CScriptEngine* scriptEngine = GetInstance(L);
    VERIFY(scriptEngine);

    switch (iErrorCode)
    {
    case LUA_ERRRUN:
        if (caScriptFileName && caScriptFileName[0])
            scriptEngine->script_log(LuaMessageType::Error, "SCRIPT RUNTIME ERROR (%s)", caScriptFileName);
        else
            scriptEngine->script_log(LuaMessageType::Error, "SCRIPT RUNTIME ERROR");
        break;
    case LUA_ERRMEM:
        scriptEngine->script_log(LuaMessageType::Error, "SCRIPT ERROR (memory allocation)");
        break;
    case LUA_ERRERR:
        scriptEngine->script_log(LuaMessageType::Error, "SCRIPT ERROR (while running the error handler function)");
        break;
    case LUA_ERRFILE:
        if (caScriptFileName && caScriptFileName[0])
            scriptEngine->script_log(LuaMessageType::Error, "SCRIPT ERROR (while running file): %s", caScriptFileName);
        else
            scriptEngine->script_log(LuaMessageType::Error, "SCRIPT ERROR (while running file)");
        break;
    case LUA_ERRSYNTAX:
        if (caScriptFileName && caScriptFileName[0])
            scriptEngine->script_log(LuaMessageType::Error, "SCRIPT SYNTAX ERROR in %s", caScriptFileName);
        else
            scriptEngine->script_log(LuaMessageType::Error, "SCRIPT SYNTAX ERROR");
        break;
    case LUA_YIELD:
        scriptEngine->script_log(LuaMessageType::Info, "Thread is yielded");
        break;
    default: NODEFAULT;
    }
}

void CScriptEngine::flush_log()
{
    string_path log_file_name;
    strconcat(sizeof(log_file_name), log_file_name, Core.ApplicationName, "_", Core.UserName, "_lua.log");
    FS.update_path(log_file_name, "$logs$", log_file_name);
    m_output.save_to(log_file_name);
}

CScriptEngine::CScriptEngine(bool is_editor, bool is_with_profiler)
{
    luabind::allocator = &luabind_allocator;
    luabind::allocator_context = nullptr;
    m_current_thread = nullptr;
    m_virtual_machine = nullptr;
    m_profiler = is_with_profiler && !is_editor ? xr_new<CScriptProfiler>(this) : nullptr;
    m_stack_level = 0;
    m_reload_modules = false;
    m_last_no_file_length = 0;
    *m_last_no_file = 0;
#ifdef USE_DEBUGGER
#ifndef USE_LUA_STUDIO
    static_assert(false, "Do not define USE_LUA_STUDIO macro without USE_DEBUGGER macro");
    m_scriptDebugger = nullptr;
    restartDebugger();
#endif
#endif
    m_is_editor = is_editor;

    xrSentry_SetLuaStackProvider(&xrSentry_AppendLuaStackFromGEnv);
}

CScriptEngine::~CScriptEngine()
{
    xrSentry_SetLuaStackProvider(nullptr);

    if (m_profiler)
    {
        if (m_virtual_machine)
            m_profiler->OnDispose(m_virtual_machine);

        xr_delete(m_profiler);
    }

    if (m_virtual_machine)
    {
        xray::script_wrapper_cache::OnStateReset();
        lua_close(m_virtual_machine);
        ++s_lua_state_generation;
    }
    while (!m_script_processes.empty())
        remove_script_process(m_script_processes.begin()->first);
#ifdef DEBUG
    flush_log();
#endif
#ifdef USE_DEBUGGER
    xr_delete(m_scriptDebugger);
#endif
    if (scriptBuffer)
        xr_free(scriptBuffer);
}

void CScriptEngine::unload()
{
    lua_settop(lua(), m_stack_level);
    m_last_no_file_length = 0;
    *m_last_no_file = 0;
}

int CScriptEngine::lua_panic(lua_State* L)
{
    print_output(L, "", LUA_ERRRUN, "PANIC");
    FATAL("Lua panic");
    return 0;
}

void CScriptEngine::lua_error(lua_State* L)
{
    print_output(L, "", LUA_ERRRUN);
    on_error(L);

#if !XRAY_EXCEPTIONS
    xrDebug::Fatal(DEBUG_INFO, "LUA error: %s", lua_tostring(L, -1));
#else
    throw lua_tostring(L, -1);
#endif
}

int CScriptEngine::lua_pcall_failed(lua_State* L)
{
    print_output(L, "", LUA_ERRRUN);
    on_error(L);

    const auto err = lua_tostring(L, -1);
    luabind::detail::stack_pop pop{ L, lua_isstring(L, -1) ? 1 : 0 };

    xr_string lua_stack;
    if (CScriptEngine* se = GetInstance(L))
        se->format_lua_stack(L, lua_stack);
    else if (GEnv.ScriptEngine)
        GEnv.ScriptEngine->format_lua_stack(L, lua_stack);
    xrSentry_CaptureError("xrScriptEngine.lua_pcall", (err && *err) ? err : "<no error string>",
        lua_stack.empty() ? nullptr : lua_stack.c_str());

    // In shipped builds this callback is hit by script data mismatches (e.g. save/script version drift).
    // Breaking into debugger here crashes unattended runs; keep hard break only on explicit opt-in flag.
    if (xrDebug::WouldShowErrorMessage() && strstr(Core.Params, "-lua_break") != nullptr)
    {
        static bool ignoreAlways;
        const auto result = xrDebug::Fail(ignoreAlways, DEBUG_INFO, "LUA error", err);

        if (result == AssertionResult::tryAgain || result == AssertionResult::ignore)
            return LUA_OK;
    }

    return LUA_ERRRUN;
}

#if !XRAY_EXCEPTIONS
void CScriptEngine::lua_cast_failed(lua_State* L, const luabind::type_id& info)
{
    string128 buf;
    xr_sprintf(buf, "cannot cast lua value to %s", info.name());
    print_output(L, "", LUA_ERRRUN, buf);
    xrDebug::Fatal(DEBUG_INFO, "LUA error: cannot cast lua value to %s", info.name());
}
#endif

void CScriptEngine::setup_callbacks()
{
#ifdef USE_DEBUGGER
    if (debugger())
        debugger()->PrepareLuaBind();

    if (!debugger() || !debugger()->Active())
#endif
    {
#if !XRAY_EXCEPTIONS
        luabind::set_error_callback(CScriptEngine::lua_error);
#endif

        luabind::set_pcall_callback([](lua_State* L) { lua_pushcfunction(L, CScriptEngine::lua_pcall_failed); });
    }
#if !XRAY_EXCEPTIONS
    luabind::set_cast_failed_callback(CScriptEngine::lua_cast_failed);
#endif
    lua_atpanic(lua(), CScriptEngine::lua_panic);
}

void CScriptEngine::lua_hook_call(lua_State* L, lua_Debug* dbg)
{
    CScriptEngine* scriptEngine = GetInstance(L);
    VERIFY(scriptEngine);

#ifdef DEBUG
    if (scriptEngine->current_thread())
        scriptEngine->current_thread()->script_hook(L, dbg);
#endif

    if (scriptEngine->m_profiler)
        scriptEngine->m_profiler->OnLuaHookCall(L, dbg);
}

int CScriptEngine::auto_load(lua_State* L)
{
    if (lua_gettop(L) < 2 || !lua_istable(L, 1) || !lua_isstring(L, 2))
    {
        lua_pushnil(L);
        return 1;
    }
    CScriptEngine* scriptEngine = GetInstance(L);
    VERIFY(scriptEngine);
    scriptEngine->process_file_if_exists(lua_tostring(L, 2), false);
    lua_rawget(L, 1);
    return 1;
}

void CScriptEngine::setup_auto_load()
{
    luaL_newmetatable(lua(), "XRAY_AutoLoadMetaTable");
    lua_pushstring(lua(), "__index");
    lua_pushcfunction(lua(), CScriptEngine::auto_load);
    lua_settable(lua(), -3);
    lua_pushstring(lua(), GlobalNamespace);
    lua_gettable(lua(), LUA_GLOBALSINDEX);
    luaL_getmetatable(lua(), "XRAY_AutoLoadMetaTable");
    lua_setmetatable(lua(), -2);
    //. ??????????
    // lua_settop(lua(), 0);
}

// initialize lua standard library functions
struct luajit
{
    static void open_lib(lua_State* L, pcstr module_name, lua_CFunction function)
    {
        lua_pushcfunction(L, function);
        lua_pushstring(L, module_name);
        lua_call(L, 1, 0);
    }

    static void allow_escape_sequences(bool allowed) { lj_allow_escape_sequences(allowed ? 1 : 0); }
};

void CScriptEngine::init(export_func exporter, bool loadGlobalNamespace)
{
    ZoneScoped;

    reinit();
    luabind::open(lua());

    // Workarounds to preserve backwards compatibility with game scripts
    {
        const bool nilConversion =
            pSettingsOpenXRay->read_if_exists<bool>("lua_scripting", "allow_nil_conversion", true);

        luabind::allow_nil_conversion(nilConversion);
        luabind::disable_super_deprecation();

        const bool escapeSequences =
            pSettingsOpenXRay->read_if_exists<bool>("lua_scripting", "allow_escape_sequences", false);
        luajit::allow_escape_sequences(escapeSequences);
    }

    luabind::bind_class_info(lua());
    setup_callbacks();
    if (exporter)
        exporter(lua());

    luajit::open_lib(lua(), "", luaopen_base);
    luajit::open_lib(lua(), LUA_LOADLIBNAME, luaopen_package);
    luajit::open_lib(lua(), LUA_TABLIBNAME, luaopen_table);
    luajit::open_lib(lua(), LUA_IOLIBNAME, luaopen_io);
    luajit::open_lib(lua(), LUA_OSLIBNAME, luaopen_os);
    luajit::open_lib(lua(), LUA_MATHLIBNAME, luaopen_math);
    luajit::open_lib(lua(), LUA_STRLIBNAME, luaopen_string);
    luajit::open_lib(lua(), LUA_BITLIBNAME, luaopen_bit);
    luajit::open_lib(lua(), LUA_FFILIBNAME, luaopen_ffi);
#ifndef MASTER_GOLD
    luajit::open_lib(lua(), LUA_DBLIBNAME, luaopen_debug);
#endif

    luaopen_xrluafix(lua());

    tracy::LuaRegister(lua());

    // Game scripts doesn't call randomize but use random
    // So, we should randomize in the engine.
    {
        pcstr randomSeed = "math.randomseed(os.time())";
        pcstr mathRandom = "math.random()";

        luaL_dostring(lua(), randomSeed);
        // It's a good practice to call random few times before using it
        for (int i = 0; i < 3; ++i)
            luaL_dostring(lua(), mathRandom);
    }

    // Adds gamedata folder as module root for lua `require` and allows usage of built-in lua module system.
    // Notes:
    // - Does not resolve files inside archived game files
    // Example:
    // `local example = require("scripts.folder.file")` tries to import `gamedata\scripts\folder\file.script`
    {
        string_path gamedataPath;
        string_path packagePath;

        FS.update_path(gamedataPath, "$game_data$", "?.script;");
        xr_sprintf(packagePath, "package.path = package.path .. [[%s]]", gamedataPath);

        luaL_dostring(lua(), packagePath);
     }

    // 09-content-addons-vfs.md section 6 (C5): `require` through the game file system (gw_vfs_require_loader) - right
    // after package.preload, before the physical loaders of package.path / cpath, which stay as the fallback
    {
        lua_State* L = lua();
        lua_getglobal(L, LUA_LOADLIBNAME);
        if (lua_istable(L, -1))
        {
            lua_getfield(L, -1, "loaders");
            if (lua_istable(L, -1))
            {
                const int count = static_cast<int>(lua_objlen(L, -1));
                const int position = count >= 1 ? 2 : 1;
                for (int i = count; i >= position; --i)
                {
                    lua_rawgeti(L, -1, i);
                    lua_rawseti(L, -2, i + 1);
                }
                lua_pushcfunction(L, gw_vfs_require_loader);
                lua_rawseti(L, -2, position);
            }
            else
                Msg("! [script] package.loaders is not a table: require through the game file system is off");
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }

    // XXX nitrocaster: with vanilla scripts, '-nojit' option requires script profiler to be disabled. The reason
    // is that lua hooks somehow make 'super' global unavailable (is's used all over the vanilla scripts).
    // You can disable script profiler by commenting out the following lines in the beginning of _g.script:
    // if (jit == nil) then
    //     profiler.setup_hook()
    // end
    //
    // Update: '-nojit' option adds garbage to stack and luabind calls fail
    if (!strstr(Core.Params, ARGUMENT_ENGINE_NOJIT))
    {
        luajit::open_lib(lua(), LUA_JITLIBNAME, luaopen_jit);
        // Xottab_DUTY: commented this. Let's use default opt level, which is 3
        // RunJITCommand(lua(), "opt.start(2)");
#if defined(XR_PLATFORM_APPLE) && defined(XR_ARCHITECTURE_ARM64)
        // On macOS arm64 the compiler gets no memory within reach of the VM code: every attempt fails and drops
        // all traces, so it only costs time (over 10 s of a new game) and the scripts run interpreted anyway.
        // With memory given to it this LuaJIT (2021) crashes in battles. The library stays for scripts that ask for it.
        luaJIT_setmode(lua(), 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_OFF);
#endif
    }
    setup_auto_load();

#if defined(DEBUG) && !defined(USE_LUA_STUDIO)
#if defined(USE_DEBUGGER)
    if (!debugger() || !debugger()->Active())
#endif
        lua_sethook(lua(), CScriptEngine::lua_hook_call, LUA_MASKLINE | LUA_MASKCALL | LUA_MASKRET, 0);
#endif
    if (loadGlobalNamespace)
    {
        bool save = m_reload_modules;
        m_reload_modules = true;
        process_file_if_exists(GlobalNamespace, false);
        m_reload_modules = save;
    }
    m_stack_level = lua_gettop(lua());
    setvbuf(stderr, g_ca_stdout, _IOFBF, sizeof(g_ca_stdout));

    if (std::strstr(Core.Params, "-dump_bindings") && !bindingsDumped)
    {
        bindingsDumped = true;
        dumpScriptBindings();
    }
}

void CScriptEngine::dumpScriptBindings()
{
    bindingsDumped = true;
    static int dumpId = 1;
    string_path filePath;
    xr_sprintf(filePath, "ScriptBindings_%d.txt", dumpId++);
    FS.update_path(filePath, "$app_data_root$", filePath);
    IWriter* writer = FS.w_open(filePath);
    BindingsDumper dumper;
    BindingsDumper::Options options = {};
    options.ShiftWidth = 4;
    options.IgnoreDerived = true;
    options.StripThis = true;
    dumper.Dump(lua(), writer, options);
    FS.w_close(writer);
}

void CScriptEngine::remove_script_process(const ScriptProcessor& process_id)
{
    CScriptProcessStorage::iterator I = m_script_processes.find(process_id);
    if (I != m_script_processes.end())
    {
        xr_delete((*I).second);
        m_script_processes.erase(I);
    }
}

bool CScriptEngine::load_file(const char* scriptName, const char* namespaceName)
{
    if (!process_file(scriptName))
        return false;
    string1024 initializerName;
    xr_strcpy(initializerName, scriptName);
    xr_strcat(initializerName, "_initialize");
    if (object(namespaceName, initializerName, LUA_TFUNCTION))
    {
        // lua_dostring(lua(), xr_strcat(initializerName, "()"));
        luabind::functor<void> f;
        R_ASSERT(functor(initializerName, f));
        f();
    }
    return true;
}

bool CScriptEngine::process_file_if_exists(LPCSTR file_name, bool warn_if_not_exist)
{
    const size_t string_length = xr_strlen(file_name);
    if (!warn_if_not_exist && no_file_exists(file_name, string_length))
        return false;
    string_path S, S1;
    if (m_reload_modules || (*file_name && !namespace_loaded(file_name)))
    {
        FS.update_path(S, "$game_scripts$", strconcat(sizeof(S1), S1, file_name, ".script"));
        if (!warn_if_not_exist && !FS.exist(S))
        {
#ifdef DEBUG
            if (false) // XXX: restore (check script engine flags)
            {
                print_stack();
                Msg("! WARNING: Access to nonexistent variable '%s' or loading nonexistent script '%s'", file_name, S1);
            }
#endif
            add_no_file(file_name, string_length);
            return false;
        }
#ifndef MASTER_GOLD
        Msg("* Loading script: %s", S1);
#endif
        m_reload_modules = false;
        return load_file_into_namespace(S, *file_name ? file_name : GlobalNamespace);
    }
    return true;
}

bool CScriptEngine::process_file(LPCSTR file_name) { return process_file_if_exists(file_name, true); }
bool CScriptEngine::process_file(LPCSTR file_name, bool reload_modules)
{
    m_reload_modules = reload_modules;
    bool result = process_file_if_exists(file_name, true);
    m_reload_modules = false;
    return result;
}

bool CScriptEngine::function_object(LPCSTR function_to_call, luabind::object& object, int type)
{
    if (!xr_strlen(function_to_call))
        return false;
    string256 name_space = {0}, function = {0};
    parse_script_namespace(function_to_call, name_space, sizeof(name_space), function, sizeof(function));
    if (xr_strcmp(name_space, GlobalNamespace))
    {
        pstr file_name = strchr(name_space, '.');
        if (!file_name)
            process_file_if_exists(name_space, false);
        else
        {
            *file_name = 0;
            process_file_if_exists(name_space, false);
            *file_name = '.';
        }
    }
    if (!this->object(name_space, function, type))
        return false;
    luabind::object lua_namespace = this->name_space(name_space);
    object = lua_namespace[function];
    return true;
}

void CScriptEngine::add_script_process(const ScriptProcessor& process_id, CScriptProcess* script_process)
{
    VERIFY(m_script_processes.find(process_id) == m_script_processes.end());
    m_script_processes.emplace(process_id, script_process);
}

CScriptProcess* CScriptEngine::script_process(const ScriptProcessor& process_id) const
{
    auto it = m_script_processes.find(process_id);
    if (it != m_script_processes.end())
        return it->second;
    return nullptr;
}

void CScriptEngine::parse_script_namespace(pcstr name, pstr ns, size_t nsSize, pstr func, size_t funcSize)
{
    const char* p = strrchr(name, '.');
    if (!p)
    {
        xr_strcpy(ns, nsSize, GlobalNamespace);
        p = name - 1;
    }
    else
    {
        VERIFY(size_t(p - name + 1) <= nsSize);
        strncpy(ns, name, p - name);
        ns[p - name] = 0;
    }
    xr_strcpy(func, funcSize, p + 1);
}

#if defined(USE_DEBUGGER)
void CScriptEngine::stopDebugger()
{
    if (debugger())
    {
        xr_delete(m_scriptDebugger);
        Msg("Script debugger stopped.");
    }
    else
        Msg("Script debugger not present.");
}

void CScriptEngine::restartDebugger()
{
    if (debugger())
        stopDebugger();
    m_scriptDebugger = xr_new<CScriptDebugger>(this);
    debugger()->PrepareLuaBind();
    Msg("Script debugger restarted.");
}
#endif

CScriptEngine* CScriptEngine::GetInstance(lua_State* state)
{
    CScriptEngine* instance = nullptr;
    stateMapLock.Enter();
    auto it = stateMap.find(state);
    if (it != stateMap.end())
        instance = it->second;
    stateMapLock.Leave();
    return instance;
}

bool CScriptEngine::RegisterState(lua_State* state, CScriptEngine* scriptEngine)
{
    bool result = false;
    stateMapLock.Enter();
    auto it = stateMap.find(state);
    if (it == stateMap.end())
    {
        stateMap.insert({state, scriptEngine});
        result = true;
    }
    stateMapLock.Leave();
    return result;
}

bool CScriptEngine::UnregisterState(lua_State* state)
{
    if (!state)
        return true;
    bool result = false;
    stateMapLock.Enter();
    auto it = stateMap.find(state);
    if (it != stateMap.end())
    {
        stateMap.erase(it);
        result = true;
    }
    stateMapLock.Leave();
    return result;
}

bool CScriptEngine::no_file_exists(pcstr file_name, size_t string_length)
{
    if (m_last_no_file_length != string_length)
        return false;
    return !memcmp(m_last_no_file, file_name, string_length);
}

void CScriptEngine::add_no_file(pcstr file_name, size_t string_length)
{
    m_last_no_file_length = string_length;
    CopyMemory(m_last_no_file, file_name, string_length + 1);
}

void CScriptEngine::collect_all_garbage()
{
    lua_gc(lua(), LUA_GCCOLLECT, 0);
    lua_gc(lua(), LUA_GCCOLLECT, 0);
}

void CScriptEngine::on_error(lua_State* state)
{
    [[maybe_unused]] CScriptEngine* scriptEngine = GetInstance(state);
    VERIFY(scriptEngine);
}

CScriptProcess* CScriptEngine::CreateScriptProcess(shared_str name, shared_str scripts)
{
    return xr_new<CScriptProcess>(this, name, scripts);
}

CScriptThread* CScriptEngine::CreateScriptThread(LPCSTR caNamespaceName, bool do_string, bool reload)
{
    auto thread = xr_new<CScriptThread>(this, caNamespaceName, do_string, reload);
    lua_State* threadLua = thread->lua();
    if (threadLua)
        RegisterState(threadLua, this);
    else
        xr_delete(thread);
    return thread;
}

void CScriptEngine::DestroyScriptThread(const CScriptThread* thread)
{
#ifdef DEBUG
    Msg("* Destroying script thread %s", thread->script_name().c_str());
#endif
    try
    {
#ifndef LUABIND_HAS_BUGS_WITH_LUA_THREADS
        luaL_unref(lua(), LUA_REGISTRYINDEX, thread->thread_reference());
#endif
    }
    catch (...)
    {
    }
    UnregisterState(thread->lua());
}

bool CScriptEngine::is_editor() { return m_is_editor; }

// --- The Lua wrapper cache (script_wrapper_cache.hpp; 32-frame-spikes.md; always on since 2026-10-18) ---
namespace xray::script_wrapper_cache
{

namespace
{
// the Lua state of the references: moved by OnStateReset, a slot of another epoch is empty
std::atomic<unsigned> s_epoch{1};
// cached wrappers alive (lua/wrapper_cache_live)
std::atomic<s64> s_live{0};
// the references of the dead owners, unref'ed by the next Push (under Lua); {ref, epoch}
Lock s_released_lock;
xr_vector<std::pair<int, unsigned>> s_released;
std::atomic<bool> s_has_released{false};

void SetLiveGauge()
{
#if XR_PERF_METRICS
    xray::perf::SetGauge(xray::perf::Metric::lua_wrapper_cache_live, s_live.load(std::memory_order_relaxed));
#endif
}

void UnrefReleased(lua_State* L)
{
    thread_local xr_vector<std::pair<int, unsigned>> refs;
    refs.clear();
    {
        ScopeLock lock(&s_released_lock);
        refs.swap(s_released);
        s_has_released.store(false, std::memory_order_relaxed);
    }
    const unsigned epoch = s_epoch.load(std::memory_order_relaxed);
    for (const auto& [ref, ref_epoch] : refs)
    {
        if (ref_epoch == epoch) // the old state took its references with it
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
    }
}
} // namespace

bool Push(lua_State* L, Slot& slot)
{
    if (s_has_released.load(std::memory_order_relaxed))
        UnrefReleased(L);
    if (slot.ref != Slot::NoRef && slot.epoch == s_epoch.load(std::memory_order_relaxed))
    {
        lua_rawgeti(L, LUA_REGISTRYINDEX, slot.ref);
        if (lua_type(L, -1) == LUA_TUSERDATA)
        {
            PERF_INC(lua_wrapper_cache_hits);
            return true;
        }
        // never expected: the registry slot holds something else; make a new wrapper, leave the slot alone
        lua_pop(L, 1);
        slot.ref = Slot::NoRef;
        s_live.fetch_sub(1, std::memory_order_relaxed);
        SetLiveGauge();
    }
    PERF_INC(lua_wrapper_cache_misses);
    return false;
}

void Store(lua_State* L, Slot& slot)
{
    lua_pushvalue(L, -1);
    slot.ref = luaL_ref(L, LUA_REGISTRYINDEX);
    slot.epoch = s_epoch.load(std::memory_order_relaxed);
    s_live.fetch_add(1, std::memory_order_relaxed);
    SetLiveGauge();
}

void Release(Slot& slot)
{
    if (slot.ref == Slot::NoRef)
        return;
    const int ref = slot.ref;
    const unsigned ref_epoch = slot.epoch;
    slot.ref = Slot::NoRef;
    if (ref_epoch != s_epoch.load(std::memory_order_relaxed))
        return; // the state of the wrapper is gone already (OnStateReset zeroed the count)
    {
        ScopeLock lock(&s_released_lock);
        s_released.emplace_back(ref, ref_epoch);
        s_has_released.store(true, std::memory_order_relaxed);
    }
    s_live.fetch_sub(1, std::memory_order_relaxed);
    SetLiveGauge();
}

void OnStateReset()
{
    {
        ScopeLock lock(&s_released_lock);
        s_released.clear();
        s_has_released.store(false, std::memory_order_relaxed);
    }
    s_epoch.fetch_add(1, std::memory_order_relaxed);
    s_live.store(0, std::memory_order_relaxed);
    SetLiveGauge();
}
} // namespace xray::script_wrapper_cache
