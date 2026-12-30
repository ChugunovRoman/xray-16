////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_stalker.h
//	Created 	: 25.02.2003
//  Modified 	: 25.02.2003
//	Author		: Dmitriy Iassenev
//	Description : AI Behaviour for monster "Stalker"
////////////////////////////////////////////////////////////////////////////

#pragma once
#include "CustomMonster.h"
namespace world_commands { class AnimationFrame; }
#include "object_handler.h"
#include "AI_PhraseDialogManager.h"
#include "step_manager.h"
#include "Silencer.h"
#include "Scope.h"
#include "GrenadeLauncher.h"

#ifdef DEBUG
template <typename _object_type>
class CActionBase;

template <typename _object_type>
class CPropertyEvaluator;

template <typename _object_type, bool _reverse_search, typename _world_operator, typename _condition_evaluator,
    typename _world_operator_ptr, typename _condition_evaluator_ptr>
class CActionPlanner;

typedef CActionPlanner<CScriptGameObject, false, CActionBase<CScriptGameObject>, CPropertyEvaluator<CScriptGameObject>,
    CActionBase<CScriptGameObject>*, CPropertyEvaluator<CScriptGameObject>*>
    script_planner;
#endif

namespace MonsterSpace
{
enum EMovementDirection : u32;
}

namespace StalkerSpace
{
enum EBodyAction : u32;
}

namespace smart_cover
{
class cover;
class loophole;

namespace transitions
{
class action;
}
}

enum ECriticalWoundType : u32;

class CALifeSimulator;
class CCharacterPhysicsSupport;
class CWeapon;
class CCoverPoint;
class CCoverEvaluatorCloseToEnemy;
class CCoverEvaluatorFarFromEnemy;
class CCoverEvaluatorBest;
class CCoverEvaluatorAngle;
class CCoverEvaluatorSafe;
class CCoverEvaluatorAmbush;
class CAgentManager;
class CMotionDef;
class CStalkerAnimationManager;
class CStalkerPlanner;
class CSightManager;
class stalker_movement_manager_smart_cover;
class CStalkerSoundDataVisitor;
class CWeaponShotEffector;
struct SBoneProtections;
class CDangerLocation;
class CRestrictedObject;

enum class EStalkerUpdateLod : u32
{
    Near = 0,
    Medium,
    Far
};

class CAI_Stalker : public CCustomMonster, public CObjectHandler, public CAI_PhraseDialogManager, public CStepManager
{
protected:
    using inherited = CCustomMonster;

public:
    using inherited::useful;
    using inherited::evaluate;

private:
    CStalkerAnimationManager* m_animation_manager;
    CStalkerPlanner* m_brain;
    CSightManager* m_sight_manager;
    stalker_movement_manager_smart_cover* m_movement_manager;

#ifdef DEBUG
    const script_planner* m_debug_planner;
#endif

    // ALife
private:
    SBoneProtections* m_boneHitProtection;

    // Model change online (ChangeVisual, plans/addon_companion_extended/npc_visual.md)
private:
    // net_Spawn is finished; a model set during it (the Lua net_spawn of the binder) is completed at its end
    bool m_net_spawn_complete{};
    bool m_visual_swapped_on_spawn{};
    void on_visual_swapped(bool spawn_in_progress);
    bool visual_fits_stalker() const;
    void reload_visual_protections();
    void apply_faction_editor_immunities();

    // weapon dispersion
private:
    float m_disp_walk_stand;
    float m_disp_walk_crouch;
    float m_disp_run_stand;
    float m_disp_run_crouch;
    float m_disp_stand_stand;
    float m_disp_stand_crouch;
    float m_disp_stand_stand_zoom;
    float m_disp_stand_crouch_zoom;
    // GW 2026-11-15: the shooter's own dispersion is multiplied by this while his weapon carries a scope
    float m_disp_scope_k;
    // GW 2026-12-29: the same while he holds a pistol
    float m_disp_pistol_k;

private:
    float m_power_fx_factor;

private:
    bool m_is_trader{false};
    u32 m_next_think_update_time{0};
    u32 m_think_update_interval{0};
    friend class world_commands::AnimationFrame;
    u32 m_next_animation_update_time{0}; // animation LOD throttle for far, non-combat NPCs
    u32 m_next_visibility_update_time{0};
    u32 m_visibility_update_interval{0};
    u32 m_next_agent_manager_update_time{0};
    u32 m_agent_manager_update_interval{0};
    u32 m_next_memory_update_time{0};
    u32 m_memory_update_interval{0};
    u32 m_next_feel_touch_update_time{0};
    u32 m_feel_touch_update_interval{0};
    u32 m_next_process_enemies_update_time{0};
    u32 m_process_enemies_update_interval{0};

    // Per-frame LOD cache to avoid repeated distance checks in vision/memory budget helpers.
    mutable EStalkerUpdateLod m_cached_lod{EStalkerUpdateLod::Near};
    mutable u32 m_cached_lod_frame{u32(-1)};

private:
    float m_fRankDisperison;
    float m_fRankVisibility;
    float m_fRankImmunity;

    // best item/ammo selection members
public:
    bool m_item_actuality;
    CInventoryItem* m_best_item_to_kill;
    float m_best_item_value;
    CInventoryItem* m_best_ammo;
    const CInventoryItem* m_best_found_item_to_kill;
    const CInventoryItem* m_best_found_ammo;

    // covers being used
public:
    CCoverEvaluatorCloseToEnemy* m_ce_close;
    CCoverEvaluatorFarFromEnemy* m_ce_far;
    CCoverEvaluatorBest* m_ce_best;
    CCoverEvaluatorAngle* m_ce_angle;
    CCoverEvaluatorSafe* m_ce_safe;
    CCoverEvaluatorAmbush* m_ce_ambush;

    // physics support
public:
    CCharacterPhysicsSupport* m_pPhysics_support;

public:
    bool m_wounded;

public:
    CAI_Stalker();
    virtual ~CAI_Stalker();

public:
    virtual CCharacterPhysicsSupport* character_physics_support() { return m_pPhysics_support; }
    virtual const CCharacterPhysicsSupport* character_physics_support() const { return m_pPhysics_support; }
    virtual CPHDestroyable* ph_destroyable();
    virtual CAttachmentOwner* cast_attachment_owner() { return this; }
    virtual CInventoryOwner* cast_inventory_owner() { return this; }
    virtual CEntityAlive* cast_entity_alive() { return this; }
    virtual CEntity* cast_entity() { return this; }
    virtual CGameObject* cast_game_object() { return this; }
    virtual CPhysicsShellHolder* cast_physics_shell_holder() { return this; }
    virtual CParticlesPlayer* cast_particles_player() { return this; }
    virtual Feel::Sound* dcast_FeelSound() { return this; }
    virtual CAI_Stalker* cast_stalker() { return this; }
    virtual CCustomMonster* cast_custom_monster() { return this; }
    virtual CScriptEntity* cast_script_entity() { return this; }

#if XR_PERF_METRICS
    void sample_first_update_wait() const;
#endif

    // Performance LOD helpers
    IC EStalkerUpdateLod get_cached_update_lod() const;
    virtual u32 vision_rays_budget() const override;
    float memory_collect_budget_multiplier() const;
public:
    void init();
    virtual void Load(LPCSTR section);
    virtual void reinit();
    virtual void reload(LPCSTR section);
    virtual void LoadSounds(LPCSTR section);

    virtual bool net_Spawn(CSE_Abstract* DC);
    virtual void net_Export(NET_Packet& P);
    virtual void net_Import(NET_Packet& P);
    virtual void net_Destroy();
    virtual void net_Save(NET_Packet& P);
    virtual bool net_SaveRelevant();
    virtual void net_Relcase(IGameObject* O);
    // R1 (32-frame-spikes.md): the whole chain of net_Relcase in one pass per list
    virtual void net_RelcaseBatch(const RelcaseBatch& batch);

private:
    // The parallel relcase (32-frame-spikes.md): net_RelcaseBatch split in two. Own - the lists of this stalker
    // (conditions, memory with the group lists through relcase_first_visit, sight, movement): put off by the active pass
    // to CObjectList's parallel phase, may run on a task worker. Shared - the agent manager of the group and the physics
    // support, on the calling thread. The parts read nothing the other one changes.
    void net_RelcaseBatchOwn(const RelcaseBatch& batch);
    void net_RelcaseBatchShared(const RelcaseBatch& batch);
    static void net_RelcaseBatchOwnDeferred(void* self, const RelcaseBatch& batch);
    // CObjectList::relcase_batch_stamp() of the batch whose own part was put off (0 = none): once per batch
    u32 m_relcase_parallel_stamp = 0;

public:
    // save/load server serialization
    virtual void save(NET_Packet& output_packet);
    virtual void load(IReader& input_packet);

    virtual void UpdateCL();

    // 28-plan.md S4 (-ucl_workers 1): the whole UpdateCL of the LOD tier "full" (off screen, no fight, far) runs on a
    // task worker in place. UclWorkerClassify is the read-only gate (parallel PreUpdateCL pass, no writes); UclWorkerUpdate
    // is the worker half (the gate again, then the serial sequence with the owner-only effects as scope events);
    // UclWorkerApplyEvent executes one event on the owner in the drain; UclWorkerCheckState is the verify post-check.
    virtual bool UclWorkerClassify() override;
    virtual bool UclWorkerUpdate() override;
    virtual void UclWorkerApplyEvent(const UclWorkerEvent& event) override;
    virtual bool UclWorkerCheckState() override;

private:
    // The UpdateCL LOD (stage 3 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md): true = this frame
    // the UpdateCL of this stalker is skipped by the distance LOD and was replaced with UpdateCLSkippedRoot(); the
    // caller (CAI_Stalker::UpdateCL, the top of the chain) returns at once
    bool TrySkipUpdateCLLod();

    // The object handler LOD (plans/optimization_mt/22-game-thread.md, step 1; npc_perf_object_handler_lod_*): true =
    // this UpdateCL does not run the object handler (the weapon planner) of an idle stalker far from the camera
    bool TrySkipObjectHandlerLod();
    // K8c of plans/optimization_mt/26-framemove-game-next.md: true = this UpdateCL does not run the
    // object handler of a fighting stalker far from the camera
    bool TrySkipObjectHandlerCombatLod();
    // The scheduler interval of a settled corpse (22-game-thread.md, step 1; npc_perf_dead_shed_interval_ms)
    void UpdateDeadShedLod();
    u32 m_object_handler_lod_last_time{0}; // Device.dwTimeGlobal of the last object handler run from UpdateCL
    u32 m_object_handler_lod_last_frame{0}; // Device.dwFrame of that run (K8c)
    u32 m_object_handler_lod_skips{u32(-1)}; // skips since that run; -1 = not counted yet (the phase is set by ID)
    bool m_object_handler_lod_combat_skipped{false}; // K8c: the last UpdateCL pass skipped the handler in a fight
    bool m_dead_shed_lod_applied{false}; // shedule.t_min / t_max hold the long corpse interval
    // Device.dwTimeGlobal of the last shedule_Update while alive (22-game-thread.md: the real update period, the DT
    // the scheduler passes is clamped to max(t_max, 1000) ms); 0 = none yet
    u32 m_shed_alive_last_ms{0};

#if XR_PERF_METRICS
    // Per online lifetime. Time zero is a valid spawn timestamp.
    enum class FirstUpdatePhase : u8 { Inactive, WaitingForUpdate, WaitingForDecision };
    FirstUpdatePhase m_first_phase{FirstUpdatePhase::Inactive};
    bool m_first_cl_pending{};
    u32 m_first_spawn_ms{};
    void record_first_decision(bool scripted);
#endif

public:
    // The friendly-fire pick LOD (22-game-thread.md, step 1): true = update_can_kill_info may keep the last pick
    bool can_kill_pick_lod_reuse() const;

public:
    virtual void shedule_Update(u32 dt);
    virtual void Think();
    virtual void SelectAnimation(const Fvector& _view, const Fvector& _move, float speed);
    virtual bool should_update_animation(u32 now_ms) override; // animation LOD: throttle far, non-combat NPCs
    virtual bool UsedAI_Locations();

    virtual void g_WeaponBones(int& L, int& R1, int& R2);
    virtual void g_fireParams(const CHudItem* pHudItem, Fvector& P, Fvector& D);
    virtual void HitSignal(float P, Fvector& vLocalDir, IGameObject* who, s16 element);
    virtual void Die(IGameObject* who);

    virtual void OnEvent(NET_Packet& P, u16 type);
    virtual void feel_touch_new(IGameObject* O);
    virtual void feel_touch_delete(IGameObject* O);
    // skip_bones (B2 of 30-game-events.md): no in_UpdateCL + CalculateBones(true) of the owner first
    void on_ownership_reject(IGameObject* O, bool just_before_destroy, bool skip_bones = false);
    void renderable_Render(u32 context_id, IRenderable* root) override;
    virtual void Exec_Look(float dt);
    virtual void Hit(SHit* pHDS);
    virtual void PHHit(SHit& H);
    virtual bool feel_vision_isRelevant(IGameObject* who);
    virtual float Radius() const;
#ifdef DEBUG
    void OnHUDDraw(u32 context_id, CCustomHUD* hud, IRenderable* root) override;
    virtual void OnRender();
    void debug_text();
    bool m_dbg_hud_draw;
#endif

    virtual bool useful(const CItemManager* manager, const CGameObject* object) const;
    virtual float evaluate(const CItemManager* manager, const CGameObject* object) const;
    virtual bool useful(const CEnemyManager* manager, const CEntityAlive* object) const;
    bool is_nearby_idle_state_optimization_candidate() const;

    // PDA && Dialogs
    //	virtual void						ReceivePdaMessage					(u16 who, EPdaMsg msg, shared_str
    // info_id);
    virtual void UpdateAvailableDialogs(CPhraseDialogManager* partner);

    // scripts
    virtual CWeapon* GetCurrentWeapon() const;
    virtual u32 GetWeaponAmmo() const;
    //	virtual CInventoryItem				*GetCurrentEquipment	() const; <- moved to
    // InventoryOwner::GetCurrentOutfit
    virtual CInventoryItem* GetMedikit() const;
    virtual CInventoryItem* GetFood() const;
    virtual bool bfAssignMovement(CScriptEntityAction* tpEntityAction);
    virtual bool bfAssignWatch(CScriptEntityAction* tpEntityAction);
    virtual void ResetScriptData(void* P = 0);
    virtual bool bfAssignObject(CScriptEntityAction* tpEntityAction);
    virtual bool bfAssignAnimation(CScriptEntityAction* tpEntityAction);

    // physics
    virtual u16 PHGetSyncItemsNumber() { return inherited::PHGetSyncItemsNumber(); }
    virtual CPHSynchronize* PHGetSyncItem(u16 item) { return inherited::PHGetSyncItem(item); }
    virtual void PHUnFreeze() { return inherited::PHUnFreeze(); }
    virtual void PHFreeze() { return inherited::PHFreeze(); }
    // miscellanious functions
    void DropItemSendMessage(IGameObject* O);
    bool bfCheckForNodeVisibility(u32 dwNodeID, bool bIfRyPick = false);
    virtual ALife::ERelationType tfGetRelationType(const CEntityAlive* tpEntityAlive) const;
    virtual const SRotation Orientation() const;
    virtual const MonsterSpace::SBoneRotation& head_orientation() const;

    // InventoryOwner stuff
    virtual bool CanPutInSlot(PIItem item, u32 slot) { return (slot != OUTFIT_SLOT) && (slot != PDA_SLOT); };
    //////////////////////////////////////////////////////////////////////////
    // action/evaluators support functions
    //////////////////////////////////////////////////////////////////////////
public:
    virtual void OnItemTake(CInventoryItem* inventory_item);
    virtual void OnItemDrop(CInventoryItem* inventory_item, bool just_before_destroy);
    bool item_to_kill();
    bool item_can_kill();
    bool remember_item_to_kill();
    bool remember_ammo();
    bool ready_to_kill();
    bool ready_to_detour();
    void update_best_item_info();
    void update_best_item_info_impl();
    void ResetBoneProtections(pcstr imm_sect, pcstr bone_sect);
    // Changes the model of the stalker while it is online (plans/addon_companion_extended/npc_visual.md): the model,
    // then everything the engine keeps of it - the animations and bone callbacks, the bone ids of the weapon, the feet,
    // the sounds and the particles, the hit factors, immunities and armour of the model, IK, the death and hit
    // animations. A live stalker without a physics shell only. Called on the game logic thread beside the render, it is
    // done at the end of the frame. visual: a path under meshes without the extension, lower case, the file exists.
    // save_to_server: the server object gets the model once it is set (the save, going offline and online keep it).
    // true: changed, queued or the same model already; false: refused (in the log)
    bool ChangeVisual(shared_str const& visual, bool save_to_server = false);
    virtual float GetWeaponAccuracy() const;
    virtual bool unlimited_ammo();
    virtual void spawn_supplies();
    IC CAgentManager& agent_manager() const;

    virtual bool human_being() const { return (true); }
    bool undetected_anomaly();
    bool inside_anomaly();

private:
    bool m_can_kill_member;
    bool m_can_kill_enemy;
    float m_pick_distance;
    u32 m_pick_frame_id;
    u32 m_pick_time{0}; // Device.dwTimeGlobal of the last real pick (the friendly-fire pick LOD)
    collide::rq_results rq_storage;
    // 24-critical-path.md, G2a (the friendly-fire pick cache): the aim of the last real pick, how many frames reused it
    Fvector m_ff_cache_position{};
    Fvector m_ff_cache_direction{};
    float m_ff_cache_range{0.f};
    u16 m_ff_cache_enemy{u16(-1)};
    u16 m_ff_cache_item{u16(-1)};
    u32 m_ff_cache_reused{0};

private:
    void can_kill_entity(
        const Fvector& position, const Fvector& direction, float distance, collide::rq_results& rq_storage, size_t ray_index);
    void can_kill_entity_from(const Fvector& position, Fvector direction, float distance);
    void update_can_kill_info();
    bool ff_pick_cache_reuse(const Fvector& position, const Fvector& direction);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    void queue_weapon_ray_geometry();
#endif

public:
    bool can_kill_member();
    bool can_kill_enemy();
    float pick_distance();
    IC float start_pick_distance() const;
    bool fire_make_sense();

    virtual LPCSTR Name() const;
    virtual bool feel_touch_contact(IGameObject* O);
    virtual bool feel_touch_on_contact(IGameObject* O);

    //флаги, какие действия совершал актер по отношению к сталкеру
    //(помог, атаковал и т.д.)
    Flags32 m_actor_relation_flags;

    // ALife
private:
    struct CTradeItem
    {
        CInventoryItem* m_item;
        ALife::_OBJECT_ID m_owner_id;
        ALife::_OBJECT_ID m_new_owner_id;

        IC CTradeItem(CInventoryItem* item, ALife::_OBJECT_ID owner_id, ALife::_OBJECT_ID new_owner_id)
        {
            m_item = item;
            m_owner_id = owner_id;
            m_new_owner_id = new_owner_id;
        }

        IC bool operator<(const CTradeItem& trade_item) const;
        IC bool operator==(u16 id) const;
    };

private:
    CGameObject* m_trader_game_object;
    CInventoryOwner* m_current_trader;
    xr_vector<CTradeItem> m_temp_items;
    u32 m_total_money;
    bool m_sell_info_actuality;
    bool m_can_select_weapon;

public:
    bool can_select_weapon() { return m_can_select_weapon; }
    void can_select_weapon(bool can) { m_can_select_weapon = can; }
    bool can_take(CInventoryItem const* item);

protected:
    u32 fill_items(CInventory& inventory, CGameObject* old_owner, ALife::_OBJECT_ID new_owner_id);

    IC void buy_item_virtual(CTradeItem& item);
    void attach_available_ammo(CWeapon* weapon);
    void attach_available_addons(CWeapon* weapon);
    void choose_food();
    void choose_weapon(ALife::EWeaponPriorityType weapon_priority_type);
    void choose_medikit();
    void choose_detector();
    void choose_equipment();

    void select_items();
    void transfer_item(CInventoryItem* item, CGameObject* old_owner, CGameObject* new_owner);

    void update_sell_info();
    bool tradable_item(CInventoryItem* inventory_item, const u16& current_owner_id);
    bool can_sell(CInventoryItem* item);
    // Traders and mechanics carry addons as stock, not as gear: they must never equip them,
    // otherwise the goods disappear from the counter into their own weapon.
    bool keeps_addons_as_stock() const;

    bool non_conflicted(const CInventoryItem* item, const CWeapon* new_weapon) const;
    bool enough_ammo(const CWeapon* new_weapon) const;
    bool conflicted(
        const CInventoryItem* item, const CWeapon* new_weapon, bool new_wepon_enough_ammo, int new_weapon_rank) const;
    void update_conflicted(CInventoryItem* item, const CWeapon* new_weapon);
    void remove_personal_only_ammo(const CInventoryItem* item);
    void on_after_take(const CGameObject* object);
    void on_after_take_silencer(const CSilencer* pSilencer);
    void on_after_take_scope(const CScope* pScope);
    void on_after_take_gl(const CGrenadeLauncher* pGrenadeLauncher);
    virtual bool AllowItemToTrade(CInventoryItem const* item, const SInvItemPlace& place) const;

public:
    IC CStalkerAnimationManager& animation() const;
    IC CStalkerPlanner& brain() const;
    IC CSightManager& sight() const;

private:
    CStalkerSoundDataVisitor* m_sound_user_data_visitor;

protected:
    virtual CSound_UserDataVisitor* create_sound_visitor();
    virtual CMemoryManager* create_memory_manager();
    virtual CMovementManager* create_movement_manager();

public:
    IC stalker_movement_manager_smart_cover& movement() const;
    virtual IFactoryObject* _construct();

private:
    IC bool frame_check(u32& frame);
    virtual bool natural_weapon() const { return false; }
    virtual bool natural_detector() const { return false; }
    virtual bool use_center_to_aim() const;
    void process_enemies();

private:
    bool m_group_behaviour;

public:
    IC bool group_behaviour() const;
    virtual void update_range_fov(float& new_range, float& new_fov, float start_range, float start_fov);
    void update_object_handler();
    bool mt_object_handler_update_allowed() const;
    bool zoom_state() const;
    void react_on_grenades();
    void react_on_member_death();

private:
    CWeaponShotEffector* m_weapon_shot_effector;
    s32 m_weapon_shot_random_seed;

public:
    virtual void on_weapon_shot_start(CWeapon* weapon);
    virtual void on_weapon_shot_update();
    virtual void on_weapon_shot_stop();
    virtual void on_weapon_shot_remove(CWeapon* weapon);
    virtual void on_weapon_hide(CWeapon* weapon);
    IC CWeaponShotEffector& weapon_shot_effector() const;
    IC Fvector weapon_shot_effector_direction(const Fvector& current) const;
    virtual void UpdateCamera();
    virtual bool can_attach(const CInventoryItem* inventory_item) const;

#ifdef DEBUG
    void debug_planner(const script_planner* planner);
#endif

private:
    u32 m_pstl_min_queue_size_far;
    u32 m_pstl_max_queue_size_far;
    u32 m_pstl_min_queue_interval_far;
    u32 m_pstl_max_queue_interval_far;

    u32 m_pstl_min_queue_size_medium;
    u32 m_pstl_max_queue_size_medium;
    u32 m_pstl_min_queue_interval_medium;
    u32 m_pstl_max_queue_interval_medium;

    u32 m_pstl_min_queue_size_close;
    u32 m_pstl_max_queue_size_close;
    u32 m_pstl_min_queue_interval_close;
    u32 m_pstl_max_queue_interval_close;

    u32 m_shtg_min_queue_size_far;
    u32 m_shtg_max_queue_size_far;
    u32 m_shtg_min_queue_interval_far;
    u32 m_shtg_max_queue_interval_far;

    u32 m_shtg_min_queue_size_medium;
    u32 m_shtg_max_queue_size_medium;
    u32 m_shtg_min_queue_interval_medium;
    u32 m_shtg_max_queue_interval_medium;

    u32 m_shtg_min_queue_size_close;
    u32 m_shtg_max_queue_size_close;
    u32 m_shtg_min_queue_interval_close;
    u32 m_shtg_max_queue_interval_close;

    u32 m_snp_min_queue_size_far;
    u32 m_snp_max_queue_size_far;
    u32 m_snp_min_queue_interval_far;
    u32 m_snp_max_queue_interval_far;

    u32 m_snp_min_queue_size_medium;
    u32 m_snp_max_queue_size_medium;
    u32 m_snp_min_queue_interval_medium;
    u32 m_snp_max_queue_interval_medium;

    u32 m_snp_min_queue_size_close;
    u32 m_snp_max_queue_size_close;
    u32 m_snp_min_queue_interval_close;
    u32 m_snp_max_queue_interval_close;

    u32 m_mchg_min_queue_size_far;
    u32 m_mchg_max_queue_size_far;
    u32 m_mchg_min_queue_interval_far;
    u32 m_mchg_max_queue_interval_far;

    u32 m_mchg_min_queue_size_medium;
    u32 m_mchg_max_queue_size_medium;
    u32 m_mchg_min_queue_interval_medium;
    u32 m_mchg_max_queue_interval_medium;

    u32 m_mchg_min_queue_size_close;
    u32 m_mchg_max_queue_size_close;
    u32 m_mchg_min_queue_interval_close;
    u32 m_mchg_max_queue_interval_close;

    u32 m_auto_min_queue_size_far;
    u32 m_auto_max_queue_size_far;
    u32 m_auto_min_queue_interval_far;
    u32 m_auto_max_queue_interval_far;

    u32 m_auto_min_queue_size_medium;
    u32 m_auto_max_queue_size_medium;
    u32 m_auto_min_queue_interval_medium;
    u32 m_auto_max_queue_interval_medium;

    u32 m_auto_min_queue_size_close;
    u32 m_auto_max_queue_size_close;
    u32 m_auto_min_queue_interval_close;
    u32 m_auto_max_queue_interval_close;

    //	float			m_pstl_queue_fire_dist_close;
    float m_pstl_queue_fire_dist_med;
    float m_pstl_queue_fire_dist_far;

    //	float			m_shtg_queue_fire_dist_close;
    float m_shtg_queue_fire_dist_med;
    float m_shtg_queue_fire_dist_far;

    //	float			m_snp_queue_fire_dist_close;
    float m_snp_queue_fire_dist_med;
    float m_snp_queue_fire_dist_far;

    //	float			m_mchg_queue_fire_dist_close;
    float m_mchg_queue_fire_dist_med;
    float m_mchg_queue_fire_dist_far;

    //	float			m_auto_queue_fire_dist_close;
    float m_auto_queue_fire_dist_med;
    float m_auto_queue_fire_dist_far;

public:
    IC u32 pstl_min_queue_size_far() const;
    IC u32 pstl_max_queue_size_far() const;
    IC u32 pstl_min_queue_interval_far() const;
    IC u32 pstl_max_queue_interval_far() const;

    IC u32 pstl_min_queue_size_medium() const;
    IC u32 pstl_max_queue_size_medium() const;
    IC u32 pstl_min_queue_interval_medium() const;
    IC u32 pstl_max_queue_interval_medium() const;

    IC u32 pstl_min_queue_size_close() const;
    IC u32 pstl_max_queue_size_close() const;
    IC u32 pstl_min_queue_interval_close() const;
    IC u32 pstl_max_queue_interval_close() const;

    IC u32 shtg_min_queue_size_far() const;
    IC u32 shtg_max_queue_size_far() const;
    IC u32 shtg_min_queue_interval_far() const;
    IC u32 shtg_max_queue_interval_far() const;

    IC u32 shtg_min_queue_size_medium() const;
    IC u32 shtg_max_queue_size_medium() const;
    IC u32 shtg_min_queue_interval_medium() const;
    IC u32 shtg_max_queue_interval_medium() const;

    IC u32 shtg_min_queue_size_close() const;
    IC u32 shtg_max_queue_size_close() const;
    IC u32 shtg_min_queue_interval_close() const;
    IC u32 shtg_max_queue_interval_close() const;

    IC u32 snp_min_queue_size_far() const;
    IC u32 snp_max_queue_size_far() const;
    IC u32 snp_min_queue_interval_far() const;
    IC u32 snp_max_queue_interval_far() const;

    IC u32 snp_min_queue_size_medium() const;
    IC u32 snp_max_queue_size_medium() const;
    IC u32 snp_min_queue_interval_medium() const;
    IC u32 snp_max_queue_interval_medium() const;

    IC u32 snp_min_queue_size_close() const;
    IC u32 snp_max_queue_size_close() const;
    IC u32 snp_min_queue_interval_close() const;
    IC u32 snp_max_queue_interval_close() const;

    IC u32 mchg_min_queue_size_far() const;
    IC u32 mchg_max_queue_size_far() const;
    IC u32 mchg_min_queue_interval_far() const;
    IC u32 mchg_max_queue_interval_far() const;

    IC u32 mchg_min_queue_size_medium() const;
    IC u32 mchg_max_queue_size_medium() const;
    IC u32 mchg_min_queue_interval_medium() const;
    IC u32 mchg_max_queue_interval_medium() const;

    IC u32 mchg_min_queue_size_close() const;
    IC u32 mchg_max_queue_size_close() const;
    IC u32 mchg_min_queue_interval_close() const;
    IC u32 mchg_max_queue_interval_close() const;

    IC u32 auto_min_queue_size_far() const;
    IC u32 auto_max_queue_size_far() const;
    IC u32 auto_min_queue_interval_far() const;
    IC u32 auto_max_queue_interval_far() const;

    IC u32 auto_min_queue_size_medium() const;
    IC u32 auto_max_queue_size_medium() const;
    IC u32 auto_min_queue_interval_medium() const;
    IC u32 auto_max_queue_interval_medium() const;

    IC u32 auto_min_queue_size_close() const;
    IC u32 auto_max_queue_size_close() const;
    IC u32 auto_min_queue_interval_close() const;
    IC u32 auto_max_queue_interval_close() const;

    //	IC		float						pstl_queue_fire_dist_close		() const;
    IC float pstl_queue_fire_dist_med() const;
    IC float pstl_queue_fire_dist_far() const;

    //	IC		float						shtg_queue_fire_dist_close		() const;
    IC float shtg_queue_fire_dist_med() const;
    IC float shtg_queue_fire_dist_far() const;

    //	IC		float						snp_queue_fire_dist_close		() const;
    IC float snp_queue_fire_dist_med() const;
    IC float snp_queue_fire_dist_far() const;

    //	IC		float						mchg_queue_fire_dist_close		() const;
    IC float mchg_queue_fire_dist_med() const;
    IC float mchg_queue_fire_dist_far() const;

    //	IC		float						auto_queue_fire_dist_close		() const;
    IC float auto_queue_fire_dist_med() const;
    IC float auto_queue_fire_dist_far() const;

public:
    typedef fastdelegate::FastDelegate<void(const CCoverPoint*, const CCoverPoint*)> on_best_cover_changed_delegate;
    typedef fastdelegate::FastDelegate<bool(SHit const*)> HitCallback;

private:
    typedef xr_vector<on_best_cover_changed_delegate> cover_delegates;

private:
    cover_delegates m_cover_delegates;
    const CCoverPoint* m_best_cover;
    float m_best_cover_value;
    bool m_best_cover_actual;
    bool m_best_cover_can_try_advance;
    const CCoverPoint* m_best_cover_advance_cover{};
    void remove_cover_links(const RelcaseBatch& batch);
    // K7 (plans/optimization_mt/26-framemove-game-next.md, npc_cover_none_hold_ms): the last cover search of
    // best_cover that found nothing - when, from where and against which threat position (0 = no such search)
    u32 m_cover_none_time{0};
    Fvector m_cover_none_position{};
    Fvector m_cover_none_threat{};

public:
    const CCoverPoint* find_best_cover(const Fvector& position_to_cover_from);

private:
    float best_cover_value(const Fvector& position_to_cover_from);
    // 45-engine-ai-audit.md, N12: best_item = best_weapon() from find_best_cover (one call for both)
    void compute_enemy_distances(
        const CInventoryItem* best_item, float& minimum_enemy_distance, float& maximum_enemy_distance);
    void update_best_cover_actuality(const Fvector& position_to_cover_from);
    bool best_cover_still_good(const Fvector& position_to_cover_from);
    void drop_cover_inertia_k7();
    void on_best_cover_changed(const CCoverPoint* new_cover, const CCoverPoint* old_cover);

public:
    void best_cover_invalidate();
    void best_cover_can_try_advance();
    const CCoverPoint* best_cover(const Fvector& position_to_cover_from);
    IC CCoverPoint const* const& current_best_cover() const;

public:
    void subscribe_on_best_cover_changed(const on_best_cover_changed_delegate& delegate);
    void unsubscribe_on_best_cover_changed(const on_best_cover_changed_delegate& delegate);

public:
    virtual void on_enemy_change(const CEntityAlive* enemy);
    virtual void on_restrictions_change();
    void on_cover_blocked(const CCoverPoint* cover);
    void on_danger_location_add(const CDangerLocation& location);
    void on_danger_location_remove(const CDangerLocation& location);

public:
    void wounded(bool value);
    bool wounded(const CRestrictedObject* object) const;
    IC bool wounded() const;

    // throwing grenades
private:
    // actuality parameters
    bool m_throw_actual;
    Fvector m_computed_object_position;
    Fvector m_computed_object_direction;
    // target parameters
    Fvector m_throw_target_position;
    IGameObject* m_throw_ignore_object;
    u16 m_throw_ignore_object_id{};
    // computed
    Fvector m_throw_position;
    Fvector m_throw_velocity;
    // collision prediction
    Fvector m_throw_collide_position;
    bool m_throw_enabled;

    u32 m_last_throw_time;
    u32 m_throw_time_interval;

#ifdef DEBUG
    xr_vector<trajectory_pick> m_throw_picks;
    xr_vector<Fvector> m_throw_collide_tris;
#endif // DEBUG

public:
    IC const bool& throw_enabled();

private:
    bool m_can_throw_grenades;

public:
    IC const bool& can_throw_grenades() const;
    IC void can_throw_grenades(const bool& value);

private:
    bool throw_check_error(
        float low, float high, const Fvector& start, const Fvector& velocity, const Fvector& gravity);
    void check_throw_trajectory(const float& throw_time);
    void throw_target_impl(const Fvector& position, IGameObject* throw_ignore_object);
    void compute_throw_miss(u32 const vertex_id);

public:
    virtual bool use_default_throw_force();
    virtual float missile_throw_force();
    virtual bool use_throw_randomness();
    void throw_target(const Fvector& position, IGameObject* throw_ignore_object);
    void throw_target(const Fvector& position, u32 const vertex_id, IGameObject* throw_ignore_object);
    IC const Fvector& throw_target() const;
    void update_throw_params();
    void on_throw_completed();
    IC const u32& last_throw_time() const;

#ifdef DEBUG
public:
    void dbg_draw_vision();
    void dbg_draw_visibility_rays();
#endif

    //////////////////////////////////////////////////////////////////////////
    // Critical Wounds
    //////////////////////////////////////////////////////////////////////////
private:
    virtual void load_critical_wound_bones();
    virtual bool critical_wound_external_conditions_suitable();
    virtual void critical_wounded_state_start();

    void fill_bones_body_parts(LPCSTR bone_id, const ECriticalWoundType& wound_type);

public:
    typedef xr_vector<float> CRITICAL_WOUND_WEIGHTS;

private:
    CRITICAL_WOUND_WEIGHTS m_critical_wound_weights;

public:
    bool critically_wounded();
    IC const CRITICAL_WOUND_WEIGHTS& critical_wound_weights() const;

private:
    bool can_cry_enemy_is_wounded() const;
    void on_critical_wound_initiator(const CAI_Stalker* critically_wounded);
    void on_enemy_wounded_or_killed(const CAI_Stalker* wounded_or_killed);
    void notify_on_wounded_or_killed(IGameObject* object);
    void notify_on_wounded_or_killed();
    void remove_critical_hit();
    //////////////////////////////////////////////////////////////////////////
private:
    bool m_registered_in_combat_on_migration;

public:
    virtual void on_before_change_team();
    virtual void on_after_change_team();

public:
    virtual void create_anim_mov_ctrl(CBlend* b, Fmatrix* start_pose, bool local_animation);
    virtual void destroy_anim_mov_ctrl();

private:
    bool m_can_select_items;

public:
    IC const u32& throw_time_interval() const;
    IC void throw_time_interval(const u32& value);

public:
    bool too_far_to_kill_enemy(const Fvector& position);

public:
    virtual float shedule_Scale() const;
    // 22-game-thread.md, step 4d (the urgent near heap): in a fight or hit recently - first in the near class of the
    // scheduler (ai_stalker_misc.cpp)
    virtual bool shedule_Urgent() const override;

private:
    bool m_sniper_update_rate;
    bool m_sniper_fire_mode;

public:
    IC void sniper_update_rate(bool value);
    IC bool sniper_update_rate() const;
    IC void sniper_fire_mode(bool value);
    IC bool sniper_fire_mode() const;

private:
    shared_str m_aim_bone_id;

public:
    void aim_bone_id(shared_str const& bone_id);
    shared_str const& aim_bone_id() const;
    void aim_target(Fvector& result, const CGameObject* object);

private:
    HitCallback m_hit_callback;

public:
    IC void hit_callback(HitCallback const& callback);
    void use_smart_covers_only(bool value);
    bool use_smart_covers_only() const;

public:
    typedef fastdelegate::FastDelegate<void(Fmatrix&)> EyeMatrixCallback;

private:
    virtual bool AlwaysTheCrow();

public:
    IC void take_items_enabled(bool value);
    IC bool take_items_enabled() const;

    IC void death_sound_enabled(bool value);
    IC bool death_sound_enabled() const;

private:
    bool m_take_items_enabled;
    bool m_death_sound_enabled;

public:
    smart_cover::cover const* get_current_smart_cover();
    smart_cover::loophole const* get_current_loophole();
    bool can_fire_right_now();

public:
    typedef xr_vector<IGameObject*> ignored_touched_objects_type;
    inline ignored_touched_objects_type& ignored_touched_objects() { return m_ignored_touched_objects; }
    void generate_take_event(IGameObject const* const object) const;

private:
    ignored_touched_objects_type m_ignored_touched_objects;

    DECLARE_SCRIPT_REGISTER_FUNCTION(CGameObject, CScriptActionPlannerExport);
};

#include "ai_stalker_inline.h"
