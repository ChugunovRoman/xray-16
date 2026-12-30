////////////////////////////////////////////////////////////////////////////
//	Module 		: movement_manager_physic.cpp
//	Created 	: 03.12.2003
//  Modified 	: 03.12.2003
//	Author		: Dmitriy Iassenev
//	Description : Movement manager : physic character movement
////////////////////////////////////////////////////////////////////////////

#include "StdAfx.h"
#include "WorldCommandBuffer.h"
#include "xrCore/Profiling/StalkerUpdateProfile.hpp"
#include "movement_manager.h"
#include "npc_cpp_profile.h"
#include "entity_alive.h"
#include "PhysicsShellHolder.h"
#include "PHMovementControl.h"
#include "detail_path_manager.h"
#include "Level.h"
#include "CustomMonster.h"
#include "xrCore/Threading/ParallelFor.hpp"
#include "Actor.h"
#include "xrPhysics/IColisiondamageInfo.h"
#include "xrPhysics/PhysicsShell.h"
#include "performance_cvars.h"
#include "memory_manager.h"
#include "enemy_manager.h"

#include "ai_space.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrPhysics/IElevatorState.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "xrCDB/Intersect.hpp"
#include "npc_surface_alignment.h"

#include "xrEngine/profiler.h"
#include "xrEngine/xr_object.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

#include <atomic>
#include <cstring>

// Lain: added
#include "steering_behaviour.h"

#ifdef DEBUG
#include "PHDebug.h"

#define DBG_PH_MOVE_CONDITIONS(c) c
#else // DEBUG
#define DBG_PH_MOVE_CONDITIONS(c)
#endif // DEBUG

#define DISTANCE_PHISICS_ENABLE_CHARACTERS 2.f

namespace
{
// Maximum time step (s) passed to a single non-kinematic TryPosition() call when nearby physics objects exist.
constexpr float kMaxPhysicsStepSec = 0.10f;
// Upper sanity bound on sub-steps in move_along_path_body().
constexpr u32 kMaxPhysicsSubsteps = 16u;

u32 compute_physics_substeps(float time_delta)
{
    if (!std::isfinite(time_delta) || time_delta <= kMaxPhysicsStepSec)
        return 1u;
    const float steps_f = std::ceil(time_delta / kMaxPhysicsStepSec);
    const u32 steps = steps_f >= 1.f ? static_cast<u32>(steps_f) : 1u;
    return std::clamp(steps, 1u, kMaxPhysicsSubsteps);
}
} // namespace

// Ф1 (PHYSICS_ACTIVE_SET_PLAN, far-NPC kinematic): distance to the actor beyond which a live AI NPC is
// forced into pure kinematic movement (SetPosition+DisableCharacter, see should_force_far_kinematic()
// below), regardless of nearby dynamic physics objects. 0 = feature off (old behavior). Registered in
// console_commands.cpp.
float ph_npc_kinematic_far_dist = 100.f;
float ph_npc_kinematic_far_hyst = 20.f;
// Ф3 (plans/optimization_mt/21-physics-step.md): nearer NPCs that nobody sees -> the same kinematic movement, see
// unseen_kinematic(). Always on; the distance is a cvar.
float ph_npc_kinematic_unseen_dist = 30.f;
// Live NPCs left high in the air (plans/optimization_mt/21-physics-step.md, 2026-10-15): see ground_snap(). Always on;
// the threshold and the speed are saved cvars, registered in console_commands.cpp.
float ai_npc_ground_snap_height = 1.f;
float ai_npc_ground_snap_speed = 10.f;

namespace
{
// How move_along_path() moved the NPC this update (CMovementManager::m_ground_prev_branch, the "! [npc_ground]" lines).
enum ground_branch : u8
{
    gb_none, // returned before moving it (no character, no time, the travel point reached)
    gb_idle, // not on a path, the character disabled: left where it is
    gb_idle_physics, // not on a path, the character enabled: Calculate(), the frame step
    gb_idle_kinematic, // not on a path, the character disabled by the far / unseen rule
    gb_kinematic_forced, // on a path, SetPosition by the far / unseen rule (no neighbour query)
    gb_kinematic_free, // on a path, SetPosition: no physical neighbour within reach
    gb_try_skip, // on a path, SetPosition: TryPosition skipped (stage 4 budget)
    gb_try_ok, // on a path, a successful TryPosition (local steps without gravity)
    gb_physics, // on a path, TryPosition failed: Calculate(), the frame step
    gb_count
};

const char* const ground_branch_names[gb_count] = {"none", "idle", "idle_physics", "idle_kinematic_forced",
    "kinematic_forced", "kinematic_no_neighbours", "try_position_skipped", "try_position_ok", "physics"};

// m_ground_air_updates / lift metrics: 0 kinematic (SetPosition), 1 TryPosition, 2 physics, 3 other
u8 ground_branch_kind(u8 branch)
{
    switch (branch)
    {
    case gb_idle_kinematic:
    case gb_kinematic_forced:
    case gb_kinematic_free:
    case gb_try_skip: return 0;
    case gb_try_ok: return 1;
    case gb_idle_physics:
    case gb_physics: return 2;
    default: return 3;
    }
}

// The diagnostics: "high" above the floor, the release of that latch, "stands on the floor" (resets the air counts)
constexpr float ground_high = 3.f;
constexpr float ground_high_release = 2.f;
constexpr float ground_on_floor = 0.5f;
// ground_snap(): the lowering goes on until the NPC is this close to the floor
constexpr float ground_snap_done = 0.05f;
// the first lifts of a session that go to the log
constexpr u32 ground_log_max = 16;
std::atomic<u32> s_ground_logged{0};
} // namespace

float CMovementManager::speed(CPHMovementControl* movement_control) const
{
    VERIFY(movement_control);
    if (fis_zero(m_speed))
        return (0.f);

    if (movement_control->IsCharacterEnabled())
        return (movement_control->GetXZActVelInGoingDir());

    return (m_speed);
}
#ifdef DEBUG
BOOL dbg_dump_collision_hit = FALSE;
void dump_collision_hit(CPHMovementControl* movement_control)
{
    if (!dbg_dump_collision_hit)
        return;
    VERIFY(movement_control);
    // CPHCharacter * phch = movement_control->PHCharacter();
    // VERIFY( phch );

    IPhysicsShellHolder* iobj = movement_control->PhysicsRefObject();
    VERIFY(iobj);
    VERIFY(smart_cast<CPhysicsShellHolder*>(iobj));
    CPhysicsShellHolder* obj = static_cast<CPhysicsShellHolder*>(iobj);
    Msg("ai unit: %s hited by collision; power: %f, spawn frame %d, current frame %d ", obj->cName().c_str(),
        movement_control->gcontact_HealthLost, obj->spawn_time(), Device.dwFrame);
    // CPhysicsShellHolder* object
    // =static_cast<CPhysicsShellHolder*>(Level().Objects.net_Find(m_collision_damage_info.m_obj_id));
    // const ICollisionDamageInfo * di=movement_control->CollisionDamageInfo();
    // VERIFY( di );
    // di->
}
#endif
void CMovementManager::apply_collision_hit(CPHMovementControl* movement_control)
{
    UCL_PROFILE_SCOPE(Game, Hit);
    VERIFY(movement_control);
    if (object().g_Alive() && !fsimilar(0.f, movement_control->gcontact_HealthLost))
    {
#ifdef DEBUG
        dump_collision_hit(movement_control);
#endif
        const ICollisionDamageInfo* di = movement_control->CollisionDamageInfo();
        VERIFY(di);
        Fvector dir;
        di->HitDir(dir);

        SHit HDS = SHit(movement_control->gcontact_HealthLost, .0, dir, di->DamageInitiator(),
            movement_control->ContactBone(), di->HitPos(), 0.f, di->HitType(), 0.0f, false);
        object().Hit(&HDS);
    }
    // Consume the value: gcontact_HealthLost is recomputed only inside Calculate() (UpdateCollisionDamage),
    // which is skipped while the character is disabled/kinematic (including the Ф1 far-kinematic branches).
    // Left as is, the last collision's damage was re-applied on every idle tick until the next Calculate().
    movement_control->gcontact_HealthLost = 0.f;
}

// Ф1 (PHYSICS_ACTIVE_SET_PLAN, far-NPC kinematic): see move_along_path() for the call site. Deliberately a
// fresh, independent distance-to-actor check rather than reusing CAI_Stalker::get_cached_update_lod() -
// that LOD is stalker-only (ai_stalker.h/.cpp), while move_along_path() is shared by every CCustomMonster
// mover (stalkers, mutants, rats); reusing it would silently leave non-stalker AI unoptimized.
bool CMovementManager::should_force_far_kinematic(CPHMovementControl* movement_control, const Fvector& dest_position)
{
    m_kinematic_by_unseen = false;

    CActor* actor = smart_cast<CActor*>(Level().CurrentEntity());
    if (!actor)
    {
        m_kinematic_far_forced = false;
        m_kinematic_unseen_band = false;
        return false; // fail-safe: no actor (e.g. certain non-gameplay states) -> behave as before
    }

    // Hysteresis tracks distance independently of bypass flags, so a one-tick impulse/jump inside
    // the band does not lose the "already far" latch.
    const float dist_sq = dest_position.distance_to_sqr(actor->Position());
    if (ph_npc_kinematic_far_dist > 0.f)
    {
        float const engage_dist = ph_npc_kinematic_far_dist;
        float const release_dist = _max(0.f, engage_dist - ph_npc_kinematic_far_hyst);
        float const threshold = m_kinematic_far_forced ? release_dist : engage_dist;
        m_kinematic_far_forced = dist_sq > threshold * threshold;
    }
    else
        m_kinematic_far_forced = false;

    // Ф3: nearer than the far rule, but unseen. Evaluated on every call, so its latch stays current.
    const bool unseen = unseen_kinematic(dist_sq, actor);
    if (!m_kinematic_far_forced && !unseen)
        return false;
    m_kinematic_by_unseen = !m_kinematic_far_forced;

    // Never override while something else needs the real physics step this tick - forcing kinematic here
    // would snap a jump arc, cut a NoGravityZone/impulse short, or teleport an NPC that just lost footing.
    if (movement_control->JumpState() || movement_control->ForcedPhysicsControl() ||
        movement_control->bExernalImpulse || movement_control->IsLosingControl())
        return false;

    return true;
}

// Ф3 (plans/optimization_mt/21-physics-step.md): with hundreds of NPCs around the player the
// far rule (ph_npc_kinematic_far_dist, 100 m) catches few of them, and the live NPC controllers dominate the physics
// step (session 2026-10-14 17:02:53: 250-690 active controllers, 17-35 ms of step a frame). Nobody sees most of them:
// behind the camera, behind walls. Such an NPC moves the way the far ones do (move_along_path's kinematic branch:
// SetPosition + DisableCharacter, no GetNearest / TryPosition, no Calculate), if
// - farther than ph_npc_kinematic_unseen_dist (at least 10 m, see console_commands.cpp) from the actor - an NPC right
//   behind the player is never taken: the actor collides with it and pushes it as before. Engages beyond the distance,
//   releases under it minus a band, so an NPC walking along the boundary does not flip every frame;
// - not drawn in the main pass for unseen_frames frames in a row (CGameObject::rendered_in_main_pass: the frustum and
//   occlusion result of the render's own main pass, stamped per object, no extra rays). Shadows and the second viewport
//   do not count; while a second viewport (scope) renders, the rule is off - a scope shows far NPCs up close. Becoming
//   visible again releases it on the next update;
// - the actor is not its selected enemy (memory().enemy()): an NPC fighting the player keeps its full movement, cover
//   approach included, even off screen (physics/npc_kinematic_unseen_skip_combat).
// The safety exclusions of the far rule (jump, forced physics control, a pending impulse, losing ground) are applied by
// the caller. What is given up while kinematic: NPC-vs-NPC and NPC-vs-prop/door/corpse pushing (they pass through each
// other along the AI-map path; the level geometry is respected by the path itself). Hits and explosions still reach the
// NPC (bExernalImpulse puts it back on the physics path), bullets do not use the controller.
bool CMovementManager::unseen_kinematic(float dist_sq, const IGameObject* actor)
{
    // ~0.3-0.7 s at 15-30 FPS: a look around does not flip NPCs that only left the screen for a moment
    constexpr u32 unseen_frames = 10;
    // the distance band of the latch
    constexpr float release_band = 5.f;

    const float engage_dist = ph_npc_kinematic_unseen_dist;
    const float release_dist = _max(0.f, engage_dist - release_band);
    const float threshold = m_kinematic_unseen_band ? release_dist : engage_dist;
    m_kinematic_unseen_band = engage_dist > 0.f && dist_sq > threshold * threshold;
    if (!m_kinematic_unseen_band)
        return false;
    if (Device.m_SecondViewport.IsSVPActive() || object().rendered_in_main_pass(unseen_frames))
        return false;
    const CEntityAlive* enemy = object().memory().enemy().selected();
    if (enemy && static_cast<const IGameObject*>(enemy) == actor)
    {
        PERF_INC(ph_npc_kinematic_unseen_skip_combat);
        return false;
    }
    return true;
}

void CMovementManager::count_forced_kinematic() const
{
    if (m_kinematic_by_unseen)
        PERF_INC(ph_npc_kinematic_unseen_forced);
    else
        PERF_INC(ph_npc_kinematic_far_forced);
}

// Stage 4 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md (U2b + U2c, TryPosition coherence).
//
// Measured in a crowd: almost every moving NPC has a neighbour within contact reach, yet TryPosition (1-15
// step_single calls of 15-25 us) nearly always succeeds - it only confirms that nothing is in the way.
// A successful CPHAICharacter::TryPosition ends with the character disabled at the destination (it calls
// Disable() itself), i.e. in the very state the "no neighbours" branch of move_along_path leaves it in
// (SetPosition + DisableCharacter): the body is out of the active list of the physics world, while its geoms
// stay in the physics spatial space (SetPosition -> spatial_move; only CollisionEnable(FALSE) unregisters them).
// So the actor, awake props and awake characters still collide with a disabled NPC and wake it up
// (NearCallback -> EnableObject). A skipped frame therefore takes that same kinematic branch; what it gives up
// is the check against bodies that are asleep as well: other skipped / kinematic NPCs and resting props.
// The rules:
// - budget: after a success up to K frames skip TryPosition, then a full check. A failure empties the budget
//   and the streak; skipping resumes after npc_perf_move_try_skip_recover successes in a row;
// - K per NPC: the near K (on screen within npc_perf_move_try_skip_far_dist of the camera, and every NPC while
//   a second viewport renders - a scope shows far ones up close) or the far K (off screen or farther);
// - distance budget: the path a run of skips walks unchecked is capped, so the overlap depth stays bounded at
//   a low FPS too (at 80 ms a frame a running NPC walks ~0.35 m);
// - never skip (a full check): the NPC is the current entity; its character is awake (woken by a contact,
//   external impulse, non-interactive mode - IsCharacterEnabled), jumping, losing ground, under forced physics
//   control or carrying a capture; a big height step; a frame gap (the first frame of moving after standing or
//   after the NPC was not updated); the current entity within npc_perf_move_try_skip_actor_dist; the actor, an
//   awake physics shell (a prop, a car, a falling corpse) among the neighbours, or a resting shell within
//   contact reach. DoCollideObj() itself is the collision query TryPosition pays for - it cannot be asked
//   for less; an awake body touching the NPC shows up as IsCharacterEnabled() on the next frame instead.
// Two skipped neighbours may walk into each other for up to K frames. The next TryPosition of either one then
// collides (DoCollideObj -> merged island -> false), that NPC goes through Calculate() with a real physics step
// that pushes them apart and wakes the other one (NearCallback -> EnableObject -> a forced check on its next
// frame), and the hysteresis keeps both on full checks until they are clear again.
#include <mutex>

namespace npc_motion
{
bool conflictsEnabled();
bool conflict(u16 id, const Fvector& start, const Fvector& end, IGameObject& other);
}

bool CMovementManager::try_position_skip(
    CPHMovementControl* movement_control, const Fvector& dest_position, float motion)
{
    // An update gap longer than this: the NPC stood still or was not updated (offline, update LOD) - check.
    constexpr u32 max_frame_gap = 4;
    // A height change in one frame above this (stairs, a ledge, a path over an obstacle) - check.
    constexpr float max_step_y = 0.3f;
    // The path a run of skips may walk unchecked: about a capsule diameter near, more where nobody sees it.
    constexpr float max_unchecked_near = 1.f;
    constexpr float max_unchecked_far = 3.f;
    // The contact reach of a resting body, as in the stage 0 close_contact estimate in move_along_path.
    constexpr float self_radius = 0.4f;
    constexpr float body_margin = 0.2f;

    const u32 frame = Device.dwFrame;
    const bool continuous =
        m_try_skip_frame != 0 && frame >= m_try_skip_frame && frame - m_try_skip_frame <= max_frame_gap;
    m_try_skip_frame = frame;

    // K of this NPC now: it also refills the budget if this frame ends up checking and the check succeeds
    bool far_tier = false;
    if (!Device.m_SecondViewport.IsSVPActive())
    {
        const float far_dist = float(npc_perf_move_try_skip_far_dist);
        far_tier = !object().rendered_in_main_pass() ||
            (far_dist > 0.f && Device.vCameraPosition.distance_to_sqr(dest_position) > far_dist * far_dist);
    }
    const int k = far_tier ? npc_perf_move_try_skip_frames_far : npc_perf_move_try_skip_frames;
    m_try_skip_k = u8(_max(0, _min(k, 255)));

    // The NPC came from the far tier into the near one: the shorter budget applies at once
    if (m_try_skip_left > m_try_skip_k)
        m_try_skip_left = m_try_skip_k;
    if (!m_try_skip_left)
        return false; // the budget is spent (or K = 0 here): a regular full check

    const bool profile = npc_cpp_profile::enabled();
    IGameObject* const current = Level().CurrentEntity();

    // From here on the budget would allow a skip: every early return below is a check the rules force
    if (m_try_skip_dist + motion > (far_tier ? max_unchecked_far : max_unchecked_near))
    {
        m_try_skip_left = 0; // the distance budget is spent: a regular check, not counted as forced
        return false;
    }

    if (!continuous || current == &object() || movement_control->IsCharacterEnabled() ||
        movement_control->bExernalImpulse || movement_control->ForcedPhysicsControl() ||
        movement_control->JumpState() || movement_control->IsLosingControl() || movement_control->PHCapture() ||
        _abs(dest_position.y - object().Position().y) > max_step_y)
    {
        if (profile)
            npc_cpp_profile::count(ENpcCppProfileStage::MovementTrySkipForcedState);
        m_try_skip_left = 0;
        return false;
    }

    bool body_near = false;
    const float actor_dist = float(npc_perf_move_try_skip_actor_dist);
    if (current && actor_dist > 0.f && current->Position().distance_to_sqr(dest_position) < actor_dist * actor_dist)
        body_near = true;
    for (auto it = m_nearest_objects.begin(); !body_near && it != m_nearest_objects.end(); ++it)
    {
        IGameObject* const neighbour = *it;
        if (neighbour == current || smart_cast<CActor*>(neighbour))
        {
            body_near = true;
            break;
        }
        // A conflict vetoes only the unchecked shortcut. The normal controller
        // still owns the final collision response, callbacks and velocity.
        if (npc_motion::conflictsEnabled() && object().cast_stalker() &&
            npc_motion::conflict(object().ID(), object().Position(), dest_position, *neighbour))
        {
            body_near = true;
            break;
        }
        // Living characters have no physics shell (their capsule is the CPHMovementControl character): they are
        // what the skipping is for. A shell is a prop, a car, a door, an item or a corpse.
        CPhysicsShellHolder* const holder = smart_cast<CPhysicsShellHolder*>(neighbour);
        CPhysicsShell* const shell = holder ? holder->PPhysicsShell() : nullptr;
        if (!shell || !shell->isActive())
            continue;
        if (shell->isEnabled())
        {
            body_near = true; // moving: it may come into the NPC this frame
            break;
        }
        // Asleep: it would not wake for a disabled NPC walking into it, so only TryPosition sees it
        const float reach = self_radius + neighbour->Radius() + motion + body_margin;
        const float dx = neighbour->Position().x - dest_position.x;
        const float dz = neighbour->Position().z - dest_position.z;
        if (dx * dx + dz * dz < reach * reach)
            body_near = true;
    }
    if (body_near)
    {
        if (profile)
            npc_cpp_profile::count(ENpcCppProfileStage::MovementTrySkipForcedBody);
        m_try_skip_left = 0;
        return false;
    }

    --m_try_skip_left;
    m_try_skip_dist += motion;
    m_try_skip_after_skip = true;
    if (profile)
    {
        npc_cpp_profile::count(
            far_tier ? ENpcCppProfileStage::MovementTrySkipFar : ENpcCppProfileStage::MovementTrySkipNear);
    }
    return true;
}

// Stage 4: the outcome of a real TryPosition. A success refills the budget with this NPC's K once the streak
// after the last failure is long enough; a failure empties both, so the next frames are full checks.
void CMovementManager::try_position_skip_result(bool success)
{
    if (success)
    {
        if (m_try_skip_streak != u8(-1))
            ++m_try_skip_streak;
        m_try_skip_left = int(m_try_skip_streak) >= npc_perf_move_try_skip_recover ? m_try_skip_k : 0;
    }
    else
    {
        // The main sign of harm: the skipped frames let the NPC into something the check now has to resolve
        if (m_try_skip_after_skip && npc_cpp_profile::enabled())
            npc_cpp_profile::count(ENpcCppProfileStage::MovementTrySkipFailAfterSkip);
        m_try_skip_streak = 0;
        m_try_skip_left = 0;
    }
    m_try_skip_dist = 0.f;
    m_try_skip_after_skip = false;
}

// Stage 4: the NPC stands or has no neighbours (the old kinematic branch) - its next frame with neighbours
// is a full check. The streak is kept: standing does not mean a collision.
void CMovementManager::try_position_skip_reset()
{
    m_try_skip_left = 0;
    m_try_skip_dist = 0.f;
    m_try_skip_after_skip = false;
}

bool CMovementManager::move_along_path() const
{
    if (!enabled())
        return (false);

    if (!actual() && !can_follow_pending_path())
        return (false);

    //	if (path_completed())
    //		return			(true);

    if (detail().path().empty())
        return (false);

    if (detail().completed(object().Position(), true))
        return (false);

    if (detail().curr_travel_point_index() >= detail().path().size() - 1)
        return (false);

    if (fis_zero(old_desirable_speed()))
        return (false);

    return (true);
}

Fvector CMovementManager::path_position(const float& velocity, const Fvector& position, const float& time_delta,
    u32& current_travel_point, float& dist, float& dist_to_target, Fvector& dir_to_target)
{
    VERIFY(current_travel_point < (detail().path().size() - 1));

    Fvector dest_position = position;

    // Вычислить пройденную дистанцию, определить целевую позицию на маршруте,
    //			 изменить detail().m_current_travel_point

    float desirable_speed = velocity; // желаемая скорость объекта
    dist = desirable_speed * time_delta; // пройденное расстояние в соостветствие с желаемой скоростью

    // определить целевую точку
    Fvector target;

    // обновить detail().m_current_travel_point в соответствие с текущей позицией
    while (current_travel_point < detail().path().size() - 2)
    {
        float pos_dist_to_cur_point = dest_position.distance_to(detail().path()[current_travel_point].position);
        float pos_dist_to_next_point = dest_position.distance_to(detail().path()[current_travel_point + 1].position);
        float cur_point_dist_to_next_point = detail().path()[current_travel_point].position.distance_to(
            detail().path()[current_travel_point + 1].position);

        if ((pos_dist_to_cur_point > cur_point_dist_to_next_point) && (pos_dist_to_cur_point > pos_dist_to_next_point))
        {
            ++current_travel_point;
        }
        else
            break;
    }

    target.set(detail().path()[current_travel_point + 1].position);
    // определить направление к целевой точке
    dir_to_target.sub(target, dest_position);

    // дистанция до целевой точки
    dist_to_target = dir_to_target.magnitude();

    while (dist > dist_to_target)
    {
        dest_position.set(target);
        dist -= dist_to_target;

        if (current_travel_point + 1 >= detail().path().size())
        {
            //			VERIFY				(dist <= dist_to_target);
            return (dest_position);
        }

        ++current_travel_point;
        if ((current_travel_point + 1) >= detail().path().size())
        {
            //			VERIFY				(dist <= dist_to_target);
            dist = 0.f;
            return (dest_position);
        }

        target.set(detail().path()[current_travel_point + 1].position);
        dir_to_target.sub(target, dest_position);
        dist_to_target = dir_to_target.magnitude();
    }

    VERIFY(dist <= dist_to_target);
    return (dest_position);
}

Fvector CMovementManager::path_position(const float& time_to_check)
{
    if (path_completed())
        return (object().Position());

    if (detail().path().empty())
        return (object().Position());

    if (detail().completed(object().Position(), true))
        return (object().Position());

    Fvector dir_to_target;
    float dist_to_target;
    float dist;
    u32 current_travel_point = detail().m_current_travel_point;
    return (path_position(old_desirable_speed(), object().Position(), time_to_check, current_travel_point, dist,
        dist_to_target, dir_to_target));
}

// Live NPCs left high in the air (plans/optimization_mt/21-physics-step.md, 2026-10-15). In a dense crowd living NPCs
// ended up tens of metres up and kept walking there, sinking slowly. Every branch of move_along_path() below except a
// failed TryPosition moves the NPC without gravity: SetPosition (far / unseen / no neighbours / TryPosition skipped) puts
// it at the path position, and a successful CPHAICharacter::TryPosition steps it with gravity off; the path position
// comes from the NPC's own position moved toward the next travel point in 3D (path_position), so an NPC that got high
// stays there and only descends along the slope to the travel point - and not at all while it stands. Whatever lifted it,
// such an NPC is now lowered to the AI floor (ground_snap). The diagnostics (ground_diag) tell what lifts it.

// The AI floor under a position: the plane of the NPC's level vertex, or - outside its cell, the vertex lags behind a
// moving NPC by a cell or so - of the cell under the position on the NPC's own surface. That cell is one the vertex is
// linked with, directly or through a neighbour (a diagonal step). It is not looked up by height: CLevelGraph::vertex
// takes the nearest cell UNDER the given height, so where storeys lie one over another it returned the storey below
// whenever the neighbour's plane was a millimetre above the extrapolated one - half of the cell borders of an upper
// level (predban pre_baza1, 2026-11-10: "4.6 m above the AI floor (vertex 260062, floor -5.76 ...)", vertex 260062
// being the upper level at -0.65) - and ground_snap() pulled the walker down through the floor it walked on. A ladder
// link leads to a cell metres above or below, which no lookup by height can tell from another storey either.
// Farther than two cells from the vertex (a long update) the cell is looked up by height; of two storeys the one nearer
// to the NPC's own plane is taken. No cell under the position: no reliable floor (off the AI map).
bool CMovementManager::ground_floor_y(const Fvector& position, float /*refine_above*/, float& floor_y) const
{
    UCL_PROFILE_SCOPE(Game, Floor);
    if (!ai().get_level_graph())
        return false;
    const CLevelGraph& graph = ai().level_graph();
    const u32 vertex_id = object().ai_location().level_vertex_id();
    if (!graph.valid_vertex_id(vertex_id))
        return false;
    floor_y = graph.vertex_plane_y(vertex_id, position.x, position.z);
    const Fvector probe = {position.x, floor_y, position.z};
    if (graph.inside(vertex_id, probe))
    {
        if (_abs(position.y - floor_y) > npc_surface::storey_gap)
        {
            const Fvector stacked = {position.x, position.y + 0.5f, position.z};
            const u32 alt = graph.valid_vertex_position(stacked) ? graph.vertex_id(stacked) : u32(-1);
            if (graph.valid_vertex_id(alt) && alt != vertex_id && graph.inside(alt, probe))
            {
                const float alt_y = graph.vertex_plane_y(alt, position.x, position.z);
                if (_abs(alt_y - position.y) < _abs(floor_y - position.y))
                    floor_y = alt_y;
            }
        }
        return true;
    }

    u32 found = u32(-1);
    for (u32 i = 0; i < 4; ++i)
    {
        const u32 next = graph.vertex(vertex_id)->link(i);
        if (graph.valid_vertex_id(next) && graph.inside(next, probe))
        {
            found = next;
            break;
        }
    }
    if (!graph.valid_vertex_id(found))
    {
        // through a neighbour; two such cells over one another (a ladder beside a stacked level): the nearer in height
        float best = flt_max;
        for (u32 i = 0; i < 4; ++i)
        {
            const u32 next = graph.vertex(vertex_id)->link(i);
            if (!graph.valid_vertex_id(next))
                continue;
            for (u32 j = 0; j < 4; ++j)
            {
                const u32 far_id = graph.vertex(next)->link(j);
                if (far_id == vertex_id || !graph.valid_vertex_id(far_id) || !graph.inside(far_id, probe))
                    continue;
                const float distance = _abs(graph.vertex_plane_y(far_id, position.x, position.z) - floor_y);
                if (distance < best)
                {
                    best = distance;
                    found = far_id;
                }
            }
        }
    }
    if (!graph.valid_vertex_id(found))
    {
        found = graph.vertex(vertex_id, probe);
        if (!graph.valid_vertex_id(found) || !graph.inside(found, probe))
            return false;
        const float below = floor_y - graph.vertex_plane_y(found, position.x, position.z);
        if (below > npc_surface::storey_gap)
        {
            // the nearest cell under a height that far above the plane instead: one that lies nearer, if there is one
            const Fvector above = {position.x, floor_y + below, position.z};
            const u32 upper = graph.valid_vertex_position(above) ? graph.vertex_id(above) : u32(-1);
            if (graph.valid_vertex_id(upper) && upper != found && graph.inside(upper, probe) &&
                _abs(graph.vertex_plane_y(upper, position.x, position.z) - floor_y) < below)
                found = upper;
        }
    }
    floor_y = graph.vertex_plane_y(found, position.x, position.z);
    return true;
}

// The height the NPC's own route gives it at a position: the current segment of the detail path, interpolated along
// it. The points of the path lie on the planes of the cells they enter, so on a floor or a stair this is the floor.
// A ladder link is different: AI nodes on a ladder or a ship stair are one cell (0.7 m) apart and metres above one
// another (the tower stair of predban pre_military_main climbs 1.9 + 3.5 + 1.9 m, the ladders of the pre_baza2
// buildings 4.4 to 9 m), the segment between them is nearly vertical and the NPC goes along it in 3D, as it always
// did - up to 9 m above the floor of the cell it is still in. Such a segment (climbs more than
// npc_surface::ladder_rise, steeper than 45 degrees) allows any height up to its upper end: the NPC heads for the next
// point from wherever it is (after a rebuilt path too). False: no such segment (the last point reached, no path).
bool CMovementManager::ground_route_y(const Fvector& position, float& route_y, bool& ladder) const
{
    ladder = false;
    const auto& path = detail().path();
    const u32 index = detail().curr_travel_point_index();
    if (index + 1 >= path.size())
        return false;
    const Fvector& from = path[index].position;
    const Fvector& to = path[index + 1].position;
    const float dx = to.x - from.x;
    const float dz = to.z - from.z;
    const float rise = to.y - from.y;
    const float length_sqr = dx * dx + dz * dz;
    if (_abs(rise) > npc_surface::ladder_rise && rise * rise > length_sqr)
    {
        ladder = true;
        route_y = _max(from.y, to.y);
        return true;
    }
    float part = 1.f;
    if (length_sqr > EPS)
        part = _max(0.f, _min(1.f, ((position.x - from.x) * dx + (position.z - from.z) * dz) / length_sqr));
    route_y = from.y + rise * part;
    return true;
}

// The AI plane selects the storey; a narrow static query finds the actual support on that storey.
// The cache holds a real support triangle, never a scalar height carried across a slope or another floor.
bool CMovementManager::ground_surface_y(const Fvector& position, float ai_y, float& surface_y)
{
    constexpr float margin = npc_surface::probe_margin;
    const u32 vertex = object().ai_location().level_vertex_id();
    const u32 now = Device.dwTimeGlobal;
    Fvector start = {position.x, ai_y + margin, position.z};
    const Fvector down = {0.f, -1.f, 0.f};
    if (m_surface_queried && vertex == m_surface_vertex && now - m_surface_query_at < 150 &&
        _abs(ai_y - m_surface_ai_y) < .1f)
    {
        if (!m_surface_valid && position.distance_to_xz_sqr(m_surface_query_position) < .0625f)
            return false;
        float u, v, range;
        if (m_surface_valid && CDB::TestRayTri(start, down, m_surface_triangle, u, v, range, true) &&
            range >= 0.f && range <= 2.f * margin)
        {
            surface_y = start.y - range;
            return true;
        }
    }
    m_surface_query_at = now;
    m_surface_vertex = vertex;
    m_surface_query_position = position;
    m_surface_ai_y = ai_y;
    m_surface_queried = true;
    m_surface_valid = false;
    // UpdateCL may run on workers: neither the legacy global XRC nor shared result arrays are used.
    static thread_local xrXRC collider("npc_surface");
    collider.ray_query(CDB::OPT_CULL, Level().ObjectSpace.GetStaticModel(), start, down, 2.f * margin);
    float best = 2.f * margin, water = 2.f * margin + 1.f;
    auto* triangles = Level().ObjectSpace.GetStaticTris();
    auto* vertices = Level().ObjectSpace.GetStaticVerts();
    for (size_t i = 0; i < collider.r_count(); ++i)
    {
        const auto& hit = collider.r_begin()[i];
        const auto& tri = triangles[hit.id];
        const auto* material = GMLib.GetMaterialByIdx(tri.material);
        if (material->Flags.test(SGameMtl::flLiquid))
        {
            water = _min(water, hit.range);
            continue;
        }
        if (material->Flags.test(SGameMtl::flPassable) || hit.range > best)
            continue;
        Fvector normal;
        normal.mknormal(vertices[tri.verts[0]], vertices[tri.verts[1]], vertices[tri.verts[2]]);
        if (normal.y < .5f)
            continue;
        best = hit.range;
        for (u32 j = 0; j < 3; ++j)
            m_surface_triangle[j] = vertices[tri.verts[j]];
        m_surface_valid = true;
    }
    if (water <= best)
        m_surface_valid = false; // don't lower a walker through visible water to the bottom
    if (!m_surface_valid)
        return false;
    surface_y = start.y - best;
    return true;
}

float CMovementManager::take_surface_route_offset(CPHMovementControl* movement_control, Fvector& start)
{
    const bool valid = m_surface_route.valid;
    m_surface_route.valid = false;
    if (movement_control->IsCharacterEnabled() || ground_snap_excluded(movement_control))
        return 0.f;

    if (valid && m_surface_route.path_built_at == detail().time_path_built() &&
        m_surface_route.travel_point == detail().m_current_travel_point &&
        start.similar(m_surface_route.applied_position))
    {
        const float offset = start.y - m_surface_route.path_y;
        start.y = m_surface_route.path_y;
        return offset;
    }

    // TryPosition and rebuilt paths have no saved SetPosition correction. Recover only a small offset
    // confirmed by static support on this storey. Otherwise a 3D path step spends its budget moving back
    // to the AI plane, and ground_snap cancels it again at each waypoint (walking in place).
    float route_y, floor_y, surface_y;
    bool ladder;
    if (!move_along_path() || !ground_route_y(start, route_y, ladder) || ladder ||
        _abs(start.y - route_y) > npc_surface::start_height_error ||
        !ground_floor_y(start, npc_surface::start_height_error, floor_y) ||
        _abs(route_y - floor_y) > npc_surface::probe_margin)
        return 0.f;

    // A stale segment elsewhere must not supply the walker's route height.
    const auto& path = detail().path();
    const u32 index = detail().curr_travel_point_index();
    const Fvector& from = path[index].position;
    const Fvector& to = path[index + 1].position;
    const float dx = to.x - from.x, dz = to.z - from.z;
    const float length_sqr = dx * dx + dz * dz;
    const float part = length_sqr > EPS ?
        _max(0.f, _min(1.f, ((start.x - from.x) * dx + (start.z - from.z) * dz) / length_sqr)) : 0.f;
    const Fvector on_segment = {from.x + part * dx, route_y, from.z + part * dz};
    if (start.distance_to_xz_sqr(on_segment) > .75f * .75f ||
        !ground_surface_y(start, floor_y, surface_y) || _abs(start.y - surface_y) > .05f)
        return 0.f;

    const float offset = start.y - route_y;
    start.y = route_y;
    return offset;
}

// The NPC is legitimately off the floor or its position is not ours to change: a jump, physics control (script,
// NoGravityZone), a pending impulse, losing ground (falls by itself under physics), a capture, a ladder, an animation
// moving it (smart cover transitions, animpoints), a smart cover or a poltergeist (ground_snap_allowed), attached to a
// parent, the current entity (a possessed NPC).
bool CMovementManager::ground_snap_excluded(CPHMovementControl* movement_control) const
{
    if (!movement_control->CharacterExist() || movement_control->JumpState() ||
        movement_control->ForcedPhysicsControl() || movement_control->bExernalImpulse ||
        movement_control->IsLosingControl() || movement_control->PHCapture())
        return true;
    if (IElevatorState* elevator = movement_control->ElevatorState())
    {
        const Estate state = elevator->State();
        if (state == clbClimbingUp || state == clbClimbingDown || state == clbDepart)
            return true;
    }
    CCustomMonster& npc = object();
    return !npc.g_Alive() || npc.animation_movement_controlled() || npc.H_Parent() ||
        Level().CurrentEntity() == static_cast<IGameObject*>(&npc) || !ground_snap_allowed();
}

// Ground snap (always on): a destination the NPC is about to be moved to without gravity that hangs more than
// ai_npc_ground_snap_height above the AI floor (the floor of the NPC's own level vertex - the right storey in a building,
// the plane the path itself lies on) is lowered toward it at ai_npc_ground_snap_speed (0 = at once), and the lowering
// goes on until the NPC is on the floor. Why not "leave it to physics": a fall from tens of metres under the frame step
// is a collision hit that kills or cripples the NPC for a bug it did not cause, and a hanging NPC far away or off screen
// would need its controller enabled and stepped - the very cost the kinematic branches remove. A controlled descent at
// about a falling speed reads as a fall where it is seen and costs nothing. Lowered by up to a frame's descent before
// TryPosition too: it steps the NPC with gravity off, and its collisions keep it on whatever it really stands on
// (a TryPosition that touches another object fails and the frame step with gravity takes over).
// 2026-11-11: an NPC on its own route is not hanging. The height is measured from the floor or from the route where
// that runs above it (ground_route_y: a ladder link, up to its upper end), and the lowering stops there. Before, an
// NPC climbing a ladder link was thrown back to the floor of its cell as soon as it rose a metre above it: it could
// not get up a tower or to an upper storey at all. The small surface corrections are not made on a ladder link (the
// floor under it is not what the NPC stands on), and an NPC that stops on one stays where it is.
// Returns true if dest_position was lowered.
bool CMovementManager::ground_snap(CPHMovementControl* movement_control, Fvector& dest_position, float time_delta,
    float surface_offset, bool* surface_adjusted)
{
    const float threshold = m_ground_snapping ? ground_snap_done : ai_npc_ground_snap_height;
    float floor_y;
    if (!ground_floor_y(dest_position, threshold, floor_y))
    {
        PERF_INC(ai_npc_ground_no_floor);
        m_ground_snapping = false;
        // The path step began on the AI plane. Without a destination floor there is no basis
        // for changing the previously supported height, so retain its offset across this step.
        dest_position.y += surface_offset;
        if (surface_adjusted)
            *surface_adjusted = surface_offset != 0.f;
        return surface_offset != 0.f;
    }
    // The NPC's own route, looked up once and only where it matters (near the floor or more than the threshold above)
    bool route_known = false, on_route = false, ladder = false;
    float route_y = floor_y;
    const auto route = [&]() {
        if (!route_known)
        {
            route_known = true;
            on_route = move_along_path() && ground_route_y(dest_position, route_y, ladder);
        }
        return on_route;
    };
    // Kinematic walking has no gravity. Correct small float AND penetration against real nearby geometry;
    // active physics, jumps, root-motion animations, ladders and standing on dynamic objects retain ownership.
    float surface_position_y = dest_position.y + surface_offset;
    const bool continuing = surface_offset != 0.f;
    const float height_error = continuing ? npc_surface::continued_height_error : npc_surface::start_height_error;
    if (time_delta > 0.f && !movement_control->IsCharacterEnabled() &&
        _abs(dest_position.y - floor_y) <= height_error &&
        _abs(surface_position_y - floor_y) <= height_error && move_along_path() &&
        !ground_snap_excluded(movement_control) && !(route() && ladder))
    {
        float surface_y;
        const bool has_support = ground_surface_y(dest_position, floor_y, surface_y) &&
            (_abs(surface_position_y - floor_y) <= npc_surface::start_height_error ||
                _abs(surface_position_y - surface_y) <= npc_surface::start_height_error);
        if (has_support || continuing)
        {
            if (has_support)
                npc_surface::align(floor_y, surface_y, time_delta, surface_position_y, continuing);
            else
                // At a tread edge the next AI cell can start just before its physical support.
                surface_position_y -= npc_surface::correction(surface_offset, time_delta);

            const bool adjusted = surface_position_y != dest_position.y;
            dest_position.y = surface_position_y;
            if (surface_adjusted)
                *surface_adjusted = adjusted;
            m_ground_snapping = false;
            m_ground_ladder_hold = false;
            return adjusted;
        }
    }
    if (continuing && time_delta > 0.f)
    {
        // a surface correction is still applied, and the route has left its window (onto a ladder link, up a ledge of
        // 0.75..1 m): it is let go at the correction rate, not in one frame
        surface_position_y -= npc_surface::correction(surface_offset, time_delta);
        const bool adjusted = surface_position_y != dest_position.y;
        dest_position.y = surface_position_y;
        if (surface_adjusted)
            *surface_adjusted = adjusted;
        m_ground_snapping = false;
        m_ground_ladder_hold = false;
        return adjusted;
    }
    float reference = floor_y;
    if (dest_position.y - floor_y > threshold)
    {
        if (route())
            reference = _max(floor_y, route_y);
        else if (m_ground_ladder_hold &&
            dest_position.distance_to_sqr(m_ground_ladder_position) <= _sqr(npc_surface::ladder_hold_error))
        {
            // stopped on a ladder link: it stays there until it moves on (or something else moves it)
            m_ground_snapping = false;
            return false;
        }
    }
    if (dest_position.y - reference <= threshold)
    {
        m_ground_snapping = false;
        m_ground_ladder_hold = on_route && ladder && dest_position.y > floor_y;
        if (m_ground_ladder_hold)
            m_ground_ladder_position = dest_position;
        return false;
    }
    m_ground_ladder_hold = false;
    if (ground_snap_excluded(movement_control))
    {
        PERF_INC(ai_npc_ground_snap_excluded);
        m_ground_snapping = false;
        return false;
    }
    float support_y = 0.f;
    if (dest_position.y - reference > npc_surface::storey_gap &&
        ground_surface_y(dest_position, dest_position.y, support_y) &&
        _abs(dest_position.y - support_y) <= 0.45f)
    {
        m_ground_snapping = false;
        return false;
    }
    m_ground_snapping = true;
    float y = reference;
    if (ai_npc_ground_snap_speed > 0.f)
        y = _max(reference, dest_position.y - ai_npc_ground_snap_speed * _max(time_delta, 0.f));
    dest_position.y = y;
    return true;
}

// The lift diagnostics (every update of a live NPC): the height of the final position above the
// AI floor; crossing 3 m counts ai/npc_ground/lift/<how this update moved it>, and the first crossings of a session are
// logged with the previous update, the updates spent in the air by kind and the live NPCs within 1 m (a crowd, standing
// on someone's head) - what lifts the NPC.
void CMovementManager::ground_diag(CPHMovementControl* movement_control, const Fvector& position, u8 branch)
{
    float floor_y;
    if (!ground_floor_y(position, ground_high_release, floor_y))
    {
        m_ground_prev_valid = false;
        return;
    }
    // the same reference as ground_snap(): an NPC on a ladder link of its route, or stopped on one, is not "lifted"
    float reference = floor_y;
    if (position.y - floor_y > ground_on_floor)
    {
        float route_y;
        bool ladder;
        if (move_along_path() && ground_route_y(position, route_y, ladder))
            reference = _max(floor_y, route_y);
        else if (m_ground_ladder_hold &&
            position.distance_to_sqr(m_ground_ladder_position) <= _sqr(npc_surface::ladder_hold_error))
            reference = position.y;
    }
    const float height = position.y - reference;
    const u8 kind = ground_branch_kind(branch);
    if (height > ground_on_floor)
    {
        if (m_ground_air_updates[kind] != u16(-1))
            ++m_ground_air_updates[kind];
    }
    else
    {
        for (u16& updates : m_ground_air_updates)
            updates = 0;
    }

    // 28-plan.md S4: the lift diagnostics below query the spatial DB (GetNearest); a worker UpdateCL skips them
    if (height > ground_high && !ucl_worker_active())
    {
        PERF_INC(ai_npc_ground_high);
#if XR_PERF_METRICS
        if (xray::perf::g_perf_metrics_active)
            xray::perf::UpdateMax(xray::perf::Metric::ai_npc_ground_max_height_mm, s64(height * 1000.f));
#endif
        if (!m_ground_high)
        {
            m_ground_high = true;
            switch (kind)
            {
            case 0: PERF_INC(ai_npc_ground_lift_kinematic); break;
            case 1: PERF_INC(ai_npc_ground_lift_try); break;
            case 2: PERF_INC(ai_npc_ground_lift_physics); break;
            default: PERF_INC(ai_npc_ground_lift_other); break;
            }

            // The neighbours at the moment of the lift (once per crossing): live NPCs within 1 m in xz and 3 m in height,
            // those of them at least 0.5 m below (this one stands on them), corpses there
            u32 live = 0, below = 0, corpses = 0;
            xr_vector<IGameObject*> nearest;
            Level().ObjectSpace.GetNearest(nearest, position, 1.5f, &object());
            for (IGameObject* neighbour : nearest)
            {
                CEntityAlive* alive = smart_cast<CEntityAlive*>(neighbour);
                if (!alive)
                    continue;
                const Fvector& p = neighbour->Position();
                const float dx = p.x - position.x;
                const float dz = p.z - position.z;
                const float dy = p.y - position.y;
                if (dx * dx + dz * dz > 1.f || _abs(dy) > 3.f)
                    continue;
                if (!alive->g_Alive())
                {
                    ++corpses;
                    continue;
                }
                ++live;
                if (dy < -0.5f)
                    ++below;
            }
            if (live)
                PERF_INC(ai_npc_ground_lift_crowd);
            if (below)
                PERF_INC(ai_npc_ground_lift_stacked);

            if (s_ground_logged.fetch_add(1, std::memory_order_relaxed) < ground_log_max)
            {
                Fvector velocity;
                movement_control->GetCharacterVelocity(velocity);
                Msg("! [npc_ground] '%s' %.1f m above the AI floor (vertex %u, floor %.2f, pos %.1f %.1f %.1f): this update "
                    "%s, the previous %s at %.1f m %u frames ago; updates in the air since the floor: kinematic %u, "
                    "try_position %u, physics %u, other %u; character %s, vy %.2f, jump %d, losing control %d, "
                    "impulse %d, forced physics %d; live NPCs within 1 m: %u (%u at least 0.5 m below), corpses %u",
                    object().cName().c_str(), height, object().ai_location().level_vertex_id(), floor_y, position.x,
                    position.y, position.z, ground_branch_names[branch < gb_count ? branch : gb_none],
                    m_ground_prev_valid ? ground_branch_names[m_ground_prev_branch] : "-",
                    m_ground_prev_valid ? m_ground_prev_height : 0.f,
                    m_ground_prev_valid ? Device.dwFrame - m_ground_prev_frame : 0u, u32(m_ground_air_updates[0]),
                    u32(m_ground_air_updates[1]), u32(m_ground_air_updates[2]), u32(m_ground_air_updates[3]),
                    movement_control->IsCharacterEnabled() ? "enabled" : "disabled", velocity.y,
                    int(movement_control->JumpState()), int(movement_control->IsLosingControl()),
                    int(movement_control->bExernalImpulse), int(movement_control->ForcedPhysicsControl()), live, below,
                    corpses);
            }
        }
    }
    else if (height < ground_high_release)
        m_ground_high = false;

    m_ground_prev_height = height;
    m_ground_prev_frame = Device.dwFrame;
    m_ground_prev_branch = branch < gb_count ? branch : u8(gb_none);
    m_ground_prev_valid = true;
}

namespace npc_motion
{
struct Input
{
    Fvector position, from, to;
    float speed;
    u32 point, time, frame;
    u16 id;
    bool last;
    bool maySkip;
};
struct Output
{
    Fvector direction, motion, velocity;
    float delta, distance, length;
    bool valid;
    Fvector end;
    u16 nearby[12];
    u16 mask, size;
    bool blocked, yield;
};
struct Job
{
    Input in;
    Output out;
};
constexpr u32 batch = 32;
constexpr u32 capacity = 4096;
static xr_vector<Job> jobs;
static std::atomic<bool> ready[65536 / batch];
static u32 slot[65536];
// Slot is consumed as each actor advances. The read-only index remains
// stable for the whole batch. Only the main thread records actual moves.
static u16 environment[65536];
static u16 byX[65536];
struct Applied
{
    Fvector start, end;
    bool moved;
};
static Applied applied[capacity];
static bool sweep;
static u32 tested, reused, forced, resolved;

bool conflictsEnabled()
{
    static const bool on = strstr(Core.Params, "-npc_motion_conflicts") != nullptr;
    return on;
}

// Closest approach of the two foot trajectories during this tick. The
// radii are a conservative skip policy, never a replacement for ODE.
static bool crosses(const Fvector& a, const Fvector& b, const Fvector& c, const Fvector& d)
{
    Fvector offset, v, w;
    offset.sub(a, c);
    v.sub(b, a);
    w.sub(d, c);
    v.sub(w);
    const float speed2 = v.x * v.x + v.z * v.z;
    float t = speed2 > EPS_S ? -(offset.x * v.x + offset.z * v.z) / speed2 : 0.f;
    clamp(t, 0.f, 1.f);
    offset.mad(v, t);
    return _abs(offset.y) < 1.6f && offset.x * offset.x + offset.z * offset.z < 0.8f * 0.8f;
}

static xr_vector<Input> next;
static u32 count, now, fp;
static bool active;
static struct Counters
{
    u32 frames, prepared, queries, late, changed, unsupported, used, errors;
} stats;

bool world()
{
    static const bool on = strstr(Core.Params, "-npc_world_intents") != nullptr;
    return on;
}

bool enabled()
{
#if defined(XR_ARCHITECTURE_X64)
    static const bool on = strstr(Core.Params, "-npc_motion_batch") != nullptr;
    return on || world();
#else
    return false;
#endif
}
static bool moveShadow()
{
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    static const bool on = strstr(Core.Params, "-move_shadow") != nullptr;
    return on;
#else
    return false;
#endif
}

bool verify()
{
    static const bool check = moveShadow() || strstr(Core.Params, "-wcb_move_verify") || strstr(Core.Params, "-ucl_position_verify") ||
        strstr(Core.Params, "-npc_motion_batch_verify") ||
        strstr(Core.Params, "-npc_world_intents_verify");
    return check;
}

static Fvector makeVelocity(Fvector v, float speed)
{
    v.normalize_safe();
    if (v.y > 0.9f)
        v.y = 0.8f;
    if (v.y < -0.9f)
        v.y = -0.8f;
    v.normalize_safe();
    v.mul(speed);
    return v;
}

// Read the live level only on the owner thread, before the first SingleUpdate.
// The participation mask excludes sleeping actors from path access while still
// keeping their positions as stationary obstacles.
static u32 participating[65536];
static u32 epoch;
static struct WorldStats
{
    u32 frames, actors, plans, moving, pairs, limited, applied;
} worldStats;

static bool soa()
{
    static const bool on = world() && strstr(Core.Params, "-npc_world_soa");
    return on;
}

// Spawn notifications never mutate the published columns. Re-resolve IDs
// on the owner thread, including after a despawn/respawn between two ticks.
static std::mutex spawnLock;
static xr_vector<u16> pending;
void spawned(u16 id)
{
    if (soa())
    {
        std::lock_guard<std::mutex> guard(spawnLock);
        pending.push_back(id);
    }
}

static void readPlan(CCustomMonster* npc, Input& a)
{
    a.speed = 0.f;
    a.frame = Device.dwFrame;
    if (participating[a.id] == epoch)
    {
        auto& m = npc->movement();
        if (m.enabled() && m.actual() && m.old_desirable_speed() > 0.f)
        {
            const auto& path = m.detail().path();
            if (path.size() >= 2 && !m.detail().completed(a.position, true))
            {
                const u32 point = m.detail().curr_travel_point_index();
                if (point < path.size() - 1)
                {
                    a.point = point;
                    a.from = path[point].position;
                    a.to = path[point + 1].position;
                    a.last = point + 2 == path.size();
                    a.speed = m.old_desirable_speed();
                    const u32 cap = npc->ucl_lod_skipped_last_frame() ?
                        std::max(100u, u32(npc_perf_ucl_lod_max_delta_ms)) : 100u;
                    a.time = now - std::min(cap, now - npc->last_client_update_time());
                }
            }
        }
    }
}

static CCustomMonster* living(IGameObject* obj)
{
    if (!obj || obj->getDestroy() || obj->H_Parent())
        return nullptr;
    auto* npc = obj->cast_custom_monster();
    return npc && npc->g_Alive() && _valid(npc->Position()) ? npc : nullptr;
}

static bool same(const Fvector&, const Fvector&);
struct WorldColumns
{
    xr_vector<u16> registry, ids;
    xr_vector<float> x, y, z, speed;
    u32 row[65536]{};
    bool tracked[65536]{};
    bool seeded = false;
    u32 changes = 0, errors = 0;

    u32 segmentWrites = 0, segmentHits = 0;

    // The path is mutable even between builds. Compare its effective segment
    // directly so in-place edits and multiple rebuilds per tick are visible.
    void refreshPlan(u32 i, CCustomMonster& npc, bool fresh)
    {
        auto& a = jobs[i].in;
        float desired = 0.f;
        if (participating[a.id] == epoch)
        {
            auto& m = npc.movement();
            if (m.enabled() && m.actual())
            {
                const float value = m.old_desirable_speed();
                if (value > 0.f)
                {
                    const auto& detail = m.detail();
                    const auto& path = detail.path();
                    const u32 n = u32(path.size());
                    if (n >= 2)
                    {
                        const u32 point = detail.curr_travel_point_index();
                        if (point < n - 1)
                        {
                            const bool last = point + 2 == n;
                            const auto& from = path[point].position;
                            const auto& to = path[point + 1].position;
                            if (fresh || !a.speed || point != a.point || last != a.last ||
                                !same(from, a.from) || !same(to, a.to))
                            {
                                a.point = point;
                                a.last = last;
                                a.from = from;
                                a.to = to;
                                ++segmentWrites;
                            }
                            else
                                ++segmentHits;
                            desired = value;
                            const u32 cap = npc.ucl_lod_skipped_last_frame() ?
                                std::max(100u, u32(npc_perf_ucl_lod_max_delta_ms)) : 100u;
                            a.time = now - std::min(cap, now - npc.last_client_update_time());
                            ++worldStats.plans;
                        }
                    }
                }
            }
        }
        if (fresh || speed[i] != desired)
            speed[i] = a.speed = desired;
    }

    void track(u16 id)
    {
        if (!tracked[id])
        {
            registry.push_back(id);
            tracked[id] = true;
        }
    }

    void remove(u16 id)
    {
        if (!row[id])
            return;
        const u32 i = row[id] - 1;
        ids[i] = ids.back();
        row[ids[i]] = i + 1;
        row[id] = 0;
        jobs[i].in = jobs[ids.size() - 1].in;
        ids.pop_back();
        for (auto* column : {&x, &y, &z, &speed})
        {
            (*column)[i] = column->back();
            column->pop_back();
        }
    }

    void refresh()
    {
        auto& objects = Level().Objects;
        if (!seeded)
        {
            for (u32 k = 0, n = objects.o_count(); k < n; ++k)
                if (auto* obj = objects.o_get_by_iterator(k))
                    if (obj->cast_custom_monster())
                        track(obj->ID());
            seeded = true;
        }
        {
            std::lock_guard<std::mutex> guard(spawnLock);
            for (u16 id : pending)
                track(id);
            pending.clear();
        }
        if (jobs.size() < registry.size())
            jobs.resize(registry.size());
        const u32 previous = u32(ids.size());
        bool dirty = false;
        // Direct Lua/physics writes can bypass movement callbacks. Check only
        // registered monsters, including sleepers and possible revivals.
        for (u32 k = 0; k < registry.size();)
        {
            const u16 id = registry[k];
            auto* obj = objects.net_Find(id);
            auto* npc = living(obj);
            if (!npc)
            {
                dirty |= row[id] != 0;
                remove(id);
                if (!obj || !obj->cast_custom_monster())
                {
                    tracked[id] = false;
                    registry[k] = registry.back();
                    registry.pop_back();
                    continue;
                }
                ++k;
                continue;
            }
            ++k;
            const bool fresh = !row[id];
            if (fresh)
            {
                ids.push_back(id);
                row[id] = u32(ids.size());
                for (auto* column : {&x, &y, &z, &speed})
                    column->push_back(0.f);
            }
            const u32 i = row[id] - 1;
            auto& a = jobs[i].in;
            const auto& p = npc->Position();
            if (fresh || !same(a.position, p))
            {
                dirty |= fresh || x[i] != p.x;
                x[i] = p.x;
                y[i] = p.y;
                z[i] = p.z;
                a.position = p;
                a.id = id;
                ++changes;
            }
            refreshPlan(i, *npc, fresh);
        }
        // A removal can move an already refreshed row. Publish slots once
        // compaction is complete, without touching live objects again.
        count = u32(ids.size());
        for (u32 i = 0; i < count; ++i)
            slot[ids[i]] = i + 1;
        for (u32 i = previous; i < count; ++i)
            byX[i] = u16(i);
        if (previous > count)
            for (u32 i = 0; i < count; ++i)
                byX[i] = u16(i);
        auto less = [this](u16 a, u16 b) { return x[a] < x[b]; };
        if (dirty && !std::is_sorted(byX, byX + count, less))
            std::sort(byX, byX + count, less);
    }
};
static WorldColumns columns;

static void snapshot(IGameObject* const* first, IGameObject* const* last)
{
    if (!++epoch)
    {
        std::fill_n(participating, 65536, 0u);
        ++epoch;
    }
    for (; first != last; ++first)
        participating[(*first)->H_Root()->ID()] = epoch;
    if (soa())
        columns.refresh();
    if (!soa() || verify())
    {
        auto& objects = Level().Objects;
        for (u32 k = 0, n = objects.o_count(); k < n; ++k)
        {
            auto* npc = living(objects.o_get_by_iterator(k));
            if (!npc)
                continue;
            Input a{};
            a.id = npc->ID();
            a.position = npc->Position();
            readPlan(npc, a);
            next.push_back(a);
            if (!soa())
                worldStats.plans += a.speed > 0.f;
            else if (const u32 index = slot[a.id])
            {
                const auto& b = jobs[index - 1].in;
                columns.errors += b.id != a.id || !same(a.position, b.position) || a.speed != b.speed ||
                    (a.speed && (a.point != b.point || a.last != b.last || a.time != b.time ||
                        !same(a.from, b.from) || !same(a.to, b.to)));
            }
            else
                ++columns.errors;
        }
        if (soa())
        {
            columns.errors += next.size() != count;
            next.clear();
        }
    }
    ++worldStats.frames;
    worldStats.actors += soa() ? count : u32(next.size());
}

// Resolve from immutable desired trajectories, never from partially modified
// neighbours. The lower-priority mover yields if half a step clears the pair.
// Ties rotate by frame. ODE remains authoritative even for unresolved pairs.
void resolveWorld()
{
    ZoneScopedN("npc_motion/resolve_world");
    float longest = 0.f;
    for (u32 i = 0; i < count; ++i)
    {
        auto& j = jobs[i];
        auto& o = j.out;
        o.blocked = o.yield = false;
        o.end = j.in.position;
        if (!ready[i / batch].load(std::memory_order_acquire))
            o.valid = false;
        if (o.valid)
        {
            o.end.add(o.motion);
            longest = std::max(longest, o.distance);
            ++worldStats.moving;
        }
    }
    // Query only movers, retaining all stationary actors as candidates.
    // Visit moving pairs once. Neither priority nor the half-step test
    // depends on the order in which the pairs are enumerated.
    struct Pair { u32 first, second; };
    static xr_vector<xr_vector<Pair>> groups;
    const u32 n = (count + batch - 1) / batch;
    if (!n)
        return;
    if (groups.size() < n)
        groups.resize(n);
    auto gather = [longest](u32 group)
    {
        ZoneScopedN("npc_motion/collision_candidates");
        auto& pairs = groups[group];
        pairs.clear();
        const u32 end = std::min(count, (group + 1) * batch);
        for (u32 i = group * batch; i < end; ++i)
        {
            auto& a = jobs[i];
            if (!a.out.valid)
                continue;
            const auto& x = a.in.position;
            const float reach = 0.8f + longest + a.out.distance;
            auto it = std::lower_bound(byX, byX + count, x.x - reach,
                [](u16 index, float left) { return (soa() ? columns.x[index] : jobs[index].in.position.x) < left; });
            for (; it != byX + count; ++it)
            {
                if (soa())
                {
                    if (columns.x[*it] > x.x + reach)
                        break;
                    if (_abs(columns.z[*it] - x.z) > reach)
                        continue;
                }
                auto& b = jobs[*it];
                const auto& y = b.in.position;
                if (y.x > x.x + reach)
                    break;
                if ((b.out.valid && *it <= i) || _abs(x.z - y.z) > reach ||
                    !crosses(x, a.out.end, y, b.out.end))
                    continue;
                pairs.push_back({i, *it});
            }
        }
    };
    static const bool parallel = strstr(Core.Params, "-wcb_pairs") != nullptr;
    if (parallel && n > 1 && TaskScheduler && TaskScheduler->GetPoolWorkersCount())
        xr_parallel_for(TaskRange<u32>(0, n, 1), true, [gather](const TaskRange<u32>& range)
        {
            for (u32 g = range.begin(); g < range.end(); ++g)
                gather(g);
        });
    else
        for (u32 g = 0; g < n; ++g)
            gather(g);

    static const bool verifyPairs = strstr(Core.Params, "-wcb_pairs_verify") != nullptr;
    if (verifyPairs)
    {
        for (u32 g = 0; g < n; ++g)
        {
            const auto reference = groups[g];
            gather(g);
            const auto& result = groups[g];
            if (reference.size() != result.size() || !std::equal(reference.begin(), reference.end(), result.begin(),
                    [](const Pair& a, const Pair& b) { return a.first == b.first && a.second == b.second; }))
                Msg("! [wcb_pairs] mismatch group=%u", g);
        }
    }

    // Reduce in original actor and neighbour order after all worker reads.
    for (u32 g = 0; g < n; ++g)
    {
        for (const auto& pair : groups[g])
        {
            auto& a = jobs[pair.first];
            auto& b = jobs[pair.second];
            const auto& x = a.in.position;
            const auto& y = b.in.position;
            ++worldStats.pairs;
            a.out.blocked = b.out.blocked = true;
            if (crosses(x, x, y, y))
                continue; // never slow separation of an existing overlap
            const bool preferA = (a.in.id < b.in.id) != ((Device.dwFrame & 1u) != 0);
            auto& slow = (!b.out.valid || !preferA) ? a : b;
            const auto& other = &slow == &a ? b : a;
            Fvector half = slow.in.position;
            half.mad(slow.out.motion, 0.5f);
            if (!crosses(slow.in.position, half, other.in.position, other.out.end))
                slow.out.yield = true;
        }
    }
    for (u32 i = 0; i < count; ++i)
        worldStats.limited += jobs[i].out.yield;
}

u32 begin(IGameObject* const* first, IGameObject* const* last)
{
    ZoneScopedN("npc_motion/snapshot");
    active = true;
    sweep = !world() && conflictsEnabled();
    now = Device.dwTimeGlobal;
#ifdef XR_ARCHITECTURE_X64
    fp = _mm_getcsr() & 0xffc0u;
#endif
    count = 0;
    if (world())
    {
        next.clear();
        snapshot(first, last);
    }
    if (jobs.size() < next.size())
        jobs.resize(next.size());
    for (const Input& in : next)
    {
        if (Device.dwFrame - in.frame > 3 || !_valid(in.position.x))
            continue;
        jobs[count].in = in;
        if (world())
            byX[count] = u16(count);
        if (sweep)
        {
            byX[count] = u16(count);
            applied[count].moved = false;
            environment[in.id] = u16(count + 1);
        }
        slot[in.id] = ++count;
    }
    if (sweep || (world() && !soa()))
        std::sort(byX, byX + count, [](u16 a, u16 b) { return jobs[a].in.position.x < jobs[b].in.position.x; });
    next.clear();
    next.reserve(capacity);
    stats.prepared += count;
    const u32 batches = (count + batch - 1) / batch;
    for (u32 i = 0; i < batches; ++i)
        ready[i].store(false, std::memory_order_relaxed);
    return batches;
}

static bool computeSegment(const Input& a, Output& o, u32 clockMs)
{
    o.delta = float(clockMs - a.time) / 1000.f;
    if (!(o.delta >= EPS && o.delta <= 0.25f && a.speed >= 0.f))
        return false;
    // Leave waypoint transitions and their callbacks to path_position.
    if (!a.last)
    {
        const float d = a.position.distance_to(a.from);
        if (d > a.from.distance_to(a.to) && d > a.position.distance_to(a.to))
            return false;
    }
    o.direction.sub(a.to, a.position);
    o.length = o.direction.magnitude();
    o.distance = a.speed * o.delta;
    if (!(o.length >= EPS_L && o.distance <= o.length))
        return false;
    o.motion.mul(o.direction, o.distance / o.length);
    o.velocity = makeVelocity(o.direction, a.speed);
    o.valid = true;
    o.size = o.mask = 0;
    return true;
}

// One immutable input per root. Object pointers are kept in the owner index only.
struct PositionPlan
{
    Input in{};
    Output out{};
    float actorDistance{};
    bool computed{};
};

struct PlanIndex
{
    const CCustomMonster* owner{};
    u32 index{};
};

static thread_local struct PositionFrame
{
    xr_vector<PositionPlan> plans;
    xr_vector<PlanIndex> slots;
    Fvector actor{};
    bool hasActor{};
    u32 frame{u32(-1)};
    u32 movement{}, reused{}, animation{}, distances{}, frames{};
} positionFrame;

static bool bufferedMovement()
{
    static const bool on = strstr(Core.Params, "-wcb_move") != nullptr;
    return on;
}

static thread_local world_commands::WorldCommandBuffer<u32> moveCommands;

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
// Replay actual query inputs against the frame-start snapshot. The serial cache
// remains authoritative. No object pointer survives a query or enters a task.
struct SphereRecord { Fsphere sphere; u16 id; };
struct QueryRecord
{
    Fvector point;
    float radius;
    u16 id;
    bool obstacle, first;
    xr_vector<u16> expected, found;
    u32 triangles{};
};
struct Replay
{
    xr_vector<SphereRecord> space;
    xr_vector<QueryRecord> queries;
    u32 frame{}, count{}, triangles{};
    float widest{};
    bool open{};
};
static thread_local Replay replay;
static thread_local struct ReplayStats
{
    u32 frames{}, spheres{}, moves{}, obstacles{}, sameMoves{}, sameObstacles{}, ordered{}, staticBoxes{};
    u64 capture{}, segments{}, compute{}, check{};
} costs;

static void snapshotSpace()
{
    auto& r = replay;
    r.open = true;
    r.frame = Device.dwFrame;
    r.count = 0;
    r.widest = 0.f;
    r.space.clear();
    auto& objects = Level().Objects;
    const auto count = objects.o_count();
    for (u32 i = 0; i < count; ++i)
    {
        auto* obj = objects.o_get_by_iterator(i);
        const auto& data = obj->GetSpatialData();
        if (!(data.type & STYPE_COLLIDEABLE) || !_valid(data.sphere.P) || !_valid(data.sphere.R))
            continue;
        r.widest = std::max(r.widest, data.sphere.R);
        r.space.push_back({data.sphere, obj->ID()});
    }
    std::sort(r.space.begin(), r.space.end(), [](const SphereRecord& a, const SphereRecord& b)
        { return a.sphere.P.x < b.sphere.P.x; });
    r.triangles = u32(Level().ObjectSpace.GetStaticModel()->get_tris_count());
    costs.spheres += u32(r.space.size());
}

void recordQuery(const Fvector& point, float radius, u16 id, bool obstacle, bool first,
    const xr_vector<IGameObject*>& result)
{
    auto& r = replay;
    if (!r.open || r.frame != Device.dwFrame)
        return;
    const auto start = xray::perf::Ticks();
    if (r.count == r.queries.size())
        r.queries.emplace_back();
    auto& q = r.queries[r.count++];
    q.point = point;
    q.radius = radius;
    q.id = id;
    q.obstacle = obstacle;
    q.first = first;
    q.expected.clear();
    for (auto* object : result)
        q.expected.push_back(object->ID());
    costs.check += xray::perf::Ticks() - start;
}

void finishShadow()
{
    auto& r = replay;
    if (!r.open)
        return;
    r.open = false;
    const auto* model = Level().ObjectSpace.GetStaticModel();
    if (r.frame != Device.dwFrame || r.triangles != model->get_tris_count())
        return;
    const auto start = xray::perf::Ticks();
    const auto* space = &r.space;
    auto* queries = r.queries.data();
    const float widest = r.widest;
    if (r.count)
        xr_parallel_for(TaskRange<u32>(0, r.count, 32), true, [=](const TaskRange<u32>& range)
        {
            ZoneScopedN("move_shadow/nearest");
            CDB::COLLIDER collider;
            for (u32 i = range.begin(); i < range.end(); ++i)
            {
                auto& q = queries[i];
                q.found.clear();
                Fsphere area;
                area.set(q.point, q.radius);
                const float extent = widest + q.radius;
                auto it = std::lower_bound(space->begin(), space->end(), q.point.x - extent,
                    [](const SphereRecord& item, float x) { return item.sphere.P.x < x; });
                for (; it != space->end() && it->sphere.P.x <= q.point.x + extent; ++it)
                    if (it->id != q.id && area.intersect(it->sphere))
                        q.found.push_back(it->id);
                q.triangles = 0;
                if (q.obstacle && q.radius > 0.f)
                {
                    collider.box_query(0, model, q.point, Fvector().set(q.radius, q.radius, q.radius));
                    q.triangles = u32(collider.r_count());
                }
            }
        });
    const auto check = xray::perf::Ticks();
    costs.compute += check - start;
    for (u32 i = 0; i < r.count; ++i)
    {
        auto& q = r.queries[i];
        costs.ordered += q.first ? (q.found.empty() == q.expected.empty() &&
            (q.found.empty() || q.found.front() == q.expected.front())) : q.found == q.expected;
        std::sort(q.found.begin(), q.found.end());
        std::sort(q.expected.begin(), q.expected.end());
        const bool sameSet = q.first ? q.found.empty() == q.expected.empty() : q.found == q.expected;
        ++(q.obstacle ? costs.obstacles : costs.moves);
        (q.obstacle ? costs.sameObstacles : costs.sameMoves) += sameSet;
        costs.staticBoxes += q.triangles != 0;
    }
    costs.check += xray::perf::Ticks() - check;
    if (++costs.frames == 32)
    {
        const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
        Msg("* [move_space] frames=%u spheres=%u moves=%u obstacles=%u same_moves=%u same_obstacles=%u ordered=%u "
            "static_boxes=%u capture_us=%.2f segments_us=%.2f replay_us=%.2f check_us=%.2f", costs.frames, costs.spheres,
            costs.moves, costs.obstacles, costs.sameMoves, costs.sameObstacles, costs.ordered, costs.staticBoxes,
            us(costs.capture), us(costs.segments), us(costs.compute), us(costs.check));
        costs = {};
    }
}
#endif

static bool positionEnabled()
{
    static const bool on = strstr(Core.Params, "-ucl_position") != nullptr;
    return (on || bufferedMovement() || moveShadow()) && !enabled();
}

void preparePositionAnimation(IGameObject* const* first, IGameObject* const* last)
{
    if (!positionEnabled() || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount())
        return;
    auto& frame = positionFrame;
    ZoneScopedN("ucl_position/prepare");
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    const auto startTick = moveShadow() ? xray::perf::Ticks() : 0;
    if (moveShadow())
        snapshotSpace();
#endif
    if (frame.slots.empty())
        frame.slots.resize(65536);
    for (const auto& plan : frame.plans)
        frame.slots[plan.in.id].owner = nullptr;
    frame.plans.clear();
    const bool buffered = bufferedMovement();
    if (buffered)
        moveCommands.begin();
    frame.frame = Device.dwFrame;
    const auto* actor = smart_cast<CActor*>(Level().CurrentEntity());
    frame.hasActor = actor != nullptr;
    if (actor)
        frame.actor = actor->Position();
    const u32 clockMs = Device.dwTimeGlobal;
    {
        ZoneScopedN("ucl_position/snapshot");
        for (auto it = first; it != last; ++it)
        {
            auto* obj = *it;
            if (buffered && obj->H_Parent())
                obj = obj->H_Root();
            if (obj->H_Parent() || !obj->cast_stalker())
                continue;
            auto* npc = living(obj);
            if (!npc || !npc->Local() || npc->ID() == u16(-1))
                continue;
            const u16 id = npc->ID();
            auto& slot = frame.slots[id];
            if (slot.owner)
                continue;
            slot = {npc, u32(frame.plans.size())};
            auto& plan = frame.plans.emplace_back();
            auto& a = plan.in;
            a.id = id;
            a.position = npc->Position();
            auto& m = npc->movement();
            const auto& path = m.detail().path();
            const u32 point = m.detail().curr_travel_point_index();
            if (path.size() < 2 || point >= path.size() - 1 || !(m.old_desirable_speed() > 0.f))
                continue;
            a.point = point;
            a.from = path[point].position;
            a.to = path[point + 1].position;
            a.last = point + 2 == path.size();
            a.speed = m.old_desirable_speed();
            const u32 cap = npc->ucl_lod_skipped_last_frame() ?
                std::max(100u, u32(npc_perf_ucl_lod_max_delta_ms)) : 100u;
            a.time = clockMs - std::min(cap, clockMs - npc->last_client_update_time());
        }
    }
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    const auto readyTick = moveShadow() ? xray::perf::Ticks() : 0;
    costs.capture += readyTick - startTick;
#endif
    const u32 n = u32(frame.plans.size());
    if (!n)
        return;
    const Fvector origin = frame.actor;
    const bool hasActor = frame.hasActor;
    auto* plans = frame.plans.data();
    auto* commands = buffered ? &moveCommands : nullptr;
    const auto* slots = frame.slots.data();
#ifdef XR_ARCHITECTURE_X64
    const u32 control = _mm_getcsr() & 0xffc0u;
#endif
    xr_parallel_for(TaskRange<u32>(0, n, 64), true, [=](const TaskRange<u32>& range)
    {
        ZoneScopedN("ucl_position/compute");
        ZoneValue(range.end() - range.begin());
#ifdef XR_ARCHITECTURE_X64
        if ((_mm_getcsr() & 0xffc0u) != control)
            return;
#endif
        for (u32 i = range.begin(); i < range.end(); ++i)
        {
            auto& plan = plans[i];
            if (hasActor)
                plan.actorDistance = plan.in.position.distance_to_sqr(origin);
            if (plan.in.speed > 0.f)
                computeSegment(plan.in, plan.out, clockMs);
            plan.computed = true;
            // Publish an index into the immutable frame array, not a copy of the physics output.
            const auto id = plan.in.id;
            if (commands && plan.out.valid && commands->reserve(id))
                commands->publish(id, slots[id].owner, i);
        }
    });
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (moveShadow())
        costs.segments += xray::perf::Ticks() - readyTick;
#endif
    if (++frame.frames == 32)
    {
        Msg("* [ucl_position] movement=%u reused=%u animation=%u distances=%u", frame.movement,
            frame.reused, frame.animation, frame.distances);
        frame.frames = frame.movement = frame.reused = frame.animation = frame.distances = 0;
    }
}

static const PositionPlan* currentPlan(const CCustomMonster& npc)
{
    auto& frame = positionFrame;
    if (frame.slots.empty())
        return nullptr;
    const auto& slot = frame.slots[npc.ID()];
    if (frame.frame != Device.dwFrame || slot.owner != &npc)
        return nullptr;
    const auto& plan = frame.plans[slot.index];
    return plan.computed && same(plan.in.position, npc.Position()) ? &plan : nullptr;
}

bool animationDistance(const CCustomMonster& npc, const Fvector& actor, float& distance)
{
    if (!positionEnabled() || moveShadow())
        return false;
    auto& frame = positionFrame;
    ++frame.animation;
    const auto* plan = currentPlan(npc);
    if (!plan || !frame.hasActor || !same(actor, frame.actor))
        return false;
    ++frame.distances;
    distance = plan->actorDistance;
    return true;
}

void compute(u32 group)
{
    ZoneScopedN("npc_motion/compute");
    const bool combined = world() && world_commands::StalkerUpdateJob::enabled();
    ZoneNamedN(stalkerBatch, "StalkerUpdateJob/Compute", combined);
#ifdef XR_ARCHITECTURE_X64
    if ((_mm_getcsr() & 0xffc0u) != fp)
        return;
#endif
    const u32 end = std::min(count, (group + 1) * batch);
    for (u32 i = group * batch; i < end; ++i)
    {
        const Input& a = jobs[i].in;
        Output& o = jobs[i].out;
        o.valid = false;
        const bool moving = (!world() || (soa() ? columns.speed[i] : a.speed)) && computeSegment(a, o, now);
        if (combined)
            world_commands::StalkerUpdateJob::publish(a.id, i, moving);
        if (!moving)
            continue;
        if (!sweep || !a.maySkip)
            continue;
        o.end.add(a.position, o.motion);
        // Hints only. Missing, truncated or changed pairs use the live path.
        const float reach = o.distance + 1.0f;
        auto it = std::lower_bound(byX, byX + count, a.position.x - reach,
            [](u16 index, float x) { return jobs[index].in.position.x < x; });
        for (; it != byX + count && o.size < 12; ++it)
        {
            const u32 j = *it;
            const auto& b = jobs[j].in;
            if (b.position.x > a.position.x + reach)
                break;
            if (i == j || _abs(b.position.x - a.position.x) > reach ||
                _abs(b.position.z - a.position.z) > reach)
                continue;
            if (crosses(a.position, o.end, b.position, b.position))
                o.mask |= u16(1u << o.size);
            o.nearby[o.size++] = u16(j);
        }
    }
    ready[group].store(true, std::memory_order_release);
}

static bool same(const Fvector& a, const Fvector& b)
{
    return std::memcmp(&a, &b, sizeof(Fvector)) == 0;
}

static const Output* resolve(u16 id, const Fvector& position, float speed, float delta, u32 point,
    const Fvector& from, const Fvector& to, bool last)
{
    ++stats.queries;
    if (!slot[id])
        return nullptr;
    const u32 index = slot[id] - 1;
    const auto& a = jobs[index].in;
    const auto& o = jobs[index].out;
    if (!ready[index / batch].load(std::memory_order_acquire))
        ++stats.late;
    else if (!o.valid)
        ++stats.unsupported;
    else if (a.point != point || a.last != last || a.speed != speed || o.delta != delta ||
        !same(a.position, position) || !same(a.from, from) || !same(a.to, to))
        ++stats.changed;
    else
    {
        if (world_commands::StalkerUpdateJob::enabled() &&
            !world_commands::StalkerUpdateJob::acceptMovement(id, index))
            return nullptr;
        ++stats.used;
        return &o;
    }
    return nullptr;
}

bool conflict(u16 id, const Fvector& start, const Fvector& end, IGameObject& other)
{
    if (!active || !sweep || other.getDestroy() || !other.cast_stalker() || !other.cast_entity_alive() ||
        !other.cast_entity_alive()->g_Alive())
        return false;
    ++tested;
    const auto& live = other.Position();
    const u16 peer = environment[other.ID()];
    const u16 own = slot[id];
    const Applied* prior = peer ? &applied[peer - 1] : nullptr;
    const bool moved = prior && prior->moved && same(prior->end, live);
    bool hit = false, cached = false;
    if (own && peer && !moved && ready[(own - 1) / batch].load(std::memory_order_acquire))
    {
        const auto& job = jobs[own - 1];
        const auto& o = job.out;
        if (o.valid && o.size && same(start, job.in.position) && same(end, o.end) &&
            same(live, jobs[peer - 1].in.position))
        {
            for (u16 k = 0; k < o.size; ++k)
                if (o.nearby[k] == peer - 1)
                {
                    hit = (o.mask & (1u << k)) != 0;
                    cached = true;
                    ++reused;
                    break;
                }
        }
    }
    if (!cached || verify())
    {
        const bool current = crosses(start, end, moved ? prior->start : live, live);
        if (cached && current != hit)
        {
            ++stats.errors;
            Msg("! [npc_motion] mismatch sweep id=%u", u32(id));
        }
        hit = current;
    }
    forced += hit;
    resolved += hit && moved;
    return hit;
}

// Called after the batch tasks have joined. Keep skipped NPCs for the next LOD tick.
void end()
{
    active = false;
    for (u32 i = 0; i < count; ++i)
    {
        const auto& a = jobs[i].in;
        if (!world() && slot[a.id] && next.size() < capacity && Device.dwFrame - a.frame < 3)
            next.push_back(a);
        if (sweep)
            environment[a.id] = 0;
        slot[a.id] = 0;
    }
    if (++stats.frames == 32)
    {
        if (soa())
        {
            Msg("* [npc_soa] rows=%u writes=%u errors=%u", count, columns.changes, columns.errors);
            Msg("* [npc_segments] writes=%u hits=%u", columns.segmentWrites, columns.segmentHits);
            columns.segmentWrites = columns.segmentHits = 0;
            columns.changes = 0;
        }
        Msg("* [npc_motion] verify=%u prepared=%u queries=%u late=%u changed=%u unsupported=%u used=%u errors=%u",
            u32(verify()), stats.prepared, stats.queries, stats.late, stats.changed, stats.unsupported, stats.used, stats.errors);
        if (sweep)
            Msg("* [npc_sweep] tested=%u reused=%u forced=%u prior=%u", tested, reused, forced, resolved);
        if (world())
        {
            const auto& w = worldStats;
            Msg("* [npc_world] frames=%u actors=%u plans=%u moving=%u pairs=%u limited=%u applied=%u",
                w.frames, w.actors, w.plans, w.moving, w.pairs, w.limited, w.applied);
            worldStats = {};
        }
        tested = reused = forced = resolved = 0;
        stats = {};
    }
}
} // namespace npc_motion

void CMovementManager::move_along_path(CPHMovementControl* movement_control, Fvector& dest_position, float time_delta)
{
    u8 branch = gb_none;
    npc_motion::Applied* actual = nullptr;
    if (npc_motion::active && npc_motion::sweep && object().cast_stalker())
    {
        const u16 index = npc_motion::environment[object().ID()];
        if (index)
        {
            actual = &npc_motion::applied[index - 1];
            actual->start = object().Position();
        }
    }
    move_along_path_body(movement_control, dest_position, time_delta, branch);
    m_step_collision = branch == gb_try_ok || branch == gb_physics;
    if (!m_step_collision)
        m_step_wait = 0.f;
    if (actual)
    {
        actual->end = dest_position;
        actual->moved = !npc_motion::same(actual->start, actual->end);
    }
    if (npc_motion::active && !npc_motion::world() && object().cast_stalker())
    {
        const u16 id = object().ID();
        npc_motion::slot[id] = 0;
        const u32 point = detail().m_current_travel_point;
        const auto& path = detail().path();
        if (branch != gb_none && branch != gb_idle && point < path.size() && point + 1 < path.size() &&
            old_desirable_speed() > 0.f && npc_motion::next.size() < npc_motion::capacity)
        {
            npc_motion::next.push_back({dest_position, path[point].position, path[point + 1].position,
                old_desirable_speed(), point, Device.dwTimeGlobal, Device.dwFrame, id, point + 2 == path.size(), m_try_skip_left != 0});
        }
    }
    UCL_PROFILE_SCOPE(Game, Ground);
    PERF_SCOPE(mv_ground); // 28-updatecl-main.md: movement/ground (ground_diag here, ground_snap in the body)
    ground_diag(movement_control, dest_position, branch);
}

void CMovementManager::move_along_path_body(
    CPHMovementControl* movement_control, Fvector& dest_position, float time_delta, u8& branch)
{
    START_PROFILE("Build Path/Move Along Path")

    VERIFY(movement_control);

    Fvector motion;
    dest_position = object().Position();
    Fvector path_start = dest_position;
    const float surface_offset = take_surface_route_offset(movement_control, path_start);

    float precision = 0.5f;

    // Stage 4 (TryPosition coherence): with both K = 0 nothing below touches its state - the old behaviour
    const bool try_skip_on = npc_perf_move_try_skip_frames > 0 || npc_perf_move_try_skip_frames_far > 0;

    // Если нет движения по пути
    if (!move_along_path())
    {
        UCL_PROFILE_SCOPE(Game, Idle);
        m_speed = 0.f;
        if (try_skip_on)
            try_position_skip_reset(); // the first frame of moving again is a full check

        DBG_PH_MOVE_CONDITIONS(if (ph_dbg_draw_mask.test(phDbgNeverUseAiPhMove)) {
            movement_control->SetPosition(dest_position);
            if (movement_control->CharacterExist())
                movement_control->DisableCharacter();
        })
        branch = gb_idle;
        if (movement_control->IsCharacterEnabled())
        {
            // Ф1: idle far NPCs still pay a full physics step via Calculate() while enabled - force them
            // out of m_objects the same way the moving kinematic branch does (except jump/impulse/etc.).
            // Only for an existing character: a destroyed one (a wounded stalker) still reads as enabled through
            // bNonInteractiveMode / bExernalImpulse - it takes the vanilla Calculate(), which handles that itself
            // (plans/optimization_mt/50u-disable-destroyed-character.md).
            bool force_kinematic =
                movement_control->CharacterExist() && should_force_far_kinematic(movement_control, dest_position);
            if (ucl_worker_active() && !force_kinematic)
            {
                // 28-plan.md S5 fixes (-ucl_workers 1): the safety net. ucl_worker_frame_safe() let this object on a
                // worker as the kinematic frame, but the serial decision here says otherwise (the character was woken
                // by a contact or an impulse after the gate, or the render stamp of the unseen rule flipped between
                // the parallel PreUpdateCL pass and the tile). ODE (Calculate) must not run on a worker: take the
                // kinematic branch and count it, verify reports the count
                ucl_worker_note_kick();
                force_kinematic = true;
            }
            if (force_kinematic)
            {
                movement_control->DisableCharacter();
                count_forced_kinematic();
                branch = gb_idle_kinematic;
            }
            else
            {
                UCL_PROFILE_SCOPE(Game, IdleCalc);
                PERF_SCOPE(mv_idle_calc); // 28-updatecl-main.md: the frame step of a standing NPC with its character on
                movement_control->Calculate(detail().path(), 0.f, detail().m_current_travel_point, precision);
                movement_control->GetPosition(dest_position);
                branch = gb_idle_physics;
            }
        }
        // Ground snap: a standing NPC with its character disabled is never moved at all - one left in the air
        // would hang there until it walks again
        bool idle_snapped;
        {
            UCL_PROFILE_SCOPE(Game, Ground);
            PERF_SCOPE(mv_ground);
            idle_snapped =
                !movement_control->IsCharacterEnabled() && ground_snap(movement_control, dest_position, time_delta);
        }
        if (idle_snapped)
        {
            movement_control->SetPosition(dest_position);
            PERF_INC(ai_npc_ground_snap_kinematic);
        }

        // проверка на хит
        apply_collision_hit(movement_control);
        //		Msg				("[%6d][%s] no move,
        // curr_tp=%d",Device.dwFrame,*object().cName(),detail().m_current_travel_point);
        return;
    }

    //. 	VERIFY2(movement_control->CharacterExist() || object().animation_movement_controlled() , "! Can not move -
    // physics movement shell does not exist. Try to move in wonded state?" );
    if (!movement_control->CharacterExist())
        return;

    if (time_delta < EPS)
        return;

    float desirable_speed = old_desirable_speed(); // желаемая скорость объекта
    float desirable_dist = desirable_speed * time_delta;
    // A neighbour can pin a walker to a tread below the AI waypoint.
    // Advance before resolving buffered motion so an old segment cannot be reused.
    const auto stepIndex = detail().m_current_travel_point;
    const auto& steps = detail().path();
    bool held = false;
    if (m_step_collision && desirable_dist > EPS && stepIndex < steps.size() && stepIndex + 1 < steps.size())
    {
        const auto& from = steps[stepIndex].position;
        const auto& to = steps[stepIndex + 1].position;
        const float gap = _abs(to.y - path_start.y);
        const float rise = to.y - from.y;
        held = gap > desirable_dist && gap <= npc_surface::continued_height_error &&
            path_start.distance_to_xz_sqr(to) <= .0025f &&
            !(_abs(rise) > npc_surface::ladder_rise && rise * rise > from.distance_to_xz_sqr(to));
    }
    if (!held || m_step_path != detail().time_path_built() || m_step_index != stepIndex)
        m_step_wait = 0.f;
    if (held)
    {
        m_step_path = detail().time_path_built();
        m_step_index = stepIndex;
        m_step_wait += time_delta;
        if (m_step_wait >= .25f)
        {
            m_step_wait = 0.f;
            on_travel_point_change(stepIndex);
            if (++detail().m_current_travel_point + 1 >= steps.size())
            {
                m_speed = 0.f;
                return;
            }
        }
    }
    float dist;

    // position_computation
    Fvector dir_to_target;
    float dist_to_target;
    u32 current_travel_point = detail().m_current_travel_point;
    const npc_motion::Output* prepared = nullptr;
    if (surface_offset == 0.f)
    {
        if (npc_motion::active && (npc_motion::world() || object().cast_stalker()))
        {
            const auto& path = detail().path();
            const u32 i = current_travel_point;
            if (i < path.size() && i + 1 < path.size())
                prepared = npc_motion::resolve(object().ID(), path_start, desirable_speed, time_delta,
                    i, path[i].position, path[i + 1].position, i + 2 == path.size());
        }
        if (npc_motion::positionEnabled() && object().cast_stalker())
        {
            ++npc_motion::positionFrame.movement;
            const auto* plan = npc_motion::currentPlan(object());
            if (plan && npc_motion::bufferedMovement())
            {
                u32 index;
                if (!npc_motion::moveCommands.take(object().ID(), &object(), index) ||
                    index != npc_motion::positionFrame.slots[object().ID()].index)
                    plan = nullptr;
            }
            if (plan && plan->out.valid)
            {
                const auto& a = plan->in;
                const auto& path = detail().path();
                const u32 i = current_travel_point;
                if (i == a.point && i < path.size() && i + 1 < path.size() &&
                    a.last == (i + 2 == path.size()) && a.speed == desirable_speed &&
                    time_delta == plan->out.delta && npc_motion::same(a.from, path[i].position) &&
                    npc_motion::same(a.to, path[i + 1].position))
                {
                    ++npc_motion::positionFrame.reused;
                    prepared = &plan->out;
                }
            }
        }
    }
    const bool apply = prepared && !npc_motion::verify();
    if (apply)
    {
        dest_position = path_start;
        dist = prepared->distance;
        dist_to_target = prepared->length;
        dir_to_target = prepared->direction;
    }
    else
    {
        UCL_PROFILE_SCOPE(Game, PathPosition);
        PERF_SCOPE(mv_path_position); // 28-updatecl-main.md: movement/path_position
        dest_position = path_position(old_desirable_speed(), path_start, time_delta, current_travel_point,
            dist, dist_to_target, dir_to_target);
        if (prepared && (current_travel_point != detail().m_current_travel_point ||
            !npc_motion::same(dest_position, path_start) || dist != prepared->distance ||
            dist_to_target != prepared->length || !npc_motion::same(dir_to_target, prepared->direction)))
        {
            ++npc_motion::stats.errors;
            Msg("! [npc_motion] mismatch path id=%u", u32(object().ID()));
        }
    }

    // Lain: added steering behaviour
    // 	Fvector target;
    // 	target.add(dest_position, dir_to_target);
    // 	Fvector steer_offs = m_steer_manager->calc_acceleration();
    // 	steer_offs.mul(time_delta*10.f);
    // 	target.add(steer_offs);
    // 	dir_to_target.sub(target, dest_position);
    // 	dist_to_target = dir_to_target.magnitude();
    // 	Fvector steer_offs = m_steer_manager->calc_acceleration();
    // 	steer_offs.mul(time_delta*1000.f);
    // 	movement_control->AddControlVel(steer_offs);

    if (dist_to_target < EPS_L)
    {
        if (detail().m_current_travel_point != current_travel_point)
            on_travel_point_change(detail().m_current_travel_point);
        detail().m_current_travel_point = current_travel_point;
#pragma todo("Dima to ? : is this correct?")
        if (current_travel_point + 1 < detail().path().size())
            detail().m_current_travel_point = current_travel_point + 1;
        else
            detail().m_current_travel_point = detail().path().size() - 1;
        m_speed = 0.f;
        // Msg				("[%6d][%s] strange exit,
        // curr_tp=%d",Device.dwFrame,*object().cName(),detail().m_current_travel_point);
        return;
    }
    //	Msg					("[%6d][%s] curr_tp=%d",Device.dwFrame,*object().cName(),detail().m_current_travel_point);

    VERIFY(dist >= 0.f);
    VERIFY(dist_to_target >= 0.f);
    //	VERIFY				(dist <= dist_to_target);
    const bool contested = apply && npc_motion::world() && prepared->blocked;
    const bool slow = contested && prepared->yield && !movement_control->PhysicsOnlyMode() &&
        !movement_control->bExernalImpulse && !movement_control->ForcedPhysicsControl() &&
        !movement_control->JumpState() && !movement_control->IsLosingControl() && !movement_control->PHCapture();
    if (apply)
    {
        motion = prepared->motion;
        if (slow)
        {
            ++npc_motion::worldStats.applied;
            motion.mul(0.5f);
            desirable_speed *= 0.5f;
            desirable_dist = dist = prepared->distance * 0.5f;
        }
    }
    else
        motion.mul(dir_to_target, dist / dist_to_target);

    // Физика устанавливает новую позицию
    // получить физ. объекты в радиусе
    const bool large_time_step = time_delta > kMaxPhysicsStepSec;
    m_nearest_objects.clear();
    Fvector neighbor_probe = dest_position;
    if (large_time_step)
        neighbor_probe.add(motion);
    neighbor_probe.y += surface_offset;
    const bool forced_serial = should_force_far_kinematic(movement_control, neighbor_probe);
    bool forced_kinematic = forced_serial;
    if (ucl_worker_active() && !forced_kinematic)
    {
        // 28-plan.md S5 fixes (-ucl_workers 1): the safety net of the worker movement gate. The gate
        // (ucl_worker_frame_safe) let this object on a worker as the kinematic frame, but the serial decision at the
        // moved destination says otherwise (the character was woken by a contact or an impulse after the gate, the
        // render stamp of the unseen rule flipped, the frame outran the margin). The nearest query and TryPosition
        // are main's: take the kinematic branch and count it, verify reports the count
        ucl_worker_note_kick();
        forced_kinematic = true;
    }
    if (!forced_kinematic)
    {
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::MovementNearestQuery);
        UCL_PROFILE_SCOPE(Game, Nearest);
        PERF_SCOPE(mv_nearest); // 26-framemove-game-next.md, M3: movement/*
        const float base_radius =
            DISTANCE_PHISICS_ENABLE_CHARACTERS + (movement_control->IsCharacterEnabled() ? 0.5f : 0.f);
        // With no skip budget try_position_skip returns before inspecting any bodies.
        // Keep the full list for contact diagnostics and every potential skip decision.
        const bool first_only = (!try_skip_on || !m_try_skip_left) && !npc_cpp_profile::enabled();
        if (large_time_step)
        {
            // Swept sphere covering the entire path arc [path_start .. neighbor_probe]: by triangle inequality,
            // every point on a curve of arc length <= desirable_dist lies within 0.5 * max(chord, desirable_dist)
            // of the chord midpoint.
            Fvector start_probe = path_start;
            start_probe.y += surface_offset;
            Fvector sweep_center;
            sweep_center.add(start_probe, neighbor_probe).mul(0.5f);
            const float sweep_radius =
                base_radius + 0.5f * _max(start_probe.distance_to(neighbor_probe), desirable_dist);
            Level().ObjectSpace.GetNearestImpl(m_nearest_objects, sweep_center, sweep_radius, &object(),
                first_only, nullptr, CObjectSpace::NearestSource::Movement);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
            if (npc_motion::moveShadow())
                npc_motion::recordQuery(sweep_center, sweep_radius, object().ID(), false, first_only, m_nearest_objects);
#endif
        }
        else
        {
            Level().ObjectSpace.GetNearestImpl(m_nearest_objects, neighbor_probe, base_radius, &object(),
                first_only, nullptr, CObjectSpace::NearestSource::Movement);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
            if (npc_motion::moveShadow())
                npc_motion::recordQuery(neighbor_probe, base_radius, object().ID(), false, first_only, m_nearest_objects);
#endif
        }
    }
    else
    {
        // Ф1: skip the neighbor query entirely - m_nearest_objects stays empty, which already routes into
        // the existing kinematic branch below (SetPosition+DisableCharacter), same code path the engine
        // already takes whenever no dynamic physics object is nearby. Ф3: or unseen, see unseen_kinematic().
        count_forced_kinematic();
    }

    float real_motion = motion.magnitude() + desirable_dist - dist;
    const bool substep_physics = large_time_step && !forced_kinematic && !m_nearest_objects.empty() &&
        DBG_PH_MOVE_CONDITIONS(
            !ph_dbg_draw_mask.test(phDbgAlwaysUseAiPhMove) && !ph_dbg_draw_mask.test(phDbgNeverUseAiPhMove) &&) true;

    if (substep_physics)
    {
        // Large-delta NPC with nearby dynamic physics objects (e.g. after a LOD skip or scheduled wake):
        // sub-step along detail().path() in <= 0.10 s chunks so CPHAICharacter::TryPosition never
        // cuts corners or approaches its 15*FootRadius tunneling limit, and a collision stops cleanly at the contact
        // waypoint before calling Calculate().
        if (try_skip_on)
            try_position_skip_reset();

        const u32 substeps = compute_physics_substeps(time_delta);
        const float step_dt = time_delta / float(substeps);
        static const bool verify_steps = strstr(Core.Params, "-nav_verify") != nullptr;
        u32 attempted = 0;
        const auto report_steps = [&]
        {
            if (!verify_steps)
                return;
            static std::atomic<u32> reports{0};
            if (reports.fetch_add(1, std::memory_order_relaxed) < 12)
                Msg("~ [nav] npc=%u dt=%.1f ms steps=%u/%u attempted_dt=%.1f ms",
                    u32(object().ID()), time_delta * 1000.f, attempted, substeps, attempted * step_dt * 1000.f);
        };
        Fvector step_pos = path_start;
        dest_position = object().Position();
        float step_surface_offset = surface_offset;
        float total_real_motion = 0.f;
        bool any_ground_snapped = false;
        bool collided = false;

        for (u32 step = 0; step < substeps; ++step)
        {
            u32 step_travel_point = detail().m_current_travel_point;
            if (step_travel_point + 1 >= detail().path().size())
                break;

            Fvector step_dir_to_target;
            float step_dist = 0.f;
            float step_dist_to_target = 0.f;
            Fvector step_dest;
            {
                UCL_PROFILE_SCOPE(Game, PathPosition);
                PERF_SCOPE(mv_path_position);
                step_dest = path_position(desirable_speed, step_pos, step_dt, step_travel_point,
                    step_dist, step_dist_to_target, step_dir_to_target);
            }

            if (step_dist_to_target < EPS_L)
            {
                report_steps();
                if (detail().m_current_travel_point != step_travel_point)
                    on_travel_point_change(detail().m_current_travel_point);
                if (step_travel_point + 1 < detail().path().size())
                    detail().m_current_travel_point = step_travel_point + 1;
                else
                    detail().m_current_travel_point = detail().path().size() - 1;
                m_speed = 0.f;
                return;
            }

            VERIFY(step_dist >= 0.f);
            VERIFY(step_dist_to_target >= 0.f);
            Fvector step_motion;
            step_motion.mul(step_dir_to_target, step_dist / step_dist_to_target);
            step_dest.add(step_motion);

            const float step_path_y = step_dest.y;
            bool step_surface_adjusted = false;
            bool step_snapped;
            {
                UCL_PROFILE_SCOPE(Game, Ground);
                PERF_SCOPE(mv_ground);
                step_snapped = ground_snap(
                    movement_control, step_dest, step_dt, step_surface_offset, &step_surface_adjusted);
            }
            any_ground_snapped = any_ground_snapped || step_snapped;

            const Fvector step_velocity = npc_motion::makeVelocity(step_dir_to_target, desirable_speed);

            if (!movement_control->PhysicsOnlyMode())
                movement_control->SetCharacterVelocity(step_velocity);

            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::MovementCollisionMove);
            UCL_PROFILE_SCOPE(Game, Collision);
            PERF_SCOPE(mv_collision_move);

            ++attempted;
            if (!movement_control->TryPosition(step_dest))
            {
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::MovementTryPositionFail);
                UCL_PROFILE_SCOPE(Game, Failed);
                PERF_SCOPE(mv_try_fail);
                branch = gb_physics;
                if (try_skip_on)
                    try_position_skip_result(false);
                movement_control->GetPosition(dest_position);
                movement_control->Calculate(
                    detail().path(), desirable_speed, detail().m_current_travel_point, precision);
                apply_collision_hit(movement_control);
                movement_control->GetPosition(dest_position);
                collided = true;
                break;
            }

            if (detail().m_current_travel_point != step_travel_point)
                on_travel_point_change(detail().m_current_travel_point);
            detail().m_current_travel_point = step_travel_point;
            movement_control->b_exect_position = true;
            branch = gb_try_ok;
            movement_control->GetPosition(dest_position);
            total_real_motion += step_motion.magnitude() + desirable_speed * step_dt - step_dist;
            step_pos = dest_position;
            if (step_surface_adjusted)
            {
                step_surface_offset = dest_position.y - step_path_y;
                step_pos.y = step_path_y;
            }
            else
            {
                step_surface_offset = 0.f;
            }

            if (detail().completed(dest_position, true))
                break;
        }

        report_steps();
        if (!collided && any_ground_snapped)
            PERF_INC(ai_npc_ground_snap_try);

        real_motion = total_real_motion;
    }
    else
    {
        if (detail().m_current_travel_point != current_travel_point)
            on_travel_point_change(detail().m_current_travel_point);
        detail().m_current_travel_point = current_travel_point;

        // установить позицию
        dest_position.add(motion);

        // Ground snap: every branch below but a failed TryPosition moves the NPC to this point without gravity
        const float path_y = dest_position.y;
        bool surface_adjusted = false;
        bool ground_snapped;
        {
            UCL_PROFILE_SCOPE(Game, Ground);
            PERF_SCOPE(mv_ground);
            ground_snapped = ground_snap(movement_control, dest_position, time_delta, surface_offset, &surface_adjusted);
        }

        Fvector velocity = apply ? prepared->velocity : npc_motion::makeVelocity(dir_to_target, desirable_speed);
        if (slow)
            velocity.mul(0.5f);
        if (prepared && !apply && (!npc_motion::same(motion, prepared->motion) ||
            !npc_motion::same(velocity, prepared->velocity)))
        {
            ++npc_motion::stats.errors;
            Msg("! [npc_motion] mismatch motion id=%u", u32(object().ID()));
        }

        if (!movement_control->PhysicsOnlyMode())
            movement_control->SetCharacterVelocity(velocity);

        // -npc_cpp_profile only (stage 0 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md): does a
        // neighbour with a body reach the destination this frame? Living ones: two character capsules (~0.4 m each);
        // bodies with a physics shell: their bounding sphere. A margin on top: the estimate errs to "contact"
        if (!m_nearest_objects.empty() && npc_cpp_profile::enabled())
        {
            constexpr float self_radius = 0.4f;
            constexpr float margin = 0.2f;
            const float reach_motion = motion.magnitude();
            for (IGameObject* neighbour : m_nearest_objects)
            {
                CEntityAlive* alive = smart_cast<CEntityAlive*>(neighbour);
                CPhysicsShellHolder* holder = smart_cast<CPhysicsShellHolder*>(neighbour);
                const bool character = alive && alive->g_Alive();
                if (!character && !(holder && holder->PPhysicsShell()))
                    continue;
                const float reach = self_radius + (character ? 0.4f : neighbour->Radius()) + reach_motion + margin;
                const float dx = neighbour->Position().x - dest_position.x;
                const float dz = neighbour->Position().z - dest_position.z;
                if (dx * dx + dz * dz < reach * reach)
                {
                    npc_cpp_profile::count(ENpcCppProfileStage::MovementNearestCloseContact);
                    break;
                }
            }
        }

        // Stage 4: a frame inside the TryPosition budget of this NPC moves it the way the "no neighbours" branch
        // below does - the same state a successful TryPosition leaves (see try_position_skip for why that is safe)
        if (!contested && try_skip_on && DBG_PH_MOVE_CONDITIONS(!ph_dbg_draw_mask.test(phDbgAlwaysUseAiPhMove) &&)
            !m_nearest_objects.empty() && try_position_skip(movement_control, dest_position, motion.magnitude()))
        {
            movement_control->SetPosition(dest_position);
            movement_control->DisableCharacter();
            movement_control->b_exect_position = true;
            branch = gb_try_skip;
            PERF_INC(mv_try_skip);
            if (ground_snapped)
                PERF_INC(ai_npc_ground_snap_kinematic);
        }
        else if (DBG_PH_MOVE_CONDITIONS(ph_dbg_draw_mask.test(phDbgNeverUseAiPhMove) ||
                !ph_dbg_draw_mask.test(phDbgAlwaysUseAiPhMove) &&) !(m_nearest_objects.empty()))
        { //  физ. объект
            // calls = the frames a physical object was near: the share of the query that pays off
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::MovementCollisionMove);
            UCL_PROFILE_SCOPE(Game, Collision);
            PERF_SCOPE(mv_collision_move); // TryPosition, and Calculate when it fails (movement/try_fail)

            if (DBG_PH_MOVE_CONDITIONS(!ph_dbg_draw_mask.test(phDbgNeverUseAiPhMove) &&) !movement_control->TryPosition(
                    dest_position))
            {
                NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::MovementTryPositionFail);
                UCL_PROFILE_SCOPE(Game, Failed);
                PERF_SCOPE(mv_try_fail);
                branch = gb_physics;
                if (try_skip_on)
                    try_position_skip_result(false);
                movement_control->GetPosition(dest_position);
                movement_control->Calculate(detail().path(), desirable_speed, detail().m_current_travel_point, precision);

                // проверка на хит
                apply_collision_hit(movement_control);
            }
            else
            {
                DBG_PH_MOVE_CONDITIONS(if (ph_dbg_draw_mask.test(phDbgNeverUseAiPhMove)) {
                    movement_control->SetPosition(dest_position);
                    movement_control->DisableCharacter();
                })
                movement_control->b_exect_position = true;
                branch = gb_try_ok;
                if (ground_snapped)
                    PERF_INC(ai_npc_ground_snap_try);
                if (try_skip_on)
                    try_position_skip_result(true);
            }
            movement_control->GetPosition(dest_position);
        }
        else
        {
            NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::MovementKinematic);
            UCL_PROFILE_SCOPE(Game, Kinematic);
            PERF_SCOPE(mv_kinematic); // 28-updatecl-main.md: the branch without neighbours (SetPosition, DisableCharacter)
            if (try_skip_on)
                try_position_skip_reset(); // no neighbours: the next frame with some is a full check
            // DBG_PH_MOVE_CONDITIONS(
            // if(ph_dbg_draw_mask.test(phDbgNeverUseAiPhMove)){movement_control->SetPosition(dest_position);movement_control->DisableCharacter();})
            movement_control->SetPosition(dest_position);
            movement_control->DisableCharacter();
            movement_control->b_exect_position = true;
            branch = forced_kinematic ? gb_kinematic_forced : gb_kinematic_free;
            if (ground_snapped)
                PERF_INC(ai_npc_ground_snap_kinematic);
        }
        if (surface_adjusted && ground_branch_kind(branch) == 0)
            m_surface_route = {dest_position, path_y, detail().time_path_built(), current_travel_point, true};
    }

    /*
    } else { // есть физ. объекты

        movement_control->Calculate				(detail().path(), desirable_speed, detail().m_current_travel_point,
    precision);
        movement_control->GetPosition			(dest_position);

        // проверка на хит
        apply_collision_hit						(movement_control);
    }
        */

    // установить скорость
    float real_speed = real_motion / time_delta;

    m_speed = 0.5f * desirable_speed + 0.5f * real_speed;

    // Физика устанавливает позицию в соответствии с нулевой скоростью
    if (detail().completed(dest_position, true))
    {
        if (!movement_control->PhysicsOnlyMode())
        {
            Fvector velocity = {0.f, 0.f, 0.f};
            movement_control->SetVelocity(velocity);
            m_speed = 0.f;
        }
    }
    STOP_PROFILE
}

// 28-plan.md S4 (-ucl_workers 1): the read-only gate of the UpdateCL worker path. Every branch that would touch ODE
// (Calculate, TryPosition), the spatial DB (GetNearest) or game events (Hit) is refused: the object stays the owner's.
bool CMovementManager::ucl_worker_frame_safe()
{
    if (npc_motion::active || npc_motion::positionEnabled())
        return false;
    // update_path() runs when !actual() or when the path is not verified / completed (see on_frame()). An idle stalker
    // without a path (ePathTypeNoPath) sits in ePathStateDummy: its update_path() only resets its own path managers
    // and returns (no search, no builder).
    const bool no_path_build =
        (actual() && (m_path_state == ePathStatePathVerification || m_path_state == ePathStatePathCompleted)) ||
        (m_path_state == ePathStateDummy && m_path_type == MovementManager::ePathTypeNoPath);
    if (enabled() && !no_path_build)
        return false; // update_path() would run: path builders, level graph searches, seqParallel
    CPHMovementControl* const movement_control = object().character_physics_support()->movement();
    if (!movement_control || !movement_control->CharacterExist())
        return false;
    if (!fsimilar(0.f, movement_control->gcontact_HealthLost))
        return false; // apply_collision_hit() would call Hit() on the worker
    const bool forced = ucl_worker_forced_kinematic(object().Position(), Level().CurrentEntity());
    if (!move_along_path())
    {
        // the idle branch: with an enabled character and without the far/unseen rule move_along_path_body runs Calculate()
        return !movement_control->IsCharacterEnabled() || forced;
    }
    // the moving branch: only the kinematic one (should_force_far_kinematic() true): no nearest query, no TryPosition
    return forced;
}

bool CMovementManager::ucl_worker_forced_kinematic(const Fvector& position, const IGameObject* current_entity) const
{
    const CActor* const actor = smart_cast<const CActor*>(current_entity);
    if (!actor)
        return false;
    // 28-plan.md S5 fixes: the gate must be conservative against the serial decision at the destination, not at the
    // object's current position. move_along_path_body() calls should_force_far_kinematic() with the destination that
    // path_position() has already moved along the path by up to old_desirable_speed() * time_delta - on a long frame
    // that is metres, not the fixed 3 m of the first version. The margin is therefore the whole step of this frame plus
    // the old 3 m; the delta is the one the body will use (client_update_fdelta(); Device.fTimeDelta as well in case
    // the frame is longer than the clamp). The other inputs of should_force_far_kinematic() - the latches, the safety
    // exclusions, the render stamp of the unseen rule - cannot be predicted here; the body has a safety net for them
    // (ucl_worker_note_kick), which verify reports.
    const float step = old_desirable_speed() * _max(Device.fTimeDelta, object().client_update_fdelta());
    const float margin = 3.f + _max(0.f, step);
    const float dist_sq = position.distance_to_sqr(actor->Position());
    if (ph_npc_kinematic_far_dist > 0.f)
    {
        const float engage = ph_npc_kinematic_far_dist;
        const float release = _max(0.f, engage - ph_npc_kinematic_far_hyst);
        const float threshold = (m_kinematic_far_forced ? release : engage) + margin;
        if (dist_sq > threshold * threshold)
            return true;
    }
    const float engage = ph_npc_kinematic_unseen_dist;
    if (engage > 0.f)
    {
        const float release = _max(0.f, engage - 5.f);
        const float threshold = (m_kinematic_unseen_band ? release : engage) + margin;
        if (dist_sq > threshold * threshold && !Device.m_SecondViewport.IsSVPActive() &&
            !object().rendered_in_main_pass(10))
        {
            const CEntityAlive* const enemy = object().memory().enemy().selected();
            if (!enemy || static_cast<const IGameObject*>(enemy) != actor)
                return true;
        }
    }
    return false;
}
