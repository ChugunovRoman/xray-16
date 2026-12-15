#include "pch_script.h"
#include "CommandMode.h"
#include "MutantEvolution.h"
#include "Actor.h"
#include "ActorEffector.h"
#include "Level.h"
#include "CharacterPhysicsSupport.h"
#include "PHMovementControl.h"
#include "xrPhysics/PHStepDefer.h"
#include "xrEngine/IInputReceiver.h"
#include "xrEngine/xr_input.h"
#include "xrEngine/CameraManager.h"
#include "xrEngine/CameraBase.h"
#include "xrEngine/Environment.h"
#include "xrEngine/IGame_Persistent.h"
#include "xrUICore/Cursor/UICursor.h"
#include "UIGameCustom.h"
#include "ui/UIMainIngameWnd.h"
#include "UIZoneMap.h"
#include "script_game_object.h"
#include "script_game_object_impl.h"
#include "entity_alive.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_graph_registry.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "ai/stalker/ai_stalker.h"
#include "stalker_planner.h"
#include "stalker_movement_manager_smart_cover.h"
#include "movement_manager.h"
#include "detail_path_manager.h"
#include "memory_manager.h"
#include "enemy_manager.h"
#include "danger_manager.h"
#include "map_manager.h"
#include "map_location.h"
#include "xrEngine/xr_level_controller.h"
#include "xrUICore/ui_defs.h"
#include "xrUICore/Windows/UIWindow.h"
#include "xrUICore/XML/UITextureMaster.h"
#include "alife_object_registry.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include <array>
#include <SDL.h>
#include <cmath>
#include <mutex>

namespace command_mode
{
namespace
{
struct Event
{
    const char *kind;
    int key;
    float x;
    float y;
    bool shift;
};
struct Session
{
    bool prepared{}, running{}, expanded{}, captured{};
    CActor *actor{};
    CLevel *level{};
    bool visible{}, enabled{}, ai_visible{}, indicators{}, crosshair{}, cursor_visible{};
    Fvector position{0, 0, 0};
    float yaw{}, pitch{-.55f}, speed{12.f}, sensitivity{.0025f};
    float shift{2.5f}, alt{6.f}, shift_turn{2.5f}, alt_turn{6.f};
    float cursor_x{.5f}, cursor_y{.5f};
    xr_vector<Event> events;
    bool input_cancelled{};
    xr_set<u16> entered_transitions;
    xr_map<u16, shared_str> wake_queue;
};
Session session;
constexpr u32 kRingSegments = 24;
constexpr u32 kMaxSelected = u16(-1);
constexpr pcstr kSelectedSpot = "gw_command_selected";
struct GroundRing
{
    u16 id{};
    shared_str identity;
    Fvector position{};
    Fvector sampled{};
    std::array<float, kRingSegments> ground{};
    u32 sampled_at{};
    float opacity{};
    bool selected{};
    bool mapped{};
};
struct DestinationPulse
{
    Fvector position{};
    std::array<float, kRingSegments> ground{};
    u32 began{};
};
xr_map<u16, GroundRing> rings;
xr_vector<DestinationPulse> pulses;
ui_shader *ring_shader{};
struct NameplateAnchor
{
    CUIWindow *parent{};
    u16 id{};
    shared_str identity;
    float dx{}, dy{};
    bool shown{};
};
xr_map<CUIWindow *, NameplateAnchor> nameplate_anchors;
struct RenderHeadSample
{
    shared_str identity;
    u32 frame{u32(-1)};
    Fvector position{};
    Fvector2 screen{};
    Fvector selection_position{};
    Fvector2 selection_screen{};
    float distance{};
    bool projected{}, selection_projected{};
};
// The main dynamic build may run on render workers. Only POD/identity snapshots
// cross this lock; UI pointers are owned and moved exclusively after the join.
std::mutex render_heads_mutex;
xr_map<u16, RenderHeadSample> render_heads;
u32 render_heads_pruned_frame{u32(-1)};

bool render_head_sample(u16 id, const shared_str &identity, RenderHeadSample &sample, bool current_only)
{
    std::lock_guard<std::mutex> guard(render_heads_mutex);
    const auto it = render_heads.find(id);
    if (it == render_heads.end() || it->second.identity != identity ||
        (current_only ? it->second.frame != Device.dwFrame : Device.dwFrame - it->second.frame > 1))
        return false;
    sample = it->second;
    return true;
}
bool project_point(const Fvector &position, Fvector2 &screen)
{
    if (!_valid(position))
        return false;
    Fvector4 point;
    // The Fvector overload already performs perspective division. Preserve
    // homogeneous clip coordinates here so clipping and division happen once.
    const Fvector4 world{position.x, position.y, position.z, 1.f};
    Device.mFullTransform.transform(point, world);
    if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z) || !std::isfinite(point.w))
        return false;
    if (point.w <= EPS_L || _abs(point.x) > point.w || _abs(point.y) > point.w ||
        point.z < 0.f || point.z > point.w)
        return false;
    screen.set(.5f + .5f * point.x / point.w, .5f - .5f * point.y / point.w);
    return true;
}
bool head_visible(CAI_Stalker &npc, const Fvector &position)
{
    Fvector sight;
    sight.sub(position, Device.vCameraPosition);
    const float range = sight.magnitude();
    if (range <= EPS_L)
        return true;
    sight.div(range);
    collide::rq_result obstacle;
    return !Level().ObjectSpace.RayPick(Device.vCameraPosition, sight, range, collide::rqtBoth,
        obstacle, g_actor) || obstacle.O == &npc || obstacle.range >= range - .25f;
}
void apply_nameplate_anchors()
{
    // Called after JoinGameLogicBeforeUI, using the camera of this displayed
    // frame rather than the previous game update's screen coordinates.
    auto *ui = CurrentGameUI();
    for (auto it = nameplate_anchors.begin(); it != nameplate_anchors.end();)
    {
        CUIWindow *window = it->first;
        const auto &anchor = it->second;
        if (!ui || !ui->IsDialogToRender(anchor.parent) || !anchor.parent->IsChild(window))
        {
            it = nameplate_anchors.erase(it);
            continue;
        }
        auto *npc = smart_cast<CAI_Stalker *>(Level().Objects.net_Find(anchor.id));
        RenderHeadSample sample;
        const bool current_sample = render_head_sample(anchor.id, anchor.identity, sample, true);
        bool shown = anchor.shown && anchor.parent->IsShown() && !ui->TopInputReceiver() &&
            npc && npc->g_Alive() && !npc->getDestroy() && npc->cName() == anchor.identity;
        if (shown)
        {
            // The Game thread has joined, but its latest object transform/pose
            // may be newer than the already drawn world. Never resample it here.
            shown = current_sample && sample.projected && head_visible(*npc, sample.position);
            if (shown && expanded())
            {
                // Opaque command panels cover these world pixels. Never draw
                // head labels over their controls or move labels away from NPCs.
                const float scale = _min(float(Device.dwWidth) / 2560.f, float(Device.dwHeight) / 1440.f);
                const float x = sample.screen.x * Device.dwWidth, y = sample.screen.y * Device.dwHeight;
                const float bottom = Device.dwHeight - 22.f * scale;
                const bool panels = x >= 24.f * scale && x <= Device.dwWidth - 24.f * scale && y >= bottom - 352.f * scale;
                shown = !panels;
            }
        }
        if (shown)
        {
            Fvector2 parent_position;
            anchor.parent->GetAbsolutePos(parent_position);
            window->SetWndPos(Fvector2().set(sample.screen.x * UI_BASE_WIDTH + anchor.dx - parent_position.x,
                sample.screen.y * UI_BASE_HEIGHT + anchor.dy - parent_position.y));
        }
        window->Show(shown);
        ++it;
    }
}

float smooth(float value)
{
    value = clampr(value, 0.f, 1.f);
    return value * value * (3.f - 2.f * value);
}
void sample_ground(const Fvector &center, float radius, std::array<float, kRingSegments> &heights)
{
    const Fvector down{0.f, -1.f, 0.f};
    for (u32 i = 0; i < kRingSegments; ++i)
    {
        const float angle = PI_MUL_2 * float(i) / float(kRingSegments);
        Fvector origin{center.x + _cos(angle) * radius, center.y + .8f, center.z + _sin(angle) * radius};
        collide::rq_result hit;
        heights[i] = center.y + .035f;
        if (Level().ObjectSpace.RayPick(origin, down, 2.4f, collide::rqtStatic, hit, nullptr))
            heights[i] = origin.y - hit.range + .035f;
    }
}
void remove_selected_spot(u16 id)
{
    if (g_pGameLevel)
        Level().MapManager().RemoveMapLocation(kSelectedSpot, id);
}
void clear_visuals()
{
    for (const auto &[id, ring] : rings)
        remove_selected_spot(id);
    rings.clear();
    pulses.clear();
    nameplate_anchors.clear();
    std::lock_guard<std::mutex> guard(render_heads_mutex);
    render_heads.clear();
    render_heads_pruned_frame = u32(-1);
}
void update_visuals()
{
    const float step = clampr(Device.fTimeDelta, 0.f, .1f) / .25f;
    for (auto it = rings.begin(); it != rings.end();)
    {
        GroundRing &ring = it->second;
        auto *npc = smart_cast<CEntityAlive *>(Level().Objects.net_Find(ring.id));
        if (!npc || !npc->g_Alive() || npc->getDestroy() || npc->cName() != ring.identity)
        {
            remove_selected_spot(ring.id);
            it = rings.erase(it);
            continue;
        }
        ring.position = npc->Position();
        ring.opacity = clampr(ring.opacity + (ring.selected ? step : -step), 0.f, 1.f);
        if (!ring.selected && ring.opacity <= 0.f)
        {
            it = rings.erase(it);
            continue;
        }
        // Terrain rays are throttled and cached; the mesh still follows the
        // NPC every frame. Its feet remain the anchor on stairs and slopes.
        if (!ring.sampled_at || (Device.dwTimeGlobal - ring.sampled_at >= 50 &&
                (ring.position.distance_to_sqr(ring.sampled) > .0064f || Device.dwTimeGlobal - ring.sampled_at > 200)))
        {
            sample_ground(ring.position, .78f, ring.ground);
            ring.sampled = ring.position;
            ring.sampled_at = Device.dwTimeGlobal;
        }
        ++it;
    }
    pulses.erase(std::remove_if(pulses.begin(), pulses.end(), [](const DestinationPulse &pulse) {
        return Device.dwTimeGlobal - pulse.began >= 1100;
    }), pulses.end());
}
float setting(pcstr name, float fallback)
{
    return pSettings->read_if_exists<float>("gw_command_camera", name, fallback);
}
// Is a key bound to the action held now: the first two slots of the binding (the keyboard; the pad is not read here,
// as it never was). The camera of the command mode has actions of its own, so a key the player gives to another action
// (the map, the PDA) or rebinds for his movement never moves it by accident.
bool action_held(EGameActions action)
{
    if (!pInput)
        return false;
    const key_binding &binding = g_key_bindings[action];
    for (u8 i = 0; i < 2; ++i)
    {
        const keyboard_key *key = binding.m_keyboard[i];
        if (key && key->dik != 0 && pInput->iGetAsyncKeyState(key->dik))
            return true;
    }
    return false;
}
float multiplier()
{
    if (action_held(kCOMMAND_SPEED))
        return session.alt;
    if (action_held(kCOMMAND_ADD_SELECT))
        return session.shift;
    return 1.f;
}
void push(const char *kind, int key = 0)
{
    if (session.events.size() < 128)
        session.events.push_back(
            {kind, key, session.expanded ? session.cursor_x : .5f, session.expanded ? session.cursor_y : .5f,
                action_held(kCOMMAND_ADD_SELECT)});
}
bool ui_input()
{
    auto *ui = CurrentGameUI();
    return ui && ui->TopInputReceiver();
}
class Input final : public IInputReceiver
{
  public:
    void IR_OnDeactivate() override
    {
        // The base receiver synthesizes releases for held buttons. A modal or
        // focus change must cancel a world gesture, never commit its rectangle.
        session.events.clear();
        session.input_cancelled = true;
    }
    void IR_OnKeyboardPress(int key) override
    {
        if (ui_input())
        {
            Level().IR_OnKeyboardPress(key);
            return;
        }
        const auto command = GetBindedAction(key, EKeyContext::Command);
        if (command != kNOTBINDED)
        {
            if (command == kCOMMAND_EXPAND)
            {
                set_expanded(!session.expanded);
                push("middle");
            }
            // Movement and modifiers are polled. They still own this key,
            // including overlaps with gameplay bindings and numeric hotkeys.
            return;
        }
        switch (GetBindedAction(key))
        {
        case kACTIVE_JOBS:
        case kMAP:
            // Lua handles the strategic window on the game thread, rather
            // than entering the script VM from the input/render thread.
            push("pda");
            return;
        case kPAUSE:
        case kSCREENSHOT:
        case kCONSOLE:
        case kQUIT:
        case kQUICK_SAVE:
        case kQUICK_LOAD:
            // Let Level apply its normal guards and callbacks to the bound action.
            Level().IR_OnKeyboardPress(key);
            return;
        default:
            break;
        }
        if (session.expanded && key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_0)
            push("hotkey", key == SDL_SCANCODE_0 ? 10 : key - SDL_SCANCODE_1 + 1);
    }
    void IR_OnKeyboardRelease(int key) override
    {
        if (ui_input())
            Level().IR_OnKeyboardRelease(key);
    }
    void IR_OnKeyboardHold(int key) override
    {
        if (ui_input())
            Level().IR_OnKeyboardHold(key);
    }
    void IR_OnMousePress(int key) override
    {
        if (ui_input())
        {
            Level().IR_OnMousePress(key);
            return;
        }
        // The panel opens by its own bind (command_expand, the middle button by default), a keyboard key or a mouse one
        if (GetBindedAction(key, EKeyContext::Command) == kCOMMAND_EXPAND)
        {
            set_expanded(!session.expanded);
            push("middle");
        }
        else if (key == MOUSE_1)
            push("left");
        else if (key == MOUSE_2)
            push("right");
    }
    void IR_OnMouseRelease(int key) override
    {
        if (ui_input())
        {
            Level().IR_OnMouseRelease(key);
            return;
        }
        if (key == MOUSE_1)
            push("left_release");
        else if (key == MOUSE_2)
            push("right_release");
    }
    void IR_OnMouseWheel(float x, float y) override
    {
        if (ui_input())
        {
            Level().IR_OnMouseWheel(x, y);
            return;
        }
        push("wheel", y > 0 ? 1 : -1);
    }
    void IR_OnMouseMove(int dx, int dy) override
    {
        if (ui_input())
        {
            Level().IR_OnMouseMove(dx, dy);
            return;
        }
        if (session.expanded)
        {
            session.cursor_x = clampr(session.cursor_x + float(dx) / _max(1u, Device.dwWidth), 0.f, 1.f);
            session.cursor_y = clampr(session.cursor_y + float(dy) / _max(1u, Device.dwHeight), 0.f, 1.f);
            GetUICursor().SetUICursorPosition({session.cursor_x * 1024.f, session.cursor_y * 768.f});
            return;
        }
        const bool alt = action_held(kCOMMAND_SPEED);
        const bool shift = action_held(kCOMMAND_ADD_SELECT);
        const float turn = session.sensitivity * (alt ? session.alt_turn : shift ? session.shift_turn : 1.f);
        session.yaw += dx * turn;
        session.pitch = clampr(session.pitch - dy * turn, -1.55f, 1.55f);
    }
};
Input input;
void anchor_physics(CActor &actor, const Fvector &position)
{
    auto *movement = actor.character_physics_support()->movement();
    movement->CollisionEnable(FALSE);
    if (movement->CharacterExist())
    {
        movement->SetPosition(position);
        movement->SetVelocity(0, 0, 0);
    }
}
void enforce_anchor()
{
    auto *actor = session.actor;
    if (!actor || actor != g_actor || actor->getDestroy())
        return;
    actor->setVisible(false);
    actor->setEnabled(false);
    actor->spatial.type.fetch_and(~STYPE_VISIBLEFORAI, std::memory_order_relaxed);
    // The observer shares the normal actor controller. Changing its ODE space
    // while the parallel physics step walks it can corrupt the collision list.
    const Fvector position = session.position;
    if (!ph_step_defer::DeferForObject(ph_step_defer::Kind::Teleport, actor->ID(),
            [position](IGameObject &object) {
                auto *current = smart_cast<CActor *>(&object);
                if (current && command_mode::anchor(*current))
                    anchor_physics(*current, position);
            }))
        anchor_physics(*actor, position);
    actor->Position() = session.position;
    actor->spatial_move();
    // ALife switches objects by the server actor position, not the disabled
    // client's transform. Keep the online bubble centred on the observer.
    if (ai().get_alife())
    {
        auto *server_actor = ai().alife().graph().actor();
        if (server_actor && server_actor->ID == actor->ID())
            server_actor->o_Position = session.position;
    }
}
} // namespace
bool prepare()
{
    if (mutant_evolution::prepared())
        return false;
    session.prepared = true;
    return true;
}
bool begin(const char *)
{
    if (session.running)
        return true;
    if (!session.prepared || !g_actor || !g_pGameLevel || Device.dwPrecacheFrame || load_screen_renderer.IsActive())
        return false;
    if (session.actor != g_actor)
    {
        session.visible = g_actor->getVisible();
        session.enabled = g_actor->getEnabled();
        session.ai_visible = (g_actor->spatial.type & STYPE_VISIBLEFORAI) != 0;
    }
    session.actor = g_actor;
    session.level = &Level();
    session.position = g_actor->Position();
    session.position.y += setting("initial_height", 18.f);
    session.speed = clampr(setting("speed", 12.f), .1f, 1000.f);
    session.sensitivity = clampr(setting("sensitivity", .0025f), .00001f, .1f);
    session.shift = clampr(setting("shift_multiplier", 2.5f), 1.f, 30.f);
    session.alt = clampr(setting("alt_multiplier", 6.f), 1.f, 100.f);
    session.shift_turn = clampr(setting("shift_turn_multiplier", 2.5f), .1f, 30.f);
    session.alt_turn = clampr(setting("alt_turn_multiplier", 6.f), .1f, 100.f);
    session.yaw = -g_actor->Direction().getH();
    session.pitch = -.55f;
    session.running = true;
    session.cursor_visible = GetUICursor().IsVisible();
    session.events.clear();
    session.expanded = false;
    g_actor->StopAnyMove();
    enforce_anchor();
    if (auto *ui = CurrentGameUI())
    {
        session.indicators = ui->GameIndicatorsShown();
        session.crosshair = ui->CrosshairShown();
        ui->ShowGameIndicators(false);
        ui->ShowCrosshair(false);
    }
    input.IR_Capture();
    session.captured = true;
    return true;
}
void end()
{
    clear_visuals();
    xr_delete(ring_shader);
    if (session.captured && pInput)
        input.IR_Release();
    if (session.actor && session.actor == g_actor && g_pGameLevel && session.level == g_pGameLevel &&
        !g_actor->getDestroy())
    {
        g_actor->setVisible(session.visible);
        g_actor->setEnabled(session.enabled);
        if (session.ai_visible)
            g_actor->spatial.type |= STYPE_VISIBLEFORAI;
        const shared_str identity = g_actor->cName();
        // Restoring an observer also changes the physics spatial database.
        // Like entering observer mode, defer that mutation until the step joins.
        if (!ph_step_defer::DeferForObject(ph_step_defer::Kind::Contact, g_actor->ID(),
                [identity](IGameObject &object) {
                    auto *current = smart_cast<CActor *>(&object);
                    if (current && current == g_actor && current->cName() == identity &&
                        !command_mode::anchor(*current))
                        current->character_physics_support()->movement()->CollisionEnable(TRUE);
                }))
            g_actor->character_physics_support()->movement()->CollisionEnable(TRUE);
        if (session.running)
        {
            if (auto *ui = CurrentGameUI())
            {
                ui->ShowGameIndicators(session.indicators);
                ui->ShowCrosshair(session.crosshair);
            }
            if (session.cursor_visible)
                GetUICursor().Show();
            else
                GetUICursor().Hide();
        }
    }
    session = Session{};
}
bool active()
{
    return session.running && g_pGameLevel == session.level && g_actor == session.actor;
}
bool anchor(const CActor &actor)
{
    return session.prepared && g_actor == &actor;
}
bool expanded()
{
    return active() && session.expanded;
}
bool input_blocked()
{
    return active() && (ui_input() || !pInput || pInput->CurrentIR() != &input ||
        Device.Paused() || load_screen_renderer.IsActive());
}
bool transition_edge(u16 id, bool inside)
{
    if (!inside)
    {
        session.entered_transitions.erase(id);
        return false;
    }
    return session.entered_transitions.insert(id).second;
}
void set_expanded(bool value)
{
    session.expanded = value;
    if (value)
    {
        GetUICursor().SetUICursorPosition({session.cursor_x * 1024.f, session.cursor_y * 768.f});
        GetUICursor().Show();
    }
    else
        GetUICursor().Hide();
}
Fvector camera_position()
{
    return session.position;
}
Fvector camera_direction()
{
    Fvector result;
    return result.setHP(-session.yaw, session.pitch);
}
void set_camera(const Fvector &position, const Fvector &direction)
{
    if (!_valid(position) || !_valid(direction) || direction.square_magnitude() < EPS_S)
        return;
    session.position = position;
    Fvector d = direction;
    d.normalize();
    session.yaw = -d.getH();
    session.pitch = d.getP();
}
void frame(CLevel &level)
{
    // Hide the technical actor during precache too, before it can enter AI memory.
    if (session.prepared && !session.running && g_actor)
    {
        if (session.actor != g_actor)
        {
            session.actor = g_actor;
            session.level = &level;
            session.visible = g_actor->getVisible();
            session.enabled = g_actor->getEnabled();
            session.ai_visible = (g_actor->spatial.type & STYPE_VISIBLEFORAI) != 0;
            session.position = g_actor->Position();
        }
        enforce_anchor();
        return;
    }
    if (!active() || &level != session.level)
        return;
    enforce_anchor();
    update_visuals();
    // Replan once on the next game frame, outside any executing Lua callback.
    // The manual action owns navigation even while enemy/danger are active;
    // retaining the combat detail path here would keep its old cover target.
    xr_map<u16, shared_str> pending_wakes;
    pending_wakes.swap(session.wake_queue);
    for (const auto &[id, identity] : pending_wakes)
    {
        auto *npc = smart_cast<CAI_Stalker *>(level.Objects.net_Find(id));
        if (!npc || !npc->g_Alive() || npc->getDestroy() || npc->cName() != identity)
            continue;
        npc->brain().command_wake();
        npc->movement().detail().make_inactual();
        npc->Think();
    }
    if (!Device.Paused() && !Device.dwPrecacheFrame && !load_screen_renderer.IsActive() &&
        pInput->CurrentIR() == &input && !ui_input())
    {
        const float step = clampr(Device.fTimeDelta, 0.f, .1f) * session.speed * multiplier();
        Fvector direction = camera_direction(), right;
        right.crossproduct(Fvector().set(0, 1, 0), direction);
        right.normalize_safe();
        Fvector delta{0, 0, 0};
        // The camera moves by the actions of its own group in the options (Controls -> Command mode): they repeat the
        // movement keys by default but are set up apart, so a key of another action (the map, the PDA) or a rebind of the
        // movement never moves the camera, and a rebind here never moves the actor.
        if (action_held(kCOMMAND_FWD))
            delta.add(direction);
        if (action_held(kCOMMAND_BACK))
            delta.sub(direction);
        if (action_held(kCOMMAND_RIGHT))
            delta.add(right);
        if (action_held(kCOMMAND_LEFT))
            delta.sub(right);
        if (action_held(kCOMMAND_UP))
            delta.y += 1;
        if (action_held(kCOMMAND_DOWN))
            delta.y -= 1;
        if (delta.square_magnitude() > EPS_S)
        {
            delta.normalize();
            session.position.mad(delta, step);
            enforce_anchor();
        }
        set_expanded(session.expanded);
    }
}
void disconnect(CLevel &level)
{
    if (session.level == &level)
    {
        end();
    }
}
bool camera(CActor &actor, float fov)
{
    if (!active() || !anchor(actor))
        return false;
    const Fvector direction = camera_direction(), up{0, 1, 0};
    const float far_plane = g_pGamePersistent->Environment().CurrentEnv.far_plane;
    constexpr auto flags = CCameraBase::flPositionRigid | CCameraBase::flDirectionRigid;
    actor.Cameras().Update(session.position, direction, up, fov, 1.f, far_plane, flags);
    Level().Cameras().Update(session.position, direction, up, fov, 1.f, far_plane, flags);
    actor.Cameras().ApplyDevice();
    return true;
}
luabind::object cursor(lua_State *L)
{
    auto result = luabind::newtable(L);
    result["x"] = session.cursor_x;
    result["y"] = session.cursor_y;
    result["shift"] = action_held(kCOMMAND_ADD_SELECT);
    return result;
}
luabind::object poll(lua_State *L)
{
    auto result = luabind::newtable(L);
    int index = 1;
    if (session.input_cancelled)
    {
        auto item = luabind::newtable(L);
        item["kind"] = "cancel";
        item["x"] = session.cursor_x;
        item["y"] = session.cursor_y;
        result[index++] = item;
        session.input_cancelled = false;
    }
    if (!active() || input_blocked())
    {
        session.events.clear();
        return result;
    }
    for (const auto &event : session.events)
    {
        auto item = luabind::newtable(L);
        item["kind"] = event.kind;
        item["key"] = event.key;
        item["x"] = event.x;
        item["y"] = event.y;
        item["shift"] = event.shift;
        result[index++] = item;
    }
    session.events.clear();
    return result;
}
luabind::object project(lua_State *L, const Fvector &position)
{
    auto result = luabind::newtable(L);
    Fvector2 screen;
    const bool visible = project_point(position, screen);
    result["visible"] = visible;
    result["x"] = visible ? screen.x : -1.f;
    result["y"] = visible ? screen.y : -1.f;
    return result;
}
luabind::object pick(lua_State *L, float x, float y)
{
    auto result = luabind::newtable(L);
    result["valid"] = false;
    if (!active() || !std::isfinite(x) || !std::isfinite(y))
        return result;
    Fvector direction = Device.vCameraDirection;
    direction.mad(Device.vCameraRight, (x * 2.f - 1.f) / Device.mProject._11);
    direction.mad(Device.vCameraTop, (1.f - y * 2.f) / Device.mProject._22);
    direction.normalize_safe();
    collide::rq_result hit;
    const bool found =
        Level().ObjectSpace.RayPick(Device.vCameraPosition, direction, 2000.f, collide::rqtBoth, hit, g_actor);
    Fvector destination;
    destination.mad(Device.vCameraPosition, direction, found ? hit.range : 2000.f);
    result["valid"] = found;
    result["position"] = destination;
    auto *entity = found && hit.O ? smart_cast<CEntityAlive *>(hit.O) : nullptr;
    // A small screen-space cone makes selection comfortable without permitting
    // commands through buildings. Every candidate has its own visibility ray.
    if (!entity)
    {
        float best = setting("pick_radius_pixels", 20.f);
        best *= best;
        for (u32 index = 0; index < Level().Objects.o_count(); ++index)
        {
            auto *candidate = smart_cast<CEntityAlive *>(Level().Objects.o_get_by_iterator(index));
            if (!candidate || candidate == g_actor || !candidate->g_Alive() || candidate->getDestroy() ||
                candidate->Position().distance_to_sqr(Device.vCameraPosition) > 2000.f * 2000.f)
                continue;
            Fvector center = candidate->Position();
            center.y += .9f;
            Fvector2 screen;
            if (!project_point(center, screen))
                continue;
            const float dx = (screen.x - x) * Device.dwWidth;
            const float dy = (screen.y - y) * Device.dwHeight;
            const float distance = dx * dx + dy * dy;
            if (distance >= best)
                continue;
            Fvector sight;
            sight.sub(center, Device.vCameraPosition);
            const float range = sight.magnitude();
            if (range < EPS_L)
                continue;
            sight.div(range);
            collide::rq_result obstacle;
            if (Level().ObjectSpace.RayPick(Device.vCameraPosition, sight, range, collide::rqtBoth, obstacle,
                                            g_actor) &&
                obstacle.O != candidate && obstacle.range < range - .2f)
                continue;
            entity = candidate;
            best = distance;
        }
    }
    if (entity && entity->g_Alive())
    {
        result["object"] = entity->lua_game_object();
        result["valid"] = true;
    }
    return result;
}

void select_visuals(const luabind::object &ids)
{
    if (!active() || luabind::type(ids) != LUA_TTABLE)
        return;
    for (auto &[id, ring] : rings)
        ring.selected = false;
    u32 count = 0;
    for (luabind::iterator it(ids), last; it != last && count < kMaxSelected; ++it)
    {
        if (luabind::type(*it) != LUA_TNUMBER)
            continue;
        const double value = luabind::object_cast<double>(*it);
        if (!std::isfinite(value) || value <= 0 || value >= u16(-1) || std::floor(value) != value)
            continue;
        auto *npc = smart_cast<CEntityAlive *>(Level().Objects.net_Find(u16(value)));
        if (!npc || !npc->g_Alive() || npc->getDestroy() || npc == g_actor)
            continue;
        GroundRing &ring = rings[npc->ID()];
        if (ring.identity != npc->cName())
        {
            ring = GroundRing{};
            ring.id = npc->ID();
            ring.identity = npc->cName();
        }
        if (!ring.mapped)
        {
            CMapLocation *spot = Level().MapManager().AddMapLocation(kSelectedSpot, npc->ID());
            if (spot)
            {
                spot->SetColor(color_rgba(201, 175, 137, 255));
                spot->SetSerializable(false);
                spot->DisablePointer();
                ring.mapped = true;
            }
        }
        ring.selected = true;
        ++count;
    }
    for (auto &[id, ring] : rings)
        if (!ring.selected)
        {
            remove_selected_spot(id);
            ring.mapped = false;
        }
}
void pulse(const Fvector &position)
{
    if (!active() || !_valid(position))
        return;
    if (pulses.size() >= 8)
        pulses.erase(pulses.begin());
    DestinationPulse next;
    next.position = position;
    next.began = Device.dwTimeGlobal;
    sample_ground(position, 2.8f, next.ground);
    pulses.push_back(next);
}
bool wake(u16 id)
{
    if (!active())
        return false;
    auto *npc = smart_cast<CAI_Stalker *>(Level().Objects.net_Find(id));
    if (!npc || !npc->g_Alive() || npc->getDestroy())
        return false;
    // IDs can be recycled between this request and the next game frame.
    session.wake_queue[id] = npc->cName();
    return true;
}
void capture_render_head(CGameObject &object, const Fmatrix &world)
{
    if (!active() || xray::perf::TlPass() != xray::perf::pass::Main)
        return;
    auto *npc = smart_cast<CAI_Stalker *>(&object);
    if (!npc || !npc->g_Alive() || npc->getDestroy())
        return;
    auto *bones = smart_cast<IKinematics *>(npc->Visual());
    if (!bones || npc->eye_bone < 0 || npc->eye_bone >= bones->LL_BoneCount())
        return;
    // add_Visual has just calculated the pose submitted for this model. Read
    // its bone under the existing per-model lock; never force another pose or
    // substitute the live object transform at the later UI/game join.
    const void *unlock_token{};
    if (!bones->LockBones(unlock_token))
        return;
    if (!bones->BonesPrepass_Done())
    {
        bones->UnlockBones(unlock_token);
        return;
    }
    RenderHeadSample sample;
    sample.identity = npc->cName();
    sample.frame = Device.dwFrame;
    world.transform_tiny(sample.position, bones->LL_GetTransform(u16(npc->eye_bone)).c);
    bones->UnlockBones(unlock_token);
    // Match the reference's single world-space point just above the head.
    // All near/far representations share this point; no camera-dependent shift.
    sample.position.y += .155f;
    sample.distance = sample.position.distance_to(Device.vCameraPosition);
    sample.projected = project_point(sample.position, sample.screen);
    // Rectangle selection targets the rendered model's center, not its feet.
    // Reuse the submitted world transform and camera without changing labels.
    world.transform_tiny(sample.selection_position, npc->Visual()->getVisData().sphere.P);
    sample.selection_projected = project_point(sample.selection_position, sample.selection_screen);
    std::lock_guard<std::mutex> guard(render_heads_mutex);
    if (render_heads_pruned_frame != Device.dwFrame)
    {
        render_heads_pruned_frame = Device.dwFrame;
        for (auto it = render_heads.begin(); it != render_heads.end();)
            if (Device.dwFrame - it->second.frame > 2)
                it = render_heads.erase(it);
            else
                ++it;
    }
    render_heads[npc->ID()] = sample;
}

luabind::object npc_marker(lua_State *L, u16 id)
{
    auto result = luabind::newtable(L);
    result["visible"] = false;
    if (!active())
        return result;
    auto *npc = smart_cast<CAI_Stalker *>(Level().Objects.net_Find(id));
    if (!npc || !npc->g_Alive() || npc->getDestroy())
        return result;
    result["health"] = clampr(npc->GetfHealth() / _max(.001f, npc->GetMaxHealth()), 0.f, 1.f);
    result["action"] = npc->brain().initialized() ? npc->brain().current_action_id() : u32(-1);
    result["path_failed"] = npc->movement().detail().failed();
    result["path_ready"] = npc->movement().detail().actual();
    // A previous-frame candidate is enough for Lua crowd/LOD decisions. The
    // displayed anchor still requires this frame's main-view sample below.
    RenderHeadSample sample;
    const bool sampled = render_head_sample(id, npc->cName(), sample, false);
    result["sampled"] = sampled;
    if (sampled)
    {
        result["visible"] = sample.projected;
        result["x"] = sample.screen.x;
        result["y"] = sample.screen.y;
        result["position"] = sample.position;
        result["distance"] = sample.distance;
    }
    return result;
}

luabind::object npc_selection(lua_State *L, u16 id)
{
    auto result = luabind::newtable(L);
    result["visible"] = false;
    if (!active())
        return result;
    auto *npc = smart_cast<CAI_Stalker *>(Level().Objects.net_Find(id));
    if (!npc || !npc->g_Alive() || npc->getDestroy())
        return result;
    RenderHeadSample sample;
    // Lua can run before this frame's main-view submission. Accept at most the
    // last displayed frame; never pick an unrendered/stale/off-screen model.
    if (!render_head_sample(id, npc->cName(), sample, false) || !sample.selection_projected)
        return result;
    // The main-view render sample already excludes culled models. Do not ray
    // pick again: another selected soldier can cover this model's center.
    result["visible"] = true;
    result["x"] = sample.selection_screen.x;
    result["y"] = sample.selection_screen.y;
    return result;
}

luabind::object npc_portrait(lua_State *L, u16 id, const char *profile_icon)
{
    auto result = luabind::newtable(L);
    if (!active() || id == u16(-1))
        return result;
    xr_string icon = profile_icon ? profile_icon : "";
    xr_string lower = icon;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    // Several real profiles declare No Data despite an exact model portrait
    // being present. Resolve that model only; never choose an unrelated face.
    if (icon.empty() || lower.find("no_data") != xr_string::npos || lower.find("noise") != xr_string::npos ||
        !CUITextureMaster::ItemExist(icon.c_str()))
    {
        // Offline/despawn transitions may remove the server object before a
        // portrait refresh. A missing optional portrait must not assert.
        auto *entity = ai().get_alife() ? ai().alife().objects().object(id, true) : nullptr;
        auto *visual = smart_cast<CSE_Visual *>(entity);
        auto *npc = smart_cast<CAI_Stalker *>(Level().Objects.net_Find(id));
        xr_string model = npc ? npc->cNameVisual().c_str() : visual && visual->get_visual() ? visual->get_visual() : "";
        const auto slash = model.find_last_of("\\/");
        if (slash != xr_string::npos) model.erase(0, slash + 1);
        if (model.size() > 4 && model.substr(model.size() - 4) == ".ogf") model.resize(model.size() - 4);
        for (const char *prefix : {"ui_inGame2_", "ui_npc_u_"})
        {
            const xr_string candidate = xr_string(prefix) + model;
            if (!model.empty() && CUITextureMaster::ItemExist(candidate.c_str())) { icon = candidate; break; }
        }
    }
    if (icon.empty() || !CUITextureMaster::ItemExist(icon.c_str())) icon = "ui_inGame2_No_Data";
    result["icon"] = icon.c_str();
    return result;
}

bool anchor_npc(CUIWindow *window, u16 id, float dx, float dy)
{
    if (!active() || !window || !window->GetParent() || !std::isfinite(dx) || !std::isfinite(dy))
        return false;
    auto *npc = smart_cast<CAI_Stalker *>(Level().Objects.net_Find(id));
    if (!npc || !npc->g_Alive() || npc->getDestroy())
        return false;
    nameplate_anchors[window] = {window->GetParent(), id, npc->cName(), dx, dy, window->IsShown()};
    return true;
}
luabind::object minimap_pick(lua_State *L, float x, float y)
{
    auto result=luabind::newtable(L);
    result["valid"]=false;
    auto *ui=CurrentGameUI();
    if (!active() || !expanded() || !ui || !ui->UIMainIngameWnd || input_blocked())
        return result;
    auto *map=ui->UIMainIngameWnd->ZoneMap();
    Fvector position;
    u16 id=u16(-1);
    if (!map || !map->CommandPick(x,y,position,id))
        return result;
    result["valid"]=true;
    result["position"]=position;
    if (id!=u16(-1))
    {
        result["id"]=id;
        if (auto *object=smart_cast<CGameObject *>(Level().Objects.net_Find(id)))
            result["object"]=object->lua_game_object();
    }
    return result;
}
bool anchor_remove(CUIWindow *window)
{
    return nameplate_anchors.erase(window) != 0;
}

namespace
{
u32 tint(float alpha, bool dark = false)
{
    return color_rgba(dark ? 24 : 201, dark ? 22 : 175, dark ? 18 : 137,
        u32(clampr(alpha, 0.f, 1.f) * 255.f));
}
void ring_band(const Fvector &center, const Fvector &sampled, const std::array<float, kRingSegments> &ground,
    float sample_radius, float inner, float outer, u32 inner_color, u32 outer_color)
{
    auto vertex = [&](u32 i, float radius, u32 color) {
        const float angle = PI_MUL_2 * float(i % kRingSegments) / float(kRingSegments);
        const float relative = ground[i % kRingSegments] - sampled.y - .035f;
        const float y = center.y + .035f + relative * radius / sample_radius;
        GEnv.UIRender->PushPoint(center.x + _cos(angle) * radius, y,
            center.z + _sin(angle) * radius, color, .5f, .5f);
    };
    for (u32 i = 0; i < kRingSegments; ++i)
    {
        vertex(i, inner, inner_color);
        vertex(i, outer, outer_color);
        vertex(i + 1, outer, outer_color);
        vertex(i, inner, inner_color);
        vertex(i + 1, outer, outer_color);
        vertex(i + 1, inner, inner_color);
    }
}
}
void render()
{
    if (!active())
        return;
    apply_nameplate_anchors();
    if ((rings.empty() && pulses.empty()) || !GEnv.UIRender)
        return;
    if (!ring_shader)
    {
        ring_shader = xr_new<ui_shader>();
        (*ring_shader)->create("effects\\command", "ui\\gw_command\\white");
    }
    GEnv.UIRender->CacheSetXformWorld(Fidentity);
    GEnv.UIRender->SetScissor(nullptr);
    GEnv.UIRender->SetShader(**ring_shader);
    // Applying a shader also applies its rasterizer state. Override culling
    // afterwards so terrain bands remain visible from either camera side.
    GEnv.UIRender->CacheSetCullMode(IUIRender::cmNONE);
    for (const auto &[id, ring] : rings)
    {
        Fvector4 projected;
        // Keep x/y and w in homogeneous clip space, as in project_point().
        const Fvector4 world{ring.position.x, ring.position.y, ring.position.z, 1.f};
        Device.mFullTransform.transform(projected, world);
        if (projected.w <= EPS_L || _abs(projected.x) > projected.w * 1.05f ||
            _abs(projected.y) > projected.w * 1.1f || !ring.sampled_at)
            continue;
        const float fade = smooth(ring.opacity);
        const float scale = .72f + .28f * fade + .10f * _sin(PI * fade);
        const float intensity = fade * (.88f + .10f * _sin(Device.fTimeGlobal * 2.2f + id * .27f));
        GEnv.UIRender->StartPrimitive(kRingSegments * 6 * 5, IUIRender::ptTriList, IUIRender::pttLIT);
        ring_band(ring.position, ring.sampled, ring.ground, .78f, 0.f, .55f * scale,
            tint(.018f * intensity), tint(.045f * intensity));
        ring_band(ring.position, ring.sampled, ring.ground, .78f, .55f * scale, .655f * scale,
            tint(0.f), tint(.24f * intensity));
        ring_band(ring.position, ring.sampled, ring.ground, .78f, .655f * scale, .684f * scale,
            tint(.82f * intensity), tint(.85f * intensity));
        ring_band(ring.position, ring.sampled, ring.ground, .78f, .684f * scale, .708f * scale,
            tint(.55f * intensity, true), tint(.28f * intensity, true));
        ring_band(ring.position, ring.sampled, ring.ground, .78f, .708f * scale, .78f * scale,
            tint(.13f * intensity), tint(0.f));
        GEnv.UIRender->FlushPrimitive();
    }
    for (const DestinationPulse &pulse : pulses)
    {
        const float age = clampr(float(Device.dwTimeGlobal - pulse.began) / 1100.f, 0.f, 1.f);
        const float first = .18f + 2.35f * smooth(age);
        const float second = .1f + 1.65f * smooth(clampr((age - .12f) / .88f, 0.f, 1.f));
        const float alpha = (1.f - age) * (1.f - age);
        GEnv.UIRender->StartPrimitive(kRingSegments * 6 * 3 + 12, IUIRender::ptTriList, IUIRender::pttLIT);
        ring_band(pulse.position, pulse.position, pulse.ground, 2.8f, _max(0.f, first - .085f), first,
            tint(.48f * alpha), tint(0.f));
        ring_band(pulse.position, pulse.position, pulse.ground, 2.8f, _max(0.f, second - .035f), second,
            tint(.72f * alpha), tint(.16f * alpha));
        ring_band(pulse.position, pulse.position, pulse.ground, 2.8f, 0.f, .35f + .6f * age,
            tint(.045f * alpha), tint(0.f));
        // A short confirmation beam is only alpha-blended world geometry. It
        // casts no light, has no physics and remains at the accepted position.
        const Fvector right=Device.vCameraRight;
        const float height=1.6f*(1.f-age),width=.055f+.09f*age;
        auto beam_vertex=[&](float side,float up,float opacity) {
            Fvector p=pulse.position;p.y+=.04f+up;
            p.mad(right,side*width);
            GEnv.UIRender->PushPoint(p.x,p.y,p.z,tint(opacity*alpha),.5f,.5f);
        };
        beam_vertex(-1,0,.22f);beam_vertex(1,0,.22f);beam_vertex(1,height,0.f);
        beam_vertex(-1,0,.22f);beam_vertex(1,height,0.f);beam_vertex(-1,height,0.f);
        beam_vertex(-.2f,0,.65f);beam_vertex(.2f,0,.65f);beam_vertex(.2f,height*.7f,0.f);
        beam_vertex(-.2f,0,.65f);beam_vertex(.2f,height*.7f,0.f);beam_vertex(-.2f,height*.7f,0.f);
        GEnv.UIRender->FlushPrimitive();
    }
    GEnv.UIRender->CacheSetCullMode(IUIRender::cmCCW);
}
} // namespace command_mode
