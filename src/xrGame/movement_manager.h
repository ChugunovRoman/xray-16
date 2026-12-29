////////////////////////////////////////////////////////////////////////////
//	Module 		: movement_manager.h
//	Created 	: 02.10.2001
//  Modified 	: 12.11.2003
//	Author		: Dmitriy Iassenev
//	Description : Movement manager
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "ai_monster_space.h"
#include "xrAICore/Navigation/graph_engine_space.h"
#include "xrAICore/Navigation/game_graph_space.h"
#include "Common/Noncopyable.hpp"

class IGameObject;
class CSE_Abstract;

namespace MovementManager
{
enum EPathType : u32;
};

namespace DetailPathManager
{
enum EDetailPathType : u32;
};

template <typename _Graph, typename _VertexEvaluator, typename _vertex_id_type>
class CBaseLocationSelector;

template <typename _VertexEvaluator, typename _vertex_id_type, typename _index_type>
class CBaseGamePathManager;

template <typename _VertexEvaluator, typename _vertex_id_type, typename _index_type>
class CBaseLevelPathManager;

template <typename _dist_type, typename _index_type, typename _iteration_type>
struct SVertexType;

template <typename _dist_type, typename _index_type, typename _iteration_type>
struct SBaseParameters;

template <typename _dist_type, typename _index_type, typename _iteration_type>
struct SGameVertex;

class CEnemyLocationPredictor;
class CPatrolPathManager;
class CDetailPathManager;
class CPHMovementControl;
class CGameGraph;
class CLevelGraph;
class CRestrictedObject;
class CLocationManager;
class CCustomMonster;

namespace steering_behaviour
{
class manager;
}

namespace DetailPathManager
{
struct STravelPathPoint;
};

class CLevelPathBuilder;
class CDetailPathBuilder;

class CMovementManager
{
private:
    friend class CLevelPathBuilder;
    friend class CDetailPathBuilder;

protected:
    typedef MonsterSpace::SBoneRotation CBoneRotation;
    typedef MovementManager::EPathType EPathType;
    typedef DetailPathManager::STravelPathPoint CTravelPathPoint;
    typedef GraphEngineSpace::CBaseParameters CBaseParameters;
    typedef GraphEngineSpace::CGameVertexParams CGameVertexParams;

    typedef CBaseLocationSelector<CGameGraph, SGameVertex<float, u32, u32>, u32> CGameLocationSelector;

    using CGamePathManager  = CBaseGamePathManager<SGameVertex<float, u32, u32>, u32, u32>;
    using CLevelPathManager = CBaseLevelPathManager<SBaseParameters<float, u32, u32>, u32, u32>;

private:
    enum EPathState
    {
        ePathStateSelectGameVertex = u32(0),
        ePathStateBuildGamePath,
        ePathStateContinueGamePath,

        ePathStateSelectPatrolPoint,

        ePathStateBuildLevelPath,
        ePathStateContinueLevelPath,

        ePathStateBuildDetailPath,

        ePathStatePathVerification,

        ePathStatePathCompleted,

        ePathStateTeleport,

        ePathStateDummy = u32(-1),
    };

protected:
    typedef xr_vector<IGameObject*> NEAREST_OBJECTS;

protected:
    NEAREST_OBJECTS m_nearest_objects;
    // Ф1 (PHYSICS_ACTIVE_SET_PLAN, far-NPC kinematic): hysteresis state for should_force_far_kinematic() -
    // engage beyond ph_npc_kinematic_far_dist, release only once back under (dist - ph_npc_kinematic_far_hyst).
    // Transient, not saved: safely starts false, next tick recomputes correctly from actual distance.
    bool m_kinematic_far_forced = false;
    // Ф3 (plans/optimization_mt/21-physics-step.md, ph_npc_kinematic_unseen_dist): the latch of the "far enough and
    // unseen" rule (engage beyond ph_npc_kinematic_unseen_dist, release under it minus a band), and whether the last
    // true of should_force_far_kinematic() came from that rule (physics/npc_kinematic_unseen_forced). Transient.
    bool m_kinematic_unseen_band = false;
    bool m_kinematic_by_unseen = false;
    // Stage 4 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md (TryPosition coherence, cvars
    // npc_perf_move_try_skip_*): the per-NPC state of try_position_skip(). Transient, not saved: a fresh NPC starts
    // with no budget and no streak, so its first frames with neighbours are full checks.
    u32 m_try_skip_frame = 0; // Device.dwFrame of the last skip decision (a gap = the NPC did not move meanwhile)
    float m_try_skip_dist = 0.f; // path walked since the last TryPosition by the skipped frames
    u8 m_try_skip_left = 0; // frames that may still skip TryPosition before the next full check
    u8 m_try_skip_streak = 0; // successful TryPosition calls in a row (the hysteresis after a failure)
    u8 m_try_skip_k = 0; // K of this NPC as of the last decision (refills m_try_skip_left on a success)
    bool m_try_skip_after_skip = false; // the frame before the next check skipped TryPosition
    // held_at_travel_point(): the previous update moved the NPC with collisions (TryPosition, physics); how long he has
    // been held under or over the next point of the path
    bool m_moved_with_collisions = false;
    float m_held_at_point_time = 0.f;
    // Live NPCs left high in the air (plans/optimization_mt/21-physics-step.md, 2026-10-15; ground snap): the
    // diagnostics state of ground_diag() - the height above the AI floor at the previous update, how that update moved
    // the NPC (a ground_branch value, movement_manager_physic.cpp), the latch of "higher than 3 m" and the updates spent
    // in the air (above 0.5 m) by kind since the NPC last stood on the floor. Transient, not saved.
    float m_ground_prev_height = 0.f;
    u32 m_ground_prev_frame = 0;
    u8 m_ground_prev_branch = 0;
    bool m_ground_prev_valid = false;
    bool m_ground_high = false;
    u16 m_ground_air_updates[4] = {}; // kinematic, TryPosition, physics, other
    // ground_snap(): the NPC is being lowered to the floor - keep on until it is there, not just under the threshold
    bool m_ground_snapping = false;
    // ground_snap(): the NPC was on a ladder link of its route above the floor (ground_route_y) at this position.
    // If it stops there it is left in place, as long as it stays at that position. Transient, not saved.
    bool m_ground_ladder_hold = false;
    Fvector m_ground_ladder_position = {0.f, 0.f, 0.f};
    // Short static-support probe. Transient and local to this NPC; no shared collider or saved height.
    u32 m_surface_query_at = 0;
    u32 m_surface_vertex = u32(-1);
    Fvector m_surface_query_position = {0.f, 0.f, 0.f};
    float m_surface_ai_y = 0.f;
    bool m_surface_valid = false;
    bool m_surface_queried = false;
    Fvector m_surface_triangle[3] = {};
    // A surface-corrected SetPosition must not feed the same height error back into the next path step.
    struct
    {
        Fvector applied_position = {};
        float path_y = 0.f;
        u32 path_built_at = 0;
        u32 travel_point = 0;
        bool valid = false;
    } m_surface_route;

protected:
    float m_speed;

public:
    CBoneRotation m_body;

protected:
    bool m_path_actuality;

private:
    EPathState m_path_state;
    EPathType m_path_type;
    bool m_enabled;
    Fvector m_on_disable_object_position;
    float m_old_desirable_speed;
    bool m_extrapolate_path;
    bool m_build_at_once;
    bool m_wait_for_distributed_computation;
    // 33-level-path.md (plans/optimization_mt), M: who set the current level destination (a level_dest_source value),
    // for the [path-spike] line only. set_level_dest_vertex() makes it "engine" when the vertex changes, the Lua method
    // set_dest_level_vertex_id and the plugin API call npc_set_dest_level_vertex mark it after that. Transient.
    u8 m_level_dest_source = 0;
    // 50y (plans/optimization_mt/50y-invalid-dest-level-vertex.md): the game path gave the level path a game vertex of
    // another level, reported once per object (process_game_path, reset_foreign_game_path)
    bool m_foreign_game_path_reported = false;

public:
    enum level_dest_source : u8
    {
        level_dest_engine = 0,
        level_dest_lua = 1, // CScriptGameObject::set_dest_level_vertex_id (script_game_object3.cpp)
        level_dest_plugin = 2, // gw_npc / Plugin API npc_set_dest_level_vertex (addon_api_npc_control.cpp)
    };
    void set_level_dest_source(u8 source) { m_level_dest_source = source; }
    u8 level_dest_source() const { return m_level_dest_source; }

public:
    CGameVertexParams* m_base_game_selector;
    CBaseParameters* m_base_level_selector;
    CGameLocationSelector* m_game_location_selector;
    CGamePathManager* m_game_path_manager;
    CLevelPathManager* m_level_path_manager;
    CDetailPathManager* m_detail_path_manager;
    CPatrolPathManager* m_patrol_path_manager;
    CRestrictedObject* m_restricted_object;
    CLocationManager* m_location_manager;
    CLevelPathBuilder* m_level_path_builder;
    CDetailPathBuilder* m_detail_path_builder;
    CCustomMonster* m_object;

private:
    void process_game_path();
    void reset_foreign_game_path(u32 game_vertex_id, u32 dest_level_vertex_id); // 50y
    void process_level_path();
    bool rebase_level_path_to_current_vertex();
    void process_patrol_path();
#ifdef USE_FREE_IN_RESTRICTIONS
    void verify_detail_path();
#endif // USE_FREE_IN_RESTRICTIONS
    void apply_collision_hit(CPHMovementControl* movement_control);
    // Ф1 (PHYSICS_ACTIVE_SET_PLAN, far-NPC kinematic): true if this NPC is far enough from the actor (with
    // hysteresis via m_kinematic_far_forced) to skip GetNearest()/TryPosition() entirely this tick and fall
    // straight into move_along_path's existing kinematic (SetPosition+DisableCharacter) branch. See
    // movement_manager_physic.cpp for the full rationale and the bypass conditions.
    bool should_force_far_kinematic(CPHMovementControl* movement_control, const Fvector& dest_position);
    // Ф3 (always on): the second rule of should_force_far_kinematic() - farther than
    // ph_npc_kinematic_unseen_dist from the actor and not drawn in the main pass for a while; updates
    // m_kinematic_unseen_band. dist_sq: squared distance from the destination to the actor.
    bool unseen_kinematic(float dist_sq, const IGameObject* actor);
    // the kinematic branch of move_along_path taken on should_force_far_kinematic(): count it by the rule
    void count_forced_kinematic() const;
    // Stage 4 (TryPosition coherence): true if this frame may move the NPC kinematically instead of paying
    // TryPosition although it has neighbours; try_position_skip_result() feeds the outcome of each real
    // TryPosition back. Called only while npc_perf_move_try_skip_frames or _far is non-zero. See
    // movement_manager_physic.cpp for the rules and the reasoning.
    bool try_position_skip(CPHMovementControl* movement_control, const Fvector& dest_position, float motion);
    void try_position_skip_result(bool success);
    void try_position_skip_reset();
    // Live NPCs left high in the air (ground snap, see movement_manager_physic.cpp): the body of
    // move_along_path() that also reports how it moved the NPC (branch), the AI floor under a position, the lowering
    // of a kinematic destination that hangs above it, and the lift diagnostics.
    void move_along_path_body(CPHMovementControl* movement_control, Fvector& dest_position, float time_delta, u8& branch);
    bool ground_floor_y(const Fvector& position, float refine_above, float& floor_y) const;
    bool ground_route_y(const Fvector& position, float& route_y, bool& ladder) const;
    bool ground_snap(CPHMovementControl* movement_control, Fvector& dest_position, float time_delta,
        float surface_offset = 0.f, bool* surface_adjusted = nullptr);
    bool ground_surface_y(const Fvector& position, float ai_y, float& surface_y);
    bool ground_snap_excluded(CPHMovementControl* movement_control) const;
    float take_surface_route_offset(CPHMovementControl* movement_control, Fvector& start);
    bool held_at_travel_point(const Fvector& position, float step, float time_delta);
    void ground_diag(CPHMovementControl* movement_control, const Fvector& position, u8 branch);

protected:
    // false: this mover's NPC is legitimately off the AI floor while it walks (a poltergeist, a stalker in a smart cover)
    // and ground_snap() never lowers it
    virtual bool ground_snap_allowed() const { return true; }
    virtual void teleport(u32 game_vertex_id);

public:
    CMovementManager(CCustomMonster* object);
    virtual ~CMovementManager();
    virtual void Load(LPCSTR caSection);
    virtual void reinit();
    virtual void reload(LPCSTR caSection);
    virtual BOOL net_Spawn(CSE_Abstract* data);
    virtual void net_Destroy();
    virtual void on_frame(CPHMovementControl* movement_control, Fvector& dest_position);
    IC bool actual() const;
    bool actual_all() const;
    IC void set_path_type(EPathType path_type);
    void set_game_dest_vertex(const GameGraph::_GRAPH_ID& game_vertex_id);
    virtual void set_level_dest_vertex(u32 const& level_vertex_id);
    IC void set_build_path_at_once();
    void enable_movement(bool enabled);
    EPathType path_type() const;
    GameGraph::_GRAPH_ID game_dest_vertex_id() const;
    u32 level_dest_vertex_id() const;
    IC bool enabled() const;
    IC bool path_completed() const;
    IC const float& old_desirable_speed() const;
    IC void set_desirable_speed(float speed);
    const xr_vector<CTravelPathPoint>& path() const;
    IC void set_body_orientation(const MonsterSpace::SBoneRotation& orientation);
    IC const CBoneRotation& body_orientation() const;
    void update_path();
    virtual void move_along_path(CPHMovementControl* movement_control, Fvector& dest_position, float time_delta);

    IC float speed() const;
    float speed(CPHMovementControl* movement_control) const;

    virtual void on_travel_point_change(const u32& previous_travel_point_index);
    virtual void on_build_path() {}
    template <typename T>
    IC bool accessible(T position_or_vertex_id, float radius = EPS_L) const;

    IC void extrapolate_path(bool value);
    IC bool extrapolate_path() const;

    bool distance_to_destination_greater(const float& distance_to_check) const;

    IC bool wait_for_distributed_computation() const;
    virtual bool can_use_distributed_computations(u32 option) const;

    void clear_path();

public:
    IC CGameVertexParams* base_game_params() const;
    IC CBaseParameters* base_level_params() const;
    IC CGameLocationSelector& game_selector() const;
    IC CGamePathManager& game_path() const;
    IC CLevelPathManager& level_path() const;
    IC CDetailPathManager& detail() const;
    IC CPatrolPathManager& patrol() const;
    IC CRestrictedObject& restrictions() const;
    IC CLocationManager& locations() const;
    IC CCustomMonster& object() const;
    IC CLevelPathBuilder& level_path_builder() const;
    IC CDetailPathBuilder& detail_path_builder() const;

public:
    virtual void on_restrictions_change();

protected:
    bool move_along_path() const;
    bool can_follow_pending_path() const;

protected:
    Fvector path_position(const float& time_to_check);
    Fvector path_position(const float& velocity, const Fvector& position, const float& time_delta,
        u32& current_travel_point, float& dist, float& dist_to_target, Fvector& dir_to_target);

protected:
    virtual CRestrictedObject* create_restricted_object();
    xr_vector<u32>& level_path_path();

public:
    virtual void build_level_path();

private:
    void show_game_path_info();

public:
    virtual const float& prediction_speed() const;
    Fvector predict_position(const float& time_delta, const Fvector& position, u32& current_travel_point,
        const float& prediction_speed) const;
    Fvector predict_position(const float& time_delta) const;
    Fvector target_position() const;

    // 28-plan.md S4 (-ucl_workers 1): the read-only gate of the UpdateCL worker path: the frame of on_frame() stays in the
    // idle / kinematic branches (no path build, no nearest query, no ODE step, no collision hit). Does not mutate.
    virtual bool ucl_worker_frame_safe();
    // the prediction of should_force_far_kinematic() for a position, without touching the latches: the margin over
    // the latches is the whole step of the frame (old_desirable_speed() * time_delta) plus 3 m (S5 fixes)
    bool ucl_worker_forced_kinematic(const Fvector& position, const IGameObject* current_entity) const;
};

#include "movement_manager_inline.h"
