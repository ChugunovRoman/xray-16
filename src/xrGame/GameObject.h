// GameObject.h: interface for the CGameObject class.
//
//////////////////////////////////////////////////////////////////////

#pragma once
#if !defined(AFX_GAMEOBJECT_H__3DA72D03_C759_4688_AEBB_89FA812AA873__INCLUDED_)
#define AFX_GAMEOBJECT_H__3DA72D03_C759_4688_AEBB_89FA812AA873__INCLUDED_

#include <atomic>
#include <functional>
#include <type_traits>
#include <utility>

#include "xrEngine/xr_object.h"

#include "xrServer_Space.h"
#include "alife_space.h"
#include "script_binder.h"
#include "Hit.h"
#include "game_object_space.h"

#include "xrScriptEngine/script_space_forward.hpp"

class CPhysicsShell;
class CSE_Abstract;
class CPHSynchronize;
class CScriptGameObject;
class CInventoryItem;
class CEntity;
class CEntityAlive;
class CInventoryOwner;
class CActor;
class CPhysicsShellHolder;
class CParticlesPlayer;
class CCustomZone;
class IInputReceiver;
class CArtefact;
class CCustomMonster;
class CAI_Stalker;
class CScriptEntity;
class CAI_ObjectLocation;
class CWeapon;
class CExplosive;
class CHolderCustom;
class CAttachmentOwner;
class CBaseMonster;
class CSpaceRestrictor;
class CAttachableItem;
class animation_movement_controller;
class CBlend;
class ai_obstacle;

class IKinematics;

template <typename _return_type>
class CScriptCallbackEx;

#pragma pack(push, 4)
class CGameObject : public IGameObject,
                    public FactoryObjectBase,
                    public SpatialBase,
                    public ScheduledBase,
                    public RenderableBase,
                    public CollidableBase
{
    // Some property variables
    GameObjectProperties Props;
public:
    shared_str NameObject;
    shared_str NameSection;
    shared_str NameVisual;

    bool m_spawned;

protected:
    void spatial_refresh_bounds() override;
    // Parentness
    IGameObject* Parent;
    // Geometric (transformation)
    svector<GameObjectSavedPosition, 4> PositionStack;
#ifdef DEBUG
    u32 dbg_update_cl;
#endif
    u32 dwFrame_UpdateCL;
    std::atomic_uint32_t dwFrame_AsCrow;
    // (crow_src, crow_frame) packed via xray::perf::PackCrow/Unpack* - one atomic, read/written together.
    // See xrCore/Profiling/PerfMetrics.hpp for why: two separate atomics let UpdateCL() observe a torn
    // pair (an old frame with a new src, or vice versa) across two concurrent MakeMeCrow() writes.
    std::atomic<u64> m_crow_packed{0};
    std::atomic<u32> m_main_pass_frame{0};
    // Explicit opt-in for scenario participants whose travel/combat must keep
    // progressing at the same rate outside the camera's regular update radius.
    std::atomic_bool m_force_client_update{false};
    // Bones prepass: the frame this object was last noted for the next frame's bones prepass (renderable_Render,
    // any pass, any render thread); dedups the note to once per frame. See CLevel::BonesPrepassNote.
    std::atomic<u32> m_bones_prepass_note_frame{0};
    // The frame of the last UpdateCLSkippedRoot() (stage 3, the UpdateCL LOD); 0 = never. Main thread only
    u32 m_ucl_lod_skip_frame{0};

public:
    void force_client_update(bool enabled) { m_force_client_update.store(enabled, std::memory_order_relaxed); }
    // Seen in the main render pass (frustum + HOM passed; shadow passes do not count) within the last `frames`
    // frames. The render of frame F runs before the UpdateCL of frame F+1, so 1 = "on screen last frame".
    bool rendered_in_main_pass(u32 frames = 1) const;
    // Drawn in any render pass (main view, shadows, lights, SVP) within the last `frames` frames: the note of the
    // bones prepass (renderable_Render). Shadow-only = this and not rendered_in_main_pass() (24-critical-path.md, M1)
    bool rendered_in_any_pass(u32 frames = 1) const;

protected:
    void UpdateCLCrow(const Fvector& position);

    // Props.crow used to live in the GameObjectProperties bitfield union alongside bEnabled/bVisible/
    // bDestroy/net_*/bPreDestroy. MakeMeCrow() can run on a shadow-pass worker thread while those other
    // bits are written from the main/game thread, and a bitfield write is a read-modify-write of the
    // whole storage unit - a data race. Kept as its own atomic instead; Props.crow stays declared only
    // as a DEBUG dump mirror (see DBGGetProps below), never the live state.
    std::atomic<bool> m_is_crow{false};

private:
    shared_str m_sTipText;
    bool m_bNonscriptUsable;
    Flags32 m_server_flags;
    CAI_ObjectLocation* m_ai_location;
    ALife::_STORY_ID m_story_id;
    animation_movement_controller* m_anim_mov_ctrl;
    bool m_bCrPr_Activated;
    u32 m_dwCrPr_ActivationStep;
    mutable CScriptGameObject* m_lua_game_object;
    int m_script_clsid;
    u32 m_spawn_time;
    struct Callbacks;
    Callbacks* m_callbacks;
    ai_obstacle* m_ai_obstacle;
    Fmatrix m_previous_matrix;
    CALLBACK_VECTOR m_visual_callback;

protected:
    CScriptBinder scriptBinder;
    // Anti-synchronization: script binder can cause large luabind_update spikes when many objects
    // run in the same frame. We throttle binder per-object using a next-call timestamp.
    u32 m_next_script_binder_update_time{0};
    // Stage D, W3-1: engine gate of the Lua NPC binder. Phase timers of the
    // motivator binder (medium, slow, switch, callback: the same as its is_bucket_due) and the mask of the
    // current update; consumer = the Lua binder reads the mask, so the engine may skip calls it does not need.
    struct BinderGate
    {
        u32 interval[4]{};
        u32 next[4]{};
        u32 mask{};
        bool consumer{};
    };
    BinderGate m_binder_gate;

    bool binder_gate_update(u32 now); // GameObject.cpp: computes the mask, false = skip the Lua binder update

    // plans/lua_to_cpp/57-gw-eoc-next-steps.md, L2 step D (engine gate of the restrictor and camp binders): the least
    // time between two Lua binder updates, asked by the binder itself (game_object:set_binder_interval). 0 = every
    // update, as before (the default; reset on net_Spawn). Not saved: the binder asks again after a load.
    u32 m_binder_interval{0};
    u32 m_binder_interval_next{0}; // Device.dwTimeGlobal of the next due call while m_binder_interval != 0
    bool binder_interval_due(u32 now); // GameObject.cpp: false = skip the Lua binder update this pass
    void binder_interval_schedule(u32 now); // GameObject.cpp: the next due call after a call at now

public:
    // The phase mask of this binder update, 0 when the engine gate is off (see motivator_binder:update)
    u32 binder_phase_mask()
    {
        m_binder_gate.consumer = true;
        return m_binder_gate.mask;
    }
    // L2 step D: interval_ms 0 = call the Lua binder on every update again (from the next update on); > 0 = at most
    // once per interval_ms (clamped to kBinderIntervalMax). Only the Lua binder update is skipped: the rest of
    // shedule_Update and the engine events of the binder pass (npc_on_update, actor_on_update) are not touched.
    static constexpr u32 kBinderIntervalMax = 10000;
    void set_binder_interval(u32 interval_ms);
    u32 binder_interval() const { return m_binder_interval; }

protected:
    bool m_bObjectRemoved;
    CInifile* m_ini_file;
    bool m_client_updated{};
#ifdef DEBUG
    bool m_should_process_onrender{};
#endif
    // 32-frame-spikes.md, the no-op skip: the class keeps the empty net_Relcase / net_RelcaseBatch of CGameObject
    // (set by the object factory from the type it created, ObjectFactory::client_object_created)
    bool m_relcase_noop{};
    // 37-destroy-relcase-smooth.md (always on since 2026-10-18): the same for an object of the script factory
    // (class_registrator.script), by its exact class (ObjectFactory::script_client_object_created)
    bool m_relcase_noop_script{};

public:
    CGameObject();
    virtual ~CGameObject();
// XXX: review
#ifdef DEBUG
    virtual u32 GetDbgUpdateFrame() const override { return dbg_update_cl; }
    virtual void SetDbgUpdateFrame(u32 value) override { dbg_update_cl = value; }
#endif
    virtual u32 GetUpdateFrame() const override { return dwFrame_UpdateCL; }
    virtual void SetUpdateFrame(u32 value) override { dwFrame_UpdateCL = value; }
    virtual u32 GetCrowUpdateFrame() const override { return dwFrame_AsCrow; }
    virtual void SetCrowUpdateFrame(u32 value) override { dwFrame_AsCrow = value; }
#ifdef DEBUG
    virtual void DBGGetProps(GameObjectProperties& p) const override
    {
        p = Props;
        p.crow = m_is_crow.load(std::memory_order_relaxed) ? 1 : 0;
    }
#endif
    virtual void MakeMeCrow() override;
    virtual void IAmNotACrowAnyMore() override { m_is_crow.store(false, std::memory_order_relaxed); }
    virtual bool AlwaysTheCrow() override { return m_force_client_update.load(std::memory_order_relaxed); }
    virtual bool AmICrow() const override { return m_is_crow.load(std::memory_order_relaxed); }
    // Network
    virtual bool Local() const override { return Props.net_Local; }
    virtual bool Remote() const override { return !Props.net_Local; }
    virtual u16 ID() const override { return Props.net_ID; }
    virtual void setID(u16 _ID) override { Props.net_ID = _ID; }
    virtual bool GetTmpPreDestroy() const override { return Props.bPreDestroy; }
    virtual void SetTmpPreDestroy(bool b) override { Props.bPreDestroy = b; }
    virtual float shedule_Scale() const override { return Device.vCameraPosition.distance_to(Position()) / 200.f; }
    virtual bool shedule_Needed() override;
    virtual void shedule_Update(u32 dt) override;
    // Parentness
    virtual IGameObject* H_Parent() override { return Parent; }
    virtual const IGameObject* H_Parent() const override { return Parent; }
    virtual IGameObject* H_Root() override { return Parent ? Parent->H_Root() : this; }
    virtual const IGameObject* H_Root() const override { return Parent ? Parent->H_Root() : this; }
    virtual IGameObject* H_SetParent(IGameObject* O, bool just_before_destroy = false) override;
    // Geometry xform
    virtual void Center(Fvector& C) const override;
    virtual const Fmatrix& XFORM() const override
    {
        VERIFY(_valid(renderable.xform));
        return renderable.xform;
    }
    virtual Fmatrix& XFORM() override { return renderable.xform; }
    virtual void spatial_register() override;
    virtual void spatial_unregister() override;
    virtual void spatial_move() override;
    virtual void spatial_update(float eps_P, float eps_R) override;
    virtual IGameObject* dcast_GameObject() override { return this; }
    virtual IRenderable* dcast_Renderable() override { return this; }
    virtual Fvector& Direction() override { return renderable.xform.k; }
    virtual const Fvector& Direction() const override { return renderable.xform.k; }
    virtual Fvector& Position() override { return renderable.xform.c; }
    virtual const Fvector& Position() const override { return renderable.xform.c; }
    virtual float Radius() const override;
    virtual const Fbox& BoundingBox() const override;
    virtual IRender_Sector::sector_id_t Sector() override { return H_Root()->GetSpatialData().sector_id; }
    virtual IRender_ObjectSpecific* ROS() override { return RenderableBase::renderable_ROS(); }
    virtual bool renderable_ShadowGenerate() override { return TRUE; }
    virtual bool renderable_ShadowReceive() override { return TRUE; }
    // Accessors and converters
    virtual IRenderVisual* Visual() const override { return renderable.visual; }
    virtual IPhysicsShell* physics_shell() override { return nullptr; }
    virtual const IObjectPhysicsCollision* physics_collision() override { return nullptr; }
    // Name management
    virtual shared_str cName() const override { return NameObject; }
    virtual void cName_set(shared_str N) override;
    virtual shared_str cNameSect() const override { return NameSection; }
    virtual LPCSTR cNameSect_str() const override { return NameSection.c_str(); }
    virtual void cNameSect_set(shared_str N) override;
    virtual shared_str cNameVisual() const override { return NameVisual; }
    virtual void cNameVisual_set(shared_str N) override;
    // Recreate render model from disk even when cNameVisual is unchanged (dev: mesh/bone edits).
    void ReloadVisualFromDisk();
    // Game/render overlap (plans/optimization_mt/16-b2-overlap-races.md, B2.2). True on the dedicated Game logic
    // thread while it runs in parallel with the main-thread render: a change of what the render reads (the visual,
    // the attachments) made there must wait for the end of the frame, see PostJoinForObject.
    static bool ShouldDeferToPostJoin();
    // Runs fn on the main thread at the end of the frame (CRenderDevice::PostJoin: the Game thread, the physics step
    // and the render are joined) if the object with this ID is still online and not being destroyed.
    static void PostJoinForObject(u16 id, std::function<void(CGameObject&)> fn);
    virtual shared_str shedule_Name() const override { return cName(); };
    // Properties
    virtual void processing_activate() override; // request to enable UpdateCL
    virtual void processing_deactivate() override; // request to disable UpdateCL
    virtual bool processing_enabled() override { return !!Props.bActiveCounter; }
    virtual void setVisible(bool _visible) override;
    virtual bool getVisible() const override { return Props.bVisible; }
    virtual void setEnabled(bool _enabled) override;
    virtual bool getEnabled() const override { return Props.bEnabled; }
    virtual void setDestroy(bool _destroy) override;
    virtual bool getDestroy() const override
    {
        if (this)
            return Props.bDestroy;
        return false;
    }
    virtual void setLocal(bool _local) override { Props.net_Local = _local ? 1 : 0; }
    virtual bool getLocal() const override { return Props.net_Local; }
    virtual void setSVU(bool _svu) override { Props.net_SV_Update = _svu ? 1 : 0; }
    virtual bool getSVU() const override { return Props.net_SV_Update; }
    virtual void setReady(bool _ready) override { Props.net_Ready = _ready ? 1 : 0; }
    virtual bool getReady() const override { return Props.net_Ready; }
    // functions used for avoiding most of the smart_cast
    virtual CAttachmentOwner* cast_attachment_owner() override { return NULL; }
    virtual CInventoryOwner* cast_inventory_owner() override { return NULL; }
    virtual CInventoryItem* cast_inventory_item() override { return NULL; }
    virtual CEntity* cast_entity() override { return NULL; }
    virtual CEntityAlive* cast_entity_alive() override { return NULL; }
    virtual CActor* cast_actor() override { return NULL; }
    CGameObject* cast_game_object() { return this; }
    virtual CCustomZone* cast_custom_zone() override { return NULL; }
    virtual CPhysicsShellHolder* cast_physics_shell_holder() override { return NULL; }
    virtual IInputReceiver* cast_input_receiver() override { return NULL; }
    virtual CParticlesPlayer* cast_particles_player() override { return NULL; }
    virtual CArtefact* cast_artefact() override { return NULL; }
    virtual CCustomMonster* cast_custom_monster() override { return NULL; }
    virtual CAI_Stalker* cast_stalker() override { return NULL; }
    virtual CScriptEntity* cast_script_entity() override { return NULL; }
    virtual CWeapon* cast_weapon() override { return NULL; }
    virtual CExplosive* cast_explosive() override { return NULL; }
    virtual CSpaceRestrictor* cast_restrictor() override { return NULL; }
    virtual CAttachableItem* cast_attachable_item() override { return NULL; }
    virtual CHolderCustom* cast_holder_custom() override { return NULL; }
    virtual CBaseMonster* cast_base_monster() override { return NULL; }
    CShellLauncher* cast_shell_launcher() override { return nullptr; }
    virtual bool feel_touch_on_contact(IGameObject*) override { return TRUE; }
    // Utilities
    // XXX: move out
    static void u_EventGen(NET_Packet& P, u32 type, u32 dest);
    static void u_EventSend(NET_Packet& P, u32 dwFlags = 0x0008 /*DPNSEND_GUARANTEED*/);
    // Methods
    virtual void Load(LPCSTR section) override;
    void PostLoad(LPCSTR section) override; //--#SM+#--
    void PreUpdateCL() override;
    bool preparedCameraDistance(const Fvector& position, float& squared) const;
    bool updateMatrixUnchanged() const;
    virtual void UpdateCL() override; // Called each frame, so no need for dt
    // For an override of UpdateCL that has nothing to do this frame and returns without calling the inherited one:
    // what CGameObject::UpdateCL would still have done for a child object - stay in the update list by the crow
    // rules (by the position of the root: the own XFORM of a skipped child is not refreshed). A child only
    // (H_Parent() != nullptr): a root object also needs its spatial and physics part.
    // A1 of plans/world_simulation/28-s6c-weapon-fast.md: the root is given by the caller (it already has the parent,
    // H_Root() of the child is a walk up the parents more) - root != nullptr, its Position() is what the rules use
    void UpdateCLSkippedChild(IGameObject* root);
    // The same for a root object (no parent) whose UpdateCL is skipped by the update-rate LOD (CAI_Stalker,
    // stage 3 of plans/optimization_arch/NPC_UPDATECL_WORKERS_2026-10-08.md): what CGameObject::UpdateCL would still
    // have done - the spatial DB, the crow rules (by the own position), the obstacle on a moved XFORM - and the mark
    // ucl_lod_skipped_this_frame() for the children, updated right after their root (CObjectList::SingleUpdate)
    void UpdateCLSkippedRoot();
    // UpdateCLSkippedRoot() ran this frame: the UpdateCL of this root object was skipped by the LOD. A child (the
    // weapon in the hands) may then skip its own one if it has nothing to do (CWeapon::TrySkipNpcUpdateCL, the
    // skip_owner_lod reason of CWeapon::NpcSkipReasons)
    bool ucl_lod_skipped_this_frame() const;
    // UpdateCLSkippedRoot() ran in the previous frame: this full UpdateCL ends a run of LOD skips, its time delta
    // covers several frames (CCustomMonster::UpdateCL lifts its 100 ms clamp for it)
    bool ucl_lod_skipped_last_frame() const;
    void PostUpdateCL(bool bUpdateCL_disabled) override; //--#SM+#--
    virtual void OnChangeVisual() override;
    // object serialization
    virtual void net_Save(NET_Packet& packet) override;
    virtual void net_Load(IReader& reader) override;
    virtual bool net_SaveRelevant() override;
    virtual void net_Export(NET_Packet& packet) override {} // export to server
    virtual void net_Import(NET_Packet& packet) override {} // import from server
    virtual bool net_Spawn(CSE_Abstract* entity) override;
    virtual void net_Destroy() override;
    virtual void net_ImportInput(NET_Packet& packet) override {}
    virtual bool net_Relevant() override { return getLocal(); } // send messages only if active and local
    virtual void net_MigrateInactive(NET_Packet& packet) override { Props.net_Local = FALSE; }
    virtual void net_MigrateActive(NET_Packet& packet) override { Props.net_Local = TRUE; }
    virtual void net_Relcase(IGameObject* O) override; // destroy all links to another objects
    // P17: net_Relcase for batch.objects back to front, as vanilla CObjectList did per destroyed object
    virtual void net_RelcaseBatch(const RelcaseBatch& batch) override;
    void relcase_noop(bool value) { m_relcase_noop = value; }
    void relcase_noop_script(bool value) { m_relcase_noop_script = value; }
    virtual void save(NET_Packet& output_packet) override;
    virtual void load(IReader& input_packet);
    // Position stack
    virtual u32 ps_Size() const override { return PositionStack.size(); }
    virtual GameObjectSavedPosition ps_Element(u32 ID) const override;

    virtual void ForceTransform(const Fmatrix& m) override {}
    void ForceTransformAndDirection(const Fmatrix& m) override { ForceTransform(m); }

    void OnHUDDraw(u32 context_id, CCustomHUD* /*hud*/, IRenderable* /*root*/) override {}
    void OnRenderHUD(IGameObject* pCurViewEntity) override {} //--#SM+#--
    void OnOwnedCameraMove(CCameraBase* pCam, float fOldYaw, float fOldPitch) override  {} //--#SM+#--
    virtual bool Ready() override { return getReady(); } // update only if active and fully initialized by/for network
    void renderable_Render(u32 context_id, IRenderable* root) override;
    virtual void OnEvent(NET_Packet& P, u16 type) override;
    virtual void Hit(SHit* pHDS) override {}
    virtual void SetHitInfo(IGameObject* who, IGameObject* weapon, s16 element, Fvector Pos, Fvector Dir) override {}
    virtual bool BonePassBullet(int boneID) override { return FALSE; }
    //игровое имя объекта
    virtual LPCSTR Name() const override;
    // Active/non active
    virtual void OnH_B_Chield() override; // before
    virtual void OnH_B_Independent(bool just_before_destroy) override;
    virtual void OnH_A_Chield() override; // after
    virtual void OnH_A_Independent() override;
    virtual void On_SetEntity() override {}
    virtual void On_LostEntity() override {}
    virtual bool register_schedule() const override { return true; }
    virtual Fvector get_new_local_point_on_mesh(u16& bone_id) const override;
    virtual Fvector get_last_local_point_on_mesh(const Fvector& last_point, u16 bone_id) const override;
    virtual bool IsVisibleForZones() override { return true; }
    virtual bool NeedToDestroyObject() const override;
    virtual void DestroyObject() override;
    // animation_movement_controller
    virtual void create_anim_mov_ctrl(CBlend* b, Fmatrix* start_pose, bool local_animation) override;
    virtual void destroy_anim_mov_ctrl() override;
    virtual void update_animation_movement_controller();
    virtual bool animation_movement_controlled() const override;
    virtual const animation_movement_controller* animation_movement() const override { return m_anim_mov_ctrl; }
    virtual animation_movement_controller* animation_movement() override { return m_anim_mov_ctrl; }
    // Game-specific events
    virtual bool UsedAI_Locations() override;
    virtual bool TestServerFlag(u32 Flag) const override;
    virtual bool can_validate_position_on_spawn() override { return true; }
#ifdef DEBUG
    bool ShouldProcessOnRender() const override { return m_should_process_onrender; }
    void ShouldProcessOnRender(bool should_process) override { m_should_process_onrender = should_process; }
    virtual void OnRender() override;
#endif
    virtual void reinit() override;
    virtual void reload(LPCSTR section) override;
    ///////////////////// network /////////////////////////////////////////
    virtual bool object_removed() const override { return m_bObjectRemoved; }
    virtual void make_Interpolation() override {} // interpolation from last visible to corrected position/rotation
    virtual void PH_B_CrPr() override {} // actions & operations before physic correction-prediction steps
    virtual void PH_I_CrPr() override {} // actions & operations after correction before prediction steps
#ifdef DEBUG
    virtual void PH_Ch_CrPr() override {}
    virtual void dbg_DrawSkeleton() override;
#endif
    virtual void PH_A_CrPr() override {} // actions & operations after phisic correction-prediction steps
    virtual void CrPr_SetActivationStep(u32 Step) override { m_dwCrPr_ActivationStep = Step; }
    virtual u32 CrPr_GetActivationStep() override { return m_dwCrPr_ActivationStep; }
    virtual void CrPr_SetActivated(bool Activate) override { m_bCrPr_Activated = Activate; }
    virtual bool CrPr_IsActivated() override { return m_bCrPr_Activated; };
    ///////////////////////////////////////////////////////////////////////
    virtual const SRotation Orientation() const override
    {
        SRotation rotation;
        float h, p, b;
        XFORM().getHPB(h, p, b);
        rotation.yaw = h;
        rotation.pitch = p;
        return rotation;
    }
    virtual bool use_parent_ai_locations() const override { return true; }
    virtual void add_visual_callback(visual_callback callback) override;
    virtual void remove_visual_callback(visual_callback callback) override;
    virtual CALLBACK_VECTOR& visual_callbacks() override { return m_visual_callback; }
    virtual CScriptGameObject* lua_game_object() const override;
    virtual int clsid() const override
    {
        VERIFY(m_script_clsid >= 0);
        return m_script_clsid;
    }
    virtual CInifile* spawn_ini() override { return m_ini_file; }
    virtual CAI_ObjectLocation& ai_location() const override
    {
        VERIFY(m_ai_location);
        return *m_ai_location;
    }
    virtual bool is_spawned() const override
    {
        return m_spawned;
    }
    virtual u32 spawn_time() const override
    {
        VERIFY(m_spawned);
        return m_spawn_time;
    }
    virtual const ALife::_STORY_ID& story_id() const override { return m_story_id; }
    virtual u32 ef_creature_type() const override;
    virtual u32 ef_equipment_type() const override;
    virtual u32 ef_main_weapon_type() const override;
    virtual u32 ef_anomaly_type() const override;
    virtual u32 ef_weapon_type() const override;
    virtual u32 ef_detector_type() const override;
    virtual bool natural_weapon() const override { return true; }
    virtual bool natural_detector() const override { return true; }
    virtual bool use_center_to_aim() const override { return false; }
    // [12.11.07] Alexander Maniluk: added this method for moving object
    virtual void MoveTo(const Fvector& position) override {}
    // the only usage: aimers::base::fill_bones
    virtual CScriptCallbackExVoid& callback(GameObject::ECallbackType type) const override;
    void clear_callbacks() const;
    virtual LPCSTR visual_name(CSE_Abstract* server_entity) override;
    virtual void On_B_NotCurrentEntity() override {}
    virtual bool is_ai_obstacle() const override;
    virtual ai_obstacle& obstacle() const override
    {
        VERIFY(m_ai_obstacle);
        return *m_ai_obstacle;
    }
    virtual void on_matrix_change(const Fmatrix& previous) override;

    // UsableScriptObject functions
    virtual bool use(IGameObject* obj) override;

    //строчка появляющаяся при наведении на объект (если NULL, то нет)
    virtual LPCSTR tip_text() override;
    virtual void set_tip_text(LPCSTR new_text) override;
    virtual void set_tip_text_default() override;

    //можно ли использовать объект стандартным (не скриптовым) образом
    virtual bool nonscript_usable() override;
    virtual void set_nonscript_usable(bool usable) override;
    virtual CScriptBinderObject* GetScriptBinderObject() override { return scriptBinder.object(); }
    virtual void SetScriptBinderObject(CScriptBinderObject* object) override { scriptBinder.set_object(object); }

protected:
    virtual void spawn_supplies();

private: // XXX: move to GameObjectBase
    void init();
    void setup_parent_ai_locations(bool assign_position = true);
    void validate_ai_locations(bool decrement_reference = true);
    u32 new_level_vertex_id() const;
    void update_ai_locations(bool decrement_reference);
    void SetKinematicsCallback(bool set);

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION();
};
#pragma pack(pop)

// 32-frame-spikes.md, the no-op skip: true if T keeps the empty net_Relcase and net_RelcaseBatch of CGameObject.
// &T::f has the type of a pointer to member of the class that declares f last: an override in T or in a base between
// it and CGameObject gives that class; f declared by another base too (CExplosive...) is ambiguous unless T declares
// it, the substitution fails and the answer is false - as for any doubt (an inaccessible f included).
// The member pointers are taken in function template deduction (access checked there as a substitution failure on
// all compilers; clang does not do it in the arguments of a class template partial specialization).
template <typename T>
auto game_object_relcase_members(int) -> std::pair<decltype(&T::net_Relcase), decltype(&T::net_RelcaseBatch)>;
template <typename T>
void game_object_relcase_members(...);
template <typename T>
struct game_object_relcase_noop
    : std::bool_constant<std::is_base_of_v<CGameObject, T> &&
          std::is_same_v<decltype(game_object_relcase_members<T>(0)),
              std::pair<void (CGameObject::*)(IGameObject*), void (CGameObject::*)(const RelcaseBatch&)>>>
{
};

#endif // !defined(AFX_GAMEOBJECT_H__3DA72D03_C759_4688_AEBB_89FA812AA873__INCLUDED_)
