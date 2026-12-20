//---------------------------------------------------------------------------
#include "stdafx.h"
#pragma hdrstop

#include "SkeletonAnimated.h"

#include "AnimationKeyCalculate.h"
#include "xrCore/Threading/TaskManager.hpp"
#include "ModelPool.h"
#include "SkeletonX.h"
#include "xrCore/FMesh.hpp"
#include "xrCore/xr_token.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrEngine/EngineThreading.h"
#include "xrEngine/device.h"
#include <thread>
#include <cstring>
#include <mutex>
#ifdef DEBUG
#include "xrCore/dump_string.h"
#endif

extern ENGINE_API shared_str current_player_hud_sect;

namespace xray::render::RENDER_NAMESPACE
{
extern int psSkeletonUpdate;
using namespace animation;

constexpr cpcstr WPN_HAND_ANIMATION_FOLDER = "globalwar_weapons" DELIMITER "wpn_hand_animations" DELIMITER;

// --- Animation vs the game/render overlap (plans/optimization_mt/16-b2-overlap-races.md, B2.5) ---------------------
// The blends of a model (blend_pool, blend_cycles, blend_fx, the per-bone blend vectors) are changed by the game
// (PlayCycle & co., on the Game thread beside the render) and by UpdateTracks (the render's phase A of CalculateBones,
// the game's own calls), and read by the bone math (phase B). All of them hold the per-model lock (UCalc_ModelLock)
// now, with its lock rules (UCalc_model_lock_enter): a thread holding no other bone lock blocks for it; a thread that
// holds another model's lock or the global UCalc_Mutex (the render's phase A) only TryEnters. On failure UpdateTracks
// skips (the time catches up on the next call), a mutator goes on unlocked, as before (a game change must not be lost).
// The end callbacks and the blend destroy callback run game code (stalker/monster animation logic, ScriptCallBack ->
// Lua, animation_movement_controller): a render thread beside the Game thread doesn't run them but defers them to
// main after the join (DeferBlendEvent, DispatchDeferredBlendEvents).
namespace
{
// A thread that must not run game code: any but the game logic thread while the Game thread runs in parallel (the
// render threads of a game/render overlap frame: main, SVP, workers). The other side of the predicate of the overlap
// deferrals on the Game thread (xrEngine/Render.cpp, CGameObject::ShouldDeferToPostJoin).
bool skeleton_anim_beside_game_logic()
{
    return Device.IsGameRenderOverlapFrame() && XRay::Engine::IsGameThreadRunning() &&
        !XRay::Engine::IsGameLogicThread();
}

// The model lock of an animation mutator, see above
struct SkeletonAnimMutatorLock : UCalc_model_lock
{
    SkeletonAnimMutatorLock(Lock& l, const void* model) : UCalc_model_lock(l, model)
    {
        if (!locked)
            PERF_INC(anim_mut_unlocked);
    }
};

// The deferred blend events of all models (normally a few per frame) and the dispatch that drains them
struct SkeletonDeferredBlendEvents
{
    std::mutex lock; // leaf
    xr_vector<DeferredBlendEvent> events;
    u32 queued_frame{u32(-1)}; // Device.dwFrame of the last Device.PostJoin of the dispatch
};

SkeletonDeferredBlendEvents& skeleton_deferred_blend_events()
{
    static SkeletonDeferredBlendEvents s_events;
    return s_events;
}

// An end callback reached off the game logic thread (run there in a sequential frame, deferred in an overlap frame):
// bones/blend_cb/<thread>, and a Tracy zone naming the callback ("unknown" = nobody called RegisterBlendCb() for it).
void count_blend_cb_offlogic(PlayCallback cb)
{
    if (xray::perf::g_perf_metrics_active)
    {
        // ZoneTextV, not blend_cb_zone.Text(): with TRACY_ENABLE off ZoneNamedN expands to nothing and the bare member
        // call would not compile.
        ZoneNamedN(blend_cb_zone, "blend_cb_offlogic", true);
        const char* cb_name = xray::perf::LookupBlendCb(reinterpret_cast<const void*>(cb));
        if (!cb_name)
            cb_name = "unknown";
        ZoneTextV(blend_cb_zone, cb_name, strlen(cb_name));
    }
    if (svp_worker_is_current_thread())
        PERF_INC(blend_cb_offlogic_svp);
    else if (std::this_thread::get_id() == xray::perf::g_main_tid.load(std::memory_order_acquire))
        PERF_INC(blend_cb_offlogic_main);
    else
        PERF_INC(blend_cb_offlogic_worker);
}
} // namespace

//////////////////////////////////////////////////////////////////////////
// BoneInstance methods
void CBlendInstance::construct() { Blend.clear(); }
void CBlendInstance::blend_add(CBlend* H)
{
    if (Blend.size() == MAX_BLENDED)
    {
        if (H->fall_at_end)
            return;
        BlendSVecIt _d = Blend.begin();
        for (BlendSVecIt it = Blend.begin() + 1; it != Blend.end(); it++)
            if ((*it)->blendAmount < (*_d)->blendAmount)
                _d = it;
        Blend.erase(_d);
    }
    VERIFY(Blend.size() < MAX_BLENDED);
    if (Blend.size() < MAX_BLENDED)
        Blend.push_back(H);
}
void CBlendInstance::blend_remove(CBlend* H)
{
    CBlend** I = std::find(Blend.begin(), Blend.end(), H);
    if (I != Blend.end())
        Blend.erase(I);
}

bool CKinematicsAnimated::LL_MotionSampleValid(MotionID motion_ID, u16 bone_idx) const
{
    if (!motion_ID.valid())
        return false;
    if (motion_ID.slot >= m_Motions.size())
        return false;
    const SMotionsSlot& slot = m_Motions[motion_ID.slot];
    if (bone_idx >= slot.bone_motions.size())
        return false;
    const MotionVec* bm = slot.bone_motions[bone_idx];
    if (!bm)
        return false;
    return motion_ID.idx < bm->size();
}

// Motion control
void CKinematicsAnimated::Bone_Motion_Start(CBoneData* bd, CBlend* handle)
{
    LL_GetBlendInstance(bd->GetSelfID()).blend_add(handle);
    for (auto &it : bd->children)
        Bone_Motion_Start(it, handle);
}
void CKinematicsAnimated::Bone_Motion_Stop(CBoneData* bd, CBlend* handle)
{
    LL_GetBlendInstance(bd->GetSelfID()).blend_remove(handle);
    for (auto &it : bd->children)
        Bone_Motion_Stop(it, handle);
}
void CKinematicsAnimated::Bone_Motion_Start_IM(CBoneData* bd, CBlend* handle)
{
    LL_GetBlendInstance(bd->GetSelfID()).blend_add(handle);
}
void CKinematicsAnimated::Bone_Motion_Stop_IM(CBoneData* bd, CBlend* handle)
{
    LL_GetBlendInstance(bd->GetSelfID()).blend_remove(handle);
}

#if (defined DEBUG || defined _EDITOR)

std::pair<LPCSTR, LPCSTR> CKinematicsAnimated::LL_MotionDefName_dbg(MotionID ID)
{
    shared_motions& s_mots = m_Motions[ID.slot].motions;
    for (auto &it : *s_mots.motion_map())
        if (it.second == ID.idx)
            return std::make_pair(it.first.c_str(), s_mots.id().c_str());
    return std::make_pair((LPCSTR)nullptr, (LPCSTR)nullptr);
}

static LPCSTR name_bool(BOOL v)
{
    static const xr_token token_bool[] = {{"false", 0}, {"true", 1}};
    return get_token_name(token_bool, v);
}

static LPCSTR name_blend_type(CBlend::ECurvature blend)
{
    static const xr_token token_blend[] = {{"eFREE_SLOT", CBlend::eFREE_SLOT}, {"eAccrue", CBlend::eAccrue},
        {"eFalloff", CBlend::eFalloff}};
    return get_token_name(token_blend, blend);
}

static void dump_blend(CKinematicsAnimated* K, CBlend& B, u32 index)
{
    VERIFY(K);
    Msg("----------------------------------------------------------");
    Msg("blend index: %d, poiter: %p ", index, &B);
    Msg("time total: %f, speed: %f , power: %f ", B.timeTotal, B.speed, B.blendPower);
    Msg("ammount: %f, time current: %f, frame %d ", B.blendAmount, B.timeCurrent, B.dwFrame);
    Msg("accrue: %f, fallof: %f ", B.blendAccrue, B.blendFalloff);

    Msg("bonepart: %d, channel: %d, stop_at_end: %s, fall_at_end: %s ", B.bone_or_part, B.channel,
        name_bool(B.stop_at_end), name_bool(B.fall_at_end));
    Msg("state: %s, playing: %s, stop_at_end_callback: %s ", name_blend_type(B.blend_state()), name_bool(B.playing),
        name_bool(B.stop_at_end_callback));
    Msg("callback: %p callback param: %p", B.Callback, B.CallbackParam);

    if (B.blend_state() != CBlend::eFREE_SLOT)
    {
        Msg("motion : name %s, set: %s ", K->LL_MotionDefName_dbg(B.motionID).first,
            K->LL_MotionDefName_dbg(B.motionID).second);
    }
    Msg("----------------------------------------------------------");
}

void CKinematicsAnimated::LL_DumpBlends_dbg()
{
    Msg("==================dump blends=================================================");
    for (auto &it : blend_pool)
        dump_blend(this, it, u32(&it - blend_pool.begin()));
}

#endif

u32 CKinematicsAnimated::LL_PartBlendsCount(u32 bone_part_id) { return blend_cycle(bone_part_id).size(); }
CBlend* CKinematicsAnimated::LL_PartBlend(u32 bone_part_id, u32 n)
{
    // The count and the element of the same state (UpdateTracks may destroy a cycle in between)
    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    if (LL_PartBlendsCount(bone_part_id) <= n)
        return nullptr;
    return blend_cycle(bone_part_id)[n];
}
void CKinematicsAnimated::LL_IterateBlends(IterateBlendsCallback& callback)
{
    // The game's callback changes the blends (imotion_position): a mutator
    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    BonesPrepass_NoteMutation(); // pipelined prepass: early bones of this frame are stale now
    for (auto &it : blend_pool)
        if (it.blend_state() != CBlend::eFREE_SLOT)
            callback(it);
}
/*
LPCSTR CKinematicsAnimated::LL_MotionDefName_dbg	(LPVOID ptr)
{
//.
    // cycles
    mdef::const_iterator I,E;
    I = motions.cycle()->begin();
    E = motions.cycle()->end();
    for ( ; I != E; ++I) if (&(*I).second == ptr) return *(*I).first;
    // fxs
    I = motions.fx()->begin();
    E = motions.fx()->end();
    for ( ; I != E; ++I) if (&(*I).second == ptr) return *(*I).first;
    return 0;
}
*/

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////
MotionID CKinematicsAnimated::LL_MotionID(LPCSTR B)
{
    MotionID motion_ID;
    for (int k = int(m_Motions.size()) - 1; k >= 0; --k)
    {
        shared_motions* s_mots = &m_Motions[k].motions;
        accel_map::iterator I = s_mots->motion_map()->find(pstr(B));
        if (I != s_mots->motion_map()->end())
        {
            motion_ID.set(u16(k), I->second);
            break;
        }
    }
    return motion_ID;
}
u16 CKinematicsAnimated::LL_PartID(LPCSTR B)
{
    if (nullptr == m_Partition)
        return BI_NONE;
    for (u16 id = 0; id < MAX_PARTS; id++)
    {
        CPartDef& P = (*m_Partition)[id];
        if (!P.Name)
            continue;
        if (0 == xr_stricmp(B, P.Name.c_str()))
            return id;
    }
    return BI_NONE;
}

// cycles
MotionID CKinematicsAnimated::ID_Cycle_Safe(LPCSTR N)
{
    MotionID motion_ID;
    for (int k = int(m_Motions.size()) - 1; k >= 0; --k)
    {
        shared_motions* s_mots = &m_Motions[k].motions;
        accel_map::const_iterator I = s_mots->cycle()->find(pstr(N));
        if (I != s_mots->cycle()->end())
        {
            motion_ID.set(u16(k), I->second);
            break;
        }
    }
    return motion_ID;
}
MotionID CKinematicsAnimated::ID_Cycle(shared_str N)
{
    MotionID motion_ID = ID_Cycle_Safe(N);
    R_ASSERT3(motion_ID.valid(), "! MODEL: can't find cycle: ", N.c_str());
    return motion_ID;
}
MotionID CKinematicsAnimated::ID_Cycle_Safe(shared_str N)
{
    MotionID motion_ID;
    for (int k = int(m_Motions.size()) - 1; k >= 0; --k)
    {
        shared_motions* s_mots = &m_Motions[k].motions;
        accel_map::const_iterator I = s_mots->cycle()->find(N);
        if (I != s_mots->cycle()->end())
        {
            motion_ID.set(u16(k), I->second);
            break;
        }
    }
    return motion_ID;
}
MotionID CKinematicsAnimated::ID_Cycle(LPCSTR N)
{
    MotionID motion_ID = ID_Cycle_Safe(N);
    R_ASSERT3(motion_ID.valid(), "! MODEL: can't find cycle: ", N);
    return motion_ID;
}
void CKinematicsAnimated::LL_FadeCycle(u16 part, float falloff, u8 mask_channel /*= (1<<0)*/)
{
    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    BonesPrepass_NoteMutation(); // pipelined prepass: early bones of this frame are stale now
    BlendSVec& Blend = blend_cycles[part];

    for (u32 I = 0; I < Blend.size(); I++)
    {
        CBlend& B = *Blend[I];
        if (!(mask_channel & (1 << B.channel)))
            continue;
        // B.blend				= CBlend::eFalloff;
        B.set_falloff_state();
        B.blendFalloff = falloff;
        // B.blendAccrue		= B.timeCurrent;
        if (B.stop_at_end)
            B.stop_at_end_callback = false; // callback не должен приходить!
    }
}
void CKinematicsAnimated::LL_CloseCycle(u16 part, u8 mask_channel /*= (1<<0)*/)
{
    if (BI_NONE == part)
        return;
    if (part >= MAX_PARTS)
        return;

    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    BonesPrepass_NoteMutation(); // pipelined prepass: early bones of this frame are stale now
    // destroy cycle(s)
    BlendSVecIt I = blend_cycles[part].begin(), E = blend_cycles[part].end();
    for (; I != E; I++)
    {
        CBlend& B = *(*I);
        if (!(mask_channel & (1 << B.channel)))
            continue;
        // B.blend = CBlend::eFREE_SLOT;
        B.set_free_state();

        CPartDef& P = (*m_Partition)[B.bone_or_part];
        for (u32 i = 0; i < P.bones.size(); i++)
            Bone_Motion_Stop_IM((*bones)[P.bones[i]], *I);

        blend_cycles[part].erase(I); // ?
        E = blend_cycles[part].end();
        I--;
    }
    // blend_cycles[part].clear	(); // ?
}

float CKinematicsAnimated::get_animation_length(MotionID motion_ID)
{
    VERIFY(motion_ID.slot < m_Motions.size());

    SMotionsSlot& slot = m_Motions[motion_ID.slot];

    VERIFY(LL_GetBoneRoot() < slot.bone_motions.size());

    MotionVec* bone_motions = slot.bone_motions[LL_GetBoneRoot()];

    VERIFY(motion_ID.idx < bone_motions->size());

    CMotionDef* const m_def = slot.motions.motion_def(motion_ID.idx);

    float const anim_speed = m_def ? m_def->Speed() : 1.f;

    return bone_motions->at(motion_ID.idx).GetLength() / anim_speed;
}

void CKinematicsAnimated::IBlendSetup(CBlend& B, u16 part, u8 channel, MotionID motion_ID, BOOL bMixing,
    float blendAccrue, float /*blendFalloff*/, float Speed, BOOL noloop, PlayCallback Callback, LPVOID CallbackParam)
{
    VERIFY(B.channel < MAX_CHANNELS);
    m_deferred_blends.reset(BlendSlot(B)); // a new blend in this slot: an event deferred for the old one is void
    // Setup blend params
    if (bMixing)
    {
        // B.blend		= CBlend::eAccrue;
        B.set_accrue_state();
        B.blendAmount = EPS_S;
    }
    else
    {
        // B.blend		= CBlend::eFixed;
        // B.blend		= CBlend::eAccrue;
        B.set_accrue_state();
        B.blendAmount = 1;
    }
    B.blendAccrue = blendAccrue;
    B.blendFalloff = 0; // blendFalloff used for previous cycles
    B.blendPower = 1;
    B.speed = Speed;
    B.motionID = motion_ID;
    B.timeCurrent = 0;
    B.timeTotal = m_Motions[B.motionID.slot].bone_motions[LL_GetBoneRoot()]->at(motion_ID.idx).GetLength();
    B.bone_or_part = part;
    B.stop_at_end = noloop;
    B.playing = true;
    B.stop_at_end_callback = true;
    B.Callback = Callback;
    B.CallbackParam = CallbackParam;

    B.channel = channel;
    B.fall_at_end = B.stop_at_end && (channel > 1);
}
void CKinematicsAnimated::IFXBlendSetup(
    CBlend& B, MotionID motion_ID, float blendAccrue, float blendFalloff, float Power, float Speed, u16 bone)
{
    m_deferred_blends.reset(BlendSlot(B)); // see IBlendSetup
    // B.blend			= CBlend::eAccrue;
    B.set_accrue_state();
    B.blendAmount = EPS_S;
    B.blendAccrue = blendAccrue;
    B.blendFalloff = blendFalloff;
    B.blendPower = Power;
    B.speed = Speed;
    B.motionID = motion_ID;
    B.timeCurrent = 0;
    B.timeTotal = m_Motions[B.motionID.slot].bone_motions[bone]->at(motion_ID.idx).GetLength();
    B.bone_or_part = bone;

    B.playing = true;
    B.stop_at_end_callback = true;
    B.stop_at_end = false;
    //
    B.Callback = nullptr;
    B.CallbackParam = nullptr;

    B.channel = 0;
    B.fall_at_end = false;
}

CBlend* CKinematicsAnimated::LL_SetInitialPartPose(u16 part, MotionID motion_ID, BOOL bMixing, float blendAccrue,
    float blendFalloff, float Speed, BOOL noloop, PlayCallback Callback, LPVOID CallbackParam, u8 channel /*=0*/)
{
    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    BonesPrepass_NoteMutation(); // pipelined prepass: early bones of this frame are stale now
    // validate and unroll
    if (!motion_ID.valid())
        return nullptr;
    if (BI_NONE == part)
    {
        for (u16 i = 0; i < MAX_PARTS; i++)
            LL_SetInitialPartPose(
                i, motion_ID, bMixing, blendAccrue, blendFalloff, Speed, noloop, Callback, CallbackParam, channel);
        return nullptr;
    }
    if (part >= MAX_PARTS)
        return nullptr;
    if (nullptr == m_Partition->part(part).Name.c_str())
        return nullptr;

    // Create temporary blend
    CPartDef& P = (*m_Partition)[part];
    CBlend* B = IBlend_Create();

    if (!LL_MotionSampleValid(motion_ID, iRoot))
    {
#ifndef MASTER_GOLD
        Msg("! LL_SetInitialPartPose: motion sample OOR slot=%u idx=%u bone=%u", motion_ID.slot, motion_ID.idx, iRoot);
#endif
        B->set_free_state();
        return nullptr;
    }

    // Setup blend to use first frame only
    IBlendSetup(*B, part, channel, motion_ID, bMixing, blendAccrue, blendFalloff, Speed, noloop, Callback, CallbackParam);


    // Force first frame
    B->timeCurrent = 1;
    B->playing = false; // Don't play animation
    
    // Apply to bones
    for (u32 i = 0; i < P.bones.size(); i++)
        Bone_Motion_Start((*bones)[P.bones[i]], B);
    
    // Update transforms immediately
    UpdateTracks();
    
    // Free blend slot
    B->set_free_state();

    return B;
}

CBlend* CKinematicsAnimated::LL_PlayCycle(u16 part, MotionID motion_ID, BOOL bMixing, float blendAccrue,
    float blendFalloff, float Speed, BOOL noloop, PlayCallback Callback, LPVOID CallbackParam, u8 channel /*=0*/)
{
    // This is the common terminal point all LL_PlayCycle/PlayCycle overloads below funnel into
    // (directly or through each other) - GW_OVERLAP_HAZARD lives only here, not in those thin
    // argument-adapting wrappers, to avoid firing 2-3x per external call. It also recurses into
    // itself once per part when part==BI_NONE, so the reentrancy guard covers that too.
    static thread_local bool s_ll_play_cycle_active = false;
    struct ReentryGuard
    {
        bool owns;
        ReentryGuard() noexcept : owns(!s_ll_play_cycle_active) { if (owns) s_ll_play_cycle_active = true; }
        ~ReentryGuard() noexcept { if (owns) s_ll_play_cycle_active = false; }
    } reentry_guard;
    // The model lock serializes it with the render (see the top of the file); the detector counts only the calls
    // that went on without it.
    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    BonesPrepass_NoteMutation(); // pipelined prepass: early bones of this frame are stale now
    if (reentry_guard.owns && !model_lock.locked)
        GW_OVERLAP_HAZARD("CKinematicsAnimated::LL_PlayCycle");

    // validate and unroll
    if (!motion_ID.valid())
        return nullptr;
    if (BI_NONE == part)
    {
        for (u16 i = 0; i < MAX_PARTS; i++)
            LL_PlayCycle(
                i, motion_ID, bMixing, blendAccrue, blendFalloff, Speed, noloop, Callback, CallbackParam, channel);
        return nullptr;
    }
    if (part >= MAX_PARTS)
        return nullptr;
    if (!m_Partition->part(part).Name)
        return nullptr;

    //	shared_motions* s_mots	= &m_Motions[motion.slot];
    //	CMotionDef* m_def		= s_mots->motion_def(motion.idx);

    // Process old cycles and create _new_
    if (channel == 0)
    {
        _DBG_SINGLE_USE_MARKER;
        if (bMixing)
            LL_FadeCycle(part, blendFalloff, 1 << channel);
        else
            LL_CloseCycle(part, 1 << channel);
    }
    CPartDef& P = (*m_Partition)[part];
    CBlend* B = IBlend_Create();

    if (!LL_MotionSampleValid(motion_ID, iRoot))
    {
#ifndef MASTER_GOLD
        Msg("! LL_PlayCycle: motion sample OOR slot=%u idx=%u bone=%u", motion_ID.slot, motion_ID.idx, iRoot);
#endif
        B->set_free_state();
        return nullptr;
    }

    _DBG_SINGLE_USE_MARKER;
    IBlendSetup(
        *B, part, channel, motion_ID, bMixing, blendAccrue, blendFalloff, Speed, noloop, Callback, CallbackParam);
    for (u32 i = 0; i < P.bones.size(); i++)
        Bone_Motion_Start_IM((*bones)[P.bones[i]], B);
    blend_cycles[part].push_back(B);
    return B;
}
CBlend* CKinematicsAnimated::LL_PlayCycle(
    u16 part, MotionID motion_ID, BOOL bMixIn, PlayCallback Callback, LPVOID CallbackParam, u8 channel /*=0*/)
{
    // No GW_OVERLAP_HAZARD here: forwards to the full LL_PlayCycle overload above, which fires it.
    VERIFY(motion_ID.valid());
    CMotionDef* m_def = m_Motions[motion_ID.slot].motions.motion_def(motion_ID.idx);
    VERIFY(m_def);
    return LL_PlayCycle(part, motion_ID, bMixIn, m_def->Accrue(), m_def->Falloff(), m_def->Speed(), m_def->StopAtEnd(),
        Callback, CallbackParam, channel);
}
CBlend* CKinematicsAnimated::PlayCycle(
    LPCSTR N, BOOL bMixIn, PlayCallback Callback, LPVOID CallbackParam, u8 channel /*= 0*/)
{
    // No GW_OVERLAP_HAZARD here: forwards to the MotionID overload below, which forwards in turn
    // to LL_PlayCycle, which fires it.
    MotionID motion_ID = ID_Cycle(N);
    R_ASSERT3_CURE(motion_ID.valid(), "! MODEL: can't find cycle:", N, { return nullptr; });
    return PlayCycle(motion_ID, bMixIn, Callback, CallbackParam, channel);
}
CBlend* CKinematicsAnimated::PlayCycle(
    MotionID motion_ID, BOOL bMixIn, PlayCallback Callback, LPVOID CallbackParam, u8 channel /*= 0*/)
{
    // No GW_OVERLAP_HAZARD here: forwards to LL_PlayCycle, which fires it.
    VERIFY(motion_ID.valid());
    CMotionDef* m_def = nullptr;
    if (motion_ID.slot >= m_Motions.size())
        m_def = m_Motions[m_Motions.size() - 1].motions.motion_def(motion_ID.idx);
    else
        m_def = m_Motions[motion_ID.slot].motions.motion_def(motion_ID.idx);
    VERIFY(m_def);
    return LL_PlayCycle(m_def->bone_or_part, motion_ID, bMixIn, m_def->Accrue(), m_def->Falloff(), m_def->Speed(),
        m_def->StopAtEnd(), Callback, CallbackParam, channel);
}

CBlend* CKinematicsAnimated::PlayCycle(
    u16 partition, MotionID motion_ID, BOOL bMixIn, PlayCallback Callback, LPVOID CallbackParam, u8 channel /*= 0*/)
{
    // No GW_OVERLAP_HAZARD here: forwards to LL_PlayCycle, which fires it.
    VERIFY(motion_ID.valid());
    CMotionDef* m_def = nullptr;
    if (motion_ID.slot >= m_Motions.size())
        m_def = m_Motions[m_Motions.size() - 1].motions.motion_def(motion_ID.idx);
    else
        m_def = m_Motions[motion_ID.slot].motions.motion_def(motion_ID.idx);
    VERIFY(m_def);
    return LL_PlayCycle(partition, motion_ID, bMixIn, m_def->Accrue(), m_def->Falloff(), m_def->Speed(),
        m_def->StopAtEnd(), Callback, CallbackParam, channel);
}

// fx'es
MotionID CKinematicsAnimated::ID_FX_Safe(LPCSTR N)
{
    MotionID motion_ID;
    for (int k = int(m_Motions.size()) - 1; k >= 0; --k)
    {
        shared_motions* s_mots = &m_Motions[k].motions;
        accel_map::iterator I = s_mots->fx()->find(pstr(N));
        if (I != s_mots->fx()->end())
        {
            motion_ID.set(u16(k), I->second);
            break;
        }
    }
    return motion_ID;
}
MotionID CKinematicsAnimated::ID_FX(LPCSTR N)
{
    MotionID motion_ID = ID_FX_Safe(N);
    R_ASSERT3(motion_ID.valid(), "! MODEL: can't find FX: ", N);
    return motion_ID;
}
CBlend* CKinematicsAnimated::PlayFX(MotionID motion_ID, float power_scale)
{
    VERIFY(motion_ID.valid());
    CMotionDef* m_def = m_Motions[motion_ID.slot].motions.motion_def(motion_ID.idx);
    VERIFY(m_def);
    return LL_PlayFX(m_def->bone_or_part, motion_ID, m_def->Accrue(), m_def->Falloff(), m_def->Speed(),
        m_def->Power() * power_scale);
}
CBlend* CKinematicsAnimated::PlayFX(LPCSTR N, float power_scale)
{
    MotionID motion_ID = ID_FX(N);
    return PlayFX(motion_ID, power_scale);
}

CBlend* CKinematicsAnimated::PlayFX_Safe(cpcstr N, float power_scale)
{
    MotionID motion_ID = ID_FX_Safe(N);
    if (motion_ID.valid())
        return PlayFX(motion_ID, power_scale);
    return nullptr;
}

// u16 part,u8 channel, MotionID motion_ID, BOOL  bMixing, float blendAccrue, float blendFalloff, float Speed, BOOL
// noloop, PlayCallback callback(), LPVOID CallbackParam)

CBlend* CKinematicsAnimated::LL_PlayFX(
    u16 bone, MotionID motion_ID, float blendAccrue, float blendFalloff, float Speed, float Power)
{
    if (!motion_ID.valid())
        return nullptr;
    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    BonesPrepass_NoteMutation(); // pipelined prepass: early bones of this frame are stale now
    if (blend_fx.size() >= MAX_BLENDED)
        return nullptr;
    if (BI_NONE == bone)
        bone = iRoot;

    CBlend* B = IBlend_Create();
    if (!LL_MotionSampleValid(motion_ID, bone))
    {
#ifndef MASTER_GOLD
        Msg("! LL_PlayFX: motion sample OOR slot=%u idx=%u bone=%u", motion_ID.slot, motion_ID.idx, bone);
#endif
        B->set_free_state();
        return nullptr;
    }
    _DBG_SINGLE_USE_MARKER;
    IFXBlendSetup(*B, motion_ID, blendAccrue, blendFalloff, Power, Speed, bone);
    Bone_Motion_Start((*bones)[bone], B);

    blend_fx.push_back(B);
    return B;
}

void CKinematicsAnimated::DestroyCycle(CBlend& B)
{
    if (GetBlendDestroyCallback())
        GetBlendDestroyCallback()->BlendDestroy(B);
    // B.blend 		= CBlend::eFREE_SLOT;
    B.set_free_state();
    const CPartDef& P = m_Partition->part(B.bone_or_part);
    for (u32 i = 0; i < P.bones.size(); i++)
        Bone_Motion_Stop_IM((*bones)[P.bones[i]], &B);
}

#if XR_PERF_METRICS && !defined(DEBUG)
namespace
{
struct TrackCycle
{
    u16 slot, index;
    float time, weight;
};

struct TrackPart
{
    TrackCycle cycles[2];
    u32 count;
};

struct TrackCapture
{
    CKinematics* owner{};
    bool updated{};
    bool busy{};
    bool pending{};
    TrackPart parts[MAX_PARTS]{};
};

thread_local TrackCapture capture;

bool verifyTracks()
{
    static const bool verify = strstr(Core.Params, "-oh_track_verify") != nullptr;
    return verify;
}

bool useTracks()
{
    static const bool enabled = verifyTracks() || strstr(Core.Params, "-oh_track_pose") != nullptr;
    return enabled;
}

bool batchTracks()
{
    static const bool enabled = useTracks() && strstr(Core.Params, "-oh_track_batch") != nullptr;
    return enabled;
}

bool gateTracks()
{
    static const bool enabled = batchTracks() && strstr(Core.Params, "-oh_track_gate") != nullptr;
    return enabled;
}

u32 gateIdleUs()
{
    static const u32 limit = strstr(Core.Params, "-oh_idle_12") ? 12u :
        strstr(Core.Params, "-oh_idle_24") ? 24u : 4u;
    return limit;
}

// Observe the existing iteration, including early continues. Erasing a cycle
// removes its pointer from the vector, but its storage stays in the blend pool.
struct RecordCycle
{
    TrackPart* part;
    const CBlend& blend;
    ~RecordCycle()
    {
        if (!part || part->count > 2 || blend.blend_state() == CBlend::eFREE_SLOT)
            return;
        if (blend.channel != 0 || part->count == 2 || !blend.motionID.valid())
        {
            part->count = 3;
            return;
        }
        part->cycles[part->count++] = { u16(blend.motionID.slot), u16(blend.motionID.idx),
            blend.timeCurrent, blend.blendAmount };
    }
};
} // namespace
#endif

// returns true if play time out

void CKinematicsAnimated::LL_UpdateTracks(float dt, bool b_force, bool leave_blends)
{
    // UpdateTracks holds the lock already (recursive); game code calling this directly (imotion_position) is a mutator
    SkeletonAnimMutatorLock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    BonesPrepass_NoteMutation(); // pipelined prepass: early bones of this frame are stale now
    // A render thread beside the Game thread must not run game code: the end callbacks and the blend destroy callback
    // become deferred blend events for main after the join (DeferBlendEvent). Meanwhile the blend waits at its end
    // (or at zero weight), so this frame's pose is the one the original order gives.
    const bool defer_events = skeleton_anim_beside_game_logic();
    BlendSVecIt I, E;
#if XR_PERF_METRICS && !defined(DEBUG)
    const bool collect = capture.owner == static_cast<CKinematics*>(this) && !capture.busy && !capture.pending &&
        !capture.updated && !b_force && !leave_blends;
    if (collect)
        capture.updated = true;
#endif
    // Cycles
    for (u16 part = 0; part < MAX_PARTS; part++)
    {
        if (!m_Partition->part(part).Name)
            continue;
        I = blend_cycles[part].begin();
        E = blend_cycles[part].end();
        for (; I != E; I++)
        {
            CBlend& B = *(*I);
#if XR_PERF_METRICS && !defined(DEBUG)
            RecordCycle record{ collect ? &capture.parts[part] : nullptr, B };
#endif
            if (!b_force && B.dwFrame == Device.dwFrame)
                continue;
            B.dwFrame = Device.dwFrame;
            const auto cb = B.Callback;
            const bool armed = cb && B.stop_at_end_callback;
            if (defer_events)
            {
                if (armed && B.blend_state() == CBlend::eAccrue)
                {
                    // update_play without its end transition (play_end: the callback, fall_at_end) - main runs that
                    if (B.update_play_advance(dt))
                    {
                        count_blend_cb_offlogic(cb);
                        DeferBlendEvent(B, true);
                    }
                    continue;
                }
                // Not armed: update() calls no callback
                if (B.update(dt, B.Callback) && !leave_blends)
                {
                    // Faded out. With a blend destroy callback (animation_movement_controller) DestroyCycle is game
                    // code: the blend stays (zero weight) until main destroys it after the join.
                    if (GetBlendDestroyCallback())
                    {
                        DeferBlendEvent(B, false);
                        continue;
                    }
                    DestroyCycle(B);
                    blend_cycles[part].erase(I);
                    E = blend_cycles[part].end();
                    I--;
                }
                continue;
            }
            if (B.update(dt, B.Callback) && !leave_blends)
            {
                DestroyCycle(B);
                blend_cycles[part].erase(I);
                E = blend_cycles[part].end();
                I--;
            }
            // A sequential frame (no Game thread in parallel): a render thread still runs the callback, as always
            if (armed && !B.stop_at_end_callback && !XRay::Engine::IsGameLogicThread())
                count_blend_cb_offlogic(cb);
            // else{
            //	CMotionDef* m_def						= m_Motions[B.motionID.slot].motions.motion_def(B.motionID.idx);
            //	float timeCurrent						= B.timeCurrent;
            //	xr_vector<motion_marks>::iterator it	= m_def->marks.begin();
            //	xr_vector<motion_marks>::iterator it_e	= m_def->marks.end();
            //	for(;it!=it_e; ++it)
            //	{
            //		if( (*it).pick_mark(timeCurrent) )
            //	}
            //}
        }
    }

    LL_UpdateFxTracks(dt);
}
void CKinematicsAnimated::LL_UpdateFxTracks(float dt)
{
    // FX
    BlendSVecIt I, E;
    I = blend_fx.begin();
    E = blend_fx.end();
    for (; I != E; I++)
    {
        CBlend& B = *(*I);
        if (!B.stop_at_end_callback)
        {
            B.playing = false;
            continue;
        }
        // B.timeCurrent += dt*B.speed;
        B.update_time(dt);
        switch (B.blend_state())
        {
        case CBlend::eFREE_SLOT: NODEFAULT;

        case CBlend::eAccrue:
            B.blendAmount += dt * B.blendAccrue * B.blendPower * B.speed;
            if (B.blendAmount >= B.blendPower)
            {
                // switch to fixed
                B.blendAmount = B.blendPower;
                // B.blend			= CBlend::eFalloff;//CBlend::eFixed;
                B.set_falloff_state();
            }
            break;
        case CBlend::eFalloff:
            B.blendAmount -= dt * B.blendFalloff * B.blendPower * B.speed;
            if (B.blendAmount <= 0)
            {
                // destroy fx
                // B.blend = CBlend::eFREE_SLOT;
                B.set_free_state();
                Bone_Motion_Stop((*bones)[B.bone_or_part], *I);
                blend_fx.erase(I);
                E = blend_fx.end();
                I--;
            }
            break;
        default: NODEFAULT;
        }
    }
}
void CKinematicsAnimated::UpdateTracks()
{
#if XR_PERF_METRICS
    auto* profile = CcfBoneProfile::current();
#endif
    PERF_INC(tracks_calls);
    if (Update_LastTime.load(std::memory_order_relaxed) == Device.dwTimeGlobal)
    {
#if XR_PERF_METRICS
        if (profile)
            ++profile->tracksReady;
#endif
        PERF_INC(tracks_early);
        return;
    }
    // Serialized with the game's changes of these blends and with the bone math of this model (top of the file). The
    // render's phase A (CalculateBones, the bones prepass) holds the global UCalc_Mutex here, so it only TryEnters: when
    // the lock is busy (normally the Game thread changing this model right now), skip - Update_LastTime stays, the
    // next call catches the time up (the pose of this pass is computed from the blends as they are).
#if XR_PERF_METRICS
    const u64 trackStart = profile ? xray::perf::Ticks() : 0;
#endif
    UCalc_model_lock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
#if XR_PERF_METRICS
    if (profile)
        profile->trackAcquire += xray::perf::Ticks() - trackStart;
#endif
    if (!model_lock.locked)
    {
#if XR_PERF_METRICS
        if (profile)
            ++profile->tracksFailed;
#endif
        PERF_INC(tracks_lock_skip);
        return;
    }
    _DBG_SINGLE_USE_MARKER;
    const u32 last_time = Update_LastTime.load(std::memory_order_relaxed);
    if (last_time == Device.dwTimeGlobal) // updated by the previous holder of the lock
    {
#if XR_PERF_METRICS
        if (profile)
            ++profile->tracksRechecked;
#endif
        PERF_INC(tracks_early);
        return;
    }

#if XR_PERF_METRICS
    CcfBoneTimer timer(&CcfBoneProfile::trackUpdate);
#endif
    PERF_HOT_ZONE("CKinematicsAnimated::UpdateTracks");

    u32 DT = Device.dwTimeGlobal - last_time;
    if (DT > 66)
        DT = 66;
    float dt = float(DT) / 1000.f;

    if (GetUpdateTracksCalback())
    {
#if XR_PERF_METRICS
        if (profile)
            ++profile->tracksCb;
#endif
        PERF_INC(tracks_cb);
        if ((*GetUpdateTracksCalback())(float(Device.dwTimeGlobal - last_time) / 1000.f, *this))
            Update_LastTime.store(Device.dwTimeGlobal, std::memory_order_relaxed);
        return;
    }
    Update_LastTime.store(Device.dwTimeGlobal, std::memory_order_relaxed);
#if XR_PERF_METRICS
    if (profile)
        ++profile->tracksLL;
#endif
    PERF_INC(tracks_ll);
    // 28-updatecl-main.md: tracks/ll_time/{main,game,worker} (blend callbacks included)
    PERF_SCOPE_BY_THREAD(tracks_ll_time_main, tracks_ll_time_game, tracks_ll_time_worker);
    LL_UpdateTracks(dt, false, false);
}

// A render thread beside the Game thread (LL_UpdateTracks, model lock held) reached the end of blend B with an end
// callback (end_callback), or B faded out and DestroyCycle would call the blend destroy callback: remember it, and
// make sure the dispatch runs on main after the join. Another pass over the same blend before that updates the entry.
void CKinematicsAnimated::DeferBlendEvent(CBlend& B, bool end_callback)
{
    // The owner gave the model up (it is still rendered this frame): its callbacks must not run any more. The blend
    // simply stays where it is.
    if (m_deferred_blends_owner_released.load(std::memory_order_acquire))
        return;
    const u16 slot = BlendSlot(B);
    VERIFY(slot < MAX_BLENDED_POOL);
    m_deferred_blends.set(slot);
    SkeletonDeferredBlendEvents& list = skeleton_deferred_blend_events();
    std::lock_guard<std::mutex> guard(list.lock);
    bool found = false;
    for (DeferredBlendEvent& e : list.events)
    {
        if (e.model == this && e.slot == slot)
        {
            e.time = B.timeCurrent;
            e.end_callback = end_callback;
            found = true;
            break;
        }
    }
    if (!found)
    {
        PERF_INC(blend_cb_deferred);
        list.events.push_back({this, B.timeCurrent, slot, end_callback});
        m_deferred_blends_listed.store(true, std::memory_order_relaxed);
    }
    // Once per frame: the dispatch drains the whole list. A dispatch lost with the post-join queue (Device destroy)
    // is thus queued again by the next deferral - an updated entry included (otherwise an event still listed from a
    // lost dispatch would only ever be updated, never dispatched).
    if (list.queued_frame != Device.dwFrame)
    {
        list.queued_frame = Device.dwFrame;
        Device.PostJoin(&CKinematicsAnimated::DispatchDeferredBlendEvents);
    }
}

// Device.PostJoin: main after the join and the physics flush - the game logic thread now, nothing else runs game code.
void CKinematicsAnimated::DispatchDeferredBlendEvents()
{
    ZoneScoped;
    // The callbacks may release models (e.g. Lua switching a visual), and with the overlap window closed Delete would
    // free them at once: this model, still used below, or one whose events still wait in the list. Keep the window's
    // guarantee instead - deletes queue until the next ModelDeferredClear, as for callbacks run inside the window.
    ModelPoolDeferDeletes defer_deletes;
    SkeletonDeferredBlendEvents& list = skeleton_deferred_blend_events();
    xr_vector<DeferredBlendEvent> events;
    for (;;)
    {
        CKinematicsAnimated* model;
        {
            std::lock_guard<std::mutex> guard(list.lock);
            if (list.events.empty())
                break;
            // One model at a time, its events in the order they came; the others stay in the list, where
            // DeferredBlendEvents_Unlist still finds them if a callback releases their model.
            model = list.events.front().model;
            events.clear();
            auto keep = list.events.begin();
            for (auto it = list.events.begin(); it != list.events.end(); ++it)
            {
                if (it->model == model)
                    events.push_back(*it);
                else
                    *keep++ = *it;
            }
            list.events.erase(keep, list.events.end());
            model->m_deferred_blends_listed.store(false, std::memory_order_relaxed);
        }
        model->DeferredBlendEvents_Run(events.data(), events.size());
    }
}

// Runs the deferred events of this model as LL_UpdateTracks would have, unless the game logic changed the blend first
// (closed, faded, rewound or set up anew in that slot): then the event is dropped, as if the game logic had run before
// the render, like in a sequential frame, and the blend's next update handles its new state.
void CKinematicsAnimated::DeferredBlendEvents_Run(const DeferredBlendEvent* events, size_t count)
{
    // Main holds no bone lock here: blocks if needed, never fails
    UCalc_model_lock model_lock(UCalc_ModelLock, static_cast<const CKinematics*>(this));
    for (size_t i = 0; i < count; ++i)
    {
        const DeferredBlendEvent& e = events[i];
        // The owner gave the model up meanwhile - before this dispatch or in one of the callbacks just run - and may be
        // gone: the remaining callbacks would call into it (the flag is set before the join or on this thread)
        if (m_deferred_blends_owner_released.load(std::memory_order_acquire))
        {
            PERF_ADD(blend_cb_stale, count - i);
            break;
        }
        if (!m_deferred_blends.test(e.slot)) // the slot was set up anew (IBlendSetup)
        {
            PERF_INC(blend_cb_stale);
            continue;
        }
        m_deferred_blends.reset(e.slot);
        CBlend& B = blend_pool[e.slot];
        if (e.end_callback)
        {
            // Still waiting at the end it reached: update_play's end transition (the callback if still armed,
            // fall_at_end). Not there any more (closed, faded, rewound): the normal update takes it from here.
            // "At the end" as update_time leaves it, not the exact time deferred: the game may rewrite the time of a
            // blend standing at its end (CStalkerAnimationPair::synchronize copies the legs' time every UpdateCL), and
            // an exact compare would then drop the callback for good - the AI would wait for it forever
            const float end_time = std::max(0.f, B.timeTotal - (SAMPLE_SPF + EPS));
            const bool at_end = B.speed > 0.f ? B.timeCurrent >= end_time - EPS :
                B.speed < 0.f ? B.timeCurrent <= 0.f : B.timeCurrent == e.time;
            if (B.blend_state() == CBlend::eAccrue && B.playing && B.stop_at_end && at_end)
            {
                PERF_INC(blend_cb_dispatched);
                B.play_end(B.Callback);
            }
            else
                PERF_INC(blend_cb_stale);
            continue;
        }
        // The faded-out cycle LL_UpdateTracks kept for its destroy callback: DestroyCycle and erase, as there
        if (B.blend_state() == CBlend::eFalloff && B.blendAmount <= 0.f && B.bone_or_part < MAX_PARTS)
        {
            BlendSVec& cycle = blend_cycles[B.bone_or_part];
            const BlendSVecIt it = std::find(cycle.begin(), cycle.end(), &B);
            if (it != cycle.end())
            {
                PERF_INC(blend_cb_dispatched);
                DestroyCycle(B);
                cycle.erase(it);
                continue;
            }
        }
        PERF_INC(blend_cb_stale);
    }
}

// The model leaves its owner (Depart: back to the pool) or dies: its deferred events go with it
void CKinematicsAnimated::DeferredBlendEvents_Forget()
{
    m_deferred_blends.reset();
    DeferredBlendEvents_Unlist();
}

void CKinematicsAnimated::DeferredBlendEvents_OwnerRelease()
{
    // No model lock needed: whatever a render thread still defers for this model this frame is dropped by
    // DeferredBlendEvents_Run, which sees the flag (set before the join, or on main itself)
    m_deferred_blends_owner_released.store(true, std::memory_order_release);
    DeferredBlendEvents_Unlist();
}

// Removes this model's entries from the dispatch list
void CKinematicsAnimated::DeferredBlendEvents_Unlist()
{
    if (!m_deferred_blends_listed.load(std::memory_order_relaxed))
        return;
    SkeletonDeferredBlendEvents& list = skeleton_deferred_blend_events();
    std::lock_guard<std::mutex> guard(list.lock);
    const auto keep_end = std::remove_if(list.events.begin(), list.events.end(),
        [this](const DeferredBlendEvent& e) { return e.model == this; });
    list.events.erase(keep_end, list.events.end());
    m_deferred_blends_listed.store(false, std::memory_order_relaxed);
}

void CKinematicsAnimated::Release()
{
    // xr_free bones
    //.	for (u32 i=0; i<bones->size(); i++)
    //.	{
    //.		CBoneDataAnimated* B	= (CBoneDataAnimated*)(*bones)[i];
    //.		B->Motions.clear		();
    //.	}

    // destroy shared data
    //.	xr_delete(partition);
    //.	xr_delete(motion_map);
    //.	xr_delete(m_cycle);
    //.	xr_delete(m_fx);

    inherited::Release();
}

CKinematicsAnimated::~CKinematicsAnimated()
{
    DeferredBlendEvents_Forget();
    IBoneInstances_Destroy();
}

void CKinematicsAnimated::Depart()
{
    // Back to the pool: the next owner must not get callbacks deferred for the previous one
    DeferredBlendEvents_Forget();
    inherited::Depart();
}

static bool is_addon_bone(const CBoneData* bone)
{
    const char* name = bone->name.c_str();
    return name && strstr(name, "addon_");
}

void CKinematicsAnimated::IBoneInstances_Create()
{
    inherited::IBoneInstances_Create();
    u32 size = bones->size();
    // Bone names are fixed when the shared skeleton is loaded. Pool reuse keeps the same skeleton.
    m_has_addon_bones = std::any_of(bones->begin(), bones->end(), is_addon_bone);
    blend_instances = xr_alloc<CBlendInstance>(size);
    for (u32 i = 0; i < size; i++)
        blend_instances[i].construct();
}

void CKinematicsAnimated::IBoneInstances_Destroy()
{
    inherited::IBoneInstances_Destroy();
    if (blend_instances)
    {
        xr_free(blend_instances);
        blend_instances = nullptr;
    }
}

#define PCOPY(a) a = pFrom->a
void CKinematicsAnimated::Copy(dxRender_Visual* P)
{
    inherited::Copy(P);

    CKinematicsAnimated* pFrom = (CKinematicsAnimated*)P;
    PCOPY(m_Motions);
    PCOPY(m_Partition);

    IBlend_Startup();
}

void CKinematicsAnimated::Spawn()
{
    inherited::Spawn();

    IBlend_Startup();

    for (u32 i = 0; i < bones->size(); i++)
        blend_instances[i].construct();
    m_update_tracks_callback = nullptr;
    channels.init();
}
void CKinematicsAnimated::ChannelFactorsStartup() { channels.init(); }
void CKinematicsAnimated::LL_SetChannelFactor(u16 channel, float factor) { channels.set_factor(channel, factor); }
void CKinematicsAnimated::IBlend_Startup()
{
    _DBG_SINGLE_USE_MARKER;
    CBlend B;
    // B.blend				= CBlend::eFREE_SLOT;

    B.set_free_state();

#ifdef DEBUG
    B.set_falloff_state();
#endif

    blend_pool.clear();
    for (u32 i = 0; i < MAX_BLENDED_POOL; i++)
    {
        blend_pool.push_back(B);
#ifdef DEBUG
        blend_pool.back().set_free_state();
#endif
    }
    // cycles+fx clear
    for (u32 i = 0; i < MAX_PARTS; i++)
        blend_cycles[i].clear();
    blend_fx.clear();
    m_deferred_blends.reset();
    m_deferred_blends_owner_released.store(false, std::memory_order_relaxed); // a new owner (Spawn) or none yet
    ChannelFactorsStartup();
}

CBlend* CKinematicsAnimated::IBlend_Create()
{
    // The mutators call it holding this model's lock; the detector counts only the calls without it
    if (g_ucalc_model_lock_owner != static_cast<const CKinematics*>(this))
        GW_OVERLAP_HAZARD("CKinematicsAnimated::IBlend_Create");
    UpdateTracks();
    _DBG_SINGLE_USE_MARKER;
    for (auto &it : blend_pool)
        if (it.blend_state() == CBlend::eFREE_SLOT)
            return &it;
    FATAL("Too many blended motions requisted");
    return nullptr;
}
void CKinematicsAnimated::Load(const char* N, IReader* data, u32 dwFlags)
{
    Load(N, "", data, dwFlags);
}
void CKinematicsAnimated::Load(const char* N, LPCSTR suffix, IReader* data, u32 dwFlags)
{
    inherited::Load(N, suffix, data, dwFlags);

    // Globals
    blend_instances = nullptr;
    m_Partition = nullptr;
    Update_LastTime = 0;

    // 40-parallel-prefetch.md (plans/optimization_mt): on a load thread of the parallel prefetch the motions part (of
    // the model of the list or of its LOD) runs later, on the motions chain in the order of the list; the thread goes
    // on with the load and the next model instead of waiting for the models before this one
    if (ModelMotionsDefer(this, N, data))
        return;
    LoadMotions(N, data);
}

// plans/addons_api_support/14-addon-resource-scoping.md: the motion refs of a model of an addon (VisualOwnerScope) go
// to its own omf first (meshes\@<owner>\), then to the ones of the same names of everybody
namespace
{
// One ref "folder\name" (no extension): "@<owner>\folder\name" when the owner has that omf; the ref as is otherwise
void motion_ref_name(pstr ref, size_t size)
{
    string_path own;
    if (VisualOwnerName("$game_meshes$", ref, ".omf", own) && xr_strlen(own) < size)
        xr_strcpy(ref, size, own);
}

// A set "folder\*.omf": the names of the omf of $game_meshes$ and $level$ matching it, as before, in the order of the
// names; each one the owner has under its alias root is taken from there, the ones only the owner has are added
xr_vector<xr_string> motion_set_names(pcstr mask)
{
    FS_FileSet fset;
    FS.file_list(fset, "$game_meshes$", FS_ListFiles, mask);
    FS.file_list(fset, "$level$", FS_ListFiles, mask);

    const shared_str& owner = VisualOwnerScope::current();
    if (!owner.size() || mask[0] == '@' || mask[0] == '$')
    {
        // a model of the base: the names of the set as they are (no pairs, no sort - the set is in order already)
        xr_vector<xr_string> result;
        result.reserve(fset.size());
        for (const FS_File& file : fset)
            result.emplace_back(file.name);
        return result;
    }

    xr_vector<std::pair<xr_string, xr_string>> names; // the name of everybody -> the one to load
    names.reserve(fset.size());
    for (const FS_File& file : fset)
        names.emplace_back(file.name, file.name);

    {
        string_path prefix, own_mask;
        strconcat(sizeof prefix, prefix, "@", owner.c_str(), "\\");
        strconcat(sizeof own_mask, own_mask, prefix, mask);
        FS_FileSet own;
        FS.file_list(own, "$game_meshes$", FS_ListFiles, own_mask);
        const size_t prefix_length = xr_strlen(prefix);
        for (const FS_File& file : own)
        {
            if (file.name.size() <= prefix_length)
                continue;
            const xr_string common = file.name.substr(prefix_length);
            string_path aliased;
            if (!VisualOwnerName("$game_meshes$", common.c_str(), "", aliased))
                continue; // the name of everybody is this file already (VisualOwnerName)
            const auto it = std::find_if(names.begin(), names.end(),
                [&common](const std::pair<xr_string, xr_string>& name) { return name.first == common; });
            if (it != names.end())
                it->second = file.name;
            else
                names.emplace_back(common, file.name);
        }
        std::sort(names.begin(), names.end(),
            [](const std::pair<xr_string, xr_string>& a, const std::pair<xr_string, xr_string>& b) {
                return a.first < b.first;
            });
    }

    xr_vector<xr_string> result;
    result.reserve(names.size());
    for (auto& name : names)
        result.emplace_back(std::move(name.second));
    return result;
}
} // namespace

void CKinematicsAnimated::LoadMotions(const char* N, IReader* data)
{
    const auto loadOMF = [&](LPCSTR _path)
    {
        string_path fn;
        if (!FS.exist(fn, "$level$", _path))
        {
            if (!FS.exist(fn, "$game_meshes$", _path))
            {
#ifdef _EDITOR
                Msg("! Can't find motion file '%s'.", nm);
                return;
#else
                // xrDebug::Fatal(DEBUG_INFO, "Can't find motion file '%s'\nsection '%s'\nmodel '%s'", _path, current_player_hud_sect.c_str(), N);
                Msg(make_string("Can't find motion file '%s'\nsection '%s'\nmodel '%s'", _path, current_player_hud_sect.c_str(), N).c_str());
                return;
#endif
            }
        }

        // Check compatibility
        m_Motions.push_back(SMotionsSlot());
        bool create_res = true;
        if (!g_pMotionsContainer->has(_path)) //optimize fs operations
        {
            // 36-spawn-model-load.md: an omf not loaded yet - its r_open, read (page faults) and parse (key docking)
            const bool omf_cold = ModelPoolColdLoad();
            (void)omf_cold;
            ZoneNamedN(omf_zone, "model_load/omf_file", omf_cold);
            ZoneTextV(omf_zone, _path, xr_strlen(_path));
            PERF_SCOPE_IF(omf_cold, mload_omf_file);
            IReader* MS = FS.r_open(fn);
            create_res = m_Motions.back().motions.create(_path, MS, bones);
            FS.r_close(MS);
        }
        if (create_res)
            m_Motions.back().motions.create(_path, NULL, bones);
        else
        {
            m_Motions.pop_back();
            Msg("! error in model [%s]. Unable to load motion file '%s', section '%s'.", N, _path, current_player_hud_sect.c_str());
        }
    };

    // 40-parallel-prefetch.md: the motions part below works on shared data (g_pMotionsContainer, the shared
    // motions_value and its partition): one at a time, and in the order of the list on the parallel prefetch
    // (see ModelMotionsScope)
    ModelMotionsScope motions_scope;

    // 36-spawn-model-load.md: the motions of the model (to the end of the function: partition, bone motions, blends)
    MODEL_LOAD_PART("model_load/motions", mload_motions);

    // Load animation
    if (data->find_chunk(OGF_S_MOTION_REFS))
    {
        string_path items_nm;
        data->r_stringZ(items_nm, sizeof(items_nm));
        u32 set_cnt = _GetItemCount(items_nm);
        R_ASSERT2(set_cnt < MAX_ANIM_SLOT, make_string("section '%s'\nmodel '%s'", current_player_hud_sect.c_str(), N).c_str());
        m_Motions.reserve(set_cnt);
        string_path nm;
        for (u32 k = 0; k < set_cnt; ++k)
        {
            _GetItem(items_nm, k, nm);
            if (strstr(nm, "\\*.omf"))
            {
                const xr_vector<xr_string> names = motion_set_names(nm); // 14-addon-resource-scoping.md
                m_Motions.reserve(m_Motions.size() + names.size());
                for (const xr_string& name : names)
                    loadOMF(name.c_str());
                continue;
            }

            motion_ref_name(nm, sizeof(nm)); // 14-addon-resource-scoping.md
            xr_strcat(nm, ".omf");
            loadOMF(nm);
        }
    }
    else if (data->find_chunk(OGF_S_MOTION_REFS2))
    {
        u32 set_cnt = data->r_u32();
        m_Motions.reserve(set_cnt);
        string_path nm;
        for (u32 k = 0; k < set_cnt; ++k)
        {
            data->r_stringZ(nm, sizeof(nm));
            if (strstr(nm, "\\*.omf"))
            {
                const xr_vector<xr_string> names = motion_set_names(nm); // 14-addon-resource-scoping.md
                m_Motions.reserve(m_Motions.size() + names.size());
                for (const xr_string& name : names)
                    loadOMF(name.c_str());
                continue;
            }
            motion_ref_name(nm, sizeof(nm)); // 14-addon-resource-scoping.md
            xr_strcat(nm, ".omf");
            loadOMF(nm);
        }
    }
    else
    {
        string_path nm;
        strconcat(sizeof(nm), nm, N, ".ogf");
        m_Motions.push_back(SMotionsSlot());
        m_Motions.back().motions.create(nm, data, bones);
    }

    string_path fn;
    if(strstr(N, "\\wpn_hand\\") && FS.exist(fn, "$game_meshes$", WPN_HAND_ANIMATION_FOLDER))
    {

        string_path _path;
        FS.update_path(_path, "$game_meshes$", WPN_HAND_ANIMATION_FOLDER);

        FS_FileSet fset;
        FS.file_list(fset, _path, FS_ListFiles, "*.omf");

        if (fset.size())
        {
            m_Motions.reserve(m_Motions.size() + fset.size() - 1);

            for (FS_FileSet::iterator it = fset.begin(); it != fset.end(); it++)
            {
                string_path fn_omf = { 0 };
                xr_strcat(fn_omf, WPN_HAND_ANIMATION_FOLDER);
                xr_strcat(fn_omf, (*it).name.c_str());
                loadOMF(fn_omf);
            }
        }
    }

    R_ASSERT2(m_Motions.size(), make_string("section '%s'\nmodel '%s'", current_player_hud_sect.c_str(), N).c_str());

    m_Partition = m_Motions[0].motions.partition();
    {
        MODEL_LOAD_PART("model_load/partition", mload_partition); // 36-spawn-model-load.md
        m_Partition->load(this, N);
    }

    // initialize motions
    for (auto &m_it : m_Motions)
    {
        SMotionsSlot& MS = m_it;
        MS.bone_motions.resize(bones->size());
        for (u32 i = 0; i < bones->size(); i++)
        {
            CBoneData* BD = (*bones)[i];
            MS.bone_motions[i] = MS.motions.bone_motions(BD->name);
        }
    }

    // Init blend pool
    IBlend_Startup();

    //.	if (motions.cycle()->size()<2)
    //.		Msg("* WARNING: model '%s' has only one motion. Candidate for SkeletonRigid???",N);
}

u32 CKinematicsAnimated::PreloadMotions(const char* N, IReader* data)
{
    // 50l-weak-cpu-spawn-models.md (plans/optimization_mt): the omf of the motion refs, as loadOMF of LoadMotions finds
    // them ("folder\*.omf" sets listed through FS as there). Not the motions inside the ogf itself (no refs) and not the
    // shared hand animations of wpn_hand models: the background loading takes creatures only, LoadMotions loads the rest
    // as before. An omf docked already, missing or failing is left to LoadMotions too.
    u32 docked = 0;
    const auto preload = [&](pcstr path) {
        string_path fn;
        if (!FS.exist(fn, "$level$", path) && !FS.exist(fn, "$game_meshes$", path))
            return;
        {
            ModelMotionsScope motions_scope; // g_pMotionsContainer
            if (g_pMotionsContainer->has(path))
                return;
        }
        IReader* MS = FS.r_open(fn);
        if (!MS)
            return;
        // motions_value::load uses only its own data, the bones of this model and the smem / shared_str containers
        // (thread-safe): outside the motions lock, which the main thread takes for every LoadMotions
        motions_value* loaded = xr_new<motions_value>();
        loaded->m_dwReference = 0;
        const BOOL ok = loaded->load(path, MS, bones);
        FS.r_close(MS);
        if (!ok)
        {
            xr_delete(loaded);
            return;
        }
        ModelMotionsScope motions_scope;
        if (g_pMotionsContainer->insert(path, loaded) == loaded) // else docked meanwhile, `loaded` freed
            ++docked;
    };
    const auto preload_set = [&](pcstr nm) {
        for (const xr_string& name : motion_set_names(nm)) // 14-addon-resource-scoping.md: as LoadMotions
            preload(name.c_str());
    };
    if (data->find_chunk(OGF_S_MOTION_REFS))
    {
        string_path items_nm;
        data->r_stringZ(items_nm, sizeof(items_nm));
        const u32 set_cnt = _GetItemCount(items_nm);
        string_path nm;
        for (u32 k = 0; k < set_cnt; ++k)
        {
            _GetItem(items_nm, k, nm);
            if (strstr(nm, "\\*.omf"))
            {
                preload_set(nm);
                continue;
            }
            motion_ref_name(nm, sizeof(nm)); // 14-addon-resource-scoping.md: as LoadMotions
            xr_strcat(nm, ".omf");
            preload(nm);
        }
    }
    else if (data->find_chunk(OGF_S_MOTION_REFS2))
    {
        const u32 set_cnt = data->r_u32();
        string_path nm;
        for (u32 k = 0; k < set_cnt; ++k)
        {
            data->r_stringZ(nm, sizeof(nm));
            if (strstr(nm, "\\*.omf"))
            {
                preload_set(nm);
                continue;
            }
            motion_ref_name(nm, sizeof(nm)); // 14-addon-resource-scoping.md: as LoadMotions
            xr_strcat(nm, ".omf");
            preload(nm);
        }
    }
    (void)N;
    return docked;
}

void CKinematicsAnimated::LL_BuldBoneMatrixAddonDequatize(const CBoneData* bd, u8 channel_mask, SKeyTable& keys)
{
    u16 SelfID = bd->GetSelfID();
    CBlendInstance& BLEND_INST = LL_GetBlendInstance(SelfID);
    CKey BK[MAX_CHANNELS][MAX_BLENDED]; // base keys

    for (auto &it : BLEND_INST.blend_vector())
    {
        CBlend* B = it;
        int& b_count = keys.chanel_blend_conts[B->channel];
        CKey* D = &keys.keys[B->channel][b_count];
        if (!(channel_mask & (1 << B->channel)))
            continue;
        u8 channel = B->channel;
        keys.blends[channel][b_count] = B;

        D->Q.identity();
        D->T.set(0, 0, 0);

        BK[channel][b_count].Q.identity();
        BK[channel][b_count].T.set(0, 0, 0);

        ++b_count;
    }
    for (u16 j = 0; MAX_CHANNELS > j; ++j)
        if (channels.rule(j).extern_ == animation::add)
            keys_substruct(keys.keys[j], BK[j], keys.chanel_blend_conts[j]);
}
void CKinematicsAnimated::LL_BuldBoneMatrixDequatize(const CBoneData* bd, u8 channel_mask, SKeyTable& keys)
{
    u16 SelfID = bd->GetSelfID();
    CBlendInstance& BLEND_INST = LL_GetBlendInstance(SelfID);
    CKey BK[MAX_CHANNELS][MAX_BLENDED]; // base keys

    for (auto &it : BLEND_INST.blend_vector())
    {
        CBlend* B = it;
        int& b_count = keys.chanel_blend_conts[B->channel];
        CKey* D = &keys.keys[B->channel][b_count];
        if (!(channel_mask & (1 << B->channel)))
            continue;
        u8 channel = B->channel;
        // keys.blend_factors[channel][b_count]	=  B->blendAmount;
        keys.blends[channel][b_count] = B;
        CMotion& M = *LL_GetMotion(B->motionID, SelfID);
        Dequantize(*D, *B, M);
        QR2Quat(M._keysR[0], BK[channel][b_count].Q);
        if (M.test_flag(flTKeyPresent))
        {
            if (M.test_flag(flTKey16IsBit))
                QT16_2T(M._keysT16[0], M, BK[channel][b_count].T);
            else
                QT8_2T(M._keysT8[0], M, BK[channel][b_count].T);
        }
        else
            BK[channel][b_count].T.set(M._initT);
        ++b_count;
    }
    for (u16 j = 0; MAX_CHANNELS > j; ++j)
        if (channels.rule(j).extern_ == animation::add)
            keys_substruct(keys.keys[j], BK[j], keys.chanel_blend_conts[j]);
}

// calculate single bone with key blending
void CKinematicsAnimated::LL_BoneMatrixBuild(CBoneInstance& bi, const Fmatrix* parent, const SKeyTable& keys)
{
    // Blend them together
    CKey channel_keys[MAX_CHANNELS];
    animation::channel_def BC[MAX_CHANNELS];
    u16 ch_count = 0;

    for (u16 j = 0; MAX_CHANNELS > j; ++j)
    {
        if (j != 0 && keys.chanel_blend_conts[j] == 0)
            continue;
        // data for channel mix cycle based on ch_count
        channels.get_def(j, BC[ch_count]);
        process_single_channel(
            channel_keys[ch_count], BC[ch_count], keys.keys[j], keys.blends[j], keys.chanel_blend_conts[j]);
        ++ch_count;
    }
    CKey Result;
    // Mix channels
    MixChannels(Result, channel_keys, BC, ch_count);

    Fmatrix RES;
    RES.mk_xform(Result.Q, Result.T);
    bi.mTransform.mul_43(*parent, RES);
#ifdef DEBUG
#ifndef _EDITOR
    if (!check_scale(RES))
    {
        VERIFY(check_scale(bi.mTransform));
    }
    VERIFY(_valid(bi.mTransform));
    Fbox dbg_box;
    float box_size = 100000.f;
    dbg_box.set(-box_size, -box_size, -box_size, box_size, box_size, box_size);
    // VERIFY(dbg_box.contains(bi.mTransform.c));
    VERIFY2(dbg_box.contains(bi.mTransform.c),
        (make_string("model: %s has strange bone position, matrix : ", getDebugName().c_str()) +
            get_string(bi.mTransform))
            .c_str());

// if(!is_similar(PrevTransform,RES,0.3f))
//{
//	Msg("bone %s",*bd->name)	;
//}
// BONE_INST.mPrevTransform.set(RES);
#endif
#endif
}

void CKinematicsAnimated::LL_BoneMatrixBuildAddon(CBoneInstance& bi, const CBoneData* bd, const Fmatrix* parent, const SKeyTable& keys)
{
    // 1. Смешиваем ключи (так как мы в Dequantize выставили 0 и Identity, 
    // Result тоже будет нулевым/identity смещением)
    CKey channel_keys[MAX_CHANNELS];
    animation::channel_def BC[MAX_CHANNELS];
    u16 ch_count = 0;

    for (u16 j = 0; MAX_CHANNELS > j; ++j)
    {
        if (j != 0 && keys.chanel_blend_conts[j] == 0)
            continue;
        channels.get_def(j, BC[ch_count]);
        process_single_channel(channel_keys[ch_count], BC[ch_count], keys.keys[j], keys.blends[j], keys.chanel_blend_conts[j]);
        ++ch_count;
    }

    CKey Result;
    MixChannels(Result, channel_keys, BC, ch_count);

    // 2. Генерируем матрицу анимации (она будет Identity)
    Fmatrix M_animation;
    M_animation.mk_xform(Result.Q, Result.T);

    // Локальная матрица = Bind Pose (из Blender) * Animation (Identity)
    Fmatrix L;
    L.mul_43(bd->bind_transform, M_animation);

    // 3. Сборка с родителем целиком (позиция и вращение), как у кости без анимации в CKinematics::BuildBoneMatrix.
    // Раньше бралась только позиция родителя: кость addon_* не следовала за его поворотом в анимации
    // (крышка ствольной коробки РПД на joint9, магазин Винтореза на magazin). Для костей на корне HUD-модели
    // результат прежний: корень немонолитного HUD-предмета player_hud держит в identity.
    if (parent)
        bi.mTransform.mul_43(*parent, L);
    else
        bi.mTransform = L;
}

// Добавить скриптовое смещение для кости --#SM+#--
void CKinematicsAnimated::LL_AddTransformToBone(KinematicsABT::additional_bone_transform& offset)
{
    inherited::LL_AddTransformToBone(offset);
}
// Добавить скриптовое смещение для кости --#SM+#--
void CKinematicsAnimated::LL_SetTransformToBone(KinematicsABT::additional_bone_transform& offset)
{
    inherited::LL_SetTransformToBone(offset);
}

// Обнулить скриптовое смещение для конкретной кости или всех сразу (bone_id = BI_NONE) --#SM+#--
void CKinematicsAnimated::LL_ClearAdditionalTransform(u16 bone_id) { inherited::LL_ClearAdditionalTransform(bone_id); }

#if XR_PERF_METRICS && !defined(DEBUG)
namespace
{
struct LocalInput
{
    const CMotion* motion[2];
    float time[2], weight[2];
    u32 count;
};

// Resolve per-bone motion pointers on the worker. Partition membership and
// motion tables are fixed at load time. Never pass a blend pointer to the job.
struct JobPart
{
    const CPartDef* partition;
    const BoneMotionsVec* tables[2];
    TrackPart samples;
};

struct LocalBatch
{
    enum State : u32 { Idle, Filling, Queued, Cancelled, Running, Done };
    std::atomic<State> state{ Idle };
    static constexpr u32 capacity = 64;
    LocalInput input[capacity];
    u32 size;
    alignas(64) Fmatrix local[capacity];
    alignas(64) std::atomic<u32> first{ capacity };
    u64 workerTicks;
    bool lastCancelled{};

    // The slot and the scheduled consumer have different lifetimes. An enqueued
    // consumer owns no model pointer. Only a successful acquire of Offered
    // grants access to the current snapshot, even after several cancellations.
    enum Consumer : u32 { Offline, Listening, Offered, Taken };
    alignas(64) std::atomic<Consumer> consumer{ Offline };
    // Scheduling hint only. The consumer CAS still governs snapshot ownership.
    std::atomic<bool> pending{};
    std::atomic<u64> pollTicks{};
    bool continuation{};
    JobPart parts[MAX_PARTS];
    u32 partCount{}, built{};
    u64 visible{};

    void expandTracks()
    {
        for (u32 i = 0; i < size; ++i)
            input[i].count = 0;
        for (u32 p = 0; p < partCount; ++p)
        {
            const auto& part = parts[p];
            for (const u32 i : part.partition->bones)
            {
                if (i >= size || !(visible & (u64(1) << i)))
                    continue;
                auto& in = input[i];
                in.count = 0;
                for (u32 j = 0; j < part.samples.count; ++j)
                {
                    const auto& sample = part.samples.cycles[j];
                    const auto& table = *part.tables[j];
                    const MotionVec* motions = i < table.size() ? table[i] : nullptr;
                    if (!motions || sample.index >= motions->size())
                        break;
                    const CMotion& motion = (*motions)[sample.index];
                    if (!motion._keysR || (motion.test_flag(flTKeyPresent) &&
                        (motion.test_flag(flTKey16IsBit) ? !motion._keysT16 : !motion._keysT8)))
                        break;
                    in.motion[j] = &motion;
                    in.time[j] = sample.time;
                    in.weight[j] = sample.weight;
                    ++in.count;
                }
                if (in.count != part.samples.count)
                    in.count = 0;
            }
        }
    }

    void run()
    {
        State expected = Queued;
        if (!state.compare_exchange_strong(expected, Running, std::memory_order_acq_rel))
        {
            lastCancelled = true;
            // Cancelled before dispatch. The caller has already released the motion data.
            state.store(Idle, std::memory_order_release);
            return;
        }
        compute();
        state.store(Done, std::memory_order_release);
    }

    void compute()
    {
        const u64 start = xray::perf::Ticks();
        lastCancelled = false;
        // Publish a suffix while the owner traverses from the root. Only immutable motion
        // tracks are borrowed, and only until the owner joins us under the model lock.
        built = 0;
        if (partCount)
            expandTracks();
        CBlend blend[2];
        const CBlend* sources[] = { &blend[0], &blend[1] };
        for (u32 i = size; i-- > 0;)
        {
            const auto& in = input[i];
            if (!in.count)
                continue;
            CKey keys[2], result;
            for (u32 j = 0; j < in.count; ++j)
            {
                blend[j].timeCurrent = in.time[j];
                blend[j].blendAmount = in.weight[j];
                Dequantize(keys[j], blend[j], *in.motion[j]);
            }
            MixInterlerp(result, keys, sources, in.count);
            local[i].mk_xform(result.Q, result.T);
            ++built;
            first.store(i, std::memory_order_release);
        }
        workerTicks = xray::perf::Ticks() - start;
    }

    void runBatch()
    {
        // Bound occupancy of a helper. Never poll on the main or game thread.
        constexpr u32 maxPoses = 8;
        const bool gated = gateTracks();
        if (gated)
            pending.store(false, std::memory_order_relaxed);
        const double maxIdleMs = gated ? gateIdleUs() * 0.001 : 0.024;
        const bool canPoll = xray::perf::CurrentThreadKind() == xray::perf::ThreadKind::Worker;
        u32 completed = 0;
        u64 idleStart = 0;
        for (;;)
        {
            Consumer expected = Offered;
            if (consumer.compare_exchange_strong(expected, Taken, std::memory_order_acquire))
            {
                if (idleStart)
                    pollTicks.fetch_add(xray::perf::Ticks() - idleStart, std::memory_order_relaxed);
                continuation = completed != 0;
                compute();
                ++completed;
                const bool stop = !canPoll || completed >= maxPoses;
                // The producer cannot offer another pose until Done. No snapshot
                // access is allowed after that store without a fresh claim.
                consumer.store(stop ? Offline : Listening, std::memory_order_release);
                state.store(Done, std::memory_order_release);
                if (stop)
                    return;
                idleStart = xray::perf::Ticks();
            }

            while (idleStart && consumer.load(std::memory_order_relaxed) == Listening &&
                xray::perf::TicksToMilliseconds(xray::perf::Ticks() - idleStart) < maxIdleMs)
                std::this_thread::yield();

            // Race retirement against the next offer using the same atomic.
            // If we lose, the producer saw a live consumer and did not signal.
            if (consumer.load(std::memory_order_relaxed) == Offered)
                continue;
            lastCancelled = completed == 0;
            expected = Listening;
            if (consumer.compare_exchange_strong(expected, Offline, std::memory_order_release))
            {
                if (idleStart)
                    pollTicks.fetch_add(xray::perf::Ticks() - idleStart, std::memory_order_relaxed);
                return;
            }
        }
    }
};

// Only one pending job for the ObjectHandler lane. A late task can acknowledge
// cancellation without touching model data or any storage on the caller's stack.
LocalBatch localBatch;
thread_local CKinematicsAnimated* localOwner = nullptr;
thread_local bool localVerify = false;

bool profileLocalQueue()
{
    static const bool enabled = strstr(Core.Params, "-oh_queue_profile") != nullptr;
    return enabled;
}

bool profileLocalCost()
{
    static const bool enabled = gateTracks() && !verifyTracks() && !profileLocalQueue() &&
        strstr(Core.Params, "-oh_local_cost") != nullptr;
    return enabled;
}

bool sampleLocalCost()
{
    // Do not sample a fixed bone in a repeating skeleton or perturb the game RNG.
    static thread_local u32 seed = 0x86a1b493u;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (seed & 15u) == 0;
}

struct LocalStats
{
    struct Probe
    {
        u32 hits{}, samples{};
        u64 lookup{}, serial{};
    } probes[2];
    u32 missSamples{};
    u64 missTicks{}, clockTicks{}, dispatchTicks{};
    u32 poses{}, busy{}, tooSmall{}, sent{}, cancelled{}, joined{}, inputs{}, eligible{}, missed{}, stale{}, used{}, errors{};
    u32 noUpdate{}, parts{}, cycles{}, built{};
    u32 signals{}, followups{}, reused{}, immediate{}, skippedPending{};
    u64 prepare{}, finish{}, work{}, create{}, push{};
    void flush()
    {
        if (poses < 2048)
            return;
        const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
        Msg("* [oh_local] verify=%u poses=%u busy=%u small=%u sent=%u cancelled=%u joined=%u inputs=%u "
            "eligible=%u missed=%u stale=%u used=%u errors=%u prepare_us=%.3f finish_us=%.3f work_us=%.3f",
            u32(localVerify), poses, busy, tooSmall, sent, cancelled, joined, inputs, eligible, missed,
            stale, used, errors, us(prepare), us(finish), us(work));
        if (batchTracks())
            Msg("* [oh_batch] signals=%u followups=%u reused=%u immediate=%u poll_us=%.3f",
                signals, followups, reused, immediate, us(localBatch.pollTicks.exchange(0, std::memory_order_relaxed)));
        if (gateTracks())
            Msg("* [oh_gate] skipped=%u idle_us=%u", skippedPending, gateIdleUs());
        if (profileLocalCost())
        {
            Msg("* [oh_cost] misses=%u miss_us=%.3f clock_us=%.3f dispatch_us=%.3f",
                missSamples, us(missTicks), us(clockTicks), us(dispatchTicks));
            for (u32 i = 0; i < 2; ++i)
            {
                const auto& p = probes[i];
                Msg("* [oh_cost_hit] blends=%u hits=%u samples=%u lookup_us=%.3f serial_us=%.3f",
                    i + 1, p.hits, p.samples, us(p.lookup), us(p.serial));
            }
        }
        if (profileLocalQueue())
            Msg("* [oh_submit] jobs=%u create_us=%.3f push_us=%.3f", signals, us(create), us(push));
        if (useTracks())
            Msg("* [oh_tracks] no_update=%u parts=%u cycles=%u built=%u", noUpdate, parts, cycles, built);
        *this = {};
    }
};
thread_local LocalStats localStats;

const Fmatrix* preparedLocal(CKinematicsAnimated& model, u16 id, const CBlendInstance::BlendSVec& blends)
{
    const auto& in = localBatch.input[id];
    ++localStats.eligible;
    // The worker writes input[] in track mode. Do not inspect even the count
    // before acquiring the published suffix for this pose.
    if (localBatch.first.load(std::memory_order_acquire) > id || !in.count)
    {
        ++localStats.missed;
        return nullptr;
    }
    // A previous callback may have changed the blends. BuildBoneMatrix has already
    // rechecked the channel, rule, bone type, visibility and overwrite conditions.
    bool valid = in.count == blends.size();
    for (u32 j = 0; valid && j < in.count; ++j)
    {
        const auto& b = *blends[j];
        valid = in.motion[j] == model.LL_GetMotion(b.motionID, id) &&
            std::memcmp(&in.time[j], &b.timeCurrent, sizeof(float)) == 0 &&
            std::memcmp(&in.weight[j], &b.blendAmount, sizeof(float)) == 0;
    }
    if (!valid)
    {
        ++localStats.stale;
        return nullptr;
    }
    ++localStats.used;
    return &localBatch.local[id];
}
} // namespace

CcfTrackScope::CcfTrackScope(CKinematics& skeleton)
{
    if (!useTracks() || capture.owner || xray::perf::TlBoneCaller() != xray::perf::bone::Ccf ||
        xray::perf::TlFfCaller() != xray::perf::ff_caller::ObjectHandler)
        return;
    active = true;
    capture.owner = &skeleton;
    capture.busy = localBatch.state.load(std::memory_order_relaxed) != LocalBatch::Idle;
    capture.updated = false;
    capture.pending = gateTracks() && localBatch.pending.load(std::memory_order_relaxed);
    if (!capture.busy && !capture.pending)
        for (auto& part : capture.parts)
            part.count = 0;
}

CcfTrackScope::~CcfTrackScope()
{
    if (active)
        capture.owner = nullptr;
}

CcfLocalPose::CcfLocalPose(CKinematics& skeleton)
{
    static const bool verify = useTracks() ? verifyTracks() : strstr(Core.Params, "-oh_local_verify") != nullptr;
    static const bool enabled = useTracks() || verify || strstr(Core.Params, "-oh_local_pose") != nullptr;
    if (!enabled || localOwner || xray::perf::TlBoneCaller() != xray::perf::bone::Ccf ||
        xray::perf::TlFfCaller() != xray::perf::ff_caller::ObjectHandler || !TaskScheduler ||
        !TaskScheduler->GetPoolWorkersCount())
        return;
    auto* model = static_cast<CKinematicsAnimated*>(skeleton.dcast_PKinematicsAnimated());
    if (!model || model->LL_BoneCount() > LocalBatch::capacity)
        return;

    if (useTracks() && capture.owner != &skeleton)
        return;
    localVerify = verify;
    localStats.flush();
    ++localStats.poses;
    if (useTracks() && capture.pending)
    {
        ++localStats.skippedPending;
        return;
    }
    if (useTracks() && (capture.busy || !capture.updated))
    {
        if (capture.busy)
            ++localStats.busy;
        else
            ++localStats.noUpdate;
        return;
    }
    LocalBatch::State idle = LocalBatch::Idle;
    if (!localBatch.state.compare_exchange_strong(idle, LocalBatch::Filling, std::memory_order_acquire))
    {
        ++localStats.busy;
        return;
    }
    const u64 start = xray::perf::Ticks();
    const u32 size = model->LL_BoneCount();
    u32 count = 0;
    localBatch.partCount = 0;
    u32 cycles = 0;
    if (useTracks())
    {
        localBatch.visible = model->LL_GetBonesVisible();
        if (!model->m_has_addon_bones && model->channels.rule(0).extern_ != animation::add)
        {
            for (u16 p = 0; p < MAX_PARTS; ++p)
            {
                const auto& samples = capture.parts[p];
                if (!samples.count || samples.count > 2)
                    continue;
                auto& part = localBatch.parts[localBatch.partCount];
                part.partition = &model->m_Partition->part(p);
                if (part.partition->bones.empty())
                    continue;
                part.samples = samples;
                u32 j = 0;
                for (; j < samples.count; ++j)
                {
                    const auto slot = samples.cycles[j].slot;
                    if (slot >= model->m_Motions.size())
                        break;
                    part.tables[j] = &model->m_Motions[slot].bone_motions;
                }
                if (j != samples.count)
                    continue;
                cycles += samples.count;
                count += u32(part.partition->bones.size());
                ++localBatch.partCount;
            }
        }
    }
    else
    {
        for (u16 i = 0; i < size; ++i)
        {
            auto& in = localBatch.input[i];
            in.count = 0;
            const auto& blends = model->LL_GetBlendInstance(i).blend_vector();
            if (blends.empty() || blends.size() > 2 || !model->LL_GetBoneVisible(i) ||
                model->LL_GetBoneInstance(i).callback_overwrite() ||
                (model->m_has_addon_bones && is_addon_bone(&model->LL_GetData(i))) ||
                model->channels.rule(0).extern_ == animation::add)
                continue;
            u32 j = 0;
            for (; j < blends.size(); ++j)
            {
                const auto& b = *blends[j];
                if (b.channel != 0 || !model->LL_MotionSampleValid(b.motionID, i))
                    break;
                in.motion[j] = model->LL_GetMotion(b.motionID, i);
                in.time[j] = b.timeCurrent;
                in.weight[j] = b.blendAmount;
            }
            if (j == blends.size())
            {
                in.count = j;
                ++count;
            }
        }
    }
    if (count < 8)
    {
        ++localStats.tooSmall;
        localBatch.state.store(LocalBatch::Idle, std::memory_order_release);
    }
    else
    {
        localOwner = model;
        submitted = true;
        ++localStats.sent;
        localStats.inputs += count;
        localStats.parts += localBatch.partCount;
        localStats.cycles += cycles;
        localBatch.size = size;
        localBatch.first.store(size, std::memory_order_relaxed);
        localBatch.state.store(LocalBatch::Queued, std::memory_order_release);
        if (batchTracks())
        {
            const auto prior = localBatch.consumer.exchange(LocalBatch::Offered, std::memory_order_acq_rel);
            if (prior != LocalBatch::Offline)
            {
                VERIFY(prior == LocalBatch::Listening);
                ++localStats.reused;
                localStats.prepare += xray::perf::Ticks() - start;
                return;
            }
            if (gateTracks())
                localBatch.pending.store(true, std::memory_order_relaxed);
        }
        ++localStats.signals;
        const auto run = [] {
            if (batchTracks())
                localBatch.runBatch();
            else
                localBatch.run();
        };
        if (profileLocalQueue())
        {
            PERF_BONE_CALLER(localBatch.lastCancelled ? xray::perf::bone::LocalSubmitAfterCancel :
                xray::perf::bone::LocalSubmit);
            const u64 begin = xray::perf::Ticks();
            Task& task = TaskScheduler->CreateTask(run);
            const u64 created = xray::perf::Ticks();
            TaskScheduler->PushTask(task);
            localStats.create += created - begin;
            localStats.push += xray::perf::Ticks() - created;
        }
        else if (profileLocalCost())
        {
            // Nested in prepare. Include ordinary AddTask without scheduler tracing.
            const u64 begin = xray::perf::Ticks();
            TaskScheduler->AddTask(run);
            localStats.dispatchTicks += xray::perf::Ticks() - begin;
        }
        else
            TaskScheduler->AddTask(run);
    }
    localStats.prepare += xray::perf::Ticks() - start;
}

CcfLocalPose::~CcfLocalPose()
{
    if (!submitted)
        return;
    localOwner = nullptr;
    const u64 start = xray::perf::Ticks();
    LocalBatch::State queued = LocalBatch::Queued;
    if (batchTracks())
    {
        LocalBatch::Consumer offered = LocalBatch::Offered;
        if (localBatch.consumer.compare_exchange_strong(offered, LocalBatch::Listening, std::memory_order_acq_rel))
        {
            // Nothing has claimed these inputs. The queued job can pick up
            // another pose but cannot read this one after the slot is released.
            ++localStats.cancelled;
            ++localStats.immediate;
            localBatch.state.store(LocalBatch::Idle, std::memory_order_release);
            localStats.finish += xray::perf::Ticks() - start;
            return;
        }
        // The worker may already be listening again just before publishing Done.
        queued = localBatch.state.load(std::memory_order_acquire);
    }
    else if (localBatch.state.compare_exchange_strong(queued, LocalBatch::Cancelled, std::memory_order_acq_rel))
    {
        ++localStats.cancelled;
        localStats.finish += xray::perf::Ticks() - start;
        return;
    }
    // Never steal unrelated tasks under UCalc_ModelLock. A running job only does
    // arithmetic on the snapshot, does not take locks and cannot wait for the owner.
    if (queued != LocalBatch::Done)
    {
        ++localStats.joined;
        TaskManager::SpinUntil([] { return localBatch.state.load(std::memory_order_acquire) == LocalBatch::Done; });
    }
    if (batchTracks() && localBatch.continuation)
        ++localStats.followups;
    localStats.work += localBatch.workerTicks;
    localStats.built += localBatch.built;
    localBatch.state.store(LocalBatch::Idle, std::memory_order_release);
    localStats.finish += xray::perf::Ticks() - start;
}
#endif

void CKinematicsAnimated::BuildBoneMatrix(
    const CBoneData* bd, CBoneInstance& bi, const Fmatrix* parent, u8 channel_mask /*= (1<<0)*/)
{
    // CKey				R						[MAX_CHANNELS][MAX_BLENDED];	//all keys
    // float				BA						[MAX_CHANNELS][MAX_BLENDED];	//all factors
    // int				b_counts				[MAX_CHANNELS]	= {0,0,0,0}; //channel counts
    const u16 id = bd->GetSelfID();
#ifndef DEBUG
    const auto& blends = LL_GetBlendInstance(id).blend_vector();
    const u32 count = blends.size();
#endif
    if ((m_has_addon_bones || (*bones)[id] != bd) && is_addon_bone(bd))
    {
        SKeyTable keys;
        LL_BuldBoneMatrixAddonDequatize(bd, channel_mask, keys);
        LL_BoneMatrixBuildAddon(bi, bd, parent, keys);
    }
#ifndef DEBUG
    else if ((channel_mask & 1) && (count == 1 || count == 2) && blends[0]->channel == 0 &&
        (count == 1 || blends[1]->channel == 0) && channels.rule(0).extern_ != animation::add)
    {
        // MixChannels copies channel zero unchanged. Keep the exact interpolation
        // and parent product, but avoid building four channels and additive base keys.
        const auto buildLocal = [&](Fmatrix& local)
        {
            CKey result;
            const auto& first = *blends[0];
            Dequantize(result, first, *LL_GetMotion(first.motionID, id));
            if (count == 2)
            {
                const auto& second = *blends[1];
                CKey keys[2];
                keys[0] = result;
                Dequantize(keys[1], second, *LL_GetMotion(second.motionID, id));
                MixInterlerp(result, keys, blends.begin(), count);
            }
            local.mk_xform(result.Q, result.T);
        };
        Fmatrix local;
#if XR_PERF_METRICS
        if (localOwner == this && id < localBatch.size)
        {
            const bool cost = profileLocalCost();
            const bool probe = cost && sampleLocalCost();
            const u64 start = probe ? xray::perf::Ticks() : 0;
            const Fmatrix* ready = preparedLocal(*this, id, blends);
            if (ready)
                local = *ready;
            const u64 checked = probe ? xray::perf::Ticks() : 0;
            if (ready && (localVerify || probe))
            {
                // Same live blends, under the same model lock. Keep the parent
                // product, comparison and instrumentation outside both timings.
                Fmatrix serial;
                buildLocal(serial);
                if (probe)
                {
                    const u64 end = xray::perf::Ticks();
                    auto& p = localStats.probes[count - 1];
                    ++p.samples;
                    p.lookup += checked - start;
                    p.serial += end - checked;
                }
                if (std::memcmp(&serial, &local, sizeof(local)) != 0)
                {
                    ++localStats.errors;
                    Msg("! [oh_local] mismatch id=%u count=%u", u32(id), count);
                }
                if (localVerify)
                    local = serial;
            }
            if (cost && ready)
                ++localStats.probes[count - 1].hits;
            if (probe)
            {
                if (!ready)
                {
                    ++localStats.missSamples;
                    localStats.missTicks += checked - start;
                }
                const u64 tick = xray::perf::Ticks();
                localStats.clockTicks += xray::perf::Ticks() - tick;
            }
            if (!ready)
                buildLocal(local);
        }
        else
#endif
            buildLocal(local);
        bi.mTransform.mul_43(*parent, local);
    }
#endif
    else
    {
        SKeyTable keys;
        LL_BuldBoneMatrixDequatize(bd, channel_mask, keys);
        LL_BoneMatrixBuild(bi, parent, keys);
    }

    CalculateBonesNewTransforms(bd, bi, parent, channel_mask); //--#SM+#--
    CalculateBonesAdditionalTransforms(bd, bi, parent, channel_mask); //--#SM+#--

    /*
    if(bi.mTransform.c.y>10000)
    {
    Log("BLEND_INST",BLEND_INST.Blend.size());
    Log("Bone",LL_BoneName_dbg(SelfID));
    Msg("Result.Q %f,%f,%f,%f",Result.Q.x,Result.Q.y,Result.Q.z,Result.Q.w);
    Log("Result.T",Result.T);
    Log("lp parent",(u32)parent);
    Log("parent",*parent);
    Log("RES",RES);
    Log("mT",bi.mTransform);

    CBlend*			B		=	*BI;
    CMotion&		M		=	*LL_GetMotion(B->motionID,SelfID);
    float			time	=	B->timeCurrent*float(SAMPLE_FPS);
    u32				frame	=	iFloor(time);
    u32				count	=	M.get_count();
    float			delta	=	time-float(frame);

    Log("flTKeyPresent",M.test_flag(flTKeyPresent));
    Log("M._initT",M._initT);
    Log("M._sizeT",M._sizeT);

    // translate
    if (M.test_flag(flTKeyPresent))
    {
    CKeyQT*	K1t	= &M._keysT[(frame+0)%count];
    CKeyQT*	K2t	= &M._keysT[(frame+1)%count];

    Fvector T1,T2,Dt;
    T1.x		= float(K1t->x)*M._sizeT.x+M._initT.x;
    T1.y		= float(K1t->y)*M._sizeT.y+M._initT.y;
    T1.z		= float(K1t->z)*M._sizeT.z+M._initT.z;
    T2.x		= float(K2t->x)*M._sizeT.x+M._initT.x;
    T2.y		= float(K2t->y)*M._sizeT.y+M._initT.y;
    T2.z		= float(K2t->z)*M._sizeT.z+M._initT.z;

    Dt.lerp	(T1,T2,delta);

    Msg("K1t %d,%d,%d",K1t->x,K1t->y,K1t->z);
    Msg("K2t %d,%d,%d",K2t->x,K2t->y,K2t->z);

    Log("count",count);
    Log("frame",frame);
    Log("T1",T1);
    Log("T2",T2);
    Log("delta",delta);
    Log("Dt",Dt);

    }else
    {
    D->T.set	(M._initT);
    }
    VERIFY(0);
    }
    */
}

void CKinematicsAnimated::OnCalculateBones() { UpdateTracks(); }
IBlendDestroyCallback* CKinematicsAnimated::GetBlendDestroyCallback() { return m_blend_destroy_callback; }
void CKinematicsAnimated::SetUpdateTracksCalback(IUpdateTracksCallback* callback)
{
    m_update_tracks_callback = callback;
}

void CKinematicsAnimated::SetBlendDestroyCallback(IBlendDestroyCallback* cb) { m_blend_destroy_callback = cb; }
#ifdef _EDITOR
MotionID CKinematicsAnimated::ID_Motion(LPCSTR N, u16 slot)
{
    MotionID motion_ID;
    if (slot < MAX_ANIM_SLOT)
    {
        shared_motions* s_mots = &m_Motions[slot].motions;
        // find in cycles
        accel_map::iterator I = s_mots->cycle()->find(pstr(N));
        if (I != s_mots->cycle()->end())
            motion_ID.set(slot, I->second);
        if (!motion_ID.valid())
        {
            // find in fx's
            accel_map::iterator I = s_mots->fx()->find(pstr(N));
            if (I != s_mots->fx()->end())
                motion_ID.set(slot, I->second);
        }
    }
    return motion_ID;
}
#endif
} // namespace xray::render::RENDER_NAMESPACE
