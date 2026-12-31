#include "StdAfx.h"
#include "addon_object_events.h"
#include "xrEngine/XR_IOConsole.h"
#include "entity_alive.h"
#include "game_sv_single.h"
#include "alife_simulator.h"
#include "alife_simulator_header.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrEngine/FDemoRecord.h"
#include "Level.h"
#include "MutantEvolution.h"
#include "CommandMode.h"
#include "xrEngine/xr_level_controller.h"
#include "game_cl_base.h"
#include "stalker_movement_manager_smart_cover.h"
#include "Inventory.h"
#include "xrServer.h"
#include "autosave_manager.h"
#include "xrScriptEngine/script_callback_ex.h"

#include "Actor.h"
#include "bodycam_motion.h"
#include "HudItem.h"
#include "UIGameCustom.h"
#include "ui/UIDialogWnd.h"
#include "xrEngine/xr_input.h"
#include "xrEngine/xr_object.h"
#include "saved_game_wrapper.h"
#include "xrNetServer/NET_Messages.h"

#include "Include/xrRender/DebugRender.h"

#ifdef DEBUG
#include "ai/monsters/basemonster/base_monster.h"

// Lain: add
#include "level_debug.h"
#endif

#ifdef DEBUG
extern void try_change_current_entity();
extern void restore_actor();
#endif

bool g_bDisableAllInput = false;
extern float g_fTimeFactor;

#define CURRENT_ENTITY() (game ? ((GameID() == eGameIDSingle) ? CurrentEntity() : CurrentControlEntity()) : NULL)

void CLevel::IR_OnMouseWheel(float x, float y)
{
    if (g_bDisableAllInput)
        return;


    /* avo: script callback */
    if (g_actor)
    {
        g_actor->callback(GameObject::eMouseWheel)(y, x);
    }

    if (CurrentGameUI()->IR_UIOnMouseWheel(x, y))
        return;

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused())
            return;
    }

    // D1 (plans/addon_base_building/plan.md 10.1): level_input_on_mouse_wheel(y, x) - a subscriber may consume the
    // wheel (flags.ret = true) so that the actor does not switch the weapon. After the UI, as level_input_on_key_press:
    // an open window with a scroll keeps the wheel
    if (gw::addons::objevents::LevelInputMouseWheel(y, x))
        return;

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnMouseWheel(x, y);
    }
}

void CLevel::IR_OnMousePress(int btn) { IR_OnKeyboardPress(btn); }
void CLevel::IR_OnMouseRelease(int btn) { IR_OnKeyboardRelease(btn); }
void CLevel::IR_OnMouseHold(int btn) { IR_OnKeyboardHold(btn); }

void CLevel::IR_OnMouseMove(int dx, int dy)
{
    if (g_bDisableAllInput)
        return;

    /* avo: script callback */
    if (g_actor)
    {
        g_actor->callback(GameObject::eMouseMove)(dx, dy);
    }

    if (CurrentGameUI()->IR_UIOnMouseMove(dx, dy))
        return;

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused() && !IsDemoPlay())
            return;
    }

    if (mutant_evolution::mouse(dx, dy))
        return;

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnMouseMove(dx, dy);
    }
}

// Обработка нажатия клавиш
extern bool g_block_pause;

// Lain: added TEMP!!!
#ifdef DEBUG
extern float g_separate_factor;
extern float g_separate_radius;
#endif

#include "xrScriptEngine/script_engine.hpp"
#include "ai_space.h"

static bool evolution_input_active()
{
    // The shared anchor predicate also covers Command, which owns a separate key context.
    return g_actor && !command_mode::anchor(*g_actor) && mutant_evolution::anchor(*g_actor);
}

static int evolution_movement_axis = XR_CONTROLLER_AXIS_INVALID;

static void clear_evolution_controller_movement()
{
    mutant_evolution::controller_move(0.f, 0.f);
    evolution_movement_axis = XR_CONTROLLER_AXIS_INVALID;
}

static EGameActions evolution_input_action(int key, EGameActions ordinary)
{
    if (!evolution_input_active())
        return ordinary;
    const auto action = GetBindedAction(key, EKeyContext::Evolution);
    // The usual human crouch and mutant sprint share a default physical key.
    // While controlling an actual stalker, the ordinary crouch bind wins
    // this conflict (including alternate and re-bound keys). The normal
    // sprint toggle and a separately bound Evolution sprint still work.
    if (action == kEVOLUTION_SPRINT && mutant_evolution::host_remaining() > 0)
    {
        const auto normal = ordinary == kNOTBINDED ? GetBindedAction(key) : ordinary;
        if (normal == kCROUCH || normal == kCROUCH_TOGGLE)
            return normal;
    }
    return action != kNOTBINDED ? action : ordinary;
}

void CLevel::IR_OnKeyboardPress(int key)
{
    ZoneScopedN("CLevel::IR_OnKeyboardPress");
    ZoneTextF("scancode %d", key);

    if (Device.dwPrecacheFrame)
        return;

    bool b_ui_exist = !!CurrentGameUI();

    EGameActions _curr = evolution_input_action(key, GetBindedAction(key));

    /* avo: script callback */
    if (!g_bDisableAllInput && g_actor)
    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/script_eKeyPress");
        g_actor->callback(GameObject::eKeyPress)(key);
        gw::addons::objevents::ActorKey(gw::addons::objevents::EKey::Press, key);
    }

    if (_curr == kPAUSE)
    {
        if (Device.editor_mode())
            return;

        if (!g_block_pause && (IsGameTypeSingle() || IsDemoPlay()))
        {
#ifdef MASTER_GOLD
            pcstr reason = "li_pause_key";
#else
            pcstr reason = psActorFlags.test(AF_NO_CLIP) ? "li_pause_key_no_clip" : "li_pause_key";
#endif
            clear_evolution_controller_movement();
            Device.Pause(!Device.Paused(), TRUE, TRUE, reason);
        }
        return;
    }

    if (_curr == kEDITOR)
    {
        Device.editor().SwitchToNextState();
        return;
    }

    if (g_bDisableAllInput)
        return;

    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/switch_EGameActions");
        switch (_curr)
        {
        case kSCREENSHOT:
            GEnv.Render->Screenshot();
            return;

        case kCONSOLE:
            Console->Show();
            return;

        case kQUIT:
        {
            auto* ui = CurrentGameUI();
            auto* dialog = ui ? ui->TopInputReceiver() : nullptr;
            const bool paused = Device.Paused();
            // Only explicit opt-in (SetWorkInPause) routes Escape during pause. Native dialogs such as
            // demo playback override WorkInPause() for other controls and keep their usual menu shortcut.
            if (dialog && (!paused || dialog->m_bWorkInPause) && ui->IR_UIOnKeyboardPress(key))
                return;

            if (dialog && !paused)
            {
                if (ui->TopInputReceiver() == dialog)
                    dialog->HideDialog();
            }
            else
                Console->Execute("main_menu");
            return;
        }
        case kALIFE_CMD:
        {
            ZoneScopedN("CLevel::IR_OnKeyboardPress/script_sim_combat_start_attack");
            luabind::functor<void> functor;
            if (GEnv.ScriptEngine->functor("sim_combat.start_attack", functor))
                functor();
#ifndef MASTER_GOLD
            else
            {
                Log("! failed to get sim_combat.start_attack functor");
            }
#endif
            break;
        }
        } // switch (_curr)
    }

    if (!bReady || !b_ui_exist)
        return;

    if (b_ui_exist)
    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/IR_UIOnKeyboardPress");
        if (CurrentGameUI()->IR_UIOnKeyboardPress(key))
            return;
    }

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused() && !IsDemoPlay())
            return;
    }

    if (mutant_evolution::key_press(_curr))
        return;

    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/game_cl_OnKeyboardPress");
        if (game && game->OnKeyboardPress(_curr))
            return;
    }

    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/script_level_input_on_key_press");
        // Stage B: subscribers get the key before level_input.on_key_press does its own work (quick save, ...),
        // as they did when that Lua function sent the event first.
        if (gw::addons::objevents::LevelInputKeyPress(key, _curr))
            return;
        luabind::functor<bool> funct;
        if (GEnv.ScriptEngine->functor("level_input.on_key_press", funct))
        {
            if (funct(key, _curr))
                return;
        }
    }

    // The SMS feed of the bodycam HUD: the action bodycam_sms (F11 by default, Options > Controls). It is the last
    // action, so a key bound to another action too stays with that one. API and Lua input subscribers above may
    // consume the key first.
    if(_curr==kBODYCAM_SMS && IsGameTypeSingle() &&
        gw_bodycam_motion::hud_active() && g_actor && g_actor->g_Alive() &&
        b_ui_exist && !CurrentGameUI()->TopInputReceiver() && !Device.Paused())
    {
        gw_bodycam_motion::sms_visible()^=1;
        return;
    }

    if (_curr == kQUICK_SAVE && IsGameTypeSingle())
    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/quick_save");
        Console->Execute("save");
        return;
    }
    if (_curr == kQUICK_LOAD && IsGameTypeSingle())
    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/quick_load");
#ifdef DEBUG
        FS.get_path("$game_config$")->m_Flags.set(FS_Path::flNeedRescan, TRUE);
        FS.get_path("$game_scripts$")->m_Flags.set(FS_Path::flNeedRescan, TRUE);
        FS.rescan_pathes();
#endif // DEBUG
        string_path saved_game, command;
        strconcat(sizeof(saved_game), saved_game, Core.UserName, " - ", "quicksave");
        if (!CSavedGameWrapper::valid_saved_game(saved_game))
            return;

        strconcat(sizeof(command), command, "load ", saved_game);
        Console->Execute(command);
        return;
    }

#ifndef MASTER_GOLD
    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/debug_dev_keys");
        switch (key)
        {
        case SDL_SCANCODE_F7:
    {
        if (GameID() != eGameIDSingle)
            return;
        FS.get_path("$game_config$")->m_Flags.set(FS_Path::flNeedRescan, TRUE);
        FS.get_path("$game_scripts$")->m_Flags.set(FS_Path::flNeedRescan, TRUE);
        FS.rescan_pathes();
        NET_Packet net_packet;
        net_packet.w_begin(M_RELOAD_GAME);
        Send(net_packet, net_flags(TRUE));
        return;
    }
    case SDL_SCANCODE_KP_5:
    {
        if (GameID() != eGameIDSingle)
        {
            Msg("For this game type Demo Record is disabled.");
            ///				return;
        };
        if (!pInput->iGetAsyncKeyState(SDL_SCANCODE_LSHIFT))
        {
            Console->Hide();
            Console->Execute("demo_record 1");
        }
    }
    break;

#ifdef DEBUG

    // Lain: added TEMP!!!
    case SDL_SCANCODE_UP:
    {
        g_separate_factor /= 0.9f;
        break;
    }
    case SDL_SCANCODE_DOWN:
    {
        g_separate_factor *= 0.9f;
        if (g_separate_factor < 0.1f)
        {
            g_separate_factor = 0.1f;
        }
        break;
    }
    case SDL_SCANCODE_LEFT:
    {
        g_separate_radius *= 0.9f;
        if (g_separate_radius < 0)
        {
            g_separate_radius = 0;
        }
        break;
    }
    case SDL_SCANCODE_RIGHT:
    {
        g_separate_radius /= 0.9f;
        break;
    }

    case SDL_SCANCODE_RETURN:
    {
        bDebug = !bDebug;
        return;
    }
    case SDL_SCANCODE_BACKSPACE:
        if (GameID() == eGameIDSingle)
            GEnv.DRender->NextSceneMode();
        // HW.Caps.SceneMode			= (HW.Caps.SceneMode+1)%3;
        return;

    case SDL_SCANCODE_F4:
    {
        if (pInput->iGetAsyncKeyState(SDL_SCANCODE_LALT))
            break;

        if (pInput->iGetAsyncKeyState(SDL_SCANCODE_RALT))
            break;

        bool bOk = false;
        u32 i = 0, j, n = Objects.o_count();
        if (pCurrentEntity)
            for (; i < n; ++i)
                if (Objects.o_get_by_iterator(i) == pCurrentEntity)
                    break;
        if (i < n)
        {
            j = i;
            bOk = false;
            for (++i; i < n; ++i)
            {
                CEntityAlive* tpEntityAlive = smart_cast<CEntityAlive*>(Objects.o_get_by_iterator(i));
                if (tpEntityAlive)
                {
                    bOk = true;
                    break;
                }
            }
            if (!bOk)
                for (i = 0; i < j; ++i)
                {
                    CEntityAlive* tpEntityAlive = smart_cast<CEntityAlive*>(Objects.o_get_by_iterator(i));
                    if (tpEntityAlive)
                    {
                        bOk = true;
                        break;
                    }
                }
            if (bOk)
            {
                IGameObject* tpObject = CurrentEntity();
                IGameObject* __I = Objects.o_get_by_iterator(i);
                IGameObject** I = &__I;

                SetEntity(*I);
                if (tpObject != *I)
                {
                    CActor* pActor = smart_cast<CActor*>(tpObject);
                    if (pActor)
                        pActor->inventory().Items_SetCurrentEntityHud(false);
                }
                if (tpObject)
                {
                    Engine.Sheduler.Unregister(tpObject);
                    Engine.Sheduler.Register(tpObject, TRUE);
                };
                Engine.Sheduler.Unregister(*I);
                Engine.Sheduler.Register(*I, TRUE);

                CActor* pActor = smart_cast<CActor*>(*I);
                if (pActor)
                {
                    pActor->inventory().Items_SetCurrentEntityHud(true);

                    CHudItem* pHudItem = smart_cast<CHudItem*>(pActor->inventory().ActiveItem());
                    if (pHudItem)
                    {
                        pHudItem->OnStateSwitch(pHudItem->GetState(), pHudItem->GetState());
                    }
                }
            }
        }
        return;
    }
    // Lain: added
    case SDL_SCANCODE_F5:
    {
        if (smart_cast<CBaseMonster*>(CurrentEntity()))
        {
            DBG().log_debug_info();
        }
        break;
    }

    case MOUSE_1:
    {
        if (GameID() != eGameIDSingle)
            break;

        if (pInput->iGetAsyncKeyState(SDL_SCANCODE_LALT))
        {
            if (smart_cast<CActor*>(CurrentEntity()))
                try_change_current_entity();
            else
                restore_actor();
            return;
        }
        break;
    }

#endif
        } // switch (key)
    }     // debug_dev_keys
#endif // MASTER_GOLD

    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/consoleBindCmds");
        if (g_consoleBindCmds.execute(key))
            return;
    }

    if (CURRENT_ENTITY())
    {
        ZoneScopedN("CLevel::IR_OnKeyboardPress/CurrentEntity_IR_OnKeyboardPress");
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnKeyboardPress(_curr);
    }

#ifdef _DEBUG
    IGameObject* obj = Level().Objects.FindObjectByName("monster");
    if (obj)
    {
        CBaseMonster* monster = smart_cast<CBaseMonster*>(obj);
        if (monster)
            monster->debug_on_key(key);
    }
#endif
}

void CLevel::IR_OnKeyboardRelease(int key)
{
    const bool evolution_input = mutant_evolution::key_release(
        evolution_input_action(key, GetBindedAction(key)), bReady && !g_bDisableAllInput && !Device.Paused());
    if (!bReady || g_bDisableAllInput)
        return;

    /* avo: script callback */
    if (g_actor)
    {
        g_actor->callback(GameObject::eKeyRelease)(key);
        gw::addons::objevents::ActorKey(gw::addons::objevents::EKey::Release, key);
    }

    if (CurrentGameUI() && CurrentGameUI()->IR_UIOnKeyboardRelease(key))
        return;
    if (evolution_input)
        return;
    if (game && game->OnKeyboardRelease(GetBindedAction(key)))
        return;

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused())
            return;
    }

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnKeyboardRelease(GetBindedAction(key));
    }
}

void CLevel::IR_OnKeyboardHold(int key)
{
    if (g_bDisableAllInput)
        return;

    /* avo: script callback */
    if (g_actor)
    {
        g_actor->callback(GameObject::eKeyHold)(key);
        gw::addons::objevents::ActorKey(gw::addons::objevents::EKey::Hold, key);
    }

#ifdef DEBUG
    // Lain: added
    if (key == SDL_SCANCODE_UP)
    {
        static u32 time = Device.dwTimeGlobal;
        if (Device.dwTimeGlobal - time > 20)
        {
            if (smart_cast<CBaseMonster*>(CurrentEntity()))
            {
                DBG().debug_info_up();
                time = Device.dwTimeGlobal;
            }
        }
    }
    else if (key == SDL_SCANCODE_DOWN)
    {
        static u32 time = Device.dwTimeGlobal;
        if (Device.dwTimeGlobal - time > 20)
        {
            if (smart_cast<CBaseMonster*>(CurrentEntity()))
            {
                DBG().debug_info_down();
                time = Device.dwTimeGlobal;
            }
        }
    }

#endif // DEBUG

    if (CurrentGameUI() && CurrentGameUI()->IR_UIOnKeyboardHold(key))
        return;
    if (mutant_evolution::key_hold(evolution_input_action(key, GetBindedAction(key))))
        return;

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused() && !IsDemoPlay())
            return;
    }

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnKeyboardHold(GetBindedAction(key));
    }
}

void CLevel::IR_OnTextInput(pcstr text)
{
    if (!bReady || g_bDisableAllInput)
        return;

    if (CurrentGameUI() && CurrentGameUI()->IR_UIOnTextInput(text))
        return;

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnTextInput(text);
    }
}

void CLevel::IR_OnControllerPress(int key, const ControllerAxisState& state)
{
    // Cancel the previous sample before gates or a changed binding can consume this axis.
    if (key == evolution_movement_axis)
        clear_evolution_controller_movement();
    if (g_bDisableAllInput)
        return;

    if (key > XR_CONTROLLER_BUTTON_INVALID && key < XR_CONTROLLER_BUTTON_MAX)
    {
        IR_OnKeyboardPress(key);
        return;
    }

    /* avo: script callback */
    if (g_actor)
    {
        g_actor->callback(GameObject::eControllerPress)(key, state);
    }

    if (CurrentGameUI() && CurrentGameUI()->IR_UIOnControllerPress(key, state))
        return;

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused() && !IsDemoPlay())
            return;
    }

    const auto action = evolution_input_action(key, kNOTBINDED);
    if (action != kNOTBINDED && mutant_evolution::key_press(action))
        return;

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
        {
            const auto ordinary = GetBindedAction(key);
            if (evolution_input_active() && ordinary == kMOVE_AROUND)
                evolution_movement_axis = key;
            IR->IR_OnControllerPress(ordinary, state);
        }
    }

}

void CLevel::IR_OnControllerRelease(int key, const ControllerAxisState& state)
{
    // Release by physical axis, even if its binding or mode changed since the last sample.
    if (key == evolution_movement_axis)
        clear_evolution_controller_movement();
    if (key > XR_CONTROLLER_BUTTON_INVALID && key < XR_CONTROLLER_BUTTON_MAX)
    {
        IR_OnKeyboardRelease(key);
        return;
    }

    // Release held Evolution input even if the UI, pause or an input gate consumes the event.
    const auto action = evolution_input_action(key, GetBindedAction(key));
    const bool evolution_input = mutant_evolution::key_release(action, bReady && !g_bDisableAllInput && !Device.Paused());
    if (evolution_input && action == kMOVE_AROUND)
        mutant_evolution::controller_move(0.f, 0.f);
    if (!bReady || g_bDisableAllInput)
        return;

    /* avo: script callback */
    if (g_actor)
    {
        g_actor->callback(GameObject::eControllerRelease)(key, state);
    }

    if (CurrentGameUI() && CurrentGameUI()->IR_UIOnControllerRelease(key, state))
        return;
    if (evolution_input)
        return;

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused() && !IsDemoPlay())
            return;
    }

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnControllerRelease(GetBindedAction(key), state);
    }
}

void CLevel::IR_OnControllerHold(int key, const ControllerAxisState& state)
{
    // Cancel the previous sample before gates or a changed binding can consume this axis.
    if (key == evolution_movement_axis)
        clear_evolution_controller_movement();
    if (g_bDisableAllInput)
        return;

    if (key > XR_CONTROLLER_BUTTON_INVALID && key < XR_CONTROLLER_BUTTON_MAX)
    {
        IR_OnKeyboardHold(key);
        return;
    }

    /* avo: script callback */
    if (g_actor)
    {
        g_actor->callback(GameObject::eControllerHold)(key, state);
    }

    if (CurrentGameUI() && CurrentGameUI()->IR_UIOnControllerHold(key, state))
        return;

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused() && !IsDemoPlay())
            return;
    }

    const auto action = evolution_input_action(key, kNOTBINDED);
    if (action != kNOTBINDED && mutant_evolution::key_hold(action))
        return;

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
        {
            const auto ordinary = GetBindedAction(key);
            if (evolution_input_active() && ordinary == kMOVE_AROUND)
                evolution_movement_axis = key;
            IR->IR_OnControllerHold(ordinary, state);
        }
    }
}

void CLevel::IR_OnControllerAttitudeChange(Fvector change)
{
    if (g_bDisableAllInput)
        return;

    if (g_actor)
    {
        g_actor->callback(GameObject::eControllerAttitudeChange)(change);
    }

#ifndef MASTER_GOLD
    if (!psActorFlags.test(AF_NO_CLIP))
#endif
    {
        if (Device.Paused() && !IsDemoPlay())
            return;
    }

    if (CURRENT_ENTITY())
    {
        IInputReceiver* IR = smart_cast<IInputReceiver*>(smart_cast<CGameObject*>(CURRENT_ENTITY()));
        if (IR)
            IR->IR_OnControllerAttitudeChange(change);
    }
}

void CLevel::IR_OnActivate()
{
    if (CUIGameCustom* ui = CurrentGameUI())
        ui->MarkForemost(true);

    if (!pInput)
        return;

    for (int i = 0; i < CInput::COUNT_KB_BUTTONS; i++)
    {
        if (IR_GetKeyState(i))
        {
            EGameActions action = GetBindedAction(i);
            switch (action)
            {
            case kFWD:
            case kBACK:
            case kL_STRAFE:
            case kR_STRAFE:
            case kLEFT:
            case kRIGHT:
            case kUP:
            case kDOWN:
            case kCROUCH:
            case kACCEL:
            case kL_LOOKOUT:
            case kR_LOOKOUT:
            case kWPN_FIRE:
                IR_OnKeyboardPress(i);
                break;
            };
        };
    }
}

void CLevel::IR_OnDeactivate()
{
    clear_evolution_controller_movement();
    if (CUIGameCustom* ui = CurrentGameUI())
        ui->MarkForemost(false);
}
