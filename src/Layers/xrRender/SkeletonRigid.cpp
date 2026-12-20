//---------------------------------------------------------------------------
#include "stdafx.h"
#pragma hdrstop

#include "SkeletonCustom.h"

#include "xrCore/Threading/Lock.hpp"
#include "xrCore/Threading/ParallelFor.hpp"
#include "xrCore/Threading/ScopeLock.hpp"
#include "xrRender_console.h"

namespace xray::render::RENDER_NAMESPACE
{
extern int psSkeletonUpdate;

#ifdef DEBUG
void check_kinematics(CKinematics* _k, LPCSTR s);
#endif

namespace
{
// Pipelined prepass (BonesPrepass_PhaseBEarly): this thread computes early bones while main runs the UpdateCL of other
// objects. A nested CalculateBones of another model (a bone callback reading a neighbour) must not run that model's
// phase A here - its blend callbacks are game code (Lua) and would run beside main's.
thread_local bool t_bones_early_task = false;
} // namespace

#if XR_PERF_METRICS
namespace
{
// Keep all samples for a pose together. Never use the game's random generator.
struct BoneDetail
{
    bool prefix{};
    u32 poses{}, visited{}, hidden{}, builds{}, overrides{}, replaced{}, post{}, physics{}, custom{};
    u32 plain{}, isolated{}, isolatedBuilds{}, prefixBuilds{};
    u64 total{}, build{}, replace{}, after{}, render{}, physicsTime{}, customTime{}, isolatedTime{}, prefixTime{};

    void report()
    {
        const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
        Msg("* [oh_bone_detail] poses=%u visited=%u hidden=%u builds=%u overrides=%u replaced=%u post=%u "
            "physics=%u custom=%u plain=%u isolated=%u isolated_builds=%u prefix_builds=%u",
            poses, visited, hidden, builds, overrides, replaced, post, physics, custom, plain, isolated,
            isolatedBuilds, prefixBuilds);
        Msg("* [oh_bone_time] total_us=%.3f build_us=%.3f replace_us=%.3f post_us=%.3f render_us=%.3f "
            "physics_us=%.3f custom_us=%.3f isolated_us=%.3f prefix_us=%.3f",
            us(total), us(build), us(replace), us(after), us(render), us(physicsTime), us(customTime),
            us(isolatedTime), us(prefixTime));
        *this = {};
    }
};

thread_local BoneDetail detail;
thread_local BoneDetail* livePose = nullptr;

bool samplePose()
{
    static const bool enabled = strstr(Core.Params, "-oh_bone_detail") != nullptr;
    if (!enabled)
        return false;
    static thread_local u32 seed = 0x31a43c7du;
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 29) == 0;
}
} // namespace

void CcfBoneProfile::report() const
{
    const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
    Msg("* [oh_bones] calls=%u ready=%u interval=%u rechecked=%u computed=%u skipped=%u forced=%u nested=%u "
        "started=%u deferred=%u failed=%u early=%u total_us=%.3f peak_us=%.3f ready_us=%.3f interval_us=%.3f "
        "rechecked_us=%.3f computed_us=%.3f skipped_us=%.3f clock_us=%.3f",
        calls, path[Ready].calls, path[Interval].calls, path[Rechecked].calls, path[Recomputed].calls,
        path[Skipped].calls, forced, nested, inProgress, deferred, failed, early, us(total), us(peak),
        us(path[Ready].ticks), us(path[Interval].ticks), us(path[Rechecked].ticks), us(path[Recomputed].ticks),
        us(path[Skipped].ticks), us(clockCost));
    Msg("* [oh_bones_lock] global_busy=%u global_us=%.3f global_wait_us=%.3f global_max_us=%.3f "
        "model_busy=%u denied=%u model_us=%.3f model_wait_us=%.3f model_max_us=%.3f tracks_lock_us=%.3f",
        globalBusy, us(globalAcquire), us(globalWait), us(globalMax), modelBusy, modelDenied,
        us(modelAcquire), us(modelWait), us(modelMax), us(trackAcquire));
    Msg("* [oh_bones_work] on_calc=%u ready=%u rechecked=%u failed=%u ll=%u track_cb=%u visibility=%u "
        "boxes=%u callbacks=%u slots=%u on_calc_us=%.3f track_update_us=%.3f visibility_us=%.3f "
        "math_us=%.3f visbox_us=%.3f callback_us=%.3f",
        onCalcCalls, tracksReady, tracksRechecked, tracksFailed, tracksLL, tracksCb, visibilityCalls,
        boxes, callbacks, boneSlots, us(onCalc), us(trackUpdate), us(visibility), us(math), us(visbox), us(callback));
}

namespace
{
struct CcfBoneScope
{
    CcfBoneProfile* profile{};
    u64 start{};

    explicit CcfBoneScope(BOOL force)
    {
        static const bool enabled = strstr(Core.Params, "-oh_bones_profile") != nullptr;
        if (!enabled)
            return;
        if (auto* parent = CcfBoneProfile::active)
        {
            ++parent->depth;
            ++parent->nested;
            profile = parent;
            return;
        }
        if (xray::perf::TlBoneCaller() != xray::perf::bone::Ccf ||
            xray::perf::TlFfCaller() != xray::perf::ff_caller::ObjectHandler)
            return;
        thread_local CcfBoneProfile stats;
        profile = CcfBoneProfile::active = &stats;
        stats.depth = 1;
        stats.outcome = CcfBoneProfile::Ready;
        stats.forced += !!force;
        start = xray::perf::Ticks();
    }

    ~CcfBoneScope()
    {
        if (!profile || --profile->depth)
            return;
        const u64 end = xray::perf::Ticks();
        profile->clockCost += xray::perf::Ticks() - end;
        CcfBoneProfile::active = nullptr;
        const u64 elapsed = end - start;
        profile->total += elapsed;
        profile->peak = std::max(profile->peak, elapsed);
        auto& bucket = profile->path[profile->outcome];
        ++bucket.calls;
        bucket.ticks += elapsed;
        if (++profile->calls == 8192)
        {
            profile->report();
            if (detail.poses)
                detail.report();
            *profile = {};
        }
    }
};
} // namespace
#endif

void CKinematics::CalculateBones(BOOL bForceExact)
{
    PERF_HOT_ZONE("CKinematics::CalculateBones");
    PERF_INC(bones_calls);
#if XR_PERF_METRICS
    CcfBoneScope scope(bForceExact);
    auto* profile = CcfBoneProfile::current();
#endif

    if (Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire))
    {
        PERF_INC(bones_fast_out);
        // The game logic thread computed these bones this tick in an overlap frame and left a pending visibility
        // update to us (Visibility_UpdateLocked): the render traverses children right after this call.
        if (m_visibility_deferred.load(std::memory_order_relaxed))
        {
#if XR_PERF_METRICS
            if (profile)
                ++profile->deferred;
#endif
            Visibility_ApplyDeferred();
        }
        return;
    }
#if XR_PERF_METRICS && !defined(DEBUG)
    CcfTrackScope tracks(*this);
#endif
    // --- phases ------------------------------------------------------------------------------------------
    // A (global UCalc_Mutex): OnCalculateBones (UpdateTracks can fire blend callbacks into Lua; the global lock is
    //   what serializes that between render threads) and the slow_skip check. Never waits for a
    //   model lock, so a thread holding the global lock can't take part in a lock cycle: UpdateTracks only TryEnters
    //   the model lock (serialized with the game's PlayCycle & co.) and skips when it is busy. A render thread beside
    //   the Game thread defers the blend callbacks to main after the join (SkeletonAnimated.cpp, DeferBlendEvent).
    // B (per-model lock): Visibility_Update (not on the game logic thread beside the render, see
    //   Visibility_UpdateLocked), Bone_Calculate, visbox, Update_Callback. The game also holds this lock while it
    //   swaps bone callbacks of the live skeleton (IKinematics::LockBones, CSightManager::compute_aiming). Models
    //   are independent here, so different models compute in parallel.
    // Lock order: global -> (never) model. A thread holding a model lock may block on the global one (nested
    // CalculateBones), but a global holder only TryEnters a model lock (see UCalc_model_lock).

    // Returns true when phase B has to run.
    const auto phase_a = [&]() -> bool
    {
        // Computation of this tick already started (finished, or in progress on another thread / in our own
        // recursion). Skip A, but let phase B wait for the owner: the old global lock made a second caller wait
        // until the bones were complete, and the caller reads them right after we return.
        if (Device.dwTimeGlobal == UCalc_Time)
        {
#if XR_PERF_METRICS
            if (profile)
                ++profile->inProgress;
#endif
            return true;
        }
        {
#if XR_PERF_METRICS
            if (profile)
                ++profile->onCalcCalls;
            CcfBoneTimer timer(&CcfBoneProfile::onCalc);
#endif
            PERF_SCOPE(bones_on_calc);
            OnCalculateBones();
        }
        if (!bForceExact && (Device.dwTimeGlobal < (UCalc_Time + UCalc_Interval)))
        {
            PERF_INC(bones_slow_skip);
#if XR_PERF_METRICS
            if (profile)
                profile->outcome = CcfBoneProfile::Interval;
#endif
            return false;
        }
        return true;
    };

    bool need_b;
    if (t_bones_early_task)
    {
        // Pipelined prepass task: never the global lock (main may hold it in a phase A - blend callback, Lua - while it
        // joins the early tasks, CLevel::BonesPrepassEarlyJoin) and never phase A of another model (game code): a model
        // not started this tick keeps its previous pose (as on a failed TryEnter); one started this tick is waited for
        // below (nested: TryEnter only). The unlocked read of UCalc_Time is the same check phase B repeats under the lock.
        if (Device.dwTimeGlobal != UCalc_Time)
        {
#if XR_PERF_METRICS
            if (profile)
            {
                profile->outcome = CcfBoneProfile::Skipped;
                ++profile->early;
            }
#endif
            PERF_INC(prepass_early_nested_skip);
            return;
        }
        need_b = true;
    }
    else
    {
#if XR_PERF_METRICS
        const u64 globalStart = profile ? xray::perf::Ticks() : 0;
#endif
        UCalc_mtlock lock;
#if XR_PERF_METRICS
        if (profile)
            profile->globalAcquire += xray::perf::Ticks() - globalStart;
#endif
        need_b = phase_a();
    } // global lock released before waiting for the model lock
    if (!need_b)
        return;
#if XR_PERF_METRICS
    const u64 modelStart = profile ? xray::perf::Ticks() : 0;
#endif
    UCalc_model_lock model_lock(UCalc_ModelLock, this);
#if XR_PERF_METRICS
    if (profile)
        profile->modelAcquire += xray::perf::Ticks() - modelStart;
#endif
    if (!model_lock.locked)
    {
        // We hold another model's (or the global) lock: waiting could deadlock, keep the previous pose.
#if XR_PERF_METRICS
        if (profile)
        {
            profile->outcome = CcfBoneProfile::Skipped;
            ++profile->failed;
        }
#endif
        PERF_INC(bones_lock_try_fail);
        return;
    }
    CalculateBonesPhaseB(bForceExact);
}

// Phase B of CalculateBones; the caller holds the per-model lock.
void CKinematics::CalculateBonesPhaseB(BOOL bForceExact)
{
#if XR_PERF_METRICS
    auto* profile = CcfBoneProfile::current();
#endif
    // Re-check under the lock: another thread may have recomputed this tick between phase A and now, we may have
    // waited for it (the bones are complete then), or this is our own recursion from inside the recompute below.
    if (Device.dwTimeGlobal == UCalc_Time)
    {
        PERF_INC(bones_fast_out);
#if XR_PERF_METRICS
        if (profile)
            profile->outcome = CcfBoneProfile::Rechecked;
#endif
        if (m_visibility_deferred.load(std::memory_order_relaxed))
        {
#if XR_PERF_METRICS
            if (profile)
                ++profile->deferred;
#endif
            Visibility_ApplyDeferred();
        }
        return;
    }
    PERF_INC(bones_recompute);
#if XR_PERF_METRICS
    if (profile)
    {
        profile->outcome = CcfBoneProfile::Recomputed;
        profile->boneSlots += u32(bones->size());
    }
#endif
    // bones_forced is a tag on top of bones_recompute (every forced call is also a recompute), not a
    // separate exclusive bucket - don't "fix" this into bones_recompute -= bones_forced.
    if (bForceExact)
        PERF_INC(bones_forced);
    // Bones prepass: these bones were already computed by this frame's prepass and are recomputed again, i.e.
    // something invalidated them after it (CalculateBones_Invalidate, bone visibility). A miss: the prepass work
    // was wasted, so BonesPrepass_Wanted() leaves this model to the render for a while.
    // Pipelined prepass: bones computed early in this frame and computed again (a mutator or a moved owner - by the
    // prepass, or an invalidation - by whoever reads them next): a redo. The pipeline leaves the model to the prepass
    // for a while; the redo itself is not a prepass miss (the regular stamp holds again after it).
    if (m_prepass_early_frame.load(std::memory_order_relaxed) == Device.dwFrame)
    {
        m_prepass_early_frame.store(0, std::memory_order_relaxed);
        m_prepass_early_redo_frame.store(Device.dwFrame, std::memory_order_relaxed);
        PERF_INC(prepass_redone);
    }
    else if (m_prepass_frame.load(std::memory_order_relaxed) == Device.dwFrame)
    {
        const u8 pass = xray::perf::TlPass();
        if (pass != xray::perf::pass::Prepass)
        {
            m_prepass_miss_frame.store(Device.dwFrame, std::memory_order_relaxed);
            if (pass == xray::perf::pass::None)
                PERF_INC(prepass_miss_other);
            else
                PERF_INC(prepass_miss_render);
        }
    }
#if XR_PERF_METRICS
    // bones/bone_calc: the bone math (Visibility_Update + Bone_Calculate + visbox), as opposed to UpdateTracks
    // (bones/on_calc) and Update_Callback.
    u64 perf_bone_calc_t0 = 0;
    if (xray::perf::g_perf_metrics_active)
    {
        xray::perf::Add(xray::perf::BonesRecomputePassMetric(xray::perf::TlPass()));
        perf_bone_calc_t0 = xray::perf::Ticks();
    }
#endif
    if (Update_Visibility.load(std::memory_order_relaxed))
    {
#if XR_PERF_METRICS
        if (profile)
            ++profile->visibilityCalls;
        CcfBoneTimer timer(&CcfBoneProfile::visibility);
#endif
        Visibility_UpdateLocked();
    }

    _DBG_SINGLE_USE_MARKER;
    // here we have either:
    //	1:	timeout elapsed
    //	2:	exact computation required
    UCalc_Time = Device.dwTimeGlobal;

// exact computation
// Calculate bones
#ifdef DEBUG
    RImplementation.BasicStats.Animation.Begin();
#endif

    {
        xray::perf::ScopedTime bones_caller_time(xray::perf::BoneCallerMetric(xray::perf::TlBoneCaller()));
#if XR_PERF_METRICS
        CcfBoneTimer timer(&CcfBoneProfile::math);
#ifndef DEBUG
        CcfLocalPose localPose(*this);
#endif
        if (profile && samplePose())
        {
            const u32 previousBuilds = detail.builds;
            const u64 previousTime = detail.build;
            detail.prefix = true;
            livePose = &detail;
            const u64 start = xray::perf::Ticks();
            Bone_Calculate(bones->at(iRoot), &Fidentity);
            const u64 elapsed = xray::perf::Ticks() - start;
            livePose = nullptr;
            ++detail.poses;
            detail.total += elapsed;
            if (detail.prefix)
            {
                ++detail.plain;
                if (!Update_Callback)
                {
                    ++detail.isolated;
                    detail.isolatedBuilds += detail.builds - previousBuilds;
                    detail.isolatedTime += detail.build - previousTime;
                }
            }
        }
        else
#endif
            Bone_Calculate(bones->at(iRoot), &Fidentity);
    }
#ifdef DEBUG
    check_kinematics(this, dbg_name.c_str());
    RImplementation.BasicStats.Animation.End();
#endif
    VERIFY(LL_GetBonesVisible() != 0);
    // Calculate BOXes/Spheres if needed
    UCalc_Visibox++;
    if (UCalc_Visibox >= psSkeletonUpdate)
    {
#if XR_PERF_METRICS
        if (profile)
            ++profile->boxes;
        CcfBoneTimer timer(&CcfBoneProfile::visbox);
#endif
        PERF_INC(bones_visbox);
        ZoneScopedN("Skeleton update");

        // mark
        // Own generator per thread: ::Random is a shared plain counter, a data race once models compute in parallel.
        static thread_local CRandom s_visbox_random;
        UCalc_Visibox = -(s_visbox_random.randI(psSkeletonUpdate - 1));

        // the update itself
        Fbox Box;
        Box.invalidate();
        const u32 bone_count = static_cast<u32>(bones->size());
        const auto accumulate_bone_aabb = [this](u32 b, Fbox& acc)
        {
            if (!LL_GetBoneVisible(u16(b)))
                return;
            Fobb& obb = (*bones)[b]->obb;
            Fmatrix& Mbone = bone_instances[b].mTransform;
            Fmatrix Mbox;
            obb.xform_get(Mbox);
            Fmatrix X;
            X.mul_43(Mbone, Mbox);
            Fvector& S = obb.m_halfsize;

            Fvector P, A;
            A.set(-S.x, -S.y, -S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
            A.set(-S.x, -S.y, S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
            A.set(S.x, -S.y, S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
            A.set(S.x, -S.y, -S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
            A.set(-S.x, S.y, -S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
            A.set(-S.x, S.y, S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
            A.set(S.x, S.y, S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
            A.set(S.x, S.y, -S.z);
            X.transform_tiny(P, A);
            acc.modify(P);
        };
        // Keep r__parallel_skeleton_visbox = 0 (default): xr_parallel_for lets this thread steal render tasks while
        // it holds the model lock; a stolen task only TryEnters other models (UCalc_model_lock), so it can't
        // deadlock, but it would skip recomputes (bones/lock_try_fail) and the nesting is hard to reason about.
        const bool use_parallel = r__parallel_skeleton_visbox != 0 &&
            static_cast<int>(bone_count) >= r__parallel_skeleton_visbox_min_bones;
        if (use_parallel)
        {
            PERF_INC(bones_visbox_parallel);
            Lock merge_lock;
            xr_parallel_for(TaskRange<u32>(0, bone_count), true,
                [&](const TaskRange<u32>& r)
                {
                    Fbox local;
                    local.invalidate();
                    for (u32 b = r.begin(); b != r.end(); ++b)
                        accumulate_bone_aabb(b, local);
                    if (!local.is_valid())
                        return;
                    ScopeLock sl(&merge_lock);
                    if (!Box.is_valid())
                        Box.set(local);
                    else
                        Box.merge(local);
                });
        }
        else
        {
            for (u32 b = 0; b < bone_count; b++)
                accumulate_bone_aabb(b, Box);
        }
        if (bone_count)
        {
            // previous frame we have updated box - update sphere
            vis.box.vMin = (Box.vMin);
            vis.box.vMax = (Box.vMax);
            vis.box.getsphere(vis.sphere.P, vis.sphere.R);
        }
#ifdef DEBUG
        // Validate
        VERIFY3(_valid(vis.box.vMin) && _valid(vis.box.vMax), "Invalid bones-xform in model", dbg_name.c_str());
        if (vis.sphere.R > 1000.f)
        {
            for (u16 ii = 0; ii < LL_BoneCount(); ++ii)
            {
                Fmatrix tr;
                tr = LL_GetTransform(ii);
                Log("bone ", LL_BoneName_dbg(ii));
                Log("bone_matrix", tr);
            }
            Log("end-------");
        }
        VERIFY3(vis.sphere.R < 1000.f, "Invalid bones-xform in model", dbg_name.c_str());
#endif
    }

#if XR_PERF_METRICS
    if (perf_bone_calc_t0)
        xray::perf::AddTimeSlow(xray::perf::Metric::bones_bone_calc, xray::perf::Ticks() - perf_bone_calc_t0);
#endif

    //
    if (Update_Callback)
    {
#if XR_PERF_METRICS
        if (profile)
            ++profile->callbacks;
        CcfBoneTimer timer(&CcfBoneProfile::callback);
#endif
        PERF_INC(bones_callback);
        PERF_SCOPE(bones_update_cb);
        Update_Callback(this);
    }
    UCalc_DoneTime.store(UCalc_Time, std::memory_order_release);
}

// --- Bones prepass (always, CLevel::BonesPrepass, plans/optimization_mt/04-bones-prepass.md) ----------------------
// The game calls these once per frame between the game logic and the render (device.cpp, RunBonesPrepass): phase A
// for every candidate sequentially on the main thread, then phase B for all of them in parallel. Same work, locks and
// lock order as CalculateBones(TRUE) - just phase A of all models before phase B of any. Afterwards UCalc_DoneTime ==
// Device.dwTimeGlobal, so the render's CalculateBones(TRUE) takes the unlocked fast-out.

// A model the prepass missed on (recomputed again after it in the same frame) is left to the render for this many
// frames; then the prepass tries it again. Keeps the wasted work of always-missing models (a weapon with
// bUseAttachmentSystem invalidates its bones in every renderable_Render) at about 1/64.
static constexpr u32 bones_prepass_miss_cooldown = 64;

void CKinematics::BonesPrepass_MarkRendered()
{
    const u32 frame = Device.dwFrame;
    // Many render threads (main view, cascades, lights, SVP) hit the same model: store only on change.
    if (m_render_bones_frame.load(std::memory_order_relaxed) != frame)
        m_render_bones_frame.store(frame, std::memory_order_relaxed);
}

bool CKinematics::BonesPrepass_Wanted() const
{
    const u32 frame = Device.dwFrame;
    const u32 rendered = m_render_bones_frame.load(std::memory_order_relaxed);
    // The prepass runs after FrameMove (dwFrame already advanced), so the previous render stamped frame - 1.
    if (rendered == 0 || rendered + 1 < frame)
        return false;
    const u32 miss = m_prepass_miss_frame.load(std::memory_order_relaxed);
    if (miss != 0 && frame - miss < bones_prepass_miss_cooldown)
    {
        PERF_INC(prepass_cooldown);
        return false;
    }
    return true;
}

bool CKinematics::BonesPrepass_PhaseA()
{
    // Already computed this tick (e.g. by UpdateCL: eye_pp, weapon xform, CCF) - nothing to do, the render fast-outs.
    if (Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire))
    {
        // Pipelined prepass: computed early, and the pose input changed after it (BonesPrepass_MarkEarlyDirty) -
        // recompute now. UpdateTracks of this tick is done (Update_LastTime), the bone math takes the blends as they
        // are now. Nothing else computes bones at this point (the pipeline tasks are joined, the render has not
        // started), the model lock is taken for the order of the stores only.
        const u32 frame = Device.dwFrame;
        if (m_prepass_early_frame.load(std::memory_order_relaxed) != frame ||
            m_prepass_early_dirty.load(std::memory_order_relaxed) != frame)
            return false;
        UCalc_model_lock model_lock(UCalc_ModelLock, this);
        if (!model_lock.locked)
            return false;
        PERF_INC(prepass_dirty);
        CalculateBones_Invalidate();
    }
    UCalc_mtlock lock;
    // Started this tick by someone else (or our own recursion) - phase B would only wait for it; let the render
    // handle the model as before.
    if (Device.dwTimeGlobal == UCalc_Time)
        return false;
    {
        PERF_SCOPE(bones_on_calc);
        OnCalculateBones();
    }
    return true;
}

bool CKinematics::BonesPrepass_PhaseB()
{
    if (Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire))
        return false;
    // Same rule as CalculateBones: blocking Enter only while this thread holds no other model lock and not the
    // global one (a prepass task holds nothing when it gets here); nested computations only TryEnter.
    UCalc_model_lock model_lock(UCalc_ModelLock, this);
    if (!model_lock.locked)
    {
        PERF_INC(bones_lock_try_fail);
        return false;
    }
    // Under the lock: computed in between (a bone callback of another model computed this one) - done.
    if (Device.dwTimeGlobal == UCalc_Time)
        return false;
    m_prepass_frame.store(Device.dwFrame, std::memory_order_relaxed);
    CalculateBonesPhaseB(TRUE);
    return true;
}

// --- Pipelined prepass (r__bones_prepass_pipeline, CLevel pipeline in xrGame/Level.cpp) ---------------------------------
// Phase A of a model runs on main right after the UpdateCL batch that finished its object (and everything the object
// holds), phase B on a worker while main goes on with the next batches. What changes the pose input after that marks
// the bones dirty (animation mutators: BonesPrepass_NoteMutation; the owner's XFORM: the game's check at the prepass)
// and the prepass recomputes them; invalidated bones are recomputed by whoever needs them next, as before.

// Early bones recomputed again are left to the prepass for this many frames (same idea as the miss cooldown).
// Shorter than the miss cooldown: a redo costs one extra phase B at the prepass (not a render-side recompute), and the
// models that redo (a mutator after their chunk, a moved owner) mostly do it in bursts (an attack start, a teleport).
static constexpr u32 bones_prepass_early_redo_cooldown = 16;

bool CKinematics::BonesPrepass_EarlyWanted() const
{
    const u32 frame = Device.dwFrame;
    const u32 rendered = m_render_bones_frame.load(std::memory_order_relaxed);
    if (rendered == 0 || rendered + 1 < frame)
        return false;
    const u32 miss = m_prepass_miss_frame.load(std::memory_order_relaxed);
    if (miss != 0 && frame - miss < bones_prepass_miss_cooldown)
        return false;
    const u32 redo = m_prepass_early_redo_frame.load(std::memory_order_relaxed);
    if (redo != 0 && frame - redo < bones_prepass_early_redo_cooldown)
    {
        PERF_INC(prepass_early_cooldown);
        return false;
    }
    return true;
}

bool CKinematics::BonesPrepass_PhaseBEarly()
{
    if (Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire))
        return false;
    // The task holds no lock here: blocking Enter (main may hold the lock for a mutator - we wait for it). When main runs
    // this chunk inside a Wait of its own while it holds another model's lock, only TryEnter - then the prepass does it.
    UCalc_model_lock model_lock(UCalc_ModelLock, this);
    if (!model_lock.locked)
    {
        PERF_INC(bones_lock_try_fail);
        return false;
    }
    if (Device.dwTimeGlobal == UCalc_Time)
        return false;
    const u32 frame = Device.dwFrame;
    m_prepass_frame.store(frame, std::memory_order_relaxed);
    {
        const bool prev = t_bones_early_task;
        t_bones_early_task = true;
        CalculateBonesPhaseB(TRUE);
        t_bones_early_task = prev;
    }
    // After the compute, still under the lock: a mutator that waited for it marks the bones dirty from now on, one that
    // came before is already in them.
    m_prepass_early_frame.store(frame, std::memory_order_relaxed);
    return true;
}

bool CKinematics::BonesPrepass_Done() const
{
    return Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire);
}

// Phase C owners (pipeline on): the same work as CalculateBones(FALSE) of the item's UpdateXForm, split like the prepass.
bool CKinematics::BonesPrepass_LazyPhaseA()
{
    if (Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire))
        return false;
    UCalc_mtlock lock;
    if (Device.dwTimeGlobal == UCalc_Time)
        return false;
    {
        PERF_SCOPE(bones_on_calc);
        OnCalculateBones();
    }
    if (Device.dwTimeGlobal < UCalc_Time + UCalc_Interval)
    {
        PERF_INC(bones_slow_skip);
        return false;
    }
    return true;
}

bool CKinematics::BonesPrepass_LazyPhaseB()
{
    if (Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire))
        return false;
    UCalc_model_lock model_lock(UCalc_ModelLock, this);
    if (!model_lock.locked)
    {
        PERF_INC(bones_lock_try_fail);
        return false;
    }
    if (Device.dwTimeGlobal == UCalc_Time)
        return false;
    CalculateBonesPhaseB(FALSE);
    return true;
}

// Early kick (r__bones_prepass_early_kick, CLevel in xrGame/Level.cpp): a phase C owner computed on a worker while main
// still runs the sound update, the UI and the RT scheduler. No prepass stamp (not the render's bones, no miss
// bookkeeping), but the early one: a mutator that waited for this compute marks the bones dirty, and the prepass
// recomputes them (BonesPrepass_PhaseA); a nested computation of another model never runs that model's phase A here.
bool CKinematics::BonesPrepass_LazyPhaseBEarly()
{
    if (Device.dwTimeGlobal == UCalc_DoneTime.load(std::memory_order_acquire))
        return false;
    UCalc_model_lock model_lock(UCalc_ModelLock, this);
    if (!model_lock.locked)
    {
        PERF_INC(bones_lock_try_fail);
        return false;
    }
    if (Device.dwTimeGlobal == UCalc_Time)
        return false;
    {
        const bool prev = t_bones_early_task;
        t_bones_early_task = true;
        CalculateBonesPhaseB(FALSE);
        t_bones_early_task = prev;
    }
    m_prepass_early_frame.store(Device.dwFrame, std::memory_order_relaxed);
    return true;
}

void CKinematics::BonesPrepass_MarkEarlyDirty()
{
    const u32 frame = Device.dwFrame;
    if (m_prepass_early_frame.load(std::memory_order_relaxed) != frame)
        return;
    if (m_prepass_early_dirty.load(std::memory_order_relaxed) != frame)
        m_prepass_early_dirty.store(frame, std::memory_order_relaxed);
}

#ifdef DEBUG
void check_kinematics(CKinematics* _k, LPCSTR s)
{
    CKinematics* K = _k;
    Fmatrix& MrootBone = K->LL_GetBoneInstance(K->LL_GetBoneRoot()).mTransform;
    if (MrootBone.c.y > 10000)
    {
        Msg("all bones transform:--------[%s]", s);

        for (u16 ii = 0; ii < K->LL_BoneCount(); ++ii)
        {
            Fmatrix tr;

            tr = K->LL_GetTransform(ii);
            Log("bone ", K->LL_BoneName_dbg(ii));
            Log("bone_matrix", tr);
        }
        Log("end-------");
        VERIFY3(0, "check_kinematics failed for ", s);
    }
}
#endif

// Добавить скриптовое смещение для кости --#SM+#--
void CKinematics::LL_AddTransformToBone(KinematicsABT::additional_bone_transform& offset)
{
    m_bones_offsets.push_back(offset);
}
void CKinematics::LL_SetTransformToBone(KinematicsABT::additional_bone_transform& offset)
{
    m_bones_pos[offset.m_bone_id] = offset;
}

// Обнулить скриптовое смещение для конкретной кости или всех сразу (bone_id = BI_NONE) --#SM+#--
void CKinematics::LL_ClearAdditionalTransform(u16 bone_id)
{
    if (bone_id == BI_NONE)
    {
        m_bones_offsets.clear();
        return;
    }

    BONE_TRANSFORM_VECTOR_IT it = m_bones_offsets.begin();
    while (it != m_bones_offsets.end())
    {
        if (it->m_bone_id == bone_id)
        {
            it = m_bones_offsets.erase(it);
        } 
        else
            ++it;
    }
}

void CKinematics::BuildBoneMatrix(
    const CBoneData* bd, CBoneInstance& bi, const Fmatrix* parent, u8 channel_mask /*= (1<<0)*/)
{
    bi.mTransform.mul_43(*parent, bd->bind_transform);
    CalculateBonesNewTransforms(bd, bi, parent, channel_mask); //--#SM+#--
    CalculateBonesAdditionalTransforms(bd, bi, parent, channel_mask); //--#SM+#--
}

// Добавляем константные смещения к нужным костям --#SM+#--
void CKinematics::CalculateBonesAdditionalTransforms(
    const CBoneData* bd, CBoneInstance& bi, const Fmatrix* parent, u8 channel_mask /* = (1<<0)*/)
{
    // bi.mTransform.c - содержит смещение относительно первой кости модели\центра сцены (0, 0, 0)
    for (auto& it : m_bones_offsets)
    {
        if (it.m_bone_id == bd->GetSelfID())
        {
            const Fvector vOldPos = bi.mTransform.c;
            bi.mTransform.mulB_43(it.m_transform); // Rotation
            bi.mTransform.c.add(vOldPos, it.m_transform.c); // Translation
        }
    }
}

void CKinematics::CalculateBonesNewTransforms(
    const CBoneData* bd, CBoneInstance& bi, const Fmatrix* parent, u8 channel_mask /* = (1<<0)*/)
{
    // bi.mTransform.c - содержит смещение относительно первой кости модели\центра сцены (0, 0, 0)
    for (auto& it : m_bones_pos)
    {
        if (it.first == bd->GetSelfID())
        {
            bi.mTransform.mulB_43(it.second.m_transform); // Rotation
            bi.mTransform.c.set(it.second.m_transform.c); // Translation
        }
    }
}

#if XR_PERF_METRICS
static IC void invokeBoneCallback(CBoneInstance& bi, BoneDetail* pose, bool overwrite)
{
    if (!pose)
    {
        bi.callback()(&bi);
        return;
    }
    const u32 type = bi.callback_type();
    // A callback can evaluate another hierarchy. Charge that work only to the callback.
    pose->prefix = false;
    livePose = nullptr;
    const u64 start = xray::perf::Ticks();
    bi.callback()(&bi);
    const u64 elapsed = xray::perf::Ticks() - start;
    livePose = pose;
    ++(overwrite ? pose->replaced : pose->post);
    (overwrite ? pose->replace : pose->after) += elapsed;
    if (type == bctPhysics)
    {
        ++pose->physics;
        pose->physicsTime += elapsed;
    }
    else if (type == bctCustom)
    {
        ++pose->custom;
        pose->customTime += elapsed;
    }
}
#endif

// Bone_GetAnimPos only consumes the local transform. Its scratch copies must still
// run the same visibility, overwrite and callback logic as a live pose.
static IC bool calculate_bone_transform(CKinematics& model, const CBoneData* bd, CBoneInstance& bi,
    const Fmatrix* parent, u8 channel_mask
#if XR_PERF_METRICS
    , BoneDetail* pose = nullptr
#endif
)
{
    u16 SelfID = bd->GetSelfID();

    if (model.LL_GetBoneVisible(SelfID))
    {
        if (bi.callback_overwrite())
        {
#if XR_PERF_METRICS
            if (pose)
            {
                ++pose->overrides;
                pose->prefix = false;
            }
            if (bi.callback())
                invokeBoneCallback(bi, pose, true);
#else
            if (bi.callback())
                bi.callback()(&bi);
#endif
        }
        else
        {
#if XR_PERF_METRICS
            const u64 start = pose ? xray::perf::Ticks() : 0;
#endif
            model.BuildBoneMatrix(bd, bi, parent, channel_mask);
#if XR_PERF_METRICS
            if (pose)
            {
                const u64 elapsed = xray::perf::Ticks() - start;
                ++pose->builds;
                pose->build += elapsed;
                // Only count the traversal prefix before any external pose input.
                if (pose->prefix)
                {
                    ++pose->prefixBuilds;
                    pose->prefixTime += elapsed;
                }
            }
#endif
#ifndef MASTER_GOLD
            R_ASSERT2(_valid(bi.mTransform), "anim kils bone matrix");
#endif // #ifndef MASTER_GOLD
            if (bi.callback())
            {
#if XR_PERF_METRICS
                invokeBoneCallback(bi, pose, false);
#else
                bi.callback()(&bi);
#endif
#ifndef MASTER_GOLD
                R_ASSERT2(_valid(bi.mTransform), make_string("callback kils bone matrix bone: %s ", bd->name.c_str()));
#endif // #ifndef MASTER_GOLD
            }
        }
        return true;
    }
    return false;
}

void CKinematics::CLBone(const CBoneData* bd, CBoneInstance& bi, const Fmatrix* parent, u8 channel_mask /*= (1<<0)*/)
{
#if XR_PERF_METRICS
    if (auto* pose = livePose)
    {
        ++pose->visited;
        if (!calculate_bone_transform(*this, bd, bi, parent, channel_mask, pose))
        {
            ++pose->hidden;
            return;
        }
        const u64 start = xray::perf::Ticks();
        bi.mRenderTransform.mul_43(bi.mTransform, bd->m2b_transform);
        pose->render += xray::perf::Ticks() - start;
        return;
    }
#endif
    if (calculate_bone_transform(*this, bd, bi, parent, channel_mask))
        bi.mRenderTransform.mul_43(bi.mTransform, bd->m2b_transform);
}

void CKinematics::Bone_GetAnimPos(Fmatrix& pos, u16 id, u8 mask_channel, bool ignore_callbacks)
{
    R_ASSERT(id < LL_BoneCount());
    // Reads the blends (CLBone -> BuildBoneMatrix) the render's UpdateTracks advances and the game's PlayCycle & co.
    // change: under the model lock like them (lock rules: UCalc_model_lock_enter; declined - unlocked, as before).
    UCalc_model_lock model_lock(UCalc_ModelLock, this);
    if (!model_lock.locked)
        PERF_INC(anim_mut_unlocked);
    CBoneInstance bi = LL_GetBoneInstance(id);
    BoneChain_Calculate(&LL_GetData(id), bi, mask_channel, ignore_callbacks);
#ifndef MASTER_GOLD
    R_ASSERT(_valid(bi.mTransform));
#endif
    pos.set(bi.mTransform);
}

void CKinematics::Bone_Calculate(CBoneData* bd, Fmatrix* parent)
{
    u16 SelfID = bd->GetSelfID();
    CBoneInstance& BONE_INST = LL_GetBoneInstance(SelfID);
    CLBone(bd, BONE_INST, parent, u8(-1));
    // Calculate children
    for (xr_vector<CBoneData*>::iterator C = bd->children.begin(); C != bd->children.end(); ++C)
        Bone_Calculate(*C, &BONE_INST.mTransform);
}

void CKinematics::BoneChain_Calculate(const CBoneData* bd, CBoneInstance& bi, u8 mask_channel, bool ignore_callbacks)
{
    u16 SelfID = bd->GetSelfID();
    // CBlendInstance& BLEND_INST	= LL_GetBlendInstance(SelfID);
    // CBlendInstance::BlendSVec &Blend = BLEND_INST.blend_vector();
    // bi is always a scratch copy (Bone_GetAnimPos / parrent_bi below); only its mTransform is
    // used afterwards. So the callback is dropped with the plain reset_callback() (CLBone then
    // just builds the anim matrix, as with the old nullptr/no-overwrite set_callback) and never
    // restored: set_callback() on these thread-local copies only did useless stores and flooded
    // the overlap hazard detector (CBoneInstance::set_callback, ~13M hits per session).
    if (ignore_callbacks)
        bi.reset_callback();
    if (SelfID == LL_GetBoneRoot())
    {
        calculate_bone_transform(*this, bd, bi, &Fidentity, mask_channel);
        return;
    }
    u16 ParentID = bd->GetParentID();
    R_ASSERT(ParentID != BI_NONE);
    CBoneData* ParrentDT = &LL_GetData(ParentID);
    CBoneInstance parrent_bi = LL_GetBoneInstance(ParentID);
    BoneChain_Calculate(ParrentDT, parrent_bi, mask_channel, ignore_callbacks);
    calculate_bone_transform(*this, bd, bi, &parrent_bi.mTransform, mask_channel);
}
} // namespace xray::render::RENDER_NAMESPACE
