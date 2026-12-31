#pragma once

#include "xrEngine/xr_level_controller.h"
#include <optional>

class CActor;
class IGameObject;
class IRenderable;
class CWeapon;
class CEntityAlive;
class CGameObject;
class CPhysicsShellHolder;
class IPhysicsShellHolder;
class CLevel;
class CCustomMonster;
class CScriptGameObject;
struct SHit;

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
bool player_saves_unlocked();
bool set_saves_unlocked(bool allowed);
bool can_player_save();
bool ready();
bool begin(CScriptGameObject* object);
bool transfer(CScriptGameObject* object);
void end();
CScriptGameObject* body();
bool can_place(CScriptGameObject* object);
void busy(bool value);
void feed(float seconds);
int ability_cooldown();
bool restore_ability_cooldown(int remaining);
// Challenge-only, applied to the currently possessed body. HP and bite values
// are in the PDA's 100-HP units; speeds are in metres per second.
bool configure_stats(float hp, float bite_min, float bite_max, float walk, float sprint,
    float resistance, float attack_rate, float pack_bonus, int stealth_rank);
bool configure_typed_damage(float bullet, float wound);
bool knocked_stalker(const CAI_Stalker& stalker);
bool knocked_monster(const CCustomMonster& monster);
bool configure_boar_perks(float stun_factor,float distance,float multiplier);
bool start_boar_charge();
bool start_dog_howl(float speed,float radius,int duration);
void stop_dog_howl();
bool dog_howl_ally(CScriptGameObject* object);
float dog_howl_factor(const CCustomMonster& monster);
float dog_howl_value(CScriptGameObject* object);
float dog_actual_speed(CScriptGameObject* object);
bool configure_zombie_perks(float stack_bonus,float hit_slow_factor,int grip_ms);
bool configure_fracture_perks(float reach,float leverage,float recovery,int recognition_ms,float sweep_angle,
    float sweep_range,int sweep_targets,float sweep_min,float sweep_max);
bool start_fracture_sweep();
bool fracture_sweep_active();
bool fracture_recognition(CCustomMonster* observer,const CGameObject* candidate,bool native_visible);
bool start_zombie_grip();
int zombie_grip_remaining();
float zombie_slow_value();
bool configure_controller_core(float wave_damage,float host_accuracy,float hold_range,float wave_range,float wave_cooldown,
    int disorient_ms,float turn_factor,int turn_ms,float slow_time,float host_power);
bool configure_controller_mode(int rank,int mode,int feedback,int threat_ms,int filter,float return_factor);
float controller_turn_factor(const CEntityAlive& entity);
float controller_weapon_dispersion(const CWeapon& weapon);
int controller_relation(const CEntityAlive& a,const CEntityAlive& b);
CScriptGameObject* controller_zombie_candidate();
bool controller_mark_zombie(CScriptGameObject* object,bool restoring);
void controller_unmark_zombie(CScriptGameObject* object);
int controller_target_status();
int controller_transition();
float controller_feedback_value(int index);
float controller_target_factor(CScriptGameObject* object,int kind);
bool configure_pseudodog_perks(float weak,float grip,int milliseconds,float distance,float multiplier);
bool configure_polter_perks(float visibility,float shot_radius,int shot_duration,float collision_bonus,float throw_bonus,float capture_factor,float step_factor);
bool configure_polter_remaining(int balance_ms,float inertia,float hold_threshold,float miss_factor);
void polter_hold_contact(IPhysicsShellHolder* receiver,float contact_speed,float health_lost,float threshold);
bool polter_note_surface(CPhysicsShellHolder& object,const SHit& hit);
void polter_confirm_surface_destroyed(CPhysicsShellHolder& object,const SHit& fatal_hit);
float polter_balance_factor(const CEntityAlive& target);
bool start_polter_enhanced_throw();
bool polter_enhanced_active();
bool take_polter_enhanced_throw();
float polter_visibility_range(const CGameObject* target);
float polter_step_factor(const CEntityAlive* target);
void polter_record_shot(const Fvector& position,u16 shooter);
struct PolterShotTrace { Fvector position; float alpha; };
xr_vector<PolterShotTrace> polter_shots();
bool configure_snork_perks(float detection,float recovery,float reflex,float range,float power,int stagger_ms,float wound,float walk,float grip);
bool start_snork_leap();
bool configure_snork_survival(float slow_factor);
float snork_visibility_factor(const CGameObject* target);
bool configure_cat_perks(float step_factor,float ambush,float leap_factor);
float cat_step_volume(const CEntityAlive& source,float nominal);
bool configure_bloodsucker_perks(float cloak_noise,float heal,int duration_ms,int cooldown_ms,float first_hit,float wound_resist,float walk_noise);
bool start_bloodsucker_cloak();
int bloodsucker_cloak_remaining();
int bloodsucker_cooldown();
bool restore_bloodsucker_cooldown(int remaining_ms);
float bloodsucker_since_damage();
void bloodsucker_after_hit(CCustomMonster& monster,float health_before);
bool bloodsucker_melee_corpse(CScriptGameObject* object);
float bloodsucker_noise_factor(const IGameObject* object);
bool bloodsucker_cloaked(const IGameObject* object);
bool bloodsucker_hidden_from(const IGameObject* object,const IGameObject* observer);
bool configure_chimera_perks(float bleed,float landing_factor,float long_range,float long_power,float ribs,float standing_recovery,float turn_recovery);
bool start_chimera_long_pounce();
void chimera_after_hit(CCustomMonster& monster,float health_before);
float chimera_since_damage();
bool configure_giant_perks(float turn,int stagger_ms,float range,float factor,int wave_stagger_ms,int cooldown_ms,float recovery,float base_min,float base_max);
bool configure_giant_motion(float accel_time_factor,float stagger_time_factor);
float giant_stagger_factor(const CEntityAlive& target);
bool start_giant_stomp();
bool configure_burer_perks(float gravity,float mass,float slow,int slow_ms,int shield_ms);
bool configure_burer_secondary(float push,float grab,float hold,float concentration,float release);
float burer_runtime_value(int index);
bool start_burer_barrier();
float burer_barrier_remaining();
bool pursuit_running();
bool start_predator_pounce();
bool configure_psy_dog_perks(int distract_ms,float bite,float dispersion,int count,int duration,float radius,float speed,int forget_ms,float hearing_radius);
bool start_psy_dog_pack();
bool configure_psy_dog_resist(float factor);
void psi_dog_actual_incoming_psi(CEntityAlive& target,const SHit& hit,float health_before,float psy_before);
int psy_dog_pack_count(const CCustomMonster& dog);
int psy_dog_pack_duration(const CCustomMonster& dog);
float psy_dog_search_radius(const CCustomMonster& dog);
float psy_dog_phantom_speed(const CCustomMonster& phantom);
float psy_dog_shot_factor(const CCustomMonster& target);
void psy_dog_actual_hit(CEntityAlive& target,const SHit& hit,float health_before);
bool psy_dog_distraction(const CCustomMonster& observer,const CEntityAlive& previous,const CEntityAlive& candidate);
bool psy_dog_distraction_holds(const CCustomMonster& observer,const CEntityAlive& phantom);
void psy_dog_phantom_destroyed(const CCustomMonster& phantom,const CEntityAlive& destroyer);
bool psy_dog_forget(const CCustomMonster& observer,const CEntityAlive& target);
void psy_dog_hear_step(const CEntityAlive& source,float emitted_volume);
int psy_dog_pack_remaining();
bool restore_psy_dog_pack_cooldown(int milliseconds);
bool predator_pounce_active();
float predator_grip_factor(const CEntityAlive& target);
float predator_grip_value(CScriptGameObject* object);
bool set_health(float health);
float stat_value(int index);
void break_stealth();
void adjust_hit(CEntityAlive& target, SHit& hit);
void awaken(bool value);
bool owns_attack(CScriptGameObject* object);
const char* action();
Hitmark take_hitmark();
bool take_attack_sound();

bool anchor(const CActor& actor);
// Only the possessed mutant and its invisible proxy are psi-immune, never an actual human host.
bool mutant_psi_view_immune();
bool monster_psi_target_immune(const CEntityAlive* target);
bool ignore_monster_psi_hit(const CEntityAlive& target, const SHit& hit);
bool human_host_psi_target(const CEntityAlive* target);
bool possessed(const CCustomMonster& monster);
bool controlled_stalker(const CCustomMonster& stalker);
bool controller_stupor(const CCustomMonster& target);
bool controller_stupor_active(CScriptGameObject* object);
void update_controller_stupor(CCustomMonster& target);
bool host_hud(const CActor& actor);
bool camera_first_person();
bool hide_body(const CCustomMonster& monster);
bool render_first_person_body(CGameObject& owner,u32 context_id,IRenderable* root);
void clear_first_person_models();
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
void cancel_level_change();
bool level_changing();
bool resume_level_change(const char* save_name);
}
