#pragma once

#include "xrCommon/misc_math_types.h" // SRotation

#include "xrCore/FixedVector.h"

#include "xrCDB/ISpatial.h"
#include "ISheduled.h"

#include "IRenderable.h"
#include "ICollidable.h"
#include "EngineAPI.h"
#include "xrCore/_random.h"

#include "xrGame/game_object_space.h"
#include "xrServerEntities/alife_space.h"
#include "xrServerEntities/xrServer_Space.h"

// fwd. decl.
class IRender_Sector;
class IRender_ObjectSpecific;
class IKinematics;
class CCustomHUD;
class NET_Packet;
class CSE_Abstract;
class CInifile;

//-----------------------------------------------------------------------------------------------------------
#define CROW_RADIUS (30.f)
#define CROW_RADIUS2 (60.f)

class IPhysicsShell;
class IObjectPhysicsCollision;

class CAttachmentOwner;
class CInventoryOwner;
class CInventoryItem;
class CEntity;
class CEntityAlive;
class CActor;
class CCustomZone;
class CPhysicsShellHolder;
class IInputReceiver;
class CParticlesPlayer;
class CArtefact;
class CCustomMonster;
class CAI_Stalker;
class CScriptEntity;
class CWeapon;
class CExplosive;
class CSpaceRestrictor;
class CAttachableItem;
class CHolderCustom;
class CBaseMonster;
class CShellLauncher; //--#SM+#--
class CBlend;
struct SHit;
class CScriptGameObject;
class CAI_ObjectLocation;
class CScriptBinderObject;
class ai_obstacle;
class animation_movement_controller;
class CCameraBase; //--#SM+#--

template <typename TResult>
class CScriptCallbackEx;
// 28-plan.md S4 (-ucl_workers 1): the worker scope of the UpdateCL dispatcher. A task worker that runs the whole UpdateCL
// of an object in place (the LOD tier "full", see CAI_Stalker::UclWorkerClassify) sets a thread-local scope for that
// object. The effects that must stay on the owner - main's seqParallel list, sounds, the spatial DB / AI locations and the
// physics body moves - are recorded as POD events in the scope and applied by the owner in the drain, at the object's
// position in the workload (the order of the serial walk). With no scope (main, -ucl_workers 0) every helper is the old
// call, bit for bit.
enum EUclWorkerEvent : u8
{
    ucl_event_object_handler = 0, // Device.seqParallel: CAI_Stalker::update_object_handler
    ucl_event_sound_player = 1, // Device.seqParallel: CCustomMonster::update_sound_player
    ucl_event_danger_sound = 2, // CAI_Stalker::sound().play(eStalkerSoundRunningInDanger)
    ucl_event_spatial_move = 3, // CGameObject::spatial_move()
    ucl_event_set_position = 4, // CPHMovementControl::SetPosition, payload x/y/z
    ucl_event_disable_character = 5, // CPHMovementControl::DisableCharacter
    ucl_event_character_velocity = 6, // CPHMovementControl::SetCharacterVelocity (SetVelocity goes through it), x/y/z
    ucl_event_step = 7, // CStepManager::update: the step effects of the owner, payload x = leg mask, y = hud view
    ucl_event_count
};

// Per workload position, one slot set for the root object and one for its child. The most events one object emits in
// its UpdateCL: object_handler 1, danger_sound 1, sound_player 1, spatial_move 1, step 1, and - per frame - set_position
// 1, disable_character 1, character_velocity 2 (move_along_path_body: SetCharacterVelocity and the zero velocity of the
// reached destination) = 9. The 16 slots leave room; an overflow is an error and is reported (see ucl_worker_event).
constexpr u32 ucl_worker_event_slots = 16;

struct UclWorkerEvent
{
    u8 kind;
    u8 pad[3];
    float x, y, z, f;
};

struct UclWorkerScope
{
    UclWorkerEvent* events;
    u32 count;
    u32 max_count;
    u32 frame;
    u16 id;
    u16 overflow;
    CRandom rng; // the object's own generator for the frame (stalker animation arrays): never the shared ::Random
};

ENGINE_API UclWorkerScope* ucl_worker_scope(); // the scope of this thread, nullptr on main / outside the phase
// Records an event for the owner (true), or false when there is no scope / the slots are full (counted in overflow;
// the dispatcher reports it on main after the join and -ucl_workers_verify counts it as an error).
ENGINE_API bool ucl_worker_event(u8 kind, float x = 0.f, float y = 0.f, float z = 0.f, float f = 0.f);
// The generator of the calling thread: the scope's own one on a worker, the shared ::Random on main.
ENGINE_API CRandom& ucl_worker_random();
// 28-plan.md S5 fixes: the safety net of the worker movement gate fired - the frame that the gate (ucl_worker_frame_safe)
// predicted as the kinematic one came to the serial decision with the opposite answer, so the kinematic branch was taken
// instead of ODE / the nearest query. A running count (the dispatcher reports it on main, verify prints it); never
// called on the normal path. The idle and the moving branch share the one count.
ENGINE_API void ucl_worker_note_kick();
inline bool ucl_worker_active() { return ucl_worker_scope() != nullptr; }


class IGameObject;

// 32-frame-spikes.md, always on since 2026-10-18 (their switches ol_relcase_npc_batch, ol_relcase_vision_sorted,
// ol_relcase_cb_scan, ol_relcase_skip_noop, ol_relcase_parallel removed, 41-cvar-cleanup.md):
// R1 - CAI_Stalker::net_RelcaseBatch cleans its own lists of the whole batch in one pass each (batch.contains) instead
// of the whole net_Relcase chain once per destroyed object;
// R2 - RelcaseBatch::contains answers most misses from a 64K-bit pointer hash map (ptr_bits);
// the callback scan - the relcase callbacks look for the batch by walking their lists once with that prefilter:
// Feel::Vision walks a list not longer than 24 x the batch (a longer one - a binary search per batch object in its
// sorted seen/query/diff; a wave of ~130 destroyed objects against ~600 objects in sight: 3 x 130 searches per NPC),
// Feel::Touch calls its per-object relcase only if one of its lists holds a batch object. Same result as before.
// The no-op skip - CGameObject::net_RelcaseBatch returns at once for an object whose class (the type the object
// factory created) keeps CGameObject's empty net_Relcase and net_RelcaseBatch (weapons, ammo, food, outfits, PDA...):
// vanilla called net_Relcase of every such object once per destroyed object (~8300 sleeping objects x the batch).
// The parallel relcase (the cost of every frame with a destroy, ~4 ms for ~1900 stalkers at any batch size) - two parts
// of the relcase run on the task workers, see CObjectList::relcase_objects_batch / relcase_callbacks_batch:
// - the own lists of every active stalker (R1): conditions, memory, sight,
//   movement. The stalker puts them off in the active pass (CObjectList::relcase_defer_parallel) and does there only
//   what other objects share (the agent manager) or what touches physics; the put off parts run right after the active
//   pass, on the workers. The group memory lists go to the first member that reaches them (relcase_first_visit, lock
//   free in this phase);
// - the Feel::Vision callbacks (own lists under own mutex, nothing called back), before the other callbacks.
// Everything else (other classes, the sleeping objects, Feel::Touch, HUD, sound) stays serial, in the same order.
// The objects CGameObject::net_RelcaseBatch skipped (the no-op skip), a running total; only the relcase pass of
// CObjectList (main thread) calls it, which turns the differences into objects/relcase/active_skipped / sleeping_skipped
ENGINE_API extern u32 ol_relcase_noop_skipped;
// 37-destroy-relcase-smooth.md, always on since 2026-10-18 (ol_relcase_sleep_parallel, ol_relcase_skip_noop_script
// removed, see plan 41): the sleeping pass puts off the own part of the stalkers as the active pass does (the corpses:
// ~1000+ late in a fight, ~2 ms of every frame with a destroy), CObjectList::relcase_run_deferred runs it on the task
// workers right after the sleeping pass; the objects the script factory creates (class_registrator.script: weapons,
// food, outfits...) skip the batch too when their exact class keeps the empty net_Relcase of CGameObject.
// Those of ol_relcase_noop_skipped that were script factory objects (a running total, see above)
ENGINE_API extern u32 ol_relcase_noop_script_skipped;

// P17 (plans/optimization_mt/12-relcase.md), always: all objects destroyed in this frame, handed to every
// object at once (IGameObject::net_RelcaseBatch) instead of one net_Relcase per destroyed object. Owned by CObjectList
// and valid only during its relcase pass (CObjectList::relcase_batch() returns it then, nullptr otherwise).
struct RelcaseBatch
{
    IGameObject* const* objects = nullptr; // in destroy_queue order; net_Relcase walks them back to front
    u32 count = 0;
    const IGameObject* const* sorted = nullptr; // the same pointers, ascending: contains() never dereferences
    const u8* id_marks = nullptr; // 0x10000 entries, non-zero for the ID of a destroyed object (0xffff never)
    // R2 (the relcase pass of CObjectList, else nullptr): kPtrBits bits, set for ptr_hash() of every object of the batch - a
    // clear bit means "not in the batch" without the binary search (most lookups miss: ~2000 objects in sight per NPC)
    const u64* ptr_bits = nullptr;
    static constexpr u32 kPtrBits = 0x10000;
    // P17b shortcuts that skip work the batch cannot need are always on: CBaseMonster - no UpdateMemory after the batch
    // if none of it was in the memories; Feel::Vision - feel_visible walked only if a batch object left `query`;
    // Feel::Touch - nothing done with empty lists.

    static u32 ptr_hash(const IGameObject* object)
    {
        const uintptr_t p = reinterpret_cast<uintptr_t>(object);
        return static_cast<u32>((p >> 4) ^ (p >> 20)) & (kPtrBits - 1);
    }

    bool contains(const IGameObject* object) const
    {
        if (ptr_bits)
        {
            const u32 h = ptr_hash(object);
            if (!((ptr_bits[h >> 6] >> (h & 63)) & 1))
                return false;
        }
        u32 lo = 0, hi = count;
        while (lo < hi)
        {
            const u32 mid = (lo + hi) / 2;
            if (sorted[mid] < object)
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo < count && sorted[lo] == object;
    }
    bool contains_id(u16 id) const { return id_marks[id] != 0; }
};

struct GameObjectSavedPosition
{
    u32 dwTime;
    Fvector vPosition;
};

union GameObjectProperties
{
    struct
    {
        u32 net_ID : 16;
        u32 bActiveCounter : 8;
        u32 bEnabled : 1;
        u32 bVisible : 1;
        u32 bDestroy : 1;
        u32 net_Local : 1;
        u32 net_Ready : 1;
        u32 net_SV_Update : 1;
        u32 crow : 1; // DEBUG dump mirror only (DBGGetProps) - live state is CGameObject::m_is_crow, an atomic
        u32 bPreDestroy : 1;
    };
    u32 storage;
};

class XR_NOVTABLE IGameObject
    : public virtual IFactoryObject,
      public virtual ISpatial,
      public virtual ISheduled,
      public virtual IRenderable,
      public virtual ICollidable
{
public:
    using visual_callback = void(*)(IKinematics*);
    using CALLBACK_VECTOR = svector<visual_callback, 6>;
    using CALLBACK_VECTOR_IT = CALLBACK_VECTOR::iterator;
    using CScriptCallbackExVoid = CScriptCallbackEx<void>;
    // typedef xr_map<GameObject::ECallbackType, CScriptCallbackExVoid> CALLBACK_MAP;
    // typedef CALLBACK_MAP::iterator CALLBACK_MAP_IT;

    virtual ~IGameObject() = 0;
// derived interfaces: some functions declared as final in base classes
// IFactoryObject
// virtual CLASS_ID &GetClassId() override = 0;
// virtual IFactoryObject *_construct() override = 0;
// ~IFactoryObject
// ISpatial
// virtual bool spatial_inside() override = 0;
// virtual void spatial_register() override = 0;
// virtual void spatial_unregister() override = 0;
// virtual void spatial_move() override = 0;
// virtual Fvector spatial_sector_point() override = 0;
// virtual void spatial_updatesector() override = 0;
// virtual IGameObject *dcast_GameObject() override = 0;
// virtual Feel::Sound *dcast_FeelSound() override = 0;
// virtual IRenderable *dcast_Renderable() override = 0;
// virtual IRender_Light *dcast_Light() override = 0;
// ~ISpatial
// IScheduled
// virtual SchedulerData &GetSchedulerData() override = 0;
// virtual float shedule_Scale() override = 0;
// virtual void shedule_Update(u32 dt) override = 0; // Called by sheduler
// virtual shared_str shedule_Name() const override = 0;
// virtual bool shedule_Needed() override = 0;
// ~ISheduled
// IRenderable
// virtual RenderData &GetRenderData() override = 0;
// virtual void renderable_Render(IRenderable* root) override = 0;
// virtual IRender_ObjectSpecific *renderable_ROS() override = 0;
// virtual bool renderable_ShadowGenerate() override = 0;
// virtual bool renderable_ShadowReceive() override = 0;
// ~IRenderable
// ICollidable
// virtual void SetCForm(ICollisionForm *cform) override = 0;
// virtual ICollisionForm *GetCForm() const override = 0;
// ~ICollidable
#ifdef DEBUG
    virtual u32 GetDbgUpdateFrame() const = 0;
    virtual void SetDbgUpdateFrame(u32 value) = 0;
#endif
    virtual u32 GetUpdateFrame() const = 0;
    virtual void SetUpdateFrame(u32 value) = 0;
    virtual u32 GetCrowUpdateFrame() const = 0;
    virtual void SetCrowUpdateFrame(u32 value) = 0;
// Crow-MODE
// if (object_is_visible)
// if (object_is_near)
// if (object_is_crow_always)
#ifdef DEBUG
    virtual void DBGGetProps(GameObjectProperties& p) const = 0;
#endif
    virtual void MakeMeCrow() = 0;
    virtual void IAmNotACrowAnyMore() = 0;
    virtual bool AlwaysTheCrow() = 0;
    virtual bool AmICrow() const = 0;
    // Network
    virtual bool Local() const = 0;
    virtual bool Remote() const = 0;
    virtual u16 ID() const = 0;
    virtual void setID(u16 id) = 0;
    virtual bool Ready() = 0;
    virtual bool GetTmpPreDestroy() const = 0;
    virtual void SetTmpPreDestroy(bool b) = 0;
    // Parentness
    virtual IGameObject* H_Parent() = 0;
    virtual const IGameObject* H_Parent() const = 0;
    virtual IGameObject* H_Root() = 0;
    virtual const IGameObject* H_Root() const = 0;
    virtual IGameObject* H_SetParent(IGameObject* obj, bool justBeforeDestroy = false) = 0;
    // Geometry xform
    virtual void Center(Fvector& center) const = 0;
    virtual const Fmatrix& XFORM() const = 0;
    virtual Fmatrix& XFORM() = 0;
    virtual void spatial_update(float eps_P, float eps_R) = 0;
    virtual Fvector& Direction() = 0;
    virtual const Fvector& Direction() const = 0;
    virtual Fvector& Position() = 0;
    virtual const Fvector& Position() const = 0;
    virtual float Radius() const = 0;
    virtual const Fbox& BoundingBox() const = 0;
    virtual IRender_Sector::sector_id_t Sector() = 0;
    virtual IRender_ObjectSpecific* ROS() = 0;
    // Accessors and converters
    virtual IRenderVisual* Visual() const = 0;
    virtual void OnChangeVisual() = 0;
    virtual IPhysicsShell* physics_shell() = 0;
    virtual const IObjectPhysicsCollision* physics_collision() = 0;
    // Name management
    virtual shared_str cName() const = 0;
    virtual void cName_set(shared_str N) = 0;
    virtual shared_str cNameSect() const = 0;
    virtual pcstr cNameSect_str() const = 0;
    virtual void cNameSect_set(shared_str N) = 0;
    virtual shared_str cNameVisual() const = 0;
    virtual void cNameVisual_set(shared_str N) = 0;
    // Properties
    virtual void processing_activate() = 0; // request to enable UpdateCL
    virtual void processing_deactivate() = 0; // request to disable UpdateCL
    virtual bool processing_enabled() = 0;
    virtual void setVisible(bool _visible) = 0;
    virtual bool getVisible() const = 0;
    virtual void setEnabled(bool _enabled) = 0;
    virtual bool getEnabled() const = 0;
    virtual void setDestroy(bool _destroy) = 0;
    virtual bool getDestroy() const = 0;
    virtual void setLocal(bool _local) = 0;
    virtual bool getLocal() const = 0;
    virtual void setSVU(bool _svu) = 0;
    virtual bool getSVU() const = 0;
    virtual void setReady(bool _ready) = 0;
    virtual bool getReady() const = 0;
    // ~Properties
    virtual void Load(pcstr section) = 0;
    virtual void PostLoad(pcstr section) = 0; //--#SM+#--
    // Update
    virtual void PreUpdateCL() = 0;
    virtual void UpdateCL() = 0; // Called each frame, so no need for dt
    virtual void PostUpdateCL(bool bUpdateCL_disabled) = 0; //--#SM+#-- Вызывается всегда, в отличии от UpdateCL [called always for object regardless of it being active\sleep]
    // 28-plan.md S4 (-ucl_workers 1): the UpdateCL worker contract of IGameObject (default: the object stays the owner).
    // UclWorkerClassify is the read-only gate, called in the parallel PreUpdateCL pass before any UpdateCL of the frame;
    // UclWorkerUpdate runs the whole UpdateCL in place on a task worker (the scope is set) and returns false if the gate
    // of the tile disagrees before any write (the drain then runs the serial path). UclWorkerCheckState is the verify
    // post-check of the object's fields in the drain.
    virtual bool UclWorkerClassify() { return false; }
    virtual bool UclWorkerUpdate() { return false; }
    virtual void UclWorkerApplyEvent(const UclWorkerEvent&) {}
    virtual bool UclWorkerCheckState() { return true; }
    // Position stack
    virtual u32 ps_Size() const = 0;
    virtual GameObjectSavedPosition ps_Element(u32 id) const = 0;
    virtual void ForceTransform(const Fmatrix& m) = 0;
    virtual void ForceTransformAndDirection(const Fmatrix& m) = 0;
    // HUD
    virtual void OnHUDDraw(u32 context_id, CCustomHUD* hud, IRenderable* root) = 0;
    virtual void OnRenderHUD(IGameObject* pCurViewEntity) = 0; //--#SM+#--
    virtual void OnOwnedCameraMove(CCameraBase* pCam, float fOldYaw, float fOldPitch) = 0; //--#SM+#--
    // Active/non active
    virtual void OnH_B_Chield() = 0; // before
    virtual void OnH_B_Independent(bool justBeforeDestroy) = 0;
    virtual void OnH_A_Chield() = 0; // after
    virtual void OnH_A_Independent() = 0;
    virtual void On_SetEntity() = 0;
    virtual void On_LostEntity() = 0;
    virtual bool register_schedule() const = 0;
    virtual Fvector get_new_local_point_on_mesh(u16& boneId) const = 0;
    virtual Fvector get_last_local_point_on_mesh(const Fvector& lastPoint, u16 boneId) const = 0;
    // CGameObject
    // functions used for avoiding most of the smart_cast
    virtual CAttachmentOwner* cast_attachment_owner() = 0;
    virtual CInventoryOwner* cast_inventory_owner() = 0;
    virtual CInventoryItem* cast_inventory_item() = 0;
    virtual CEntity* cast_entity() = 0;
    virtual CEntityAlive* cast_entity_alive() = 0;
    virtual CActor* cast_actor() = 0;
    virtual CCustomZone* cast_custom_zone() = 0;
    virtual CPhysicsShellHolder* cast_physics_shell_holder() = 0;
    virtual IInputReceiver* cast_input_receiver() = 0;
    virtual CParticlesPlayer* cast_particles_player() = 0;
    virtual CArtefact* cast_artefact() = 0;
    virtual CCustomMonster* cast_custom_monster() = 0;
    virtual CAI_Stalker* cast_stalker() = 0;
    virtual CScriptEntity* cast_script_entity() = 0;
    virtual CWeapon* cast_weapon() = 0;
    virtual CExplosive* cast_explosive() = 0;
    virtual CSpaceRestrictor* cast_restrictor() = 0;
    virtual CAttachableItem* cast_attachable_item() = 0;
    virtual CHolderCustom* cast_holder_custom() = 0;
    virtual CBaseMonster* cast_base_monster() = 0;
    virtual CShellLauncher* cast_shell_launcher() = 0; //--#SM+#--
    virtual bool feel_touch_on_contact(IGameObject* obj) = 0;
    // Utilities
    // XXX: move out
    // static void u_EventGen(NET_Packet& P, u32 type, u32 dest);
    // static void u_EventSend(NET_Packet& P, u32 dwFlags = DPNSEND_GUARANTEED);
    // Methods
    // object serialization
    virtual void net_Save(NET_Packet& packet) = 0;
    virtual void net_Load(IReader& reader) = 0;
    virtual bool net_SaveRelevant() = 0;
    virtual void net_Export(NET_Packet& packet) = 0; // export to server
    virtual void net_Import(NET_Packet& packet) = 0; // import from server
    virtual bool net_Spawn(CSE_Abstract* entity) = 0;
    virtual void net_Destroy() = 0;
    virtual void net_ImportInput(NET_Packet& packet) = 0;
    virtual bool net_Relevant() = 0; // relevant for export to server
    virtual void net_MigrateInactive(NET_Packet& packet) = 0;
    virtual void net_MigrateActive(NET_Packet& packet) = 0;
    virtual void net_Relcase(IGameObject* obj) = 0; // destroy all links to another objects
    // P17: net_Relcase for all objects destroyed this frame in one call. Same result as calling
    // net_Relcase for batch.objects back to front (what CGameObject does); shared containers are cleaned once per batch.
    virtual void net_RelcaseBatch(const RelcaseBatch& batch) = 0;
    virtual void save(NET_Packet& packet) = 0;
    virtual void load(IReader& reader) = 0;
    virtual void OnEvent(NET_Packet& packet, u16 type) = 0;
    virtual void Hit(SHit* hit) = 0;
    virtual void SetHitInfo(IGameObject* who, IGameObject* weapon, s16 element, Fvector pos, Fvector dir) = 0;
    virtual bool BonePassBullet(int boneId) = 0;
    // игровое имя объекта
    virtual pcstr Name() const = 0;
    virtual bool IsVisibleForZones() = 0;
    virtual bool NeedToDestroyObject() const = 0;
    virtual void DestroyObject() = 0;
    // animation_movement_controller
    virtual void create_anim_mov_ctrl(CBlend* blend, Fmatrix* startPos, bool localAnimation) = 0;
    virtual void destroy_anim_mov_ctrl() = 0;
    virtual void update_animation_movement_controller() = 0;
    virtual bool animation_movement_controlled() const = 0;
    virtual const animation_movement_controller* animation_movement() const = 0;
    virtual animation_movement_controller* animation_movement() = 0;
    // Game-specific events
    virtual bool UsedAI_Locations() = 0;
    virtual bool TestServerFlag(u32 flag) const = 0;
    virtual bool can_validate_position_on_spawn() = 0;
#ifdef DEBUG
    virtual bool ShouldProcessOnRender() const = 0;
    virtual void ShouldProcessOnRender(bool should_process) = 0;
    virtual void OnRender() = 0;
#endif
    virtual void reinit() = 0;
    virtual void reload(pcstr section) = 0;
    // network
    virtual bool object_removed() const = 0;
    virtual void make_Interpolation() = 0; // interpolation from last visible to corrected position/rotation
    virtual void PH_B_CrPr() = 0; // actions & operations before physic correction-prediction steps
    virtual void PH_I_CrPr() = 0; // actions & operations after correction before prediction steps
#ifdef DEBUG
    virtual void PH_Ch_CrPr() = 0;
    virtual void dbg_DrawSkeleton() = 0;
#endif
    virtual void PH_A_CrPr() = 0; // actions & operations after phisic correction-prediction steps
    virtual void CrPr_SetActivationStep(u32 step) = 0;
    virtual u32 CrPr_GetActivationStep() = 0;
    virtual void CrPr_SetActivated(bool activate) = 0;
    virtual bool CrPr_IsActivated() = 0;
    // ~network
    virtual const SRotation Orientation() const = 0;
    virtual bool use_parent_ai_locations() const = 0;
    virtual void add_visual_callback(visual_callback callback) = 0;
    virtual void remove_visual_callback(visual_callback callback) = 0;
    virtual CALLBACK_VECTOR& visual_callbacks() = 0;
    virtual CScriptGameObject* lua_game_object() const = 0;
    virtual int clsid() const = 0;
    virtual CInifile* spawn_ini() = 0;
    virtual CAI_ObjectLocation& ai_location() const = 0;
    virtual bool is_spawned() const = 0;
    virtual u32 spawn_time() const = 0;
    virtual const ALife::_STORY_ID& story_id() const = 0;
    virtual u32 ef_creature_type() const = 0;
    virtual u32 ef_equipment_type() const = 0;
    virtual u32 ef_main_weapon_type() const = 0;
    virtual u32 ef_anomaly_type() const = 0;
    virtual u32 ef_weapon_type() const = 0;
    virtual u32 ef_detector_type() const = 0;
    virtual bool natural_weapon() const = 0;
    virtual bool natural_detector() const = 0;
    virtual bool use_center_to_aim() const = 0;
    virtual void MoveTo(const Fvector& pos) = 0;
    virtual CScriptCallbackExVoid& callback(GameObject::ECallbackType type) const = 0;
    virtual pcstr visual_name(CSE_Abstract* entity) = 0;
    virtual void On_B_NotCurrentEntity() = 0;
    virtual bool is_ai_obstacle() const = 0;
    virtual ai_obstacle& obstacle() const = 0;
    virtual void on_matrix_change(const Fmatrix& prev) = 0;
    // UsableScriptObject functions
    virtual bool use(IGameObject* obj) = 0;
    // строчка появляющаяся при наведении на объект (если NULL, то нет)
    virtual pcstr tip_text() = 0;
    virtual void set_tip_text(pcstr text) = 0;
    virtual void set_tip_text_default() = 0;
    // можно ли использовать объект стандартным (не скриптовым) образом
    virtual bool nonscript_usable() = 0;
    virtual void set_nonscript_usable(bool usable) = 0;
    virtual CScriptBinderObject* GetScriptBinderObject() = 0;
    virtual void SetScriptBinderObject(CScriptBinderObject* obj) = 0;
};

inline IGameObject::~IGameObject() = default;
