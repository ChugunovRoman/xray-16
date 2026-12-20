#pragma once

#include "SkeletonCustom.h"
#include "Animation.h"
#include "xrCore/Animation/SkeletonMotions.hpp"

#include "Include/xrRender/KinematicsAnimated.h"

#include <bitset>

namespace xray::render::RENDER_NAMESPACE
{
//*** Bone Instance *******************************************************************************
#pragma pack(push, 8)
class CBlendInstance // Bone Instance Blend List (per-bone data)
{
public:
    typedef svector<CBlend*, MAX_BLENDED> BlendSVec;
    typedef BlendSVec::iterator BlendSVecIt;
    typedef BlendSVec::const_iterator BlendSVecCIt;

private:
    BlendSVec Blend;

public:
    // methods
    BlendSVec& blend_vector() { return Blend; }
    void construct();
    void blend_add(CBlend* H);
    void blend_remove(CBlend* H);

    u32 mem_usage()
    {
        u32 sz = sizeof(*this);
        for (auto &it : Blend)
            sz += it->mem_usage();
        return sz;
    }
};
#pragma pack(pop)

// typedef void	( * MotionMarkCallback)		(CBlend*		P);

class CKinematicsAnimated;

// An end callback or a blend destroy a render thread reached while the Game thread ran in parallel, run on main after
// the join instead (CKinematicsAnimated::DeferBlendEvent).
struct DeferredBlendEvent
{
    CKinematicsAnimated* model;
    float time; // end callback: timeCurrent the blend froze at (a rewound blend is not at its end any more)
    u16 slot; // blend_pool index
    bool end_callback; // true: the end callback (update_play reached the end); false: DestroyCycle (faded out)
};

//*** The visual itself ***************************************************************************
class ECORE_API CKinematicsAnimated : public CKinematics, public IKinematicsAnimated
{
    typedef CKinematics inherited;
#if XR_PERF_METRICS && !defined(DEBUG)
    friend struct CcfLocalPose;
#endif
    friend class CBoneData;
    friend class CMotionDef;
    friend class CSkeletonX;

private:
    // Motion control
    void Bone_Motion_Start(CBoneData* bd, CBlend* handle); // with recursion
    void Bone_Motion_Stop(CBoneData* bd, CBlend* handle); // with recursion

    void Bone_Motion_Start_IM(CBoneData* bd, CBlend* handle);
    void Bone_Motion_Stop_IM(CBoneData* bd, CBlend* handle);

public:
    // Calculation
private:
    void LL_BuldBoneMatrixDequatize(const CBoneData* bd, u8 channel_mask, SKeyTable& keys);
    void LL_BuldBoneMatrixAddonDequatize(const CBoneData* bd, u8 channel_mask, SKeyTable& keys);
    void LL_BoneMatrixBuild(CBoneInstance& bi, const Fmatrix* parent, const SKeyTable& keys);
    void LL_BoneMatrixBuildAddon(CBoneInstance& bi, const CBoneData* bd, const Fmatrix* parent, const SKeyTable& keys);
    virtual void BuildBoneMatrix(
        const CBoneData* bd, CBoneInstance& bi, const Fmatrix* parent, u8 mask_channel = (1 << 0));

public:
    virtual void LL_SetTransformToBone(KinematicsABT::additional_bone_transform& offset); //--#SM+#--
    virtual void LL_AddTransformToBone(KinematicsABT::additional_bone_transform& offset); //--#SM+#--
    virtual void LL_ClearAdditionalTransform(u16 bone_id = BI_NONE); //--#SM+#--

    virtual void OnCalculateBones();

public:
#ifdef _EDITOR
public:
#else
private:
#endif
    // Device.dwTimeGlobal of the last UpdateTracks. Written under the model lock, read before it too (the early-out).
    std::atomic<u32> Update_LastTime{0};

    bool m_has_addon_bones{true};
    CBlendInstance* blend_instances{};

    struct SMotionsSlot
    {
        shared_motions motions;
        BoneMotionsVec bone_motions;
    };
    using MotionsSlotVec = xr_vector<SMotionsSlot>;
    MotionsSlotVec m_Motions;

    CPartition* m_Partition{};

    IBlendDestroyCallback* m_blend_destroy_callback{};
    IUpdateTracksCallback* m_update_tracks_callback{};
    // Blending
    svector<CBlend, MAX_BLENDED_POOL> blend_pool;
    BlendSVec blend_cycles[MAX_PARTS];
    BlendSVec blend_fx;
    animation::channels channels;

    // Blend events a render thread deferred to main after the join (DeferBlendEvent): the blend_pool slots with one
    // pending (model lock; setting a slot up anew drops its event), whether this model is in the dispatch list
    // (written under the list's lock, read without it to skip that lock), and whether its owner gave it up since the
    // last Spawn (DeferredBlendEvents_OwnerRelease: no events are taken or run any more).
    std::bitset<MAX_BLENDED_POOL> m_deferred_blends;
    std::atomic<bool> m_deferred_blends_listed{false};
    std::atomic<bool> m_deferred_blends_owner_released{false};

    u16 BlendSlot(const CBlend& B) const { return u16(&B - blend_pool.begin()); }
    void DeferBlendEvent(CBlend& B, bool end_callback);
    void DeferredBlendEvents_Run(const DeferredBlendEvent* events, size_t count);
    void DeferredBlendEvents_Unlist();
    void DeferredBlendEvents_Forget();
    static void DispatchDeferredBlendEvents();

public:
    // CModelPool::Delete: the owner gives this model up and may be destroyed before the post-join dispatch, while the
    // deferred callbacks would call into it - drop them and take no new ones until the model is spawned again
    void DeferredBlendEvents_OwnerRelease();

private:

protected:
    // internal functions
    virtual void IBoneInstances_Create();
    virtual void IBoneInstances_Destroy();

    void IBlend_Startup();
    void ChannelFactorsStartup();
    CBlend* IBlend_Create();

private:
    void IBlendSetup(CBlend& B, u16 part, u8 channel, MotionID motion_ID, BOOL bMixing, float blendAccrue,
        float blendFalloff, float Speed, BOOL noloop, PlayCallback Callback, LPVOID CallbackParam);
    void IFXBlendSetup(
        CBlend& B, MotionID motion_ID, float blendAccrue, float blendFalloff, float Power, float Speed, u16 bone);
    bool LL_MotionSampleValid(MotionID motion_ID, u16 bone_idx) const;
    //.	bool						LoadMotions				(LPCSTR N, IReader *data);
public:
#if (defined DEBUG || defined _EDITOR)
    std::pair<LPCSTR, LPCSTR> LL_MotionDefName_dbg(MotionID ID);
    void LL_DumpBlends_dbg();
#endif
    u32 LL_PartBlendsCount(u32 bone_part_id);
    CBlend* LL_PartBlend(u32 bone_part_id, u32 n);
    void LL_IterateBlends(IterateBlendsCallback& callback);

    void SetUpdateTracksCalback(IUpdateTracksCallback* callback);
    IUpdateTracksCallback* GetUpdateTracksCalback() { return m_update_tracks_callback; }
//	LPCSTR						LL_MotionDefName_dbg	(LPVOID		ptr);

#ifdef _EDITOR
    u32 LL_CycleCount()
    {
        u32 cnt = 0;
        for (u32 k = 0; k < m_Motions.size(); k++)
            cnt += m_Motions[k].motions.cycle()->size();
        return cnt;
    }
    u32 LL_FXCount()
    {
        u32 cnt = 0;
        for (u32 k = 0; k < m_Motions.size(); k++)
            cnt += m_Motions[k].motions.fx()->size();
        return cnt;
    }
    accel_map* LL_Motions(u32 slot) { return m_Motions[slot].motions.motion_map(); }
    MotionID ID_Motion(LPCSTR N, u16 slot);
#endif
    u16 LL_MotionsSlotCount() { return (u16)m_Motions.size(); }
    const shared_motions& LL_MotionsSlot(u16 idx) { return m_Motions[idx].motions; }
    CMotionDef* LL_GetMotionDef(MotionID id) { return m_Motions[id.slot].motions.motion_def(id.idx); }
    bool LL_ValidateBoneMonition(MotionID id)
    {
        return LL_MotionSampleValid(id, iRoot);
    }
    CMotion* LL_GetRootMotion(MotionID id) { return &m_Motions[id.slot].bone_motions[iRoot]->at(id.idx); }
    CMotion* LL_GetMotion(MotionID id, u16 bone_id) { return &m_Motions[id.slot].bone_motions[bone_id]->at(id.idx); }
    virtual IBlendDestroyCallback* GetBlendDestroyCallback();
    virtual void SetBlendDestroyCallback(IBlendDestroyCallback* cb);
    // Low level interface
    MotionID LL_MotionID(LPCSTR B);
    u16 LL_PartID(LPCSTR B);

    CBlend* LL_SetInitialPartPose(u16 part, MotionID motion_ID, BOOL bMixing, float blendAccrue,
        float blendFalloff, float Speed, BOOL noloop, PlayCallback Callback, LPVOID CallbackParam, u8 channel = 0);
    CBlend* LL_PlayFX(u16 bone, MotionID motion, float blendAccrue, float blendFalloff, float Speed, float Power);
    CBlend* LL_PlayCycle(u16 partition, MotionID motion, BOOL bMixing, float blendAccrue, float blendFalloff,
        float Speed, BOOL noloop, PlayCallback Callback, LPVOID CallbackParam, u8 channel = 0);
    CBlend* LL_PlayCycle(
        u16 partition, MotionID motion, BOOL bMixIn, PlayCallback Callback, LPVOID CallbackParam, u8 channel = 0);
    void LL_FadeCycle(u16 partition, float falloff, u8 mask_channel = (1 << 0));
    void LL_CloseCycle(u16 partition, u8 mask_channel = (1 << 0));
    void LL_SetChannelFactor(u16 channel, float factor);
    CBlendInstance& LL_GetBlendInstance(u16 bone_id)
    {
        VERIFY(bone_id < LL_BoneCount());
        return blend_instances[bone_id];
    }

    // Main functionality
    void UpdateTracks(); // Update motions
    void LL_UpdateTracks(float dt, bool b_force, bool leave_blends); // Update motions
    void LL_UpdateFxTracks(float dt);
    void DestroyCycle(CBlend& B);

    // cycles
    MotionID ID_Cycle(LPCSTR N);
    MotionID ID_Cycle_Safe(LPCSTR N);
    MotionID ID_Cycle(shared_str N);
    MotionID ID_Cycle_Safe(shared_str N);
    CBlend* PlayCycle(
        LPCSTR N, BOOL bMixIn = TRUE, PlayCallback Callback = nullptr, LPVOID CallbackParam = nullptr, u8 channel = 0);
    CBlend* PlayCycle(
        MotionID M, BOOL bMixIn = TRUE, PlayCallback Callback = nullptr, LPVOID CallbackParam = nullptr, u8 channel = 0);
    CBlend* PlayCycle(u16 partition, MotionID M, BOOL bMixIn = TRUE, PlayCallback Callback = nullptr,
        LPVOID CallbackParam = nullptr, u8 channel = 0);
    // fx'es
    MotionID ID_FX(LPCSTR N);
    MotionID ID_FX_Safe(LPCSTR N);

    CBlend* PlayFX(LPCSTR N, float power_scale);
    CBlend* PlayFX(MotionID M, float power_scale);

    CBlend* PlayFX_Safe(cpcstr N, float power_scale) override;

    const CPartition& partitions() const { return *m_Partition; };
    // General "Visual" stuff
    virtual void Copy(dxRender_Visual* pFrom);
    virtual void Load(const char* N, IReader* data, u32 dwFlags);
    virtual void Load(const char* N, LPCSTR suffix, IReader* data, u32 dwFlags);
    // 40-parallel-prefetch.md (plans/optimization_mt): the motions part of Load (omf, partition, bone motions, blend
    // pool); Load calls it, or the motions chain of the parallel prefetch later (ModelMotionsDefer)
    void LoadMotions(const char* N, IReader* data);
    // 50l-weak-cpu-spawn-models.md (plans/optimization_mt): the background base loading of CModelPool (a weak CPU) runs
    // LoadMotions later on the main thread; before that, on its own thread, it loads the omf this model refers to that
    // nobody has docked yet (the parse of the keys - the costly part) outside the motions lock and docks them under it,
    // so LoadMotions only finds them. Returns the number of omf docked.
    u32 PreloadMotions(const char* N, IReader* data);
    virtual void Release();
    virtual void Spawn();
    virtual void Depart();
    virtual IKinematicsAnimated* dcast_PKinematicsAnimated() { return this; }
    virtual IRenderVisual* dcast_RenderVisual() { return this; }
    virtual IKinematics* dcast_PKinematics() { return this; }
    virtual ~CKinematicsAnimated();

    virtual u32 mem_usage(bool bInstance)
    {
        u32 sz = CKinematics::mem_usage(bInstance) + sizeof(*this) +
            (bInstance && blend_instances ? blend_instances->mem_usage() : 0);
        return sz;
    }

    const BlendSVec& blend_cycle(const u32& bone_part_id) const
    {
        VERIFY(bone_part_id < MAX_PARTS);
        return (blend_cycles[bone_part_id]);
    }

    virtual float get_animation_length(MotionID motion_ID);
};

// IC CKinematicsAnimated* PKinematicsAnimated(IRender_Visual* V) { return V?V->dcast_PKinematicsAnimated():0; }
IC CKinematicsAnimated* PKinematicsAnimated(IRenderVisual* V)
{
    return V ? (CKinematicsAnimated*)V->dcast_PKinematicsAnimated() : 0;
}
} // namespace xray::render::RENDER_NAMESPACE
