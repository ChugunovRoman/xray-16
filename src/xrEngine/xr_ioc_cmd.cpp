#include "stdafx.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrCore/Profiling/SysDiag.hpp"
#include "xrCore/Platform/HwProfile.h"
#include "xrCore/ContentPatches.h"
#include "IGame_Level.h"
#include "IGame_Persistent.h"

#include "XR_IOConsole.h"
#include "xr_ioc_cmd.h"

#include "CameraManager.h"
#include "Environment.h"
#include "xr_input.h"
#include "CustomHUD.h"
#include "Render.h"

#include "xr_object.h"
#include "xr_object_list.h"
#include "GameFont.h"

#if !defined(XR_PLATFORM_WINDOWS)
#include <cerrno>
#include <cstdio>
#include <unistd.h>
#endif

xr_vector<xr_token> VidQualityToken;

extern xr_vector<xr_token> vid_monitor_token;
extern xr_map<u32, xr_vector<xr_token>> vid_mode_token;

const xr_token vid_bpp_token[] = {{"16", 16}, {"32", 32}, {0, 0}};

void IConsole_Command::InvalidSyntax()
{
    TInfo I;
    Info(I);
    Msg("~ Invalid syntax in call to '%s'", cName);
    Msg("~ Valid arguments: %s", I);
}

//-----------------------------------------------------------------------

void IConsole_Command::add_to_LRU(shared_str const& arg)
{
    if (arg.size() == 0 || bEmptyArgsHandled)
    {
        return;
    }

    bool dup = (std::find(m_LRU.begin(), m_LRU.end(), arg) != m_LRU.end());
    if (!dup)
    {
        m_LRU.push_back(arg);
        if (m_LRU.size() > LRU_MAX_COUNT)
        {
            m_LRU.erase(m_LRU.begin());
        }
    }
}

void IConsole_Command::add_LRU_to_tips(vecTips& tips)
{
    vecLRU::reverse_iterator it_rb = m_LRU.rbegin();
    vecLRU::reverse_iterator it_re = m_LRU.rend();
    for (; it_rb != it_re; ++it_rb)
    {
        tips.push_back((*it_rb));
    }
}

// =======================================================

class CCC_Quit : public IConsole_Command
{
public:
    CCC_Quit(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args)
    {
        // TerminateProcess(GetCurrentProcess(),0);
        Console->Hide();
        Engine.Event.Defer("KERNEL:disconnect");
        Engine.Event.Defer("KERNEL:quit");
    }
};
//-----------------------------------------------------------------------
class CCC_DbgStrCheck : public IConsole_Command
{
public:
    CCC_DbgStrCheck(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args) { g_pStringContainer->verify(); }
};

class CCC_DbgStrDump : public IConsole_Command
{
public:
    CCC_DbgStrDump(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args) { g_pStringContainer->dump(); }
};
//-----------------------------------------------------------------------
class CCC_E_Dump : public IConsole_Command
{
public:
    CCC_E_Dump(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args) { Engine.Event.Dump(); }
};
class CCC_E_Signal : public IConsole_Command
{
public:
    CCC_E_Signal(pcstr N) : IConsole_Command(N){};
    virtual void Execute(pcstr args)
    {
        char Event[128], Param[128];
        Event[0] = 0;
        Param[0] = 0;
        sscanf(args, "%[^,],%s", Event, Param);
        Engine.Event.Signal(Event, (u64)Param);
    }
};

//-----------------------------------------------------------------------
// Prints the hardware profile and the policy derived from it (plans/optimization_mt/50-smart-engine-hw-profile.md).
// Stores nothing: GetStatus is empty, so cfg_save does not write it to user.ltx.
class CCC_HwInfo : public IConsole_Command
{
public:
    CCC_HwInfo(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; }
    void Execute(pcstr /*args*/) override { xray::hw::LogInfo(); }
};
//-----------------------------------------------------------------------
class CCC_Help : public IConsole_Command
{
public:
    CCC_Help(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args)
    {
        Log("- --- Command listing: start ---");
        for (const auto [name, command] : Console->Commands)
        {
            IConsole_Command& C = *command;
            TStatus status;
            C.GetStatus(status);
            TInfo info;
            C.Info(info);

            Msg("%-20s (%-10s) --- %s", C.Name(), status, info);
        }
        Log("Key: Ctrl + A         === Select all ");
        Log("Key: Ctrl + C         === Copy to clipboard ");
        Log("Key: Ctrl + V         === Paste from clipboard ");
        Log("Key: Ctrl + X         === Cut to clipboard ");
        Log("Key: Ctrl + Z         === Undo ");
        Log("Key: Ctrl + Insert    === Copy to clipboard ");
        Log("Key: Shift + Insert   === Paste from clipboard ");
        Log("Key: Shift + Delete   === Cut to clipboard ");
        Log("Key: Insert           === Toggle mode <Insert> ");
        Log("Key: Back / Delete          === Delete symbol left / right ");

        Log("Key: Up   / Down            === Prev / Next command in tips list ");
        Log("Key: Ctrl + Up / Ctrl + Down === Prev / Next executing command ");
        Log("Key: Left, Right, Home, End {+Shift/+Ctrl}       === Navigation in text ");
        Log("Key: PageUp / PageDown      === Scrolling history ");
        Log("Key: Tab  / Shift + Tab     === Next / Prev possible command from list");
        Log("Key: Enter  / NumEnter      === Execute current command ");

        Log("- --- Command listing: end ----");
    }
};

XRCORE_API void _dump_open_files(int mode);
class CCC_DumpOpenFiles : public IConsole_Command
{
public:
    CCC_DumpOpenFiles(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = false; };
    virtual void Execute(pcstr args)
    {
        int _mode = atoi(args);
        _dump_open_files(_mode);
    }
};

//-----------------------------------------------------------------------
// plans/addons_api_support/13-extension-model.md 4.2: the atoms the patches of the configs changed - DLTX (ltx keys
// and sections), XMLOverride (xml nodes), the ids of the string table and of ui textures_descr given by several owners.
// dltx_conflicts - the conflicts (two addons on one atom, the last applied wins); dltx_conflicts all - every atom.
class CCC_DltxConflicts : public IConsole_Command
{
public:
    CCC_DltxConflicts(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; }
    void Execute(pcstr args) override { xray::content_patches::PrintAtoms(args && 0 == xr_strcmp(args, "all")); }
    void Info(TInfo& I) override
    {
        xr_strcpy(I, "[all] - the conflicts of the config patches (all: every patched atom)");
    }
};

//-----------------------------------------------------------------------
// Strip an existing extension only if its dot follows the last path separator,
// so parent directories containing '.' (e.g. /Users/first.last/...) stay intact.
static void replace_ltx_extension(string_path& path)
{
    const char* last_sep = nullptr;
    for (const char* p = path; *p; ++p)
    {
        if (*p == '/' || *p == '\\')
            last_sep = p;
    }
    if (char* ext = strext(path))
    {
        if (!last_sep || ext > last_sep)
            *ext = 0;
    }
    xr_strcat(path, ".ltx");
}

class CCC_SaveCFG : public IConsole_Command
{
public:
    CCC_SaveCFG(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args)
    {
        string_path cfg_full_name;
        xr_strcpy(cfg_full_name, (xr_strlen(args) > 0) ? args : Console->ConfigFile);

        bool b_abs_name =
#if defined(XR_PLATFORM_WINDOWS)
            xr_strlen(cfg_full_name) > 2 && cfg_full_name[1] == ':';
#else
            cfg_full_name[0] == '/';
#endif

        if (!b_abs_name)
            FS.update_path(cfg_full_name, "$app_data_root$", cfg_full_name);

        replace_ltx_extension(cfg_full_name);

        bool b_allow = true;
#if defined(XR_PLATFORM_WINDOWS)
        if (FS.exist(cfg_full_name))
            b_allow = SetFileAttributes(cfg_full_name, FILE_ATTRIBUTE_NORMAL);
#endif
        if (b_allow)
        {
            if (xr_strlen(cfg_full_name) + 4 >= sizeof(cfg_full_name))
            {
                Msg("! Cannot store config file [%s]: path too long for temp file", cfg_full_name);
                return;
            }
            string_path tmp_name;
            strconcat(sizeof(tmp_name), tmp_name, cfg_full_name, ".tmp");

            IWriter* F = FS.w_open(tmp_name);
            if (!F)
            {
                Msg("! Cannot store config file [%s] (failed to open temp file [%s])", cfg_full_name, tmp_name);
                return;
            }
            for (const auto [name, command] : Console->Commands)
                command->Save(F);
            Console->SavePendingConfigCommandValues(F);
            FS.w_close(F);

            bool replaced = false;
#if defined(XR_PLATFORM_WINDOWS)
            replaced = MoveFileExA(tmp_name, cfg_full_name, MOVEFILE_REPLACE_EXISTING) != 0;
            if (!replaced)
            {
                Msg("! Cannot replace config file [%s] from [%s] (err=%lu)", cfg_full_name, tmp_name, GetLastError());
                DeleteFileA(tmp_name);
            }
#else
            // FS paths use '\\', the C library needs the separators of the OS.
            convert_path_separators(tmp_name);
            convert_path_separators(cfg_full_name);
            replaced = (::rename(tmp_name, cfg_full_name) == 0);
            if (!replaced)
            {
                Msg("! Cannot replace config file [%s] from [%s] (errno=%d)", cfg_full_name, tmp_name, errno);
                ::unlink(tmp_name);
            }
#endif
            if (replaced)
                Msg("Config-file [%s] saved successfully", cfg_full_name);
        }
        else
            Msg("! Cannot store config file [%s]", cfg_full_name);
    }
};
CCC_LoadCFG::CCC_LoadCFG(pcstr N) : IConsole_Command(N){};

void CCC_LoadCFG::Execute(pcstr args)
{
    Msg("Executing config-script \"%s\"...", args);
    string_path cfg_name;

    xr_strcpy(cfg_name, args);
    replace_ltx_extension(cfg_name);

    string_path cfg_full_name;

    FS.update_path(cfg_full_name, "$app_data_root$", cfg_name);

    if (!FS.exist(cfg_full_name))
        FS.update_path(cfg_full_name, "$fs_root$", cfg_name);

    if (!FS.exist(cfg_full_name))
        xr_strcpy(cfg_full_name, cfg_name);

    IReader* F = FS.r_open(cfg_full_name);

    string1024 str;
    if (F != nullptr)
    {
        while (!F->eof())
        {
            F->r_string(str, sizeof(str));
            if (allow(str))
                Console->Execute(str);
        }
        FS.r_close(F);
        Msg("[%s] successfully loaded.", cfg_full_name);
    }
    else
    {
        Msg("! Cannot open script file [%s]", cfg_full_name);
    }
}

CCC_LoadCFG_custom::CCC_LoadCFG_custom(pcstr cmd) : CCC_LoadCFG(cmd) { xr_strcpy(m_cmd, cmd); };
bool CCC_LoadCFG_custom::allow(pcstr cmd) { return (cmd == strstr(cmd, m_cmd)); };
//-----------------------------------------------------------------------
class CCC_Start : public IConsole_Command
{
    void parse(pstr dest, pcstr args, pcstr name)
    {
        dest[0] = 0;
        if (strstr(args, name))
            sscanf(strstr(args, name) + xr_strlen(name), "(%[^)])", dest);
    }

    void protect_Name_strlwr(pstr str)
    {
        string4096 out;
        xr_strcpy(out, sizeof(out), str);
        xr_strlwr(str);

        pcstr name_str = "name=";
        pcstr name1 = strstr(str, name_str);
        if (!name1 || !xr_strlen(name1))
        {
            return;
        }
        int begin_p = xr_strlen(str) - xr_strlen(name1) + xr_strlen(name_str);
        if (begin_p < 1)
        {
            return;
        }

        pcstr name2 = strchr(name1, '/');
        int end_p = xr_strlen(str) - ((name2) ? xr_strlen(name2) : 0);
        if (begin_p >= end_p)
        {
            return;
        }
        for (int i = begin_p; i < end_p; ++i)
        {
            str[i] = out[i];
        }
    }

#if !defined(XR_PLATFORM_WINDOWS)
    // A case-sensitive file system: the save of a load ("<save>/single/alife/load", the first part of server(...)) is
    // found by its name as written - only the options are put in lower case. Windows: all of it, as before
    static void keep_save_name_case(pstr lowered, pcstr original)
    {
        IGame_Persistent::params params;
        params.parse_cmd_line(lowered);
        if (xr_strcmp(params.m_new_or_load, "load"))
            return;
        pcstr const slash = strchr(lowered, '/');
        if (slash)
            std::memcpy(lowered, original, size_t(slash - lowered));
    }
#endif

public:
    CCC_Start(pcstr N) : IConsole_Command(N) { bLowerCaseArgs = false; };
    virtual void Execute(pcstr args)
    {
        /* if (g_pGameLevel) {
         Log ("! Please disconnect/unload first");
         return;
         }
         */
        string4096 op_server, op_client, op_demo;
        op_server[0] = 0;
        op_client[0] = 0;

        parse(op_server, args, "server"); // 1. server
        parse(op_client, args, "client"); // 2. client
        parse(op_demo, args, "demo"); // 3. demo

#if !defined(XR_PLATFORM_WINDOWS)
        string4096 op_server_case;
        xr_strcpy(op_server_case, op_server);
#endif
        xr_strlwr(op_server);
#if !defined(XR_PLATFORM_WINDOWS)
        keep_save_name_case(op_server, op_server_case);
#endif
        protect_Name_strlwr(op_client);

        if (!op_client[0] && strstr(op_server, "single"))
            xr_strcpy(op_client, "localhost");

        if ((0 == xr_strlen(op_client)) && (0 == xr_strlen(op_demo)))
        {
            Log("! Can't start game without client. Arguments: '%s'.", args);
            return;
        }
        xray::perf::LoadMarkBegin("start"); // 50z5-extra-diagnostics.md: the [load] timeline of a start / load
        if (g_pGameLevel)
            Engine.Event.Defer("KERNEL:disconnect");

        if (xr_strlen(op_demo))
        {
            Engine.Event.Defer("KERNEL:start_mp_demo", u64(xr_strdup(op_demo)), 0);
        }
        else
        {
            Engine.Event.Defer(
                "KERNEL:start", u64(xr_strlen(op_server) ? xr_strdup(op_server) : 0), u64(xr_strdup(op_client)));
        }
    }
};

class CCC_Disconnect : public IConsole_Command
{
public:
    CCC_Disconnect(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args) { Engine.Event.Defer("KERNEL:disconnect"); }
};
//-----------------------------------------------------------------------
class CCC_VID_Reset : public IConsole_Command
{
public:
    CCC_VID_Reset(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args)
    {
        if (Device.b_is_Ready)
        {
            Device.Reset();
        }
    }
};
//-----------------------------------------------------------------------
class CCC_VidMonitor : public CCC_Token
{
public:
    CCC_VidMonitor(pcstr name) : CCC_Token(name, &psDeviceMode.Monitor, nullptr) {}

    const xr_token* GetToken() noexcept override
    {
        return vid_monitor_token.data();
    }
};
//-----------------------------------------------------------------------
class CCC_VidMode : public CCC_Token
{
    u32 _dummy = 0;

public:
    CCC_VidMode(pcstr name) : CCC_Token(name, &_dummy, nullptr) {}

    void Execute(pcstr args) override
    {
        u32 w, h, r = 0;
        const int cnt = sscanf(args, "%ux%u (%uHz)", &w, &h, &r);
        if (cnt >= 2)
        {
            psDeviceMode.Width = w;
            psDeviceMode.Height = h;

            if (cnt == 3)
            {
                psDeviceMode.RefreshRate = r;
                m_Refresh60hz.set(fl_Refresh60hz, psDeviceMode.RefreshRate == 60);
            }
        }
        else
        {
            Msg("! Wrong video mode [%s]", args);
        }
    }

    const xr_token* GetToken() noexcept override
    {
        return vid_mode_token[psDeviceMode.Monitor].data();
    }

    void GetStatus(TStatus& S) override
    {
        xr_sprintf(S, "%ux%u (%uHz)", psDeviceMode.Width, psDeviceMode.Height, psDeviceMode.RefreshRate);
    }

    void Info(TInfo& I) override
    {
        xr_strcpy(I, sizeof(I), "change screen resolution WxH (RHz)");
    }

    void fill_tips(vecTips& tips, u32 /*mode*/) override
    {
        TStatus buf;
        xr_sprintf(buf, "%ux%u (%dHz) (current)", psDeviceMode.Width, psDeviceMode.Height, psDeviceMode.RefreshRate);
        tips.push_back(buf);

        const xr_token* tok = GetToken();
        while (tok->name)
        {
            tips.push_back(tok->name);
            tok++;
        }
    }

private:
    enum { fl_Refresh60hz = 1u << 0u };
    inline static Flags32 m_Refresh60hz; // for rs_refresh_60hz backwards compatibility

public:
    class CCC_Refresh60hz final : public CCC_Mask
    {
    public:
        CCC_Refresh60hz(pcstr name) : CCC_Mask(name, &m_Refresh60hz, fl_Refresh60hz)
        {
            m_Refresh60hz.set(fl_Refresh60hz, psDeviceMode.RefreshRate == 60);
        }

        void Execute(pcstr args) override
        {
            CCC_Mask::Execute(args);
            if (GetValue())
                psDeviceMode.RefreshRate = 60;
            else
                psDeviceMode.RefreshRate = 0; // Device will adjust
        }
    };
};
using CCC_Refresh60hz = CCC_VidMode::CCC_Refresh60hz;
//-----------------------------------------------------------------------
class CCC_VidWindowMode final : public CCC_Token
{
    inline static xr_token vid_window_mode_token[] =
    {
        { "st_opt_windowed",                rsWindowed             },
        { "st_opt_windowed_borderless",     rsWindowedBorderless   },
        { "st_opt_fullscreen",              rsFullscreen           },
        { "st_opt_fullscreen_borderless",   rsFullscreenBorderless },
        { nullptr,                          -1                     },
    };

public:
    CCC_VidWindowMode(pcstr name) : CCC_Token(name, &psDeviceMode.WindowStyle, vid_window_mode_token) {}

    void Execute(pcstr args) override
    {
        CCC_Token::Execute(args);
        m_fullscreen.set(fl_fullscreen, psDeviceMode.WindowStyle == rsFullscreen);
    }

private:
    enum { fl_fullscreen = 1u << 0u };
    inline static Flags32 m_fullscreen; // for rs_fullscreen backwards compatibility

public:
    class CCC_Fullscreen final : public CCC_Mask
    {
    public:
        CCC_Fullscreen(pcstr name) : CCC_Mask(name, &m_fullscreen, fl_fullscreen)
        {
            m_fullscreen.set(fl_fullscreen, psDeviceMode.WindowStyle == rsFullscreen);
        }

        void Execute(pcstr args) override
        {
            CCC_Mask::Execute(args);
            if (GetValue())
                psDeviceMode.WindowStyle = rsFullscreen;
            else
                psDeviceMode.WindowStyle = rsWindowedBorderless;
        }
    };
};
using CCC_Fullscreen = CCC_VidWindowMode::CCC_Fullscreen;
//-----------------------------------------------------------------------
class CCC_SND_Restart : public IConsole_Command
{
public:
    CCC_SND_Restart(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
    virtual void Execute(pcstr args)
    {
        GEnv.Sound->_restart();
    }
};

//-----------------------------------------------------------------------
float ps_gamma = 1.f, ps_brightness = 1.f, ps_contrast = 1.f;
class CCC_Gamma : public CCC_Float
{
public:
    CCC_Gamma(pcstr N, float* V) : CCC_Float(N, V, 0.5f, 1.5f) {}
    virtual void Execute(pcstr args)
    {
        CCC_Float::Execute(args);
        GEnv.Render->setGamma(ps_gamma);
        GEnv.Render->setBrightness(ps_brightness);
        GEnv.Render->setContrast(ps_contrast);
        GEnv.Render->updateGamma();
    }
};

//-----------------------------------------------------------------------
/*
#ifdef DEBUG
extern int g_bDR_LM_UsePointsBBox;
extern int g_bDR_LM_4Steps;
extern int g_iDR_LM_Step;
extern Fvector g_DR_LM_Min, g_DR_LM_Max;

class CCC_DR_ClearPoint : public IConsole_Command
{
public:
CCC_DR_ClearPoint(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
virtual void Execute(pcstr args) {
g_DR_LM_Min.x = 1000000.0f;
g_DR_LM_Min.z = 1000000.0f;

g_DR_LM_Max.x = -1000000.0f;
g_DR_LM_Max.z = -1000000.0f;

Msg("Local BBox (%f, %f) - (%f, %f)", g_DR_LM_Min.x, g_DR_LM_Min.z, g_DR_LM_Max.x, g_DR_LM_Max.z);
}
};

class CCC_DR_TakePoint : public IConsole_Command
{
public:
CCC_DR_TakePoint(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; };
virtual void Execute(pcstr args) {
Fvector CamPos = Device.vCameraPosition;

if (g_DR_LM_Min.x > CamPos.x) g_DR_LM_Min.x = CamPos.x;
if (g_DR_LM_Min.z > CamPos.z) g_DR_LM_Min.z = CamPos.z;

if (g_DR_LM_Max.x < CamPos.x) g_DR_LM_Max.x = CamPos.x;
if (g_DR_LM_Max.z < CamPos.z) g_DR_LM_Max.z = CamPos.z;

Msg("Local BBox (%f, %f) - (%f, %f)", g_DR_LM_Min.x, g_DR_LM_Min.z, g_DR_LM_Max.x, g_DR_LM_Max.z);
}
};

class CCC_DR_UsePoints : public CCC_Integer
{
public:
CCC_DR_UsePoints(pcstr N, int* V, int _min=0, int _max=999) : CCC_Integer(N, V, _min, _max) {};
virtual void Save (IWriter *F) {};
};
#endif
*/

ENGINE_API bool renderer_allow_override = false;

class CCC_renderer : public CCC_Token
{
    typedef CCC_Token inherited;

    u32 renderer_value = 0;
    static bool cmd_lock;

public:
    CCC_renderer(pcstr N) : inherited(N, &renderer_value, NULL) {};
    ~CCC_renderer() override {}
    void Execute(pcstr args) override
    {
        if ((renderer_allow_override == false) && (cmd_lock == true))
        {
            /*
             * It is a case when the renderer type was specified as
             * an application command line argument. This setting should
             * have the highest priority over other command invocations
             * (e.g. user config loading).
             * Since the Engine doesn't support switches between renderers
             * in runtime, it's safe to disable this command until restart.
             */
            Msg("Renderer is overrided by command line argument");
            return;
        }

        inherited::Execute(args);

        cmd_lock = true;
    }

    void Save(IWriter* F) override
    {
        if (renderer_allow_override == false)
        {   // Do not save forced value
            return;
        }

        tokens = VidQualityToken.data();
        inherited::Save(F);
    }

    const xr_token* GetToken() noexcept override
    {
        tokens = VidQualityToken.data();
        return inherited::GetToken();
    }
};
bool CCC_renderer::cmd_lock = false;

class CCC_soundDevice : public CCC_Token
{
    typedef CCC_Token inherited;

public:
    CCC_soundDevice(pcstr N) : inherited(N, &snd_device_id, NULL){};
    virtual ~CCC_soundDevice() {}
    virtual void Execute(pcstr args)
    {
#if defined(XR_PLATFORM_APPLE)
        // before the check of tokens: user.ltx runs while the list of the devices is still being made
        if (!Engine.Sound.SelectDevice(args))
            InvalidSyntax();
#else
        GetToken();
        if (!tokens)
            return;
        inherited::Execute(args);
#endif
    }

    void GetStatus(TStatus& S) override
    {
        GetToken();
        if (!tokens)
            return;
        inherited::GetStatus(S);
    }

    const xr_token* GetToken() noexcept override
    {
        tokens = Engine.Sound.GetDevicesList().data();
        return tokens;
    }

    virtual void Save(IWriter* F)
    {
#if defined(XR_PLATFORM_APPLE)
        cpcstr pinned = Engine.Sound.GetPinnedDevice();
        F->w_printf("%s %s%s\r\n", cName, pinned[0] ? SND_DEVICE_PINNED : "", pinned[0] ? pinned : SND_DEVICE_SYSTEM);
#else
        GetToken();
        if (!tokens)
            return;
        inherited::Save(F);
#endif
    }
};

//-----------------------------------------------------------------------

class CCC_ExclusiveMode : public IConsole_Command
{
private:
    typedef IConsole_Command inherited;

public:
    CCC_ExclusiveMode(pcstr N) : inherited(N) {}
    virtual void Execute(pcstr args)
    {
        bool value = false;
        if (!xr_strcmp(args, "on"))
            value = true;
        else if (!xr_strcmp(args, "off"))
            value = false;
        else if (!xr_strcmp(args, "true"))
            value = true;
        else if (!xr_strcmp(args, "false"))
            value = false;
        else if (!xr_strcmp(args, "1"))
            value = true;
        else if (!xr_strcmp(args, "0"))
            value = false;
        else
            InvalidSyntax();

        pInput->ExclusiveMode(value);
    }

    virtual void Save(IWriter* F) {}
};

class CCC_PerfMetrics : public CCC_Integer
{
public:
    using CCC_Integer::CCC_Integer;
    void Save(IWriter* F) override {}
};

class CCC_OverlapHazardProbe : public CCC_Integer
{
public:
    using CCC_Integer::CCC_Integer;
    void Save(IWriter* F) override {}
};

// 22-game-thread.md, step 4: temporary A/B switches of the scheduler - like CCC_Integer, but not kept in user.ltx
// (always start at the default); the behaviour of "1" becomes permanent once measured, the switch is then removed
class CCC_IntegerNotSavedE final : public CCC_Integer
{
public:
    using CCC_Integer::CCC_Integer;
    void Save(IWriter*) override {}
};

// 29-game-thread-next.md: a value the engine publishes (shed_budget_scale_pct) - readable from the console and by the
// plugins (cvar_get_int), not settable and not saved
class CCC_IntegerReadOnlyE final : public CCC_Integer
{
public:
    using CCC_Integer::CCC_Integer;
    void Execute(pcstr) override { Msg("! %s is read-only (set by the engine)", cName); }
    void Save(IWriter*) override {}
    void Info(TInfo& I) override { xr_sprintf(I, sizeof(I), "read-only integer, set by the engine"); }
};

class ENGINE_API CCC_HideConsole : public IConsole_Command
{
public:
    CCC_HideConsole(pcstr N) : IConsole_Command(N) { bEmptyArgsHandled = true; }
    virtual void Execute(pcstr args) { Console->Hide(); }
    void GetStatus(TStatus& S) override { S[0] = 0; }
    virtual void Info(TInfo& I) { xr_sprintf(I, sizeof(I), "hide console"); }
};

class CCC_Editor : public IConsole_Command
{
public:
    CCC_Editor(pcstr name) : IConsole_Command(name) { bEmptyArgsHandled = true; }
    void Execute(pcstr args) override
    {
        Device.editor().SetState(xray::editor::ide::visible_state::full);
    }
};

// GAME_RENDER_OVERLAP_PLAN P1.6: Device.IsFrameOverlapActive() is set by ProcessFrame for the
// Kick..Join window every frame (Phase 3 landed) and cleared at the end of it. This command only forces
// it on between frames for manual testing of the deferred CModelPool::Delete(bDiscard=TRUE) path: the
// next frame overwrites it, so it is effectively a single pulse, not a sticky mode.
class CCC_DbgForceFrameOverlap : public IConsole_Command
{
public:
    CCC_DbgForceFrameOverlap(pcstr N) : IConsole_Command(N) {}
    void Execute(pcstr args) override { Device.SetFrameOverlapActive(atoi(args) != 0); }
    void GetStatus(TStatus& S) override { xr_itoa(Device.IsFrameOverlapActive() ? 1 : 0, S, 10); }
    void Info(TInfo& I) override { xr_sprintf(I, sizeof(I), "0/1, force Device.IsFrameOverlapActive() for manual testing"); }
};

ENGINE_API float g_fov = 75.0f;
ENGINE_API float psHUD_FOV_def = 0.6f; // --#SM+#-- Default HUD FOV ( % of Camera FOV) [default hud_fov (perc. of g_fov)]
ENGINE_API float psHUD_FOV = psHUD_FOV_def; // --#SM+#-- Current HUD FOV ( % of Camera FOV) [current hud_fov (perc. of g_fov)]

// extern int psSkeletonUpdate;
extern int rsDVB_Size;
extern int rsDIB_Size;

extern int psNET_DedicatedSleep;

extern Flags32 psEnvFlags;
// extern float r__dtex_range;

extern int g_ErrorLineCount;

ENGINE_API int ps_r__Supersample = 1;
ENGINE_API int ps_r__svp_skip_details = 0;
ENGINE_API int ps_r__svp_skip_wallmarks = 0;
ENGINE_API int ps_r__svp_skip_rain_sync = 0;
ENGINE_API int ps_r__svp_skip_sun_csm = 0;
ENGINE_API int ps_r__svp_skip_zfill = 0;
ENGINE_API int ps_r__svp_frame_delay = 2;
// GL SVP parallel build (R15, experimental): the scope view's visibility build (stage A2) is pure CPU
// culling into its own dsgraph, so it CAN run on the persistent SVP worker without a deferred command
// list (the geometry recording then stays on the main thread). OFF by default: on GL the measured
// frame stays GPU-bound on the repeated scope work (sun cascades and smap pages need the DX-only
// slice selection), so the worker gave no FPS gain. 0 = legacy sequential scope pass. DX11 ignores
// this cvar. Console: r__svp_parallel_build
ENGINE_API int ps_r__svp_parallel_build = 0;
// R16: a third GL context that shares the object namespace with the primary one and is owned by a persistent
// worker thread (the GL counterpart of the DX11 deferred context).
//   0 = off (default): nothing is created.
//   1 = stage 1 PoC: the worker clears a shared 64x64 target and hands a fence to the main thread, which
//       verifies one pixel - proves the context/fence chain without touching the game image.
//   2 = stage 2a: the worker draws into the scope view's real target (rt_secondVP) attached to its own FBO.
// Console: r__svp_gl_worker_ctx
ENGINE_API int ps_r__svp_gl_worker_ctx = 0;
// 1 = the GL shared-context worker job also runs the scope geometry recording (stage 2a/2b). Requires
// r__svp_gl_worker_ctx 2. Runtime switch on purpose: the geometry path is still being brought up, so it must be
// flippable without a rebuild. Console: r__svp_gl_worker_geometry
ENGINE_API int ps_r__svp_gl_worker_geometry = 0;
// GL only: 1 (default) = R_sync_point polls the fence of the previous frame instead of draining the GPU queue
// (see Render.h). Console: r__gl_sync_point_poll
ENGINE_API int ps_r__gl_sync_point_poll = 1;
// SVP frame driver: records scope lighting/combine on the dedicated worker into deferred command
// lists (DX11 only).
ENGINE_API int ps_r__svp_smap_pages = 8;        // max packing batches per frame in the SVP atlas
ENGINE_API int ps_r__hud_overlay_debug = 0;
ENGINE_API int ps_r__hud_overlay_crossfade = 0; // 1 = crossfade alpha on ADS entry/exit, 0 = instant
ENGINE_API float gw_pause_blend = 1.f; // real-time pause UI transition, 0 = live frame, 1 = blurred/dimmed
ENGINE_API float ps_r__hud_overlay_brightness = 1.0f; // overlay HUD light multiplier: 1.0 = neutral, <1 darker (match shadowed world HUD), >1 brighter
ENGINE_API float ps_r__hud_overlay_fov_scale = 0.4f; // overlay HUD FOV scale after ADS lerp: 1.0 = g_fov size, <1 larger
ENGINE_API int ps_r__WallmarksOnSkeleton = 0;
ENGINE_API shared_str current_player_hud_sect{};

extern int ps_fps_limit;
extern int ps_fps_limit_in_menu;
extern ENGINE_API int ps_online_npc_interval;
#ifndef MASTER_GOLD
extern int g_dump_level_textures;
#endif

void CCC_Register()
{
    // General
    CMD1(CCC_Help, "help");
    CMD1(CCC_Quit, "quit");
    CMD1(CCC_Start, "start");
    CMD1(CCC_Disconnect, "disconnect");
    CMD1(CCC_SaveCFG, "cfg_save");
    CMD1(CCC_LoadCFG, "cfg_load");
    CMD1(CCC_HwInfo, "hw_info");

    // Bits: 1 = Tracy plots, 2 = 5 s Msg log, 4 = hide the engine's existing per-call hot-path Tracy zones
    // while measuring (xray::perf::HideHotZones(), PERF_HOT_ZONE). Not saved to user.ltx, see CCC_PerfMetrics.
    CMD4(CCC_PerfMetrics, "perf_metrics", &::xray::perf::g_perf_metrics, 0, 7);

    // GW_OVERLAP_HAZARD (METRICS_PLAN §8.7): warns when a render/main-only resource is touched from the
    // GameThread while it is running. Off by default, own cvar so it works without perf_metrics. Not saved.
    CMD4(CCC_OverlapHazardProbe, "overlap_hazard_probe", &::xray::perf::g_overlap_hazard_probe, 0, 1);

    // P19 spike logger (plans/optimization_mt/14-spike-instrumentation.md, xray::perf::SpikeScope): a call of a marked
    // place (object UpdateCL / shedule_Update and their stages, CLevel::OnFrame phases, relcase, physics step...) longer
    // than perf_spike_us microseconds -> "! [perf-spike]" line in the log; 0 = off. perf_spike_cpu 1 - per-object places
    // read the thread CPU time too (phases always do; costs a system call per object). perf_spike_lines - lines per 5 s
    // window, the rest only counted in the summary. Independent of perf_metrics. Not saved (same class).
    CMD4(CCC_PerfMetrics, "perf_spike_us", &::xray::perf::g_perf_spike_us, 0, 1000000);
    CMD4(CCC_PerfMetrics, "perf_spike_cpu", &::xray::perf::g_perf_spike_cpu, 0, 1);
    CMD4(CCC_PerfMetrics, "perf_spike_lines", &::xray::perf::g_perf_spike_lines, 0, 1000);
    // 32-frame-spikes.md: a frame (wall time) longer than perf_frame_peak_ms ms -> "! [frame-peak]" with the deltas of
    // that frame (Lua GC, relcase, ALife, game events, Lua binders, the bus, game_wait / frame_move / render), at most
    // 30 lines per 5 s; 0 = off. > 0 collects the metrics even with perf_metrics 0. Not saved (same class).
    CMD4(CCC_PerfMetrics, "perf_frame_peak_ms", &::xray::perf::g_perf_frame_peak_ms, 0, 10000);
    // 50n-frame-spike-report.md: the frame spike report of every build ("! [frame-spike]", two lines per frame of play
    // longer than max(perf_frame_spike_ms, 3 x the running median), at most 10 per 10 s). The emergency switch only:
    // 0 = off (the 60 s "* [frame]" window lines stay). Not saved (same class).
    CMD4(CCC_PerfMetrics, "perf_frame_spike_ms", &::xray::perf::g_perf_frame_spike_ms, 0, 10000);
    // 32-frame-spikes.md: the relcase switches R1, R2, the callback scan, the no-op skip and the parallel relcase
    // (ol_relcase_npc_batch, ol_relcase_vision_sorted, ol_relcase_cb_scan, ol_relcase_skip_noop, ol_relcase_parallel)
    // are always on since 2026-10-18 (41-cvar-cleanup.md, see xr_object.h). So are, since the same day (step 2), the
    // relcase of the sleeping stalkers on the workers and the no-op skip of the script factory objects
    // (37-destroy-relcase-smooth.md; ol_relcase_sleep_parallel, ol_relcase_skip_noop_script removed).

#ifdef DEBUG
    CMD3(CCC_Mask, "mt_particles", &psDeviceFlags, mtParticles);

    CMD1(CCC_DbgStrCheck, "dbg_str_check");
    CMD1(CCC_DbgStrDump, "dbg_str_dump");

    CMD3(CCC_Mask, "mt_sound", &psDeviceFlags, mtSound);
    CMD3(CCC_Mask, "mt_physics", &psDeviceFlags, mtPhysics);
    CMD3(CCC_Mask, "mt_network", &psDeviceFlags, mtNetwork);

    // Events
    CMD1(CCC_E_Dump, "e_list");
    CMD1(CCC_E_Signal, "e_signal");

    CMD3(CCC_Mask, "rs_clear_bb", &psDeviceFlags, rsClearBB);

    CMD1(CCC_DbgForceFrameOverlap, "dbg_force_frame_overlap");

    // CMD4(CCC_Float, "r__dtex_range", &r__dtex_range, 5, 175 );
    // CMD3(CCC_Mask, "rs_constant_fps", &psDeviceFlags, rsConstantFPS );
#endif // DEBUG

#ifndef MASTER_GOLD
    CMD3(CCC_Mask, "rs_detail", &psDeviceFlags, rsDrawDetails);
    CMD3(CCC_Mask, "rs_render_statics", &psDeviceFlags, rsDrawStatic);
    CMD3(CCC_Mask, "rs_render_dynamics", &psDeviceFlags, rsDrawDynamic);
    CMD3(CCC_Mask, "rs_render_particles", &psDeviceFlags, rsDrawParticles);
    CMD3(CCC_Mask, "rs_wireframe", &psDeviceFlags, rsWireframe);
    CMD4(CCC_IntegerNotSavedE, "rs_dump_level_textures", &g_dump_level_textures, 0, 1);
#endif

    // Render device states
    CMD4(CCC_Integer, "r__supersample", &ps_r__Supersample, 1, 4);
    CMD4(CCC_Integer, "r__svp_skip_details", &ps_r__svp_skip_details, 0, 1);
    CMD4(CCC_Integer, "r__svp_skip_wallmarks", &ps_r__svp_skip_wallmarks, 0, 1);
    CMD4(CCC_Integer, "r__svp_skip_rain_sync", &ps_r__svp_skip_rain_sync, 0, 1);
    CMD4(CCC_Integer, "r__svp_skip_sun_csm", &ps_r__svp_skip_sun_csm, 0, 1);
    CMD4(CCC_Integer, "r__svp_skip_zfill", &ps_r__svp_skip_zfill, 0, 1);
    CMD4(CCC_Integer, "r__svp_frame_delay", &ps_r__svp_frame_delay, 0, 255);
    // GL SVP parallel build: 1 = the scope visibility build (stage A2) runs on the worker on any
    // backend, 0 = legacy sequential scope pass (rollback switch).
    CMD4(CCC_Integer, "r__svp_parallel_build", &ps_r__svp_parallel_build, 0, 1);
    // R16 stage 1 (PoC): third shared GL context owned by a persistent worker thread. 0 = off (default).
    CMD4(CCC_Integer, "r__svp_gl_worker_ctx", &ps_r__svp_gl_worker_ctx, 0, 2);
    CMD4(CCC_Integer, "r__svp_gl_worker_geometry", &ps_r__svp_gl_worker_geometry, 0, 1);
    // GL only: 1 = R_sync_point polls the previous frame's fence (DX11 semantics), 0 = drain the GPU queue here.
    CMD4(CCC_Integer, "r__gl_sync_point_poll", &ps_r__gl_sync_point_poll, 0, 1);
    CMD4(CCC_Integer, "r__svp_smap_pages", &ps_r__svp_smap_pages, 1, 8);
    CMD4(CCC_Integer, "r__hud_overlay_debug", &ps_r__hud_overlay_debug, 0, 6);
    CMD4(CCC_Integer, "r__hud_overlay_crossfade", &ps_r__hud_overlay_crossfade, 0, 1);
    CMD4(CCC_Float, "gw_pause_blend", &gw_pause_blend, 0.f, 1.f);
    CMD4(CCC_Float, "r__hud_overlay_brightness", &ps_r__hud_overlay_brightness, 0.5f, 5.0f);
    CMD4(CCC_Float, "r__hud_overlay_fov_scale", &ps_r__hud_overlay_fov_scale, 0.3f, 1.5f);
    CMD4(CCC_Integer, "r__wallmarks_on_skeleton", &ps_r__WallmarksOnSkeleton, 0, 1);

    CMD1(CCC_Editor, "rs_editor");

    CMD4(CCC_Integer, "rs_fps_limit", &ps_fps_limit, 30, 501);
    CMD4(CCC_Integer, "rs_fps_limit_in_menu", &ps_fps_limit_in_menu, 30, 501);
    CMD3(CCC_Mask, "rs_always_active", &psDeviceFlags, rsAlwaysActive);
    CMD3(CCC_Mask, "rs_v_sync", &psDeviceFlags, rsVSync);
    // CMD3(CCC_Mask, "rs_disable_objects_as_crows",&psDeviceFlags, rsDisableObjectsAsCrows );
    CMD1(CCC_Fullscreen, "rs_fullscreen");
    CMD1(CCC_Refresh60hz, "rs_refresh_60hz");
    CMD3(CCC_Mask, "rs_stats", &psDeviceFlags, rsStatistic);
    CMD3(CCC_Mask, "rs_fps", &psDeviceFlags, rsShowFPS);
    CMD3(CCC_Mask, "rs_fps_graph", &psDeviceFlags, rsShowFPSGraph);
    CMD4(CCC_Float, "rs_vis_distance", &psVisDistance, 0.05f, 1.5f);
    CMD3(CCC_Mask, "rs_ids", &psDeviceFlags, rsShowIds);
    // alive online stalkers / monsters on the screen, recounted once per rs_online_interval seconds
    CMD3(CCC_Mask, "rs_online", &psDeviceFlags, rsShowOnline);
    CMD4(CCC_Integer, "rs_online_interval", &ps_online_npc_interval, 1, 30);

    CMD3(CCC_Mask, "rs_cam_pos", &psDeviceFlags, rsCameraPos);
#ifdef DEBUG
    CMD3(CCC_Mask, "rs_occ_draw", &psDeviceFlags, rsOcclusionDraw);
// CMD4(CCC_Integer, "rs_skeleton_update", &psSkeletonUpdate, 2, 128 );
#endif // DEBUG

    CMD2(CCC_Gamma, "rs_c_gamma", &ps_gamma);
    CMD2(CCC_Gamma, "rs_c_brightness", &ps_brightness);
    CMD2(CCC_Gamma, "rs_c_contrast", &ps_contrast);

    // Global UI text scale multiplier (applied at draw time, no atlas rebuild).
    CMD4(CCC_Float, "ui_text_scale", &g_text_scale, 0.5f, 3.0f);

    // Font renderer selector: 0 = FreeType TTF/OTF (default), 1 = legacy X-Ray
    // bitmap fonts (.dds + .ini). Apply via vid_restart / UI reset.
    CMD4(CCC_Integer, "r_font_legacy", &g_font_legacy, 0, 1);
    // CMD4(CCC_Integer, "rs_vb_size", &rsDVB_Size, 32, 4096);
    // CMD4(CCC_Integer, "rs_ib_size", &rsDIB_Size, 32, 4096);

    // Texture manager
    {
        // R13 of plan 50 (50d-stage2-auto-engine.md): "texture_lod auto" - one step more at <= 3 GB of video memory or
        // on an integrated GPU, the engine default otherwise. Resolved again after the real render device (stage C).
        static CCC_Integer texture_lod("texture_lod", &psTextureLOD, 0, 4);
        texture_lod.SetAuto([](int& lod) {
            const xray::hw::Policy& policy = xray::hw::GetPolicy();
            if (!xray::hw::PolicyValid(policy))
                return false;
            lod = policy.texture_lod_auto;
            return true;
        });
        Console->AddCommand(&texture_lod);
    }
    CMD4(CCC_Integer, "net_dedicated_sleep", &psNET_DedicatedSleep, 0, 64);

    // General video control
    CMD1(CCC_VidMonitor, "vid_monitor");
    CMD1(CCC_VidMode, "vid_mode");
    CMD1(CCC_VidWindowMode, "vid_window_mode");

#ifdef DEBUG
    CMD3(CCC_Token, "vid_bpp", &psDeviceMode.BitsPerPixel, vid_bpp_token);
#endif // DEBUG

    CMD1(CCC_VID_Reset, "vid_restart");

    // Sound
    CMD2(CCC_Float, "snd_volume_eff", &psSoundVEffects);
    CMD2(CCC_Float, "snd_volume_music", &psSoundVMusic);
    CMD1(CCC_SND_Restart, "snd_restart");
    CMD3(CCC_Mask, "snd_acceleration", &psSoundFlags, ss_Hardware);
    CMD3(CCC_Mask, "snd_efx", &psSoundFlags, ss_EFX);
    CMD3(CCC_Mask, "snd_use_float32", &psSoundFlags, ss_UseFloat32);
    CMD4(CCC_Integer, "snd_targets", &psSoundTargets, 4, 256);
    // 46-engine-core-render-audit.md: the PCM cache is filled by use now (sounds played twice), the cap is up to 512 MB
    {
        // R18 of plan 50 (50d-stage2-auto-engine.md): "snd_cache_size auto" - by the RAM (known at stage A, before
        // user.ltx): < 12 GB - 40 MB, 12..24 - 64, more - 96 (the engine default). The budget is read when a source
        // fills its PCM cache (SoundRender_Source.cpp), so the value is in time whenever it is set.
        static CCC_Integer snd_cache_size("snd_cache_size", &psSoundCacheSizeMB, 4, 512);
        snd_cache_size.SetAuto([](int& mb) {
            const xray::hw::Policy& policy = xray::hw::GetPolicy();
            if (!xray::hw::PolicyValid(policy) || !policy.snd_cache_mb_auto)
                return false;
            mb = policy.snd_cache_mb_auto;
            return true;
        });
        Console->AddCommand(&snd_cache_size);
    }
    CMD4(CCC_Float, "snd_cache_short_sec", &psSoundCacheShortSec, 0.0f, 30.0f);
    // plans/optimization_mt/34-sound-cold-load.md: the sound prefetch (a background thread reads ahead the .ogg of the
    // folders named by scripts and of a sound loaded cold in a game event) is always on since 2026-10-18
    // (snd_source_prefetch removed, see plan 41)
    extern int g_snd_ai_coalesce_ms;
    // Пропускать повторные звуковые события от одного источника в течение N мс.
    // Снижает нагрузку q_box при автоматическом огне. 0 = выкл.
    CMD4(CCC_Integer, "snd_ai_coalesce_ms", &g_snd_ai_coalesce_ms, 0, 1000);

    // The AI sound-reaction budget, the priority gate beyond it and the burst coalescence are permanent
    // (IGame_Level::SoundEvent_Register); their numeric limits below are saved tunables.
    extern int g_snd_ai_budget_per_frame;
    // Макс. число полностью обработанных звуковых событий (q_box + occlusion) за кадр.
    // При превышении некритичные звуки отсекаются. Увеличить если AI плохо слышит.
    CMD4(CCC_Integer, "snd_ai_budget_per_frame", &g_snd_ai_budget_per_frame, 1, 10000);
    extern float g_snd_ai_occlusion_skip_threshold;
    // Порог мощности звука, ниже которого дорогой occlusion-рейкаст заменяется консервативной оценкой.
    // 0 = всегда делать occlusion. Значение подбирать по FPS/поведению AI.
    CMD4(CCC_Float, "snd_ai_occlusion_skip_threshold", &g_snd_ai_occlusion_skip_threshold, 0.f, 1.f);
    extern float g_snd_ai_occlusion_skip_default;
    // Консервативный множитель occlusion взамен пропущенного рейкаста. Выше = AI лучше слышит слабые звуки за стенами.
    CMD4(CCC_Float, "snd_ai_occlusion_skip_default", &g_snd_ai_occlusion_skip_default, 0.f, 1.f);
    extern int g_snd_ai_burst_coalesce_time_ms;
    // Временное окно склейки burst-событий в миллисекундах. Меньше = строже, больше = агрессивнее склейка.
    CMD4(CCC_Integer, "snd_ai_burst_coalesce_time_ms", &g_snd_ai_burst_coalesce_time_ms, 0, 500);
    extern float g_snd_ai_burst_coalesce_dist;
    // Радиус склейки burst-событий в метрах. Звуки одного типа в этом радиусе считаются одним событием.
    CMD4(CCC_Float, "snd_ai_burst_coalesce_dist", &g_snd_ai_burst_coalesce_dist, 0.f, 100.f);

    // Spatial query cache tunables for CObjectSpace::GetNearest.
    CMD4(CCC_Float, "obj_nearest_cache_quant", &CObjectSpace::ps_obj_nearest_cache_quant, 0.01f, 10.0f);
    CMD4(CCC_Integer, "obj_nearest_cache_ttl", &CObjectSpace::ps_obj_nearest_cache_ttl, 0, 60);
    CMD4(CCC_Integer, "obj_nearest_cache_max_entries", &CObjectSpace::ps_obj_nearest_cache_max_entries, 0, 65535);

#ifdef DEBUG
    CMD3(CCC_Mask, "snd_stats", &g_stats_flags, st_sound);
    CMD3(CCC_Mask, "snd_stats_min_dist", &g_stats_flags, st_sound_min_dist);
    CMD3(CCC_Mask, "snd_stats_max_dist", &g_stats_flags, st_sound_max_dist);
    CMD3(CCC_Mask, "snd_stats_ai_dist", &g_stats_flags, st_sound_ai_dist);
    CMD3(CCC_Mask, "snd_stats_info_name", &g_stats_flags, st_sound_info_name);
    CMD3(CCC_Mask, "snd_stats_info_object", &g_stats_flags, st_sound_info_object);

    CMD4(CCC_Integer, "error_line_count", &g_ErrorLineCount, 6, 1024);
#endif // DEBUG

    // Mouse
    CMD3(CCC_Mask, "mouse_invert", &psMouseInvert, 1);
    psMouseSens = 0.12f;
    CMD4(CCC_Float, "mouse_sens", &psMouseSens, 0.001f, 0.6f);

    // Gamepad
    CMD3(CCC_Mask, "gamepad_invert_x", &psControllerFlags, ControllerInvertX);
    CMD3(CCC_Mask, "gamepad_invert_y", &psControllerFlags, ControllerInvertY);
    CMD4(CCC_Float, "gamepad_stick_sens_x", &psControllerStickSensX, 0.00001f, 2.0f);
    CMD4(CCC_Float, "gamepad_stick_sens_y", &psControllerStickSensY, 0.00001f, 2.0f);
    CMD4(CCC_Float, "gamepad_stick_inner_deadzone", &psControllerStickInnerDeadZone, 0.0f, 1.0f);
    CMD4(CCC_Float, "gamepad_stick_outer_deadzone", &psControllerStickOuterDeadZone, 0.0f, 1.0f);
    //CMD4(CCC_Float, "gamepad_stick_angular_deadzone", &psControllerStickAngularDeadZone, 0.0f, 1.0f);
    CMD4(CCC_Float, "gamepad_sensor_sens", &psControllerSensorSens, 0.01f, 3.f);
    CMD4(CCC_Float, "gamepad_sensor_deadzone", &psControllerSensorDeadZone, 0.001f, 1.f);
    CMD3(CCC_Mask,  "gamepad_sensors_enable", &psControllerFlags, ControllerEnableSensors);
    CMD4(CCC_Float, "gamepad_cursor_autohide_time", &psControllerCursorAutohideTime, 0.5f, 3.f);

    // Camera
    CMD2(CCC_Float, "cam_inert", &psCamInert);
    CMD2(CCC_Float, "cam_slide_inert", &psCamSlideInert);

    CMD1(CCC_renderer, "renderer");

    if (!GEnv.isDedicatedServer)
        CMD1(CCC_soundDevice, "snd_device");

    // psSoundRolloff = pSettings->r_float ("sound","rolloff"); clamp(psSoundRolloff, EPS_S, 2.f);
    psSoundOcclusionScale = pSettings->r_float("sound", "occlusion_scale");
    clamp(psSoundOcclusionScale, 0.1f, .5f);

    extern int g_Dump_Export_Obj;
    extern int g_Dump_Import_Obj;
    CMD4(CCC_Integer, "net_dbg_dump_export_obj", &g_Dump_Export_Obj, 0, 1);
    CMD4(CCC_Integer, "net_dbg_dump_import_obj", &g_Dump_Import_Obj, 0, 1);

#ifdef DEBUG
    CMD1(CCC_DumpOpenFiles, "dump_open_files");
#endif

    CMD1(CCC_DltxConflicts, "dltx_conflicts");

    CMD1(CCC_ExclusiveMode, "input_exclusive_mode");
#if defined(XR_PLATFORM_WINDOWS) // XXX: enable (remove ifdef) when text console will be available on Linux
    extern int g_svTextConsoleUpdateRate;
    CMD4(CCC_Integer, "sv_console_update_rate", &g_svTextConsoleUpdateRate, 1, 100);
#endif
    extern int g_svDedicateServerUpdateReate;
    CMD4(CCC_Integer, "sv_dedicated_server_update_rate", &g_svDedicateServerUpdateReate, 1, 1000);

    CMD1(CCC_HideConsole, "hide");

#ifdef DEBUG
    extern BOOL debug_destroy;
    CMD4(CCC_Integer, "debug_destroy", &debug_destroy, 0, 1);

    extern int g_bShowRedText;
    CMD4(CCC_Integer, "debug_show_red_text", &g_bShowRedText, 0, 1);
#endif

    extern int ps_disable_lens_flare;
    CMD4(CCC_Integer, "disable_lens_flare", &ps_disable_lens_flare, 0, 1);

    // No longer read by the scheduler (replaced by shed_budget_ms), kept for the saved configs and the options menu
    extern int ps_scheduler_max_steps_per_frame;
    CMD4(CCC_Integer, "scheduler_max_steps_per_frame", &ps_scheduler_max_steps_per_frame, 0, 65535);

    // 22-game-thread.md, step 4 (xrSheduler.cpp, see the comment at ps_shed_budget_ms): near objects first and a fixed
    // time budget of the non-RT scheduler pass; these tune it
    CMD4(CCC_Integer, "shed_budget_ms", &ps_shed_budget_ms, 1, 50);
    CMD4(CCC_Integer, "shed_near_dist", &ps_shed_near_dist, 0, 300);
    CMD4(CCC_Integer, "shed_near_seen_dist", &ps_shed_near_seen_dist, 0, 500);
    CMD4(CCC_Integer, "shed_near_item_dist", &ps_shed_near_item_dist, 0, 100);
    CMD4(CCC_Integer, "shed_far_share", &ps_shed_far_share, 0, 90);
    CMD4(CCC_Integer, "shed_near_min_steps", &ps_shed_near_min_steps, 0, 64);
    CMD4(CCC_Integer, "shed_max_steps", &ps_shed_max_steps, 16, 65535);
    CMD4(CCC_Integer, "shed_scan", &ps_shed_scan, 0, 8192);
    // Step 4c: the adaptive near radius of the living creatures (permanent; shed_near_dist and shed_near_seen_dist are
    // the maxima): the target count of the living near creatures and the minimum plain radius are tunables
    CMD4(CCC_Integer, "shed_near_target", &ps_shed_near_target, 1, 2000);
    CMD4(CCC_Integer, "shed_near_dist_min", &ps_shed_near_dist_min, 0, 300);
    // Step 4d: inside the near class those who have to react go first (xrSheduler.cpp, see the comment at
    // ps_shed_urgent_share; always on): the share of the near budget and the hit memory are tunables
    CMD4(CCC_Integer, "shed_urgent_share", &ps_shed_urgent_share, 10, 100);
    CMD4(CCC_Integer, "shed_urgent_hit_ms", &ps_shed_urgent_hit_ms, 0, 60000);
    // 29-game-thread-next.md: the adaptive budget (xrSheduler.cpp, see the comment at ps_shed_budget_min_ms; always on
    // since 2026-10-18, shed_budget_min_ms 50 = the fixed budget shed_budget_ms): tunables, not saved.
    // shed_budget_scale_pct is what it publishes for the plugins (100 * effective / base)
    CMD4(CCC_IntegerNotSavedE, "shed_budget_min_ms", &ps_shed_budget_min_ms, 1, 50);
    CMD4(CCC_IntegerNotSavedE, "shed_budget_wait_target_us", &ps_shed_budget_wait_target_us, 0, 20000);
    CMD4(CCC_IntegerNotSavedE, "shed_budget_far_keep_pct", &ps_shed_budget_far_keep_pct, 0, 100);
    CMD4(CCC_IntegerReadOnlyE, "shed_budget_scale_pct", &ps_shed_budget_scale_pct, 1, 100);
    // 30-game-events.md, B1 (xr_object_list.h; ol_destroy_child_scan_batch): always on since 2026-10-18
};
