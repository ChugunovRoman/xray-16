#pragma once

#include "xrEngine/xr_level_controller.h"
#include <optional>

class CActor;
class CEntityAlive;
class CLevel;
class CCustomMonster;
class CScriptGameObject;

namespace mutant_evolution
{
enum class Motion { Idle, Walk, Run, Attack, Feed };
enum class HitmarkKind { None, Normal, Kill };

struct Hitmark
{
    HitmarkKind kind = HitmarkKind::None;
    std::optional<Fvector> point;
};

bool supported();
bool prepare();
bool prepared();
bool ready();
bool begin(CScriptGameObject* object);
bool transfer(CScriptGameObject* object);
void end();
CScriptGameObject* body();
bool can_place(CScriptGameObject* object);
void busy(bool value);
void feed(float seconds);
int ability_cooldown();
void awaken(bool value);
bool owns_attack(CScriptGameObject* object);
const char* action();
Hitmark take_hitmark();
bool take_attack_sound();

bool anchor(const CActor& actor);
bool possessed(const CCustomMonster& monster);
bool controlled_stalker(const CCustomMonster& stalker);
bool host_hud(const CActor& actor);
bool camera_first_person();
bool hide_body(const CCustomMonster& monster);
CEntityAlive* weapon_body(const CActor& actor);
int host_remaining();
CScriptGameObject* selected_host();
bool driving_stalker_weapon(const CCustomMonster& stalker);
bool possessed_rat(const CEntityAlive& entity);
bool shielded(const CCustomMonster& monster);
Motion motion();
float locomotion_speed(const CCustomMonster& monster);
bool key_press(EGameActions key);
bool key_hold(EGameActions key);
bool key_release(EGameActions key, bool allow_action = true);
bool controller_move(float x, float y);
bool look(float yaw_delta, float pitch_delta);
bool mouse(int dx, int dy);
bool camera(CActor& actor, float fov);
void update_body(CCustomMonster& monster);
void frame(CLevel& level);
void disconnect(CLevel& level);
inline constexpr char travel_save_name[] = "__gw_evolution_travel";
bool can_change_level();
bool start_level_change();
bool level_changing();
bool resume_level_change(const char* save_name);
}
