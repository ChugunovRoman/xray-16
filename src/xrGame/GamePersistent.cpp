#include "pch_script.h"
#include "addon_event_bus.h"
#include "addon_host.h"
#include "addon_content.h"
#include "addon_api_console.h"
#include "addon_lua_console.h"
#include "addon_imgui_tools.h"
#include "addon_object_events.h"
#include "level_pack.h"
#include "GamePersistent.h"
#include "ui/UIThemeBridge.h"
#include "MutantEvolution.h"
#include "xrCore/FMesh.hpp"
#include "xrEngine/XR_IOConsole.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "Include/xrRender/Kinematics.h"
#include "xrEngine/profiler.h"
#include "MainMenu.h"
#include "xrUICore/Cursor/UICursor.h"
#include "game_base_space.h"
#include "Level.h"
#include "ParticlesObject.h"
#include "game_base_space.h"
#include "stalker_animation_data_storage.h"
#include "stalker_velocity_holder.h"

#include "ActorEffector.h"
#include "Actor.h"
#include "Spectator.h"
#include "Checker.h"

#include "xrUICore/XML/UITextureMaster.h"

#include "ai_space.h"
#include "xrAICore/Navigation/PatrolPath/patrol_path_storage.h"
#include "xrAICore/Navigation/PatrolPath/patrol_path.h"
#include "xrAICore/Navigation/PatrolPath/patrol_point.h"

#include "holder_custom.h"
#include "game_cl_base.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "xrServerEntities/xrServer_Object_Base.h"
#include "ui/UIGameTutorial.h"
#include "xrEngine/GameFont.h"
#include "xrEngine/PerformanceAlert.hpp"
#include "weapon_inv_icon.h"
#include "Weapon.h"
#include "player_hud.h"
#include "spawn_smart_terrain_map_data_source.h"
#include "xrEngine/xr_input.h"
#include "ui/UILoadingScreen.h"
#include "xrCore/Profiling/StartupMarks.hpp"
#include "AnselManager.h"
#include "xrCore/Threading/TaskManager.hpp"

#include "xrPhysics/IPHWorld.h"

#ifndef MASTER_GOLD
#include "CustomMonster.h"
#endif // MASTER_GOLD

#ifndef _EDITOR
#include "ai_debug.h"
#endif // _EDITOR

#include "xrEngine/xr_level_controller.h"

extern Checker g_checker;
extern ENGINE_API bool bShowPauseString;

namespace
{
// Keep the input gate separate from tutorial sequencers: the loading view owns
// every visible element, and readiness must not expire on a tutorial timer.
class LoadingContinueInput final : public IInputReceiver
{
    Lock eventLock;
    std::array<bool, XR_CONTROLLER_BUTTON_MAX> held{};
    std::array<bool, XR_CONTROLLER_BUTTON_MAX> fresh{};
    bool active{};
    bool armed{};
    bool accepted{};
    bool ownsPause{};
    bool pauseSound{};
    bool savedPauseString{};

    static int MouseKey(Uint8 button)
    {
        switch (button)
        {
        case SDL_BUTTON_LEFT: return MOUSE_1;
        case SDL_BUTTON_RIGHT: return MOUSE_2;
        case SDL_BUTTON_MIDDLE: return MOUSE_3;
        case SDL_BUTTON_X1: return MOUSE_4;
        case SDL_BUTTON_X2: return MOUSE_5;
        default: return -1;
        }
    }

    static bool IsModifier(int key)
    {
        return key >= SDL_SCANCODE_LCTRL && key <= SDL_SCANCODE_RGUI;
    }

    static int SDLCALL ObserveEvent(void* data, SDL_Event* event)
    {
        auto& self = *static_cast<LoadingContinueInput*>(data);
        int key = -1;
        bool down = false;
        bool allowed = true;
        switch (event->type)
        {
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            key = event->key.keysym.scancode;
            down = event->type == SDL_KEYDOWN;
            allowed = !event->key.repeat && !IsModifier(key) &&
                !(event->key.keysym.mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI));
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            key = MouseKey(event->button.button);
            down = event->type == SDL_MOUSEBUTTONDOWN;
            allowed = !(SDL_GetModState() & (KMOD_CTRL | KMOD_ALT | KMOD_GUI));
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            key = XR_CONTROLLER_BUTTON_INVALID + 1 + event->cbutton.button;
            down = event->type == SDL_CONTROLLERBUTTONDOWN;
            break;
        default:
            return 0;
        }
        if (key < 0 || size_t(key) >= self.held.size())
            return 0;
        ScopeLock lock(&self.eventLock);
        if (!down)
            self.held[key] = false;
        else if (allowed && !self.held[key])
            self.fresh[key] = true;
        return 0; // Event watches observe; system and application events stay queued.
    }

    void Press(int key)
    {
        ScopeLock lock(&eventLock);
        if (active && !accepted && key >= 0 && size_t(key) < fresh.size() &&
            fresh[key] && pInput->CurrentIR() == this &&
            SDL_GetKeyboardFocus() == Device.m_sdlWnd && LoadingScreenWorldReady())
            accepted = true;
        if (key >= 0 && size_t(key) < fresh.size())
            fresh[key] = false;
    }

public:
    bool IsActive() const { return active; }
    bool IsArmed() const { return armed; }
    bool Accepted() const { return accepted; }

    void Begin()
    {
        if (active)
            return;
        active = true;
        accepted = false;
        IR_Capture();
    }

    void Arm()
    {
        if (armed)
            return;
        // Events already queued during loading must never count as a new press.
        // Capture started before precache ended, so the first input frame is safe too.
        SDL_PumpEvents();
        IR_OnActivate();
        armed = true;
        SDL_AddEventWatch(&ObserveEvent, this);
        ownsPause = !Device.Paused();
        pauseSound = !g_loading_screen_music.load(std::memory_order_relaxed);
        savedPauseString = bShowPauseString;
        if (ownsPause)
            Device.Pause(true, true, pauseSound, "loading_screen_ready");
        bShowPauseString = false;
    }

    void End()
    {
        if (!active)
            return;
        if (armed)
            SDL_DelEventWatch(&ObserveEvent, this);
        active = false;
        IR_Release();
        if (armed)
        {
            if (ownsPause)
                Device.Pause(false, true, pauseSound, "loading_screen_continue");
            bShowPauseString = savedPauseString;
        }
        armed = false;
        ownsPause = false;
        accepted = false;
    }

    void IR_OnActivate() override
    {
        ScopeLock lock(&eventLock);
        fresh.fill(false);
        held.fill(false);
        int count = 0;
        const Uint8* keys = SDL_GetKeyboardState(&count);
        for (int i = 0; i < count && i < CInput::COUNT_KB_BUTTONS; ++i)
            held[i] = keys[i] != 0;
        const Uint32 buttons = SDL_GetMouseState(nullptr, nullptr);
        for (Uint8 button = SDL_BUTTON_LEFT; button <= SDL_BUTTON_X2; ++button)
            held[MouseKey(button)] = (buttons & SDL_BUTTON(button)) != 0;
        // Input capture resets CInput's controller cache, so snapshot the devices.
        for (int i = 0; i < SDL_NumJoysticks(); ++i)
        {
            SDL_GameController* controller = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
            if (!controller)
                continue;
            for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; ++button)
            {
                const int key = XR_CONTROLLER_BUTTON_INVALID + 1 + button;
                if (size_t(key) < held.size())
                    held[key] = held[key] || SDL_GameControllerGetButton(controller, SDL_GameControllerButton(button));
            }
        }
    }

    void IR_OnDeactivate() override
    {
        ScopeLock lock(&eventLock);
        fresh.fill(false);
    }
    void IR_OnKeyboardPress(int key) override { Press(key); }
    void IR_OnMousePress(int key) override { Press(key); }
    void IR_OnControllerPress(int key, const ControllerAxisState&) override
    {
        if (key > XR_CONTROLLER_BUTTON_INVALID && key < XR_CONTROLLER_BUTTON_MAX)
            Press(key);
    }
};

LoadingContinueInput loadingContinueInput;
}

CGamePersistent::CGamePersistent()
{
    ZoneScoped;

    m_game_params.m_e_game_type = eGameIDNoGame;

    ambient_sound_next_time.reserve(32);

    m_intro_event.bind(this, &CGamePersistent::start_logo_intro);

    if ((0 != strstr(Core.Params, "-demomode ")))
    {
        string256 fname;
        cpcstr name = strstr(Core.Params, "-demomode ") + 10;
        sscanf(name, "%s", fname);
        R_ASSERT2(fname[0], "Missing filename for 'demomode'");
        Msg("- playing in demo mode '%s'", fname);
        pDemoFile = FS.r_open(fname);
        Device.seqFrame.Add(this);
        eDemoStart = Engine.Event.Handler_Attach("GAME:demo", this);
    }

    eQuickLoad = Engine.Event.Handler_Attach("Game:QuickLoad", this);
    eSmartTerrainMapReady = Engine.Event.Handler_Attach("SMART_TERRAIN_MAP:ready", this);
    const Fvector3* DofValue = Console->GetFVectorPtr("r2_dof");
    SetBaseDof(*DofValue);
}

CGamePersistent::~CGamePersistent()
{
    ZoneScoped;

    g_checker.CloseAllDescriptors();
    g_checker.logic_files.clear();

    FS.r_close(pDemoFile);
    Device.seqFrame.Remove(this);
    Engine.Event.Handler_Detach(eDemoStart, this);
    Engine.Event.Handler_Detach(eQuickLoad, this);
    Engine.Event.Handler_Detach(eSmartTerrainMapReady, this);
}

IGame_Level* CGamePersistent::CreateLevel()
{
    return xr_new<CLevel>();
}

// console_commands.cpp, 50c-commit-growth-analysis.md (plans/optimization_mt)
extern void stat_memory_level_destroyed();
extern void stat_memory_tick();

namespace
{
// 13-extension-model.md 4.2: addons_report.json is written again once a loaded level is in play (OnFrame)
bool g_addons_report_level_written = false;
} // namespace

void CGamePersistent::DestroyLevel(IGame_Level*& lvl)
{
    xr_delete(lvl);
    g_addons_report_level_written = false; // the next level (a load of a save in a game too) writes it again
    // 50c: what the unload gave back - the level geometry (~IGame_Level -> level_Unload), the objects, the instances;
    // mi_collect(true) returns the memory the allocator kept after the level to the OS
    stat_memory_level_destroyed();
}

// 10-location-packs.md: the load of a save of the command line that cannot load in this run (its pack or the provider
// of its slot is not installed) does not start
bool CGamePersistent::CanStartLevel(pcstr op_server) { return gw::CanStartLevel(op_server); }

void CGamePersistent::PreStart(LPCSTR op)
{
    inherited::PreStart(op);
    // 50z3-startup-slow-disk-io.md: the sounds of the material library created deferred at the start-up (a slow disk)
    // get their numbers here, on main, before the game threads may play them; a no-op otherwise
    GMLib.ResolveDeferredSounds();
}

extern void clean_game_globals();
extern void init_game_globals();

void CGamePersistent::OnAppStart()
{
    ZoneScoped;

    // load game materials
    GMLib.Load(); // XXX: not ready to be loaded in parallel. Crashes on Linux, rare crashes on Windows and bugs with water became mercury on Windows.
    xray::StartupMark("app_gmlib"); // 50z1: game materials, their sounds and wallmarks

    // 50z1-startup-addon-content.md: the content of the start is mounted here - after the game materials above, which
    // are read from the base (00-roadmap.md 5a, decision 36: an addon cannot change them, addon_slots.cpp
    // WarnUnsupportedFiles), and before init_game_globals, the UI and the main menu are built on it. At the first frame
    // of the menu the content set would mount it and read everything again (ReloadContentConfigs, StringTable,
    // UI().OnUIReset, MainMenu::RestartScripts): that is the freeze at the menu. A level load of the command line keeps
    // its own path (the end of this function: the save it loads may ask for other content) - nothing is mounted here
    gw::RequestStartupLevelPack();
    const bool content_early = gw::ApplyStartupContentEarly();

    // init game globals: read over the layers of the addons mounted above (addon_slots.cpp ReloadContentConfigs does it
    // again on a switch of the content), in parallel with the UI core below
#ifndef XR_PLATFORM_WINDOWS
    init_game_globals();
#else
    const auto& initializeGlobals = TaskScheduler->AddTask(init_game_globals);
#endif

    GEnv.UI = xr_new<UICore>();
    GEnv.UI->Focus().RegisterDebuggable();
    xray::StartupMark("app_ui_core"); // 50z1: fonts, UI textures

    // 50z1-startup-addon-content.md: the communities, their relations, the ranks, the profiles, the info portions and
    // the dialogs are read before any Lua of the menu runs - the Lua restart below runs on_load of the addons, the main
    // menu runs its scripts, and both may ask for them (relation_registry, the Plugin API of a plugin's handler): a table
    // being filled on the task must not be read. The task overlaps the UI core, the longest part
#ifdef XR_PLATFORM_WINDOWS
    TaskScheduler->Wait(initializeGlobals);
#endif
    xray::StartupMark("app_game_globals_wait"); // 50z1: the wait for init_game_globals (xml of dialogs, profiles)
    if (content_early)
    {
        // The Lua state of CAI_Space::init was made over the scripts of the base: it is made again on the layers, with
        // the UI core and the game globals there (on_load of the addons ran with both before the early mount too - at
        // the first frame of the menu). The notifications that the content set is applied wait for the first frame of
        // the menu (they talk to the menu, addon_slots.cpp FinishStartupContentApplied)
        gw::RestartLuaForStartupContent();
    }
    else
        gw::native_ui::Publish();
    m_pMainMenu = xr_new<CMainMenu>();
    xray::StartupMark("app_main_menu_object"); // 50z1: the script engine (plugins, class scripts), CMainMenu
    if (GEnv.isDedicatedServer)
        m_pLoadingScreen = xr_new<NullLoadingScreen>();
    else
        m_pLoadingScreen = xr_new<UILoadingScreen>();

    inherited::OnAppStart();
    // A level load right away from the command line (-start, -load): the save it loads may bring other content (see
    // the end) - the map waits for it, else the content set would wait here for the map of the old all.spawn to load
    const bool level_waits = Engine.Event.Peek("KERNEL:start");
    // 50z3-startup-slow-disk-io.md: on a slow disk once the main menu has settled (or a map wants it), not here
    if (!gw::LevelPackSwitchPending() && !level_waits) // the switch loads the map of its own pack
        CSpawnSmartTerrainMapDataSource::StartSharedLoadingWhenIdle("all");
    xray::StartupMark("app_smart_terrain_map_started"); // 50z1

#ifdef XR_PLATFORM_WINDOWS
    ansel = xr_new<AnselManager>();
    ansel->Load();
    ansel->Init();
#endif

    xray::StartupMark("app_ansel"); // 50z1: Ansel (init_game_globals is waited for above, before the menu)

    // A level load right away from the command line (-start, its KERNEL:start waits for the first frame): no menu to
    // mount the content at - it is mounted now, before the level. After the wait: init_game_globals reads the files
    u64 start_server = 0;
    if (level_waits && Engine.Event.Peek("KERNEL:start", &start_server))
    {
        gw::ApplyStartupContentForLevel(pcstr(start_server));
        xray::StartupMark("app_addon_content"); // 50z1: the content of the addons for the level of the command line
        if (!gw::LevelPackSwitchPending()) // the content of the level is there (after the content set: a no-op)
            CSpawnSmartTerrainMapDataSource::StartSharedLoadingWhenIdle("all");
    }
}

void CGamePersistent::OnAppEnd()
{
    loadingContinueInput.End();
    // 13-extension-model.md 4.2: the last state of the addons for the launcher - the patches of the configs read in
    // this run (the levels too). Before anything goes: the host, the slots and the file system are all still here
    gw::addons::WriteAddonsReport("exit");

    if (m_pMainMenu->IsActive())
        m_pMainMenu->Activate(false);

    CSpawnSmartTerrainMapDataSource::ShutdownSharedLoading();

    xr_delete(m_pLoadingScreen);
    xr_delete(m_pMainMenu);

    inherited::OnAppEnd();

    clean_game_globals();

    xr_delete(GEnv.UI);

    GMLib.Unload();

#ifdef XR_PLATFORM_WINDOWS
    xr_delete(ansel);
#endif
}

void CGamePersistent::Start(LPCSTR op) { inherited::Start(op); }
void CGamePersistent::Disconnect()
{
    ZoneScoped;

    if (loadingContinueInput.IsActive() || load_screen_renderer.IsActive())
    {
        loadingContinueInput.End();
        m_intro_event = nullptr;
        load_screen_renderer.Stop();
    }
    // Failed/cancelled loads can end before the precache renderer was registered.
    ShowLoadingScreen(false);

    // destroy ambient particles
    CParticlesObject::Destroy(ambient_particles);

    inherited::Disconnect();
    // stop all played emitters
    GEnv.Sound->stop_emitters();
    m_game_params.m_e_game_type = eGameIDNoGame;
}

void CGamePersistent::OnGameStart()
{
    // Evolution loads its bodies on demand. Avoid warming the full weapon
    // catalogue before starting the challenge.
    if (mutant_evolution::prepared())
        LoadTitle();
    else
        inherited::OnGameStart();
    weapon_inv_icon::LoadSettings();
    UpdateGameType();
}

LPCSTR GameTypeToString(EGameIDs gt, bool bShort)
{
    switch (gt)
    {
    case eGameIDSingle:             return "single";
    case eGameIDDeathmatch:         return (bShort) ? "dm"  : "deathmatch";
    case eGameIDTeamDeathmatch:     return (bShort) ? "tdm" : "teamdeathmatch";
    case eGameIDArtefactHunt:       return (bShort) ? "ah"  : "artefacthunt";
    case eGameIDCaptureTheArtefact: return (bShort) ? "cta" : "capturetheartefact";
    case eGameIDDominationZone:     return (bShort) ? "dz"  : "dominationzone";
    case eGameIDTeamDominationZone: return (bShort) ? "tdz" : "teamdominationzone";
    default: return "---";
    }
}

LPCSTR GameTypeToStringEx(u32 gt, bool bShort)
{
    switch (gt)
    {
    case eGameIDTeamDeathmatch_SoC: gt = eGameIDTeamDeathmatch; break;
    case eGameIDArtefactHunt_SoC: gt = eGameIDArtefactHunt; break;
    }
    return GameTypeToString(static_cast<EGameIDs>(gt), bShort);
}

void CGamePersistent::UpdateGameType()
{
    inherited::UpdateGameType();

    m_game_params.m_e_game_type = ParseStringToGameType(m_game_params.m_game_type);

    if (m_game_params.m_e_game_type == eGameIDSingle)
        g_current_keygroup = _sp;
    else
        g_current_keygroup = _mp;
}

void CGamePersistent::OnGameEnd()
{
    inherited::OnGameEnd();

    xr_delete(g_stalker_animation_data_storage);
    xr_delete(g_stalker_velocity_holder);
}

void CGamePersistent::WeathersUpdate()
{
    ZoneScoped;

    if (g_pGameLevel && !GEnv.isDedicatedServer)
    {
        CActor* actor = smart_cast<CActor*>(Level().CurrentViewEntity());
        BOOL bIndoor = TRUE;
        if (actor)
            bIndoor = actor->renderable_ROS()->get_luminocity_hemi() < 0.05f;

        if (CEnvAmbient* env_amb = Environment().CurrentEnv.env_ambient)
        {
            CEnvAmbient::SSndChannelVec& vec = env_amb->get_snd_channels();

            auto I = vec.cbegin();
            const auto E = vec.cend();

            for (size_t idx = 0; I != E; ++I, ++idx)
            {
                CEnvAmbient::SSndChannel& ch = **I;

                if (ambient_sound_next_time[idx] == 0) // first
                {
                    ambient_sound_next_time[idx] = Device.dwTimeGlobal + ch.get_rnd_sound_first_time();
                }
                else if (Device.dwTimeGlobal > ambient_sound_next_time[idx])
                {
                    ref_sound& snd = ch.get_rnd_sound();

                    Fvector pos;
                    const float angle = ::Random.randF(PI_MUL_2);
                    pos.x = _cos(angle);
                    pos.y = 0;
                    pos.z = _sin(angle);
                    pos.normalize().mul(ch.get_rnd_sound_dist()).add(Device.vCameraPosition);
                    pos.y += 10.f;
                    snd.play_at_pos(nullptr, pos);

#ifdef DEBUG
                    if (!snd._handle() && !Engine.Sound.IsSoundEnabled())
                        continue;
#endif // DEBUG

                    VERIFY(snd._handle());
                    const u32 _length_ms = iFloor(snd.get_length_sec() * 1000.0f);
                    ambient_sound_next_time[idx] = Device.dwTimeGlobal + _length_ms + ch.get_rnd_sound_time();
                    //Msg("- Playing ambient sound channel [%s] file[%s]", ch.m_load_section.c_str(), snd._handle()->file_name());
                }
            }

            // start effect
            if ((FALSE == bIndoor) && (0 == ambient_particles) && Device.dwTimeGlobal > ambient_effect_next_time)
            {
                if (CEnvAmbient::SEffect* eff = env_amb->get_rnd_effect(); eff)
                {
                    Environment().wind_gust_factor = eff->wind_gust_factor;
                    ambient_effect_next_time = Device.dwTimeGlobal + env_amb->get_rnd_effect_time();
                    ambient_effect_stop_time = Device.dwTimeGlobal + eff->life_time;
                    ambient_effect_wind_start = Device.fTimeGlobal;
                    ambient_effect_wind_in_time = Device.fTimeGlobal + eff->wind_blast_in_time;
                    ambient_effect_wind_end = Device.fTimeGlobal + eff->life_time / 1000.f;
                    ambient_effect_wind_out_time =
                        Device.fTimeGlobal + eff->life_time / 1000.f + eff->wind_blast_out_time;
                    ambient_effect_wind_on = true;

                    ambient_particles = CParticlesObject::Create(eff->particles.c_str(), FALSE, false);
                    Fvector pos;
                    pos.add(Device.vCameraPosition, eff->offset);
                    ambient_particles->play_at_pos(pos);
                    if (eff->sound._handle())
                        eff->sound.play_at_pos(0, pos);

                    Environment().wind_blast_strength_start_value = Environment().wind_strength_factor;
                    Environment().wind_blast_strength_stop_value = eff->wind_blast_strength;

                    if (Environment().wind_blast_strength_start_value == 0.f)
                    {
                        Environment().wind_blast_start_time.set(
                            0.f, eff->wind_blast_direction.x, eff->wind_blast_direction.y, eff->wind_blast_direction.z);
                    }
                    else
                    {
                        Environment().wind_blast_start_time.set(0.f, Environment().wind_blast_direction.x,
                            Environment().wind_blast_direction.y, Environment().wind_blast_direction.z);
                    }
                    Environment().wind_blast_stop_time.set(
                        0.f, eff->wind_blast_direction.x, eff->wind_blast_direction.y, eff->wind_blast_direction.z);
                }
            }
        }
        if (Device.fTimeGlobal >= ambient_effect_wind_start && Device.fTimeGlobal <= ambient_effect_wind_in_time &&
            ambient_effect_wind_on)
        {
            const float delta = ambient_effect_wind_in_time - ambient_effect_wind_start;
            float t;
            if (delta != 0.f)
            {
                const float cur_in = Device.fTimeGlobal - ambient_effect_wind_start;
                t = cur_in / delta;
            }
            else
            {
                t = 0.f;
            }
            Environment().wind_blast_current.slerp(
                Environment().wind_blast_start_time, Environment().wind_blast_stop_time, t);

            Environment().wind_blast_direction.set(Environment().wind_blast_current.x,
                Environment().wind_blast_current.y, Environment().wind_blast_current.z);
            Environment().wind_strength_factor = Environment().wind_blast_strength_start_value +
                t * (Environment().wind_blast_strength_stop_value - Environment().wind_blast_strength_start_value);
        }

        // stop if time exceed or indoor
        if (bIndoor || Device.dwTimeGlobal >= ambient_effect_stop_time)
        {
            if (ambient_particles)
                ambient_particles->Stop();

            Environment().wind_gust_factor = 0.f;
        }

        if (Device.fTimeGlobal >= ambient_effect_wind_end && ambient_effect_wind_on)
        {
            Environment().wind_blast_strength_start_value = Environment().wind_strength_factor;
            Environment().wind_blast_strength_stop_value = 0.f;

            ambient_effect_wind_on = false;
        }

        if (Device.fTimeGlobal >= ambient_effect_wind_end && Device.fTimeGlobal <= ambient_effect_wind_out_time)
        {
            const float delta = ambient_effect_wind_out_time - ambient_effect_wind_end;
            float t;
            if (delta != 0.f)
            {
                const float cur_in = Device.fTimeGlobal - ambient_effect_wind_end;
                t = cur_in / delta;
            }
            else
            {
                t = 0.f;
            }
            Environment().wind_strength_factor = Environment().wind_blast_strength_start_value +
                t * (Environment().wind_blast_strength_stop_value - Environment().wind_blast_strength_start_value);
        }
        if (Device.fTimeGlobal > ambient_effect_wind_out_time && ambient_effect_wind_out_time != 0.f)
        {
            Environment().wind_strength_factor = 0.0;
        }

        // if particles not playing - destroy
        if (ambient_particles && !ambient_particles->IsPlaying())
            CParticlesObject::Destroy(ambient_particles);
    }
}

bool allow_intro()
{
    if ((0 != strstr(Core.Params, "-nointro")))
        return false;

    return true;
}

bool allow_game_intro()
{
    return !strstr(Core.Params, "-nogameintro");
}

void CGamePersistent::start_logo_intro()
{
    const bool notLoadingLevel = xr_strlen(m_game_params.m_game_or_spawn) == 0 && g_pGameLevel == nullptr;
    if (!allow_intro())
    {
        m_intro_event = nullptr;
        if (notLoadingLevel)
            m_pMainMenu->Activate(true);
        return;
    }

    if (Device.dwPrecacheFrame == 0)
    {
        m_intro_event = nullptr;
        if (!GEnv.isDedicatedServer && notLoadingLevel)
        {
            VERIFY(NULL == m_intro);
            m_intro = xr_new<CUISequencer>();
            m_intro->m_on_destroy_event.bind(this, &CGamePersistent::update_logo_intro);
            m_intro->Start("intro_logo");
        }
    }
}

void CGamePersistent::update_logo_intro()
{
    xr_delete(m_intro);
    m_pMainMenu->Activate(true);
}

void CGamePersistent::game_loaded()
{
    if (!load_screen_renderer.IsActive() || !load_screen_renderer.NeedsUserInput() ||
        m_game_params.m_e_game_type != eGameIDSingle || !g_pGameLevel || !g_pGameLevel->bReady)
    {
        loadingContinueInput.End();
        m_intro_event = nullptr;
        return;
    }
    extern int g_keypress_on_start;
    const bool forceContinue = strstr(Core.Params, "-no_load_key") != nullptr;
    if (forceContinue || !g_keypress_on_start)
    {
        if (!LoadingScreenWorldReady())
            return;
        loadingContinueInput.End();
        m_intro_event = nullptr;
        Msg("* [load] auto continue, world ready (keypress_on_start=%d force=%d)", g_keypress_on_start, int(forceContinue));
        update_game_loaded();
        return;
    }
    // Let the console release its own input before the loading gate takes over.
    // Its frame callback otherwise recaptures above the gate while retaining
    // the older stack entry below it.
    if (!loadingContinueInput.IsActive() && Console->bVisible)
        return;
    if (!loadingContinueInput.IsActive())
        loadingContinueInput.Begin();
    if (!LoadingScreenWorldReady())
        return;
    if (!loadingContinueInput.IsArmed())
    {
        loadingContinueInput.Arm();
    }
    if (loadingContinueInput.Accepted())
    {
        loadingContinueInput.End();
        m_intro_event = nullptr;
        update_game_loaded();
    }
}

void CGamePersistent::update_game_loaded()
{
    xr_delete(m_intro);
    load_screen_renderer.Stop();
    start_game_intro();
}

void CGamePersistent::start_game_intro()
{
    if (!allow_game_intro())
    {
        return;
    }

    if (g_pGameLevel && g_pGameLevel->bReady && Device.dwPrecacheFrame <= 2)
    {
        if (0 == xr_stricmp(m_game_params.m_new_or_load, "new"))
        {
            VERIFY(NULL == m_intro);
            Log("intro_start intro_game");
            m_intro = xr_new<CUISequencer>();
            m_intro->m_on_destroy_event.bind(this, &CGamePersistent::update_game_intro);
            m_intro->Start("intro_game");
        }
    }

    if (strstr(Core.Params, "-checks"))
        checks();
}

void CGamePersistent::checks()
{
    for (const auto& I : g_checker.logic_files)
    {
        string_path fn;
        FS.update_path(fn, "$game_config$", I.first.c_str());
        CInifile* ini_file = xr_new<CInifile>(fn, true, true, false);
        for (const auto& section : ini_file->sections())
        {
            u32 count = ini_file->line_count(section->Name);
            for (u32 c = 0; c < count; c++)
            {
                LPCSTR key, value;
                ini_file->r_line(section->Name, c, &key, &value);
                if (value && key && (
                    strstr(key, "artefact_ways")
                    || strstr(key, "path_walk")
                    || strstr(key, "path_look")
                    || strstr(key, "path")
                    || strstr(key, "reject_path")
                ))
                {
                    int count = _GetItemCount(value);
                    string512 S1;
                    for (int i = 0; i < count; ++i)
                    {
                        _GetItem(value, i, S1);
                        auto it = ai().patrol_paths().patrol_paths().find(S1);
                        if (it == ai().patrol_paths().patrol_paths().end())
                            g_checker.AddToCheckLog(
                                Checks::PatrolPaths,
                                make_string("! Patrol path: %s doesn't exist! Used in file: %s, section: %s", S1, I.first.c_str(), section->Name.c_str()).c_str()
                            );

                        for (auto I : ai().patrol_paths().patrol_paths())
                        {
                            for (auto I2 : I.second->vertices())
                            {
                                // if (I2.second->data().game_vertex_id() == (u16)-1 || I2.second->data().level_vertex_id() == (u32)-1)
                                // if (!ai().level_graph().valid_vertex_id(I2.second->data().level_vertex_id()))
                                if (I2.second->data().level_vertex_id() == (u32)-1)
                                    g_checker.AddToCheckLog(
                                        Checks::InvalidVertexes,
                                        make_string(
                                            "! Patrol path: %s has invalid vertex: %s vertex_id: %d game_vertex_id: %d, level_vertex_id: %d",
                                            S1,
                                            I2.second->data().name().c_str(),
                                            I2.second->vertex_id(),
                                            I2.second->data().game_vertex_id(),
                                            I2.second->data().level_vertex_id()
                                        ).c_str()
                                    );
                            }
                        }
                    }
                }
            }

        }
    }

    for (const auto& section : pSettings->sections())
    {
        u32 count = pSettings->line_count(section->Name);
        for (u32 c = 0; c < count; c++)
        {
            LPCSTR key, value;
            pSettings->r_line(section->Name, c, &key, &value);
            if (value && key && strstr(key, "spawn_point"))
            {
                auto it = ai().patrol_paths().patrol_paths().find(value);
                if (it == ai().patrol_paths().patrol_paths().end())
                    g_checker.AddToCheckLog(
                        Checks::PatrolPaths,
                        make_string("! Patrol path: %s doesn't exist! Used in section: %s", value, section->Name.c_str()).c_str()
                    );
            }
            if (value && key && (
                strstr(key, "visual")
                || strstr(key, "item_visual")
                || strstr(key, "actor_visual")
                || strstr(key, "npc_visual")
            ))
            {
                int count = _GetItemCount(value);
                string512 S1;
                for (int i = 0; i < count; ++i)
                {
                    _GetItem(value, i, S1);
                    string_path fn;
                    xr_string _path = S1;
                    if (!strstr(S1, ".ogf"))
                        _path.append(".ogf");
                    _Trim(_path);
                    if (!FS.exist(fn, "$game_meshes$", _path.c_str()))
                        g_checker.AddToCheckLog(Checks::UnexistItemModels, S1);
                }
            }
        }

    }

    auto I2 = ai().patrol_paths().patrol_paths().begin();
    auto E2 = ai().patrol_paths().patrol_paths().end();

    for (; I2 != E2; ++I2)
        g_checker.AddToDictLog(Dicts::PatrolPaths, (*I2).first);
}

void CGamePersistent::update_game_intro()
{
    xr_delete(m_intro);
}

extern CUISequencer* g_tutorial;
extern CUISequencer* g_tutorial2;

void CGamePersistent::OnFrame()
{
    ZoneScoped;

    // P19b (plans/optimization_mt/14-spike-instrumentation.md): stages of the persistent's frame, PERF_STAGE persistent/*
    // Addons: plugins stopped by a crash leave the process, plugin_reload reloads (no plugin code on the stack here).
    {
        PERF_STAGE("persistent/addons", persist_addons);
        gw::addons::OnFrame();
    }
    // Addons: events collected since the previous frame go to batch subscribers of plugins.
    {
        PERF_STAGE("persistent/event_batches", persist_event_batches);
        gw::addons::events::FlushBatches();
    }
    // engine gaps P11 (plans/addon_api_ideas/spec.md): weather_on_changed when the weather or its effect changed
    gw::addons::objevents::WeatherFrame();
    // Addons: console commands of plugins queued with console_execute_deferred (they may unload the level).
    {
        PERF_STAGE("persistent/addons_console", persist_addons);
        gw::addons::console::OnFrame();
        // addons.register_command: commands typed outside the logic thread, removed commands (gap P03)
        gw::addons::lua_console::OnFrame();
        // addons.register_imgui_tool: tool.defer functions, the asked state of the editor, imgui.ini marks
        // (20-imgui-addon-tools.md; the host draws later in this frame, ide is on seqFrame with priority -5)
        gw::addons::imgui_tools::OnFrame();
    }
    // 10-location-packs.md: a switch of the location pack asked for (Lua level_pack.switch, the start of the game)
    gw::OnFrameLevelPacks();

    if (g_tutorial2)
    {
        g_tutorial2->Destroy();
        xr_delete(g_tutorial2);
    }

    if (g_tutorial && !g_tutorial->IsActive())
    {
        xr_delete(g_tutorial);
    }
    if (0 == Device.dwFrame % 200)
    {
        ZoneScopedN("persistent/free_ui_shaders");
        CUITextureMaster::FreeCachedShaders();
    }

#ifdef DEBUG
    ++m_frame_counter;
#endif
    if (!GEnv.isDedicatedServer)
    {
        // Enter the input gate even when precache skips the frame numbered 5.
        if (load_screen_renderer.NeedsUserInput() && m_game_params.m_e_game_type == eGameIDSingle &&
            Device.dwPrecacheFrame <= 5 && g_pGameLevel && g_pGameLevel->bReady && !m_intro)
            game_loaded();
        else if (!m_intro_event.empty())
            m_intro_event();
        else if (!m_intro)
        {
            if (Device.dwPrecacheFrame == 0)
                load_screen_renderer.Stop();
        }
    }
    if (!m_pMainMenu->IsActive())
        m_pMainMenu->DestroyInternal(false);

    CSpawnSmartTerrainMapDataSource::UpdateSharedLoading(); // 50z3-startup-slow-disk-io.md

    if (!g_pGameLevel)
        return;
    if (!g_pGameLevel->bReady)
        return;

    // 13-extension-model.md 4.2: the load of the level read configs (DLTX, XML patches of the addons) - their atoms
    // reach addons_report.json once the precache is over. Once per level, the main thread
    if (!g_addons_report_level_written && Device.dwPrecacheFrame == 0)
    {
        g_addons_report_level_written = true;
        gw::addons::WriteAddonsReport("level");
    }

    g_pGameLevel->WorldRendered(false);

    if (Device.Paused())
    {
        if (Level().IsDemoPlay())
        {
            CSpectator* tmp_spectr = smart_cast<CSpectator*>(Level().CurrentControlEntity());
            if (tmp_spectr)
            {
                tmp_spectr->UpdateCL(); // updating spectator in pause (pause ability of demo play)
            }
        }
#ifndef MASTER_GOLD
        if (Level().CurrentViewEntity() && IsGameTypeSingle())
        {
            if (!g_actor || (g_actor->ID() != Level().CurrentViewEntity()->ID()))
            {
                CCustomMonster* custom_monster = smart_cast<CCustomMonster*>(Level().CurrentViewEntity());
                if (custom_monster) // can be spectator in multiplayer
                    custom_monster->UpdateCamera();
            }
            else
            {
                CCameraBase* C = NULL;
                if (g_actor)
                {
                    if (!Actor()->Holder())
                        C = Actor()->cam_Active();
                    else
                        C = Actor()->Holder()->Camera();

                    Actor()->Cameras().UpdateFromCamera(C);
                    Actor()->Cameras().ApplyDevice();

                    if (psActorFlags.test(AF_NO_CLIP))
                    {
#ifdef DEBUG
                        Actor()->SetDbgUpdateFrame(0);
                        Actor()->GetSchedulerData().dbg_update_shedule = 0;
#endif
                        Device.dwTimeDelta = 0;
                        Device.fTimeDelta = 0.01f;
                        Actor()->UpdateCL();
                        Actor()->shedule_Update(0);
#ifdef DEBUG
                        Actor()->SetDbgUpdateFrame(0);
                        Actor()->GetSchedulerData().dbg_update_shedule = 0;
#endif

                        CSE_Abstract* e = Level().Server->ID_to_entity(Actor()->ID());
                        VERIFY(e);
                        CSE_ALifeCreatureActor* s_actor = smart_cast<CSE_ALifeCreatureActor*>(e);
                        VERIFY(s_actor);
                        xr_vector<u16>::iterator it = s_actor->children.begin();
                        for (; it != s_actor->children.end(); ++it)
                        {
                            IGameObject* obj = Level().Objects.net_Find(*it);
                            if (obj && Engine.Sheduler.Registered(obj))
                            {
#ifdef DEBUG
                                obj->GetSchedulerData().dbg_update_shedule = 0;
                                obj->SetDbgUpdateFrame(0);
#endif
                                obj->shedule_Update(0);
                                obj->UpdateCL();
#ifdef DEBUG
                                obj->GetSchedulerData().dbg_update_shedule = 0;
                                obj->SetDbgUpdateFrame(0);
#endif
                            }
                        }
                    }
                }
            }
        }
#else // MASTER_GOLD
        if (g_actor && IsGameTypeSingle())
        {
            CCameraBase* C = NULL;
            if (!Actor()->Holder())
                C = Actor()->cam_Active();
            else
                C = Actor()->Holder()->Camera();

            Actor()->Cameras().UpdateFromCamera(C);
            Actor()->Cameras().ApplyDevice();
        }
#endif // MASTER_GOLD
    }
    inherited::OnFrame();

    // 50c-commit-growth-analysis.md (plans/optimization_mt): the [mem] lines once a minute in play (not in a pause; the
    // main menu has its own line), the shape of the commit curve between the loads and saves
    if (!Device.Paused() && !m_pMainMenu->IsActive())
        stat_memory_tick();

    // `Engine.Sheduler.Update()` runs on the engine `GameThread` task (see `EngineThreading.cpp`), after
    // `seqFrame` and before `seqParallel` / `seqFrameMT`, matching ixray ordering.

    // update weathers ambient
    if (!Device.Paused())
    {
        PERF_STAGE("persistent/weathers", persist_weathers);
        WeathersUpdate();
    }

    if (0 != pDemoFile)
    {
        if (Device.dwTimeGlobal > uTime2Change)
        {
            // Change level + play demo
            if (pDemoFile->elapsed() < 3)
                pDemoFile->seek(0); // cycle

            // Read params
            string512 params;
            pDemoFile->r_string(params, sizeof(params));
            string256 o_server, o_client, o_demo;
            u32 o_time;
            sscanf(params, "%[^,],%[^,],%[^,],%d", o_server, o_client, o_demo, &o_time);

            // Start _new level + demo
            Engine.Event.Defer("KERNEL:disconnect");
            Engine.Event.Defer("KERNEL:start", size_t(xr_strdup(_Trim(o_server))), size_t(xr_strdup(_Trim(o_client))));
            Engine.Event.Defer("GAME:demo", size_t(xr_strdup(_Trim(o_demo))), u64(o_time));
            uTime2Change = 0xffffffff; // Block changer until Event received
        }
    }

#ifdef DEBUG
    if ((m_last_stats_frame + 1) < m_frame_counter)
        profiler().clear();
#endif
    {
        PERF_STAGE("persistent/dof", persist_dof);
        UpdateDof();
    }
}

#include "game_sv_single.h"
#include "xrServer.h"
#include "UIGameCustom.h"
#include "ui/UIMainIngameWnd.h"
#include "ui/UIPdaWnd.h"

void CGamePersistent::OnEvent(EVENT E, u64 P1, u64 P2)
{
    ZoneScoped;

    if (E == eSmartTerrainMapReady)
    {
        CSpawnSmartTerrainMapDataSource::PublishSharedDataIfReady();
        return;
    }

    if (E == eQuickLoad)
    {
        if (Device.Paused())
            Device.Pause(FALSE, TRUE, TRUE, "eQuickLoad");

        if (CurrentGameUI())
        {
            CurrentGameUI()->HideShownDialogs();
            CurrentGameUI()->UIMainIngameWnd->reset_ui();
            CurrentGameUI()->GetPdaMenu().Reset();
        }

        if (g_tutorial)
            g_tutorial->Stop();

        if (g_tutorial2)
            g_tutorial2->Stop();

        pstr saved_name = (pstr)(P1);

        // Addons: a load of a save of the same level does not stop the level (no level_on_stop): deliver the event
        // batches of plugins while the ids in them still point to the objects removed below.
        gw::addons::events::FlushBatches(true);
        Level().remove_objects();
        game_sv_Single* game = smart_cast<game_sv_Single*>(Level().Server->GetGameState());
        R_ASSERT(game);
        game->restart_simulator(saved_name);
        xr_free(saved_name);
        return;
    }
    if (E == eDemoStart)
    {
        string256 cmd;
        pstr demo = pstr(P1);
        xr_sprintf(cmd, "demo_play %s", demo);
        Console->Execute(cmd);
        xr_free(demo);
        uTime2Change = Device.TimerAsync() + u32(P2) * 1000;
        return;
    }
    inherited::OnEvent(E, P1, P2);
}

void CGamePersistent::DumpStatistics(IGameFont& font, IPerformanceAlert* alert)
{
    IGame_Persistent::DumpStatistics(font, alert);
    if (physics_world())
        physics_world()->DumpStatistics(font, alert);

#ifdef DEBUG
#ifndef _EDITOR
    const Fvector2 prev = font.GetPosition();
    font.OutSet(400, 120);
    m_last_stats_frame = m_frame_counter;
    profiler().show_stats(font, psAI_Flags.test(aiStats));
    font.OutSet(prev.x, prev.y);
#endif
#endif
}

static BOOL bRestorePause = FALSE;
static BOOL bEntryFlag = TRUE;

void CGamePersistent::OnAppActivate()
{
    if (psDeviceFlags.test(rsAlwaysActive))
        return;

    bool bIsMP = (g_pGameLevel && Level().game && GameID() != eGameIDSingle);
    bIsMP &= !Device.Paused();

    if (!bIsMP)
        Device.Pause(FALSE, !bRestorePause, TRUE, "CGP::OnAppActivate");
    else
        Device.Pause(FALSE, TRUE, TRUE, "CGP::OnAppActivate MP");

    bEntryFlag = TRUE;
}

void CGamePersistent::OnAppDeactivate()
{
    if (!bEntryFlag || psDeviceFlags.test(rsAlwaysActive))
        return;

    bool bIsMP = (g_pGameLevel && Level().game && GameID() != eGameIDSingle);

    bRestorePause = FALSE;

    if (!bIsMP)
    {
        bRestorePause = Device.Paused();
        Device.Pause(TRUE, TRUE, TRUE, "CGP::OnAppDeactivate");
    }
    else
    {
        Device.Pause(TRUE, FALSE, TRUE, "CGP::OnAppDeactivate MP");
    }
    bEntryFlag = FALSE;
}

bool CGamePersistent::OnRenderPPUI_query()
{
    return MainMenu()->OnRenderPPUI_query();
    // enable PP or not
}

void CGamePersistent::OnRenderPPUI_main()
{
    // always
    MainMenu()->OnRenderPPUI_main();
}

void CGamePersistent::OnRenderPPUI_PP() { MainMenu()->OnRenderPPUI_PP(); }

bool CGamePersistent::CanBePaused() { return IsGameTypeSingle() || (g_pGameLevel && Level().IsDemoPlay()); }
void CGamePersistent::SetPickableEffectorDOF(bool bSet)
{
    m_bPickableDOF = bSet;
    if (!bSet)
        RestoreEffectorDOF();
}

void CGamePersistent::GetCurrentDof(Fvector3& dof) { dof = m_dof[1]; }
void CGamePersistent::SetBaseDof(const Fvector3& dof) { m_dof[0] = m_dof[1] = m_dof[2] = m_dof[3] = dof; }
void CGamePersistent::SetEffectorDOF(const Fvector& needed_dof)
{
    if (m_bPickableDOF)
        return;
    m_dof[0] = needed_dof;
    m_dof[2] = m_dof[1]; // current
}

void CGamePersistent::RestoreEffectorDOF() { SetEffectorDOF(m_dof[3]); }
#include "HUDManager.h"

//	m_dof		[4];	// 0-dest 1-current 2-from 3-original
void CGamePersistent::UpdateDof()
{
    if (m_bPickableDOF)
    {
        static float diff_far = pSettings->read_if_exists<float>("zone_pick_dof", "far", 70.0f);
        static float diff_near = pSettings->read_if_exists<float>("zone_pick_dof", "near", -70.0f);

        Fvector pick_dof;
        pick_dof.y = HUD().GetCurrentRayQuery().range;
        pick_dof.x = pick_dof.y + diff_near;
        pick_dof.z = pick_dof.y + diff_far;
        m_dof[0] = pick_dof;
        m_dof[2] = m_dof[1]; // current
    }
    if (m_dof[1].similar(m_dof[0]))
        return;

    float td = Device.fTimeDelta;
    Fvector diff;
    diff.sub(m_dof[0], m_dof[2]);
    diff.mul(td / 0.2f); // 0.2 sec
    m_dof[1].add(diff);
    (m_dof[0].x < m_dof[2].x) ? clamp(m_dof[1].x, m_dof[0].x, m_dof[2].x) : clamp(m_dof[1].x, m_dof[2].x, m_dof[0].x);
    (m_dof[0].y < m_dof[2].y) ? clamp(m_dof[1].y, m_dof[0].y, m_dof[2].y) : clamp(m_dof[1].y, m_dof[2].y, m_dof[0].y);
    (m_dof[0].z < m_dof[2].z) ? clamp(m_dof[1].z, m_dof[0].z, m_dof[2].z) : clamp(m_dof[1].z, m_dof[2].z, m_dof[0].z);
}

void CGamePersistent::OnSectorChanged(IRender_Sector::sector_id_t sector)
{
    m_lastSectorId = sector;

    if (CurrentGameUI())
        CurrentGameUI()->UIMainIngameWnd->OnSectorChanged(sector);
}

void CGamePersistent::OnAssetsChanged()
{
    IGame_Persistent::OnAssetsChanged();
    StringTable().rescan();
}

// 10-location-packs.md: UILoadingScreen reads ui_mm_loading_screen.xml and the textures it names once, in its
// constructor (OnAppStart: the files of the base). A location pack or a slot provider may bring its own - the screen is
// built again after the ui textures of the new layers (UI().OnUIReset). m_pLoadingScreen is the only pointer to it (the
// engine reaches it through g_pGamePersistent only: LoadTitle, LoadStage, LoadDraw, ShowLoadingScreen). Not while it
// is on the screen: CLoadScreenRenderer draws it (a level load, the precache); the content set never runs then
bool CGamePersistent::RecreateLoadingScreen()
{
    if (GEnv.isDedicatedServer || !GEnv.UI || !m_pLoadingScreen)
        return false;
    if (load_screen_renderer.IsActive() || Device.dwPrecacheFrame != 0)
    {
        Msg("! [level_pack] the loading screen is shown: it keeps the layout of the previous content");
        return false;
    }
    // The new one first: the textures both use stay loaded
    ILoadingScreen* previous = m_pLoadingScreen;
    m_pLoadingScreen = xr_new<UILoadingScreen>();
    xr_delete(previous);
    return true;
}

void CGamePersistent::OnWeaponIconRenderPass()
{
    weapon_inv_icon::ProcessRenderPass();
}

bool CGamePersistent::WeaponIconRenderPassPending() const
{
    return weapon_inv_icon::RenderPassPending();
}

void CGamePersistent::OnWeaponIconSnapshot(IRenderable* subject, bool begin)
{
    weapon_inv_icon::OnWeaponIconSnapshot(subject, begin);
}

void CGamePersistent::OnSystemIniReloaded()
{
    weapon_inv_icon::HotReloadInvIconSettings();

    if (GEnv.isDedicatedServer || !g_pGameLevel)
        return;

    if (CActor* actor = smart_cast<CActor*>(Level().CurrentControlEntity()))
    {
        if (PIItem active = actor->inventory().ActiveItem())
            if (CWeapon* wpn = smart_cast<CWeapon*>(active))
                wpn->HotReloadModelsAfterSystemIni();
    }
}

void CGamePersistent::OnWeaponIconUserRtsReleased()
{
    weapon_inv_icon::OnWeaponIconUserRtsReleased();
}

void CGamePersistent::OnWeaponIconRtEvicted(pcstr texture_name)
{
    weapon_inv_icon::OnInvIconRtEvicted(texture_name);
}
