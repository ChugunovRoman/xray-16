#include "StdAfx.h"
#include "PHCollideProfile.h"
#include "PHCollideBatch.h"

#include "PHWorld.h"
#include "Physics.h"
#include "tri-colliderknoopc/dTriList.h"
#include "PhysicsCommon.h"

#include "ExtendedGeom.h"
#include "dRayMotions.h"
#include "PHCollideValidator.h"

#include "params.h"
#ifdef DEBUG
#include "debug_output.h"
#endif

#include "xrServerEntities/PHSynchronize.h"
#include "xrServerEntities/PHNetState.h"
#include "GeometryBits.h"
#include "console_vars.h"
#include "PHCommander.h"
#include "PHSimpleCalls.h"

#include "xrCore/FS_internal.h"
#include "xrCore/Threading/ParallelFor.hpp"
#include "xrCore/Threading/TaskManager.hpp"
#include "xrCore/Threading/ThreadUtil.h"

#include "xrCDB/xr_area.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrEngine/defines.h"
#include "xrEngine/device.h"
#include "xrEngine/EngineThreading.h"
#include "xrEngine/GameFont.h"
#include "xrEngine/PerformanceAlert.hpp"
#include "xrEngine/xr_object.h"

#include "IPhysicsShellHolder.h"
#include "PHCharacter.h"
#include "PHShell.h"
#include "PHStepDefer.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <ode/error.h>

namespace
{
std::atomic<u32> s_ode_lcp_fallback_count{0};
std::atomic<u32> s_ode_other_msg_logged{0};

void ode_message_handler(int errnum, const char* msg, va_list ap)
{
    if (errnum == d_ERR_LCP)
    {
        s_ode_lcp_fallback_count.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (s_ode_other_msg_logged.fetch_add(1, std::memory_order_relaxed) < 16)
    {
        string512 buf;
        std::vsnprintf(buf, sizeof(buf), msg ? msg : "", ap);
        Msg("! [ODE %d] %s", errnum, buf);
    }
}
} // namespace

#ifdef DEBUG
//				void DBG_ObjAfterPhDataUpdate	( CPHObject *obj );
//				void DBG_ObjBeforePhDataUpdate	( CPHObject *obj );
//				void DBG_ObjAfterStep			( CPHObject *obj );
//				void DBG_ObjBeforeStep			( CPHObject *obj );
//				void DBG_ObjeAfterPhTune		( CPHObject *obj );
//				void DBG_ObjBeforePhTune		( CPHObject *obj );
//				void DBG_ObjAfterCollision		( CPHObject *obj );
//				void DBG_ObjBeforeCollision		( CPHObject *obj );
#endif
//////////////////////////////////////////////////////////////
//////////////CPHMesh///////////////////////////////////////////
///////////////////////////////////////////////////////////
// BOOL		g_bDebugDumpPhysicsStep				= 0;
CPHWorld* ph_world = 0;

#if PH_COLLIDE_PROFILING
namespace ph_collide_profile
{
namespace
{
// One outstanding step in the active physics world. The wake event
// publishes the reset, the done event publishes the worker's counters.
// Print only on main after WaitPhysicsStep, outside PhysicsOverlapJoin.
struct Frame
{
    u64 kick{}, start{}, finish{}, waitStart{}, waitEnd{};
    u64 collide{}, first{}, longest{};
    u32 steps{}, frame{};
};
Frame frame;
Window window;
thread_local Frame* worker = nullptr;
constexpr u32 rate = 16;

enum Mode { Off, Timings, Sample, Detail };
Mode mode()
{
    static const Mode selected = strstr(Core.Params, "-ph_collide_detail") ? Detail :
        strstr(Core.Params, "-ph_collide_profile") ? Sample :
        strstr(Core.Params, "-ph_collide_stats") ? Timings : Off;
    return selected;
}

struct Pass
{
    Frame* step;
    u64 start;
    u32 skip;
    bool sampling;

    Pass(u32 serial, u32 objects) : step(worker)
    {
        sampling = step && mode() >= Sample;
        if (!step)
            return;
        window.initial += objects;
        ++window.steps;
        // Rotate the sampled list positions across substeps without touching game RNG.
        skip = (serial * 2654435761u) >> 28;
        start = Ticks();
    }

    bool select()
    {
        if (!sampling)
            return false;
        ++window.visited;
        if (skip)
        {
            --skip;
            return false;
        }
        skip = rate - 1;
        ++window.sampled;
        return true;
    }

    ~Pass()
    {
        if (!step)
            return;
        const u64 time = Ticks() - start;
        if (!step->steps++)
            step->first = time;
        step->collide += time;
        step->longest = std::max(step->longest, time);
    }
};

void report()
{
    using xray::perf::TicksToMilliseconds;
    if (!frame.waitEnd)
        return;

    const auto ms = [](u64 value) { return TicksToMilliseconds(value); };
    const auto& f = frame;
    Msg("* [ph_frame] frame=%u mode=%u steps=%u wake=%.6f wall=%.6f collide=%.6f first=%.6f longest=%.6f "
        "available=%.6f wait=%.6f tail=%.6f", f.frame, u32(mode()), f.steps, ms(f.start - f.kick),
        ms(f.finish - f.start), ms(f.collide), ms(f.first), ms(f.longest), ms(f.waitStart - f.kick),
        ms(f.waitEnd - f.waitStart), ms(f.finish > f.waitStart ? f.finish - f.waitStart : 0));
    TracyPlot("ph_collide/ms", ms(f.collide));
    TracyPlot("ph_collide/tail_ms", ms(f.finish > f.waitStart ? f.finish - f.waitStart : 0));
    frame.waitEnd = 0;
    if (mode() < Sample || ++window.frames < 32)
        return;

    constexpr const char* domains[] = { "object", "npc", "other", "mesh", "ray" };
    constexpr const char* parts[] = { "Total", "Broad", "Box", "Filter", "Rays", "Pairs", "Static", "Near",
        "Notify", "Merge", "Wake", "Geometry", "Apply", "Surface", "Callbacks", "Init", "Attach",
        "Primitive", "Refill", "Walk", "Finish" };
    static_assert(sizeof(domains) / sizeof(*domains) == Domains && sizeof(parts) / sizeof(*parts) == Parts);
    Msg("* [ph_window] first=%u last=%u frames=%u rate=%u steps=%u initial=%u visited=%u sampled=%u detail=%u",
        window.first, f.frame, window.frames, rate, window.steps, window.initial, window.visited, window.sampled,
        u32(window.detail));
    for (u32 i = 0; i < Domains; ++i)
        for (u32 j = 0; j < Parts; ++j)
        {
            const auto& row = window.rows[i][j];
            if (row.calls)
                Msg("* [ph_part] first=%u domain=%s part=%s n=%u units=%u ms=%.6f self=%.6f", window.first,
                    domains[i], parts[j], row.calls, row.units, ms(row.total), ms(row.self));
        }
    window = {};
}
} // namespace
} // namespace ph_collide_profile
#endif

namespace
{
// B8 (plans/optimization_mt/09-physics-earlier-parallel.md): true on CPHWorld's physics thread once it is a registered
// TaskManager worker (always, from its first step). Thread-local, not a member: Step() also runs synchronously on the
// main thread (load, spawn), which must keep its own parallel island solve.
thread_local bool s_tl_physics_task_worker = false;
// B8: true on the thread running Step() while it waits for the parallel island solve. TaskManager::Wait may run foreign
// tasks on it meanwhile (render work, Game thread work it steals) - they are not part of the step, and with the islands
// solved by the pool at the same time an immediate physics mutation from them would race with it. The deferral
// predicates therefore treat this thread like any other one while the flag is set (IsStepThreadCaller). The island
// tasks themselves are pure ODE and never ask.
thread_local bool s_tl_island_wait = false;
// Parallel post-integrate (permanent, PostIntegrateGroups): true while an island-solve task runs the
// post-integrate part of its own objects, on whichever thread. That is the step's own work on objects no other thread
// touches now (the same calls the serial loop made on the stepping thread), so the deferral predicates treat it as the
// stepping thread (IsStepThreadCaller): e.g. CPHSimpleCharacter::SetVelocity is not a hazard there. Set and cleared
// inside the task body, never across a wait, so a foreign task stolen by this thread never sees it.
thread_local bool s_tl_post_task = false;

#ifndef DEBUG
// Ф2 (plans/optimization_mt/21-physics-step.md): balanced parts of the parallel island solve. TaskRange's default grain
// cut the islands, in m_objects order, into contiguous chunks of equal COUNT, so one chunk could get most of the big
// islands (ragdolls merged with their loot and contacts) and the whole solve waited for it. Here the islands go into
// `parts` groups of about equal estimated cost - the largest first, each into the currently lightest group (LPT) - and
// the batch is reordered so that every group is contiguous: part p is [part_begin[p], part_begin[p + 1]). The estimate
// is the merged island's bodies + joints (contacts included). Every island is still solved exactly once and islands are
// independent dxWorlds, so the result does not depend on the order or on the grouping. Stepping thread only.
struct IslandSolveJob
{
    CPHObject* object;
    u32 cost;
    u32 order; // position in the batch: ties keep it (std::sort, no temporary buffer of std::stable_sort)
    u32 part;
};
thread_local xr_vector<IslandSolveJob> s_tl_island_jobs;
thread_local xr_vector<u64> s_tl_island_part_load;
thread_local xr_vector<u32> s_tl_island_part_fill;
thread_local xr_vector<u32> s_tl_island_part_begin;

// Returns the number of parts (<= max_parts, <= batch size); fills s_tl_island_part_begin with parts + 1 offsets.
size_t BalanceIslandSolve(xr_vector<CPHObject*>& batch, size_t max_parts)
{
    const size_t parts = std::max<size_t>(1, std::min(max_parts, batch.size()));
    xr_vector<IslandSolveJob>& jobs = s_tl_island_jobs;
    jobs.clear();
    for (CPHObject* obj : batch)
    {
        const CPHIsland& island = obj->Island();
        jobs.push_back({obj, static_cast<u32>(island.nb + island.nj), static_cast<u32>(jobs.size()), 0});
    }
    std::sort(jobs.begin(), jobs.end(), [](const IslandSolveJob& a, const IslandSolveJob& b)
    {
        return a.cost != b.cost ? a.cost > b.cost : a.order < b.order;
    });

    xr_vector<u64>& load = s_tl_island_part_load;
    load.assign(parts, 0);
    xr_vector<u32>& part_begin = s_tl_island_part_begin;
    part_begin.assign(parts + 1, 0);
    for (IslandSolveJob& job : jobs)
    {
        size_t lightest = 0;
        for (size_t p = 1; p < parts; ++p)
        {
            if (load[p] < load[lightest])
                lightest = p;
        }
        load[lightest] += job.cost;
        job.part = static_cast<u32>(lightest);
        ++part_begin[lightest + 1];
    }
    for (size_t p = 0; p < parts; ++p)
        part_begin[p + 1] += part_begin[p];

    xr_vector<u32>& fill = s_tl_island_part_fill;
    fill.assign(part_begin.begin(), part_begin.end() - 1);
    for (const IslandSolveJob& job : jobs)
        batch[fill[job.part]++] = job.object;
    return parts;
}

struct PostTaskScope
{
    const bool previous = s_tl_post_task;
    PostTaskScope() { s_tl_post_task = true; }
    ~PostTaskScope() { s_tl_post_task = previous; }
};

// Parallel post-integrate (plans/optimization_mt/21-physics-step.md, permanent): the per-object part of the
// post-integrate of members[begin, end) of solved groups: IslandReinit of every member (Unmerge writes only the member's
// own island and the links of its own last body / first joint), then CPHObject::PostIntegrateParallel of the
// split-capable ones (shells, character controllers). Members never share a body, so they are independent of each other
// once their group is solved.
void PostIntegrateMembers(CPHObject* const* members, u32 begin, u32 end, std::thread::id step_thread)
{
    if (begin == end)
        return;
    ZoneScopedN("ph_post_integrate_part");
    PERF_SCOPE(ph_post_mt_cpu);
    PostTaskScope post_task;
    [[maybe_unused]] u32 split = 0;
    for (u32 k = begin; k != end; ++k)
    {
        CPHObject* obj = members[k];
        obj->IslandReinit();
        if (obj->PhDataUpdateSplit())
        {
            obj->PostIntegrateParallel(fixed_step);
            ++split;
        }
    }
    PERF_ADD(ph_post_mt_objects, split);
    if (std::this_thread::get_id() != step_thread)
        PERF_ADD(ph_post_mt_offthread, split);
}

// In an island-solve task, right after it solved the merge roots [first, last) of the batch: the post-integrate part of
// their objects (members[group_begin[first] .. group_begin[last]), list order within a group). A group is the whole merged
// island, so no other task touches these bodies; the serial rest runs after the solve (Step, ph_post_integrate). A big
// group (a crowd of controllers merged by contacts, a corpse pile) would put all its objects on the task that already
// carries the longest solve, so its members go to the pool in chunks (nested parallel for; PostTaskScope is only held
// inside the chunks, never across that wait).
void PostIntegrateGroups(
    CPHObject* const* members, const u32* group_begin, size_t first, size_t last, std::thread::id step_thread)
{
    constexpr u32 split_members = 16; // more members than this: chunks of split_grain on the pool
    constexpr size_t split_grain = 8;
    u32 run = group_begin[first];
    for (size_t g = first; g != last; ++g)
    {
        const u32 begin = group_begin[g];
        const u32 end = group_begin[g + 1];
        if (end - begin <= split_members)
            continue;
        PostIntegrateMembers(members, run, begin, step_thread); // the small groups before this one
        PERF_INC(ph_post_mt_split);
        xr_parallel_for(TaskRange<u32>(begin, end, split_grain), [members, step_thread](const TaskRange<u32>& range)
        {
            PostIntegrateMembers(members, range.begin(), range.end(), step_thread);
        });
        run = end;
    }
    PostIntegrateMembers(members, run, group_begin[last], step_thread);
}
#endif // !DEBUG
} // namespace

IPHWorld* physics_world() { return ph_world; }
void create_physics_world(
    bool mt, CObjectSpace* os, CObjectList* lo)
{
    ZoneScoped;
    ph_world = xr_new<CPHWorld>();
    VERIFY(os);
    //		VERIFY( lo );
    ph_world->Create(mt, os, lo);
}

void destroy_physics_world()
{
    ZoneScoped;
    ph_world->Destroy();
    xr_delete(ph_world);
}

void destroy_object_space(CObjectSpace*& os) { xr_delete(os); }
void CPHMesh::Create(dSpaceID space, dWorldID world)
{
    Geom = dCreateTriList(space, 0, 0);
    CPHGeometryBits::init_geom(*this);
}
/////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////

void CPHMesh::Destroy()
{
    dGeomDestroy(Geom);
    dTriListClass = -1;
}

////////////////////////////////////////////////////////////////////////////
///////////CPHWorld/////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////
//#define PH_PLAIN
#ifdef PH_PLAIN
dGeomID plane;
#endif

#ifdef DEBUG

void CPHWorld::OnRender() { debug_output().PH_DBG_Render(); }
#endif

CPHWorld::CPHWorld()
    : m_object_space(0), m_level_objects(0), m_default_contact_shotmark(0),
      m_default_character_contact_shotmark(0), physics_step_time_callback(0)
{
    disable_count = 0;
    m_frame_time = 0.f;
    m_previous_frame_time = 0.f;
    b_frame_mark = false;
    m_steps_num = 0;
    disc.filter = strstr(Core.Params, "-ph_disc_off") == nullptr;
    disc.enabled = disc.filter && strstr(Core.Params, "-ph_disc_bench") && !strstr(Core.Params, "-ph_disc_verify");
    m_steps_short_num = 0;
    m_frame_sum = 0.f;
    m_delay = 0;
    m_previous_delay = 0;
    m_reduce_delay = 0;
    m_update_delay_count = 0;
    b_world_freezed = false;
    b_processing = false;
    m_gravity = default_world_gravity;
    b_exist = false;
}
void CPHWorld::SetStep(float s)
{
    fixed_step = s;
    world_cfm = CFM(SPRING_S(base_cfm, base_erp, base_fixed_step), DAMPING(base_cfm, base_erp));
    world_erp = ERP(SPRING_S(base_cfm, base_erp, base_fixed_step), DAMPING(base_cfm, base_erp));
    world_spring = 1.0f * SPRING(world_cfm, world_erp);
    world_damping = 1.0f * DAMPING(world_cfm, world_erp);
    if (ph_world && ph_world->Exist())
    {
        float frame_time = Device.fTimeDelta;
        u32 it_number = iFloor(frame_time / fixed_step);
        frame_time -= it_number * fixed_step;
        ph_world->m_previous_frame_time = frame_time;
        ph_world->m_frame_time = frame_time;
    }
}
void CPHWorld::Create(bool mt, CObjectSpace* os, CObjectList* lo)
{
    ZoneScoped;

    s_ode_lcp_fallback_count.store(0, std::memory_order_relaxed);
    s_ode_other_msg_logged.store(0, std::memory_order_relaxed);
    dSetMessageHandler(&ode_message_handler);

    LoadParams();
    dWorldID phWorld = 0;
    m_object_space = os;
    m_level_objects = lo;
    Device.AddSeqFrame(this, mt);
    // B-1 / Phase 3: overlap mode runs the step from ProcessFrame (after the GameThread launch) via
    // these callbacks - see KickPhysicsOverlap()/JoinPhysicsOverlap() for what each mode does.
    Device.PhysicsBeginOverlapFrameCallback = [this] { BeginSchedulerOverlapFrame(); };
    Device.PhysicsKickOverlapCallback = [this] { KickPhysicsOverlap(); };
    Device.PhysicsWaitOverlapCallback = [this] { WaitPhysicsStep(); };
    Device.PhysicsJoinOverlapCallback = [this] { JoinPhysicsOverlap(); };
    m_commander = xr_new<CPHCommander>();
    m_script_commander = xr_new<CPHCommander>();

// dVector3 extensions={2048,256,2048};
/*
Fbox	level_box		=	Level().ObjectSpace.GetBoundingVolume();
Fvector level_size,level_center;
level_box				.	getsize		(level_size);
level_box				.	getcenter	(level_center);
dVector3 extensions		=	{ level_size.x ,256.f,level_size.z};
dVector3 center			=	{level_center.x,0.f,level_center.z};
*/

#ifdef ODE_SLOW_SOLVER
#else

    dWorldSetAutoEnableDepthSF1(phWorld, 100000000);
/// dWorldSetContactSurfaceLayer(phWorld,0.f);
// phWorld->contactp.min_depth =0.f;

#endif
    ContactGroup = dJointGroupCreate(0);
    dWorldSetGravity(phWorld, 0, -Gravity(), 0); //-2.f*9.81f
    Mesh.Create(0, phWorld);
#ifdef PH_PLAIN
    plane = dCreatePlane(Space, 0, 1, 0, 0.3f);
#endif

    // const  dReal k_p=2400000.f;//550000.f;///1000000.f;
    // const dReal k_d=200000.f;
    dWorldSetERP(phWorld, ERP(world_spring, world_damping));
    dWorldSetCFM(phWorld, CFM(world_spring, world_damping));
    // dWorldSetERP(phWorld,  0.2f);
    // dWorldSetCFM(phWorld,  0.000001f);
    disable_count = 0;
    m_motion_ray = dCreateRayMotions(0);
    phBoundaries.set(inl_ph_world().ObjectSpace().GetBoundingVolume());
    phBoundaries.y1 -= 30.f;
    CPHCollideValidator::Init();
    b_exist = true;

    StepNumIterations(phIterations);
    SetStep(ph_console::ph_step_time);
}

/////////////////////////////////////////////////////////////////////////////

void CPHWorld::Destroy()
{
    ZoneScoped;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    ph_initial::retire(true);
#endif

    // Phase 3: stop the dedicated physics thread first, before anything it could touch (Mesh,
    // m_commander, ODE world) is torn down below. By the time Destroy() runs the frame cycle for
    // this CPHWorld is normally not running (ProcessFrame always joins via PhysicsJoinOverlapCallback
    // before returning), so the thread should already be parked in m_physics_wake.Wait() - the waits
    // here are a safety net, not the normal per-frame path.
    WaitPhysicsStep();
    // Deferred game-side notifications target objects that are being destroyed with the level.
    m_deferred_processing_activate.clear();
    ph_step_defer::ClearPending();
    if (m_physics_thread.joinable())
    {
        m_physics_thread_exit.store(true, std::memory_order_release);
        m_physics_wake.Set();
        m_physics_thread.join();
        m_physics_thread_exit.store(false, std::memory_order_release);
    }

    xr_delete(m_commander);
    xr_delete(m_script_commander);
    Mesh.Destroy();
#ifdef PH_PLAIN
    dGeomDestroy(plane);
#endif
#ifdef DEBUG
    debug_output().PH_DBG_Clear();
#endif
    dGeomDestroy(m_motion_ray);
    dJointGroupEmpty(ContactGroup);
    dJointGroupDestroy(ContactGroup);
    ContactFeedBacks.clear();
    ContactEffectors.clear();
    const u32 lcp_count = s_ode_lcp_fallback_count.exchange(0, std::memory_order_relaxed);
    if (lcp_count > 0)
        Msg("* [physics] ODE LCP internal fallbacks during level session: %u", lcp_count);
    dCloseODE();
    dCylinderClassUser = -1;
    dRayMotionsClassUser = -1;
    Device.PhysicsBeginOverlapFrameCallback = nullptr;
    Device.PhysicsKickOverlapCallback = nullptr;
    Device.PhysicsWaitOverlapCallback = nullptr;
    Device.PhysicsJoinOverlapCallback = nullptr;
    Device.RemoveSeqFrame(this);
    b_exist = false;
}
void CPHWorld::SetGravity(float g)
{
    m_gravity = g;
    dWorldID phWorld = 0;
    dWorldSetGravity(phWorld, 0, -m_gravity, 0); //-2.f*9.81f
}

void CPHWorld::OnFrame()
{
    // B-1 / Phase 3: the step always runs after the GameThread scheduler launch, via
    // Device.PhysicsKickOverlapCallback (set in Create) - on CPHWorld's dedicated physics thread,
    // parallel to DoRender(). This seqFrame callback is kept registered (Device.AddSeqFrame in Create)
    // but intentionally never steps anymore, to avoid double-stepping.
}

void CPHWorld::OnFrameStep()
{
    ZoneScoped;
    stats.FrameStart();
#ifdef DEBUG
// DBG_DrawFrameStart();
// DBG_DrawStatBeforeFrameStep();
#endif
    stats.MovCollision.Begin();
    FrameStep(Device.fTimeDelta);
    stats.MovCollision.End();
#ifdef DEBUG
// DBG_DrawStatAfterFrameStep();

#endif
    stats.FrameEnd();
}

void CPHWorld::BeginSchedulerOverlapFrame()
{
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    ph_initial::retire(false);
#endif
    m_begin_camera_pos = Device.vCameraPosition; // used by the Kick only in game/render overlap frames
#if XR_PERF_METRICS
    m_overlap_begin_ticks = xray::perf::Ticks();
#endif
    m_scheduler_overlap_active.store(true, std::memory_order_release);
}

bool CPHWorld::ShouldDeferSchedulerPhysicsMutation() const
{
    if (!m_scheduler_overlap_active.load(std::memory_order_acquire))
        return false;
    // GAME_RENDER_OVERLAP_PLAN P1.2, game/render overlap frame: from the Game thread kick until the main thread's
    // join (IsGameThreadRunning() covers exactly that interval there) the scheduler on the Game thread and the
    // render on main run at the same time, and the physics step (kicked by main right before) runs beside both.
    // Every thread except the physics step thread defers - deterministic, independent of timing and of which
    // stage the Game thread is in. After the join this falls through to the step-in-flight rule below (main
    // keeps deferring while the step still runs), and once WaitPhysicsStep() returns, the flush runs for real.
    // A sequential frame never takes this branch (IsGameRenderOverlapFrame() is false).
    if (Device.IsGameRenderOverlapFrame() && XRay::Engine::IsGameThreadRunning())
        return !IsStepThreadCaller();
    // B-1 fix: a step must actually be IN FLIGHT to need deferring. Without this check,
    // flush_deferred_mutations() itself (called from JoinPhysicsOverlap() on the main thread, i.e.
    // this_thread::get_id() != m_step_thread_id == the dedicated physics thread, AFTER
    // m_physics_done.Wait() already returned) kept re-deferring its own queued ops forever: the
    // deferred action (e.g. CPHMovementControl::ApplyDeferredBoxActivation -> ActivateBoxDynamic, used
    // by crouch/walk-toggle) re-checks this predicate on every call and, seeing a non-matching thread
    // id, requeues itself instead of actually running - a permanent stall. m_step_running covers the
    // whole Kick..WaitPhysicsStep window (set on the main thread before the wake, cleared after
    // m_physics_done) - once it's false, nothing is concurrently stepping, so mutating from any thread
    // (including the post-join flush) is safe and must not defer again.
    if (!m_step_running.load(std::memory_order_acquire))
        return false;
    // Whichever thread runs FrameStep (CPHWorld's dedicated physics thread) is stable across the whole
    // window - only defer mutations from OTHER threads (GameThread scheduler, or render-path code
    // running on main while the physics thread is mid-step).
    return !IsStepThreadCaller();
}

bool CPHWorld::IsStepThreadCaller() const
{
    if (s_tl_post_task)
        return true;
    return !s_tl_island_wait && std::this_thread::get_id() == m_step_thread_id.load(std::memory_order_acquire);
}

bool CPHWorld::defer_scheduler_mutation(std::function<void()> op)
{
    if (!ShouldDeferSchedulerPhysicsMutation())
        return false;
    std::lock_guard<std::mutex> guard(m_deferred_mutations_lock);
    m_deferred_mutations.emplace_back(std::move(op));
    return true;
}

bool CPHWorld::IsStepRunningOnOtherThread() const
{
    return m_step_running.load(std::memory_order_acquire) && !IsStepThreadCaller();
}

const Fvector& CPHWorld::StepCameraPosition() const
{
    return m_step_running.load(std::memory_order_acquire) ? m_step_camera_pos : Device.vCameraPosition;
}

bool CPHWorld::IsPhysicsStepThread() const
{
    return m_step_running.load(std::memory_order_acquire) && IsStepThreadCaller();
}

void CPHWorld::flush_deferred_mutations()
{
    // Called on the main thread from JoinPhysicsOverlap(), after the step finished - apply owner-level
    // intents serially. Game-side activations first: they only re-register objects for processing.
    if (!m_deferred_processing_activate.empty())
    {
        ZoneScopedN("PhysicsDeferredProcessingActivate");
        xr_vector<IPhysicsShellHolder*> activations;
        activations.swap(m_deferred_processing_activate);
        for (IPhysicsShellHolder* holder : activations)
            holder->ObjectProcessingActivate();
    }
    xr_vector<std::function<void()>> local;
    {
        std::lock_guard<std::mutex> guard(m_deferred_mutations_lock);
        if (m_deferred_mutations.empty())
        {
            m_scheduler_overlap_active.store(false, std::memory_order_release);
            return;
        }
        local.swap(m_deferred_mutations);
    }
    ZoneScopedN("PhysicsDeferredMutations");
    ZoneValue(local.size());
    // physics/defer/flushed: every queued intent (B-1 Request* ones and the mode-2 ones of PHStepDefer.h).
    PERF_ADD(ph_defer_flushed, local.size());
    for (auto& op : local)
        op();
    m_scheduler_overlap_active.store(false, std::memory_order_release);
}

// Phase 3: body of m_physics_thread. By analogy with the SVP worker (r2_R_calculate.cpp's
// svp_worker_loop) - auto-reset Event handshake, no mid-job abort (a physics step always runs to
// completion, unlike SVP's lights stage). Thread name + per-thread FPU setup are done by
// Threading::RunThread() (KickPhysicsOverlap below), not here - that also calls
// _initialize_cpu_thread() (denormals-are-zero / xrDebug::OnThreadSpawn), which svp_worker_loop
// skips; physics is dense enough float work that this is worth not skipping too.
void CPHWorld::PhysicsWorkerLoop()
{
    Threading::SetCurrentThreadHighQos(); // plans/optimization_mt 50g, R15: main waits for the step, as for Game
    for (;;)
    {
        m_physics_wake.Wait();
#if XR_PERF_METRICS
        if (m_phys_kick_ticks)
            m_phys_wake_ticks = xray::perf::Ticks(); // 28-s6d-measure Part 3a: wake latency
#endif
        if (m_physics_thread_exit.load(std::memory_order_acquire))
        {
            // B8: like the Game thread (EngineThreading.cpp, GameLogicThreadLoop) - run what is still queued here
            // (not stolen yet; an unregistered queue is invisible to everyone), then give the worker slot back.
            if (s_tl_physics_task_worker && TaskScheduler)
            {
                while (TaskScheduler->ExecuteOneTask()) {}
                TaskScheduler->UnregisterThisThreadAsWorker();
                s_tl_physics_task_worker = false;
            }
            m_physics_done.Set(); // never leave a waiter hanging, whatever the call order
            return;
        }
        // B8 (always): become a TaskManager worker before the first step. Only registered workers' queues are
        // visible to the pool (TryToSteal); unregistered, the parallel island solve below (xr_parallel_for in
        // Step()) and every task the step pushed would run on this thread alone. Registration takes a slot reserved
        // by TaskManager (CUSTOM_THREADS_RESERVE) and gives this thread its own crow list in CObjectList
        // (GetCurrentWorkerID() < GetMaxWorkersCount()). It is kept until the thread exits (Destroy):
        // unregistering mid-game would pause the whole pool.
        if (!s_tl_physics_task_worker && TaskScheduler)
        {
            ZoneScopedN("PhysicsRegisterTaskWorker");
            TaskScheduler->RegisterThisThreadAsWorker();
            s_tl_physics_task_worker = true;
        }
        {
#if XR_PERF_METRICS
            if (m_phys_kick_ticks)
                m_phys_enter_ticks = xray::perf::Ticks(); // 28-s6d-measure Part 3a: step_lead end
#endif
            PERF_SCOPE(ph_step_wall);
#if PH_COLLIDE_PROFILING
            if (ph_collide_profile::mode())
            {
                ph_collide_profile::worker = &ph_collide_profile::frame;
                ph_collide_profile::frame.start = xray::perf::Ticks();
            }
#endif
            OnFrameStep();
#if PH_COLLIDE_PROFILING
            if (ph_collide_profile::worker)
            {
                ph_collide_profile::frame.finish = xray::perf::Ticks();
                ph_collide_profile::worker = nullptr;
            }
#endif
        }
#if XR_PERF_METRICS
        if (m_phys_kick_ticks)
        {
            m_phys_exit_ticks = xray::perf::Ticks(); // 28-s6d-measure Part 3a: out of step_wall
            m_phys_done_ticks = xray::perf::Ticks(); // before m_physics_done.Set
        }
#endif
        m_physics_done.Set();
    }
}

void CPHWorld::KickPhysicsOverlap()
{
    VERIFY(!m_physics_in_flight);
    // Lazy, one-time start - like svp_build_thread, not recreated every frame.
    if (!m_physics_thread.joinable())
        m_physics_thread = Threading::RunThread("Physics", [this] { PhysicsWorkerLoop(); });
    // Everything the step reads from the main thread's frame state is published before the wake (the
    // Event gives the physics thread a happens-before on these plain stores).
    // Game/render overlap frame: the step runs parallel to DoRender - take the camera snapshotted on main in
    // BeginSchedulerOverlapFrame, not the live Device field (the same value as the snapshot unless something
    // changed it after BeginSchedulerOverlapFrame).
    m_step_camera_pos = Device.IsGameRenderOverlapFrame() ? m_begin_camera_pos : Device.vCameraPosition;
    m_steps_num_at_kick = m_steps_num;
#if XR_PERF_METRICS
    // physics/kick_delay: how far into the overlap window the step starts.
    if (xray::perf::g_perf_metrics_active && m_overlap_begin_ticks)
        xray::perf::AddTimeSlow(xray::perf::Metric::ph_kick_delay, xray::perf::Ticks() - m_overlap_begin_ticks);
#endif
    // ThreadId: the id the step thread sees as std::this_thread::get_id() (its own large-stack thread on macOS)
    m_step_thread_id.store(Threading::ThreadId(m_physics_thread), std::memory_order_release);
    m_step_running.store(true, std::memory_order_release);
    m_physics_in_flight = true;
    m_physics_done.Reset();
#if PH_COLLIDE_PROFILING
    if (ph_collide_profile::mode())
    {
        auto& sample = ph_collide_profile::frame;
        auto& totals = ph_collide_profile::window;
        if (!totals.frames || totals.first + totals.frames != Device.dwFrame)
        {
            if (totals.frames || totals.steps)
                totals = {};
            totals.first = Device.dwFrame;
            totals.detail = ph_collide_profile::mode() == ph_collide_profile::Detail;
        }
        sample = {};
        sample.frame = Device.dwFrame;
        sample.kick = xray::perf::Ticks();
    }
#endif
#if XR_PERF_METRICS
    // 28-s6d-measure Part 3a: the kick stamp goes right before the wake; the physics thread fills the rest.
    m_phys_kick_ticks = xray::perf::g_perf_metrics_active ? xray::perf::Ticks() : 0;
#endif
    m_physics_wake.Set();
}

void CPHWorld::WaitPhysicsStep()
{
    // Only wait for this frame's job, not thread.join() - by analogy with
    // EndSecondVPCalculateParallel(). Full thread teardown is Destroy()'s job.
    if (!m_physics_in_flight)
        return;
#if PH_COLLIDE_PROFILING
    const u64 waitStart = ph_collide_profile::mode() ? xray::perf::Ticks() : 0;
#endif
    m_physics_done.Wait();
#if XR_PERF_METRICS
    // 28-s6d-measure Part 3a: the "hole" decomposition, read on main after the step is complete.
    if (xray::perf::g_perf_metrics_active && m_phys_kick_ticks && m_phys_done_ticks)
    {
        using namespace xray::perf;
        // S6-D final fix: kick is stamped on main, wake/enter/exit/done on the physics thread, so the differences
        // assume an invariant (synchronised) TSC. On an unsynchronised TSC (part of the VMs and old CPUs) a stamp of
        // the other core can be far ahead: a negative or absurdly large delta is clamped to 0 instead of wrapping to
        // ~2^64 and poisoning the six metrics for the rest of the session.
        constexpr u64 kMaxDelta = u64(1) << 62;
        const auto diff = [kMaxDelta](u64 lo, u64 hi) -> u64
        {
            return hi >= lo && hi - lo < kMaxDelta ? hi - lo : 0;
        };
        const u64 now = Ticks();
        const u64 kick = m_phys_kick_ticks;
        const u64 wake = m_phys_wake_ticks;
        const u64 enter = m_phys_enter_ticks;
        const u64 exit = m_phys_exit_ticks;
        const u64 done = m_phys_done_ticks;
        const u64 kick_to_done = diff(kick, done);
        const u64 step = diff(enter, exit);
        AddTimeSlow(Metric::ph_wake_latency, diff(kick, wake));
        AddTimeSlow(Metric::ph_step_lead, diff(wake, enter));
        AddTimeSlow(Metric::ph_step_tail, diff(exit, done));
        AddTimeSlow(Metric::ph_kick_to_done, kick_to_done);
        AddTimeSlow(Metric::ph_done_to_main, diff(done, now));
        AddTimeSlow(Metric::ph_hole, kick_to_done > step ? kick_to_done - step : 0);
    }
    m_phys_kick_ticks = 0;
#endif
#if PH_COLLIDE_PROFILING
    if (waitStart)
    {
        ph_collide_profile::frame.waitEnd = xray::perf::Ticks();
        ph_collide_profile::frame.waitStart = waitStart;
    }
#endif
    m_physics_in_flight = false;
    m_step_running.store(false, std::memory_order_release);
}

void CPHWorld::JoinPhysicsOverlap()
{
    WaitPhysicsStep();
#if PH_COLLIDE_PROFILING
    if (ph_collide_profile::mode())
        ph_collide_profile::report();
#endif
    flush_deferred_mutations();
    // Lua-wrapping physics_world():add_call() entries (see AddCall): drained here on the main thread, once
    // per frame that actually stepped (FrameStep may run zero substeps, e.g. paused or a short frame).
    if (m_steps_num != m_steps_num_at_kick)
        m_script_commander->update_threadsafety();
}

void CPHWorld::DumpStatistics(IGameFont& font, IPerformanceAlert* alert)
{
    stats.FrameEnd();
    float engineTotal = Device.GetStats().EngineTotal.result;
    float percentage = 100.0f * stats.MovCollision.result / engineTotal;
    font.OutNext("Physics:      %2.2fms, %2.1f%%", stats.MovCollision.result, percentage);
    font.OutNext("- collider:   %2.2fms", stats.Collision.result);
    font.OutNext("- solver:     %2.2fms, %d", stats.Core.result, stats.Core.count);
    if (alert && stats.MovCollision.result > 5.0f)
        alert->Print(font, "Physics   > 5ms:  %3.1f", stats.MovCollision.result);
}

//////////////////////////////////////////////////////////////////////////////
// static dReal frame_time=0.f;
static u32 start_time = 0;
void CPHWorld::Step()
{
    // P1 (plans/optimization_spawn): object count under this Step() drives how many q_box queries it
    // issues (one CollideDynamicsBroadphase per object) — see ISpatial_DB::q_box call volume during spawn.
    ZoneNamedN(___tracy_ph_world_step, "CPHWorld::Step", true);
    ZoneTextVF(___tracy_ph_world_step, "objects=%u freezed=%d", (unsigned)m_objects.count(), (int)IsFreezed());
#if XR_PERF_METRICS
    // P19 (plans/optimization_mt/14-spike-instrumentation.md): one physics substep longer than perf_spike_us
    struct StepSpikeInfo
    {
        u32 objects, update_objects, islands;
    };
    StepSpikeInfo spike_info{static_cast<u32>(m_objects.count()), static_cast<u32>(m_update_objects.count()), 0};
    const xray::perf::SpikeDescribeFn describe_spike = [](const void* ctx, char* buf, size_t size) {
        const auto* info = static_cast<const StepSpikeInfo*>(ctx);
        xr_sprintf(buf, size, "objects=%u update_objects=%u islands=%u ph_mt_island_min=%d", info->objects,
            info->update_objects, info->islands, ph_console::ph_mt_island_min);
    };
    PERF_SPIKE_NAMED(step_spike, "physics/step", &spike_info, describe_spike, true);
#endif

#ifdef DEBUG
    debug_output().dbg_reused_queries_per_step() = 0;
    debug_output().dbg_new_queries_per_step() = 0;
#endif

    VERIFY(b_processing || IsFreezed());
    // Ф0 (plans/optimization_mt/21-physics-step.md): physics/step/* time only the frame step (FrameStep on the physics
    // thread sets b_processing); the world steps on main (activation shape, FlyTo, ...) run with a frozen world instead.
    [[maybe_unused]] const bool frame_step = b_processing;

    PH_OBJECT_I i_object;
    PH_UPDATE_OBJECT_I i_update_object;

    if (disable_count == 0)
    {
        disable_count = worldDisablingParams.objects_params.L2frames;
        for (i_object = m_recently_disabled_objects.begin(); m_recently_disabled_objects.end() != i_object;)
        {
            CPHObject* obj = (*i_object);
            obj->check_recently_deactivated();
            ++i_object;
        }
    }
    if (!IsFreezed())
        --disable_count;

    ++m_steps_num;
    ++m_steps_short_num;
    // ABBA balances a changing crowd over four adjacent simulation steps.
    const bool compare = frame_step && disc.enabled;
    u64 started = 0;
    if (compare)
    {
        disc.filter = disc.steps % 4 == 1 || disc.steps % 4 == 2;
        disc.objects[disc.filter] += m_objects.count();
        started = CPU::QPC();
    }
    stats.Collision.Begin();

    {
        ZoneScopedN("ph_collide");
        PERF_SCOPE(ph_collide);
        PERF_SCOPE_IF(frame_step, ph_step_collide);
#if PH_COLLIDE_PROFILING
        ph_collide_profile::Pass pass(u32(m_steps_num), u32(m_objects.count()));
#endif
#if PH_BATCH_CHECK
        PHCollideBatch batch(frame_step && s_tl_physics_task_worker, m_objects, m_steps_num);
#endif
        // Collide must stay on one thread: q_box + smart_cast + NearCallback/ODE must not span a gap where
        // another thread can spatial_unregister or destroy ISpatial* seen in the query (parallel broadphase
        // alone caused use-after-free / invalid vptr in smart_cast).
        for (i_object = m_objects.begin(); m_objects.end() != i_object;)
        {
            CPHObject* obj = (*i_object);
#ifdef DEBUG
            debug_output().DBG_ObjBeforeCollision(obj);
#endif
#if PH_COLLIDE_PROFILING
            if (pass.select())
            {
                ZoneScopedN("ph_collide/sample");
                ph_collide_profile::Timer root(ph_collide_profile::Total, ph_collide_profile::Object,
                    &ph_collide_profile::window);
                obj->Collide();
            }
            else
#endif
                obj->Collide();
#ifdef DEBUG
            debug_output().DBG_ObjAfterCollision(obj);
#endif
            ++i_object;
        }
    }

    stats.Collision.End();
    if (compare)
    {
        disc.ticks[disc.filter] += CPU::QPC() - started;
        if (++disc.steps == 200)
        {
            const double us = 1e6 / double(CPU::qpc_freq);
            Msg("* [ph_ab] steps=100 old=%.1f new=%.1f objects=%llu/%llu pairs=%llu/%llu",
                disc.ticks[0] * us, disc.ticks[1] * us, (unsigned long long)disc.objects[0],
                (unsigned long long)disc.objects[1], (unsigned long long)disc.candidates[0],
                (unsigned long long)disc.candidates[1]);
            disc = {};
            disc.enabled = true;
        }
    }


#ifdef DEBUG
    for (i_object = m_objects.begin(); m_objects.end() != i_object;)
    {
        CPHObject* obj = (*i_object);
        if (debug_output().ph_dbg_draw_mask().test(phDbgDrawEnabledAABBS))
            debug_output().DBG_DrawPHObject(obj);
        ++i_object;
    }
#endif

    {
        ZoneScopedN("ph_phtune");
        PERF_SCOPE(ph_tune);
        PERF_SCOPE_IF(frame_step, ph_step_phtune);
        for (i_object = m_objects.begin(); m_objects.end() != i_object;)
        {
            CPHObject* obj = (*i_object);
            ++i_object;

#ifdef DEBUG
            debug_output().DBG_ObjBeforePhTune(obj);
#endif

            obj->PhTune(fixed_step);

#ifdef DEBUG
            debug_output().DBG_ObjeAfterPhTune(obj);
#endif
        }

        for (i_update_object = m_update_objects.begin(); m_update_objects.end() != i_update_object;)
        {
            CPHUpdateObject* obj = (*i_update_object);
            ++i_update_object;
            obj->PhTune(fixed_step);
        }
    }

    stats.Core.Begin();

    // Parallel post-integrate (permanent): true once the island-solve tasks below have run the per-object part
    // of the post-integrate; the post-integrate block then runs only the serial rest. Never in DEBUG.
    [[maybe_unused]] bool post_mt = false;
    {
        ZoneScopedN("ph_solve");
        PERF_SCOPE(ph_solve);
        PERF_SCOPE_IF(frame_step, ph_step_solve);
#ifdef DEBUG
        debug_output().dbg_bodies_num() = 0;
        debug_output().dbg_joints_num() = 0;
        debug_output().dbg_islands_num() = 0;
#endif
        //////////////////////////////////////////////////////////////////////
        m_commander->update_threadsafety();
        //////////////////////////////////////////////////////////////////////
        // P1: parallel island solve. Each active CPHIsland is an independent dxWorld, and the ODE
        // stepper uses only stack/local scratch, so solving distinct active islands on worker threads
        // is race-free. Collide (above) stays serial; of PhDataUpdate/spatial_move (below) the per-object part runs in
        // the island-solve tasks in the frame step (parallel post-integrate), the rest stays serial.
#ifdef DEBUG
        // DEBUG path stays serial: debug_output() touches global state.
        for (i_object = m_objects.begin(); m_objects.end() != i_object;)
        {
            CPHObject* obj = (*i_object);
            ++i_object;
            if (debug_output().ph_dbg_draw_mask().test(phDbgDrawObjectStatistics))
            {
                if (obj->Island().IsActive())
                {
                    debug_output().dbg_islands_num()++;
                    debug_output().dbg_joints_num() += obj->Island().nj;
                    debug_output().dbg_bodies_num() += obj->Island().nb;
                }
            }
            debug_output().DBG_ObjBeforeStep(obj);
            obj->IslandStep(fixed_step);
            debug_output().DBG_ObjAfterStep(obj);
        }
#else
        // Snapshot active-island roots. Valid only here: after Collide (merges done) and before
        // IslandReinit (Unmerge). Merged-away members report IsActive()==false and are skipped;
        // each active root steps its own merged dxWorld exactly once -> no cross-thread aliasing.
        m_island_solve_batch.clear();
        // Ф2 (PHYSICS_ACTIVE_SET_PLAN, distance-based corpse sleep): same O(N) pass, per corpse, no island-wide
        // synchronization (that required every member of a merged group to qualify at once, which in a busy fight
        // almost never happened - any live NPC transiently merged into the same island via contact blocked the whole
        // group forever). Old enough + far enough from the camera -> force-disable. A far corpse not reacting
        // correctly to a later impact is preferable to paying its simulation cost every step.
        const bool corpse_sleep_enabled = ph_console::ph_corpse_sleep_ms > 0;
        if (corpse_sleep_enabled)
            m_corpses_to_sleep.clear();
        // Stretch watchdog (CheckActiveCorpses): the frame step only.
        m_corpses_active.clear();
        // Parallel post-integrate: the frame step on the physics thread only (the world steps on main stay as they were),
        // with the parallel island solve below (otherwise the serial loop after the solve). m_objects does not change from
        // here to the post-integrate (the solve edits no list), so this snapshot is the list the serial loop would walk.
        const bool post_mt_wanted = frame_step;
        m_post_objects.clear();
        for (i_object = m_objects.begin(); m_objects.end() != i_object; ++i_object)
        {
            CPHObject* obj = (*i_object);
            if (obj->Island().IsActive())
                m_island_solve_batch.push_back(obj);
            if (post_mt_wanted)
                m_post_objects.push_back(obj);

            if (corpse_sleep_enabled && CPHCollideValidator::IsRagDollObject(*obj) &&
                ShouldForceSleepCorpse(obj))
            {
                m_corpses_to_sleep.push_back(obj);
            }
            if (frame_step && obj->is_active() && CPHCollideValidator::IsRagDollObject(*obj))
                m_corpses_active.push_back(obj);
        }

        const size_t island_count = m_island_solve_batch.size();
        PERF_ADD(ph_islands, island_count);
#if XR_PERF_METRICS
        spike_info.islands = static_cast<u32>(island_count);
        // Ф0: the largest island (merged root: nb/nj already include the merged members and this substep's contacts).
        if (frame_step && xray::perf::g_perf_metrics_active)
        {
            for (CPHObject* obj : m_island_solve_batch)
            {
                const CPHIsland& island = obj->Island();
                m_frame_island_max_nb = std::max(m_frame_island_max_nb, static_cast<u32>(island.nb));
                m_frame_island_max_nj = std::max(m_frame_island_max_nj, static_cast<u32>(island.nj));
            }
        }
#endif
        // P1: the islands are solved in parallel from ph_mt_island_min islands on (permanent; serial below it).
        if (TaskScheduler && island_count >= size_t(ph_console::ph_mt_island_min))
        {
            ZoneScopedN("ph_IslandStep_mt");
            // Ф2: two groups per worker of about equal estimated cost (see BalanceIslandSolve), one task each - the
            // same task count as the former equal-count chunks, with the spare groups left for work stealing.
            const size_t parts =
                BalanceIslandSolve(m_island_solve_batch, 2 * std::max<size_t>(1, TaskScheduler->GetWorkersCount()));
            CPHObject** const islands = m_island_solve_batch.data();
            const u32* const part_begin = s_tl_island_part_begin.data();
            const std::thread::id step_thread = std::this_thread::get_id();
            // Parallel post-integrate: the objects of every solved root, in the batch order BalanceIslandSolve left.
            if (post_mt_wanted)
            {
                BuildPostIntegrateGroups();
                post_mt = true;
            }
            const bool post_in_tasks = post_mt;
            CPHObject* const* const post_members = m_post_members.data();
            const u32* const post_group_begin = m_post_group_begin.data();
            s_tl_island_wait = true;
            xr_parallel_for(TaskRange<size_t>(0, parts, 1),
                [islands, part_begin, step_thread, post_in_tasks, post_members, post_group_begin](
                    const TaskRange<size_t>& range)
            {
                ZoneScopedN("ph_IslandStep_part");
                for (size_t part = range.begin(); part != range.end(); ++part)
                {
                    const size_t first = part_begin[part];
                    const size_t last = part_begin[part + 1];
                    // physics/islands_offthread: a pool worker took this part (B8: the stepping thread is a worker).
                    const bool offthread = std::this_thread::get_id() != step_thread;
                    if (offthread)
                        PERF_ADD(ph_islands_offthread, last - first);
                    {
                        // Ф0: CPU time of this part, any thread (b_processing is set before the parts are pushed).
                        PERF_SCOPE_IF(ph_world->Processing(), ph_step_solve_cpu);
                        for (size_t i = first; i != last; ++i)
                            islands[i]->IslandStep(fixed_step);
                    }
                    // The same part's objects right after their solve, on the same thread (physics/post_mt/cpu).
                    if (post_in_tasks)
                        PostIntegrateGroups(post_members, post_group_begin, first, last, step_thread);
                }
            });
            s_tl_island_wait = false;
        }
        else
        {
            PERF_SCOPE_IF(frame_step, ph_step_solve_cpu);
            for (CPHObject* obj : m_island_solve_batch)
                obj->IslandStep(fixed_step);
        }
#endif
    }

    stats.Core.End();

    {
        ZoneScopedN("ph_post_integrate");
        PERF_SCOPE(ph_post_integrate);
        PERF_SCOPE_IF(frame_step, ph_step_post);
#ifndef DEBUG
        if (post_mt)
        {
            // Parallel post-integrate, the serial rest: the old loop over the same list (m_post_objects is m_objects as it
            // was before the solve; removals here unlink only the object being processed, as before). An object done in
            // a task applies what it recorded: list edits, game callbacks, octree rebuilds - in this order, the same
            // calls the loop below makes. Any other object (not split-capable, or not in a solved group) runs the old
            // sequence here; IslandReinit again is a no-op for a member already unmerged in its task.
            for (CPHObject* obj : m_post_objects)
            {
                if (obj->PostIntegrateDone())
                    obj->PostIntegrateSerial(fixed_step);
                else
                {
                    PERF_INC(ph_post_mt_serial);
                    obj->IslandReinit();
                    obj->PhDataUpdate(fixed_step);
                    obj->spatial_move();
                }
            }
        }
        else
#endif
        for (i_object = m_objects.begin(); m_objects.end() != i_object;)
        {
            CPHObject* obj = (*i_object);
            ++i_object;
            obj->IslandReinit();

#ifdef DEBUG
            debug_output().DBG_ObjBeforePhDataUpdate(obj);
#endif

            obj->PhDataUpdate(fixed_step);

#ifdef DEBUG
            debug_output().DBG_ObjAfterPhDataUpdate(obj);
#endif

            obj->spatial_move();
        }

        for (i_update_object = m_update_objects.begin(); m_update_objects.end() != i_update_object;)
        {
            CPHUpdateObject* obj = *i_update_object;
            ++i_update_object;
            obj->PhDataUpdate(fixed_step);
        }

        ReinitMerged();
    }

    // Ф2 (PHYSICS_ACTIVE_SET_PLAN, distance-based corpse sleep): must run after ReinitMerged() above, not
    // inside the post-Collide/pre-reinit window where m_corpses_to_sleep was collected - deactivate()
    // asserts the island is not mid-merge, which is only true once Unmerge() has run on this object.
    if (ph_console::ph_corpse_sleep_ms > 0)
    {
        ZoneScopedN("ph_corpse_sleep");
        PERF_SCOPE(ph_corpse_sleep_apply);
        SleepCorpses();
    }
    // After SleepCorpses(): a corpse it has just put to sleep is skipped there.
    if (!m_corpses_active.empty())
    {
        ZoneScopedN("ph_corpse_check");
        PERF_SCOPE(ph_corpse_check);
        CheckActiveCorpses();
    }
    else if (frame_step)
        m_corpses_awake_old = 0;
    if (frame_step)
        FlushFrameContactMetrics();

#ifdef DEBUG
    debug_output().dbg_contacts_num() = ContactGroup->num;
#endif
    {
        ZoneScopedN("ph_contact_cleanup");
        PERF_SCOPE(ph_contact_cleanup);
        dJointGroupEmpty(ContactGroup); // this is to be called after PhDataUpdate!!!-the order is critical!!!
        ContactFeedBacks.empty();
        ContactEffectors.empty();
    }

    if (physics_step_time_callback)
    {
        physics_step_time_callback(start_time, start_time + u32(fixed_step * 1000));
        start_time += u32(fixed_step * 1000);
    };
}

void CPHWorld::StepTouch()
{
    // P1 (plans/optimization_spawn): see CPHWorld::Step — same q_box volume concern.
    ZoneNamedN(___tracy_ph_world_step_touch, "CPHWorld::StepTouch", true);
    ZoneTextVF(___tracy_ph_world_step_touch, "objects=%u", (unsigned)m_objects.count());

    PH_OBJECT_I i_object;
    for (i_object = m_objects.begin(); m_objects.end() != i_object;)
    {
        CPHObject* obj = (*i_object);
        obj->Collide();

        ++i_object;
    }

    for (i_object = m_objects.begin(); m_objects.end() != i_object;)
    {
        CPHObject* obj = (*i_object);
        ++i_object;
        obj->Island().Enable();
    }
    for (i_object = m_objects.begin(); m_objects.end() != i_object;)
    {
        CPHObject* obj = (*i_object);
        ++i_object;
        obj->IslandReinit();
        obj->spatial_move();
    }
    ReinitMerged();
    dJointGroupEmpty(ContactGroup);
    ContactFeedBacks.empty();
    ContactEffectors.empty();
}

void CPHWorld::RegisterMerged(CPHObject* obj)
{
    VERIFY(obj);
    m_merged_objects.push_back(obj);
}

void CPHWorld::ReinitMerged()
{
    for (CPHObject* obj : m_merged_objects)
        obj->IslandReinit();
    m_merged_objects.clear();
}

void CPHWorld::BuildPostIntegrateGroups()
{
    // Parallel post-integrate (permanent): after Collide (all merges of the substep done) and before the solve,
    // so every merge chain still leads to its root. Batch entry i is a root solved this step: stamp it, then hand every
    // object of m_post_objects to the root its chain ends at (counting sort, list order kept within a group). An object
    // whose root is not in the batch stays out of every group (u32(-1)) and runs the old serial sequence.
    const size_t groups = m_island_solve_batch.size();
    const u64 stamp = m_steps_num;
    for (size_t i = 0; i < groups; ++i)
    {
        CPHIsland& root = m_island_solve_batch[i]->Island();
        root.m_post_group_step = stamp;
        root.m_post_group = static_cast<u32>(i);
    }
    const size_t count = m_post_objects.size();
    m_post_object_group.resize(count);
    m_post_group_begin.assign(groups + 1, 0);
    for (size_t s = 0; s < count; ++s)
    {
        CPHIsland* root = m_post_objects[s]->Island().ActiveRootReadOnly();
        u32 group = u32(-1);
        if (root && root->m_post_group_step == stamp)
        {
            group = root->m_post_group;
            ++m_post_group_begin[group + 1];
        }
        m_post_object_group[s] = group;
    }
    for (size_t g = 0; g < groups; ++g)
        m_post_group_begin[g + 1] += m_post_group_begin[g];
    m_post_members.resize(m_post_group_begin[groups]);
    m_post_group_fill.assign(m_post_group_begin.begin(), m_post_group_begin.end() - 1);
    for (size_t s = 0; s < count; ++s)
    {
        const u32 group = m_post_object_group[s];
        if (group != u32(-1))
            m_post_members[m_post_group_fill[group]++] = m_post_objects[s];
    }
}

bool CPHWorld::ShouldForceSleepCorpse(CPHObject* obj)
{
    // Ф2 (PHYSICS_ACTIVE_SET_PLAN, distance-based corpse sleep): per corpse, no "settled for N ms" wait, no
    // island-wide synchronization. Old enough + far enough from the camera, plus two cheap guards against freezing a
    // broken pose (see below; SleepCorpses() repeats them after the solve). The early sleep of settled corpses
    // (ph_corpse_sleep_settled) was tried and removed: ODE's own sleep with the 50 Hz thresholds puts a settled corpse
    // to sleep earlier (plans/optimization_mt/21-physics-step.md). safe cast: cbClassRagDoll is only ever set by
    // CPHShell::SetRagDoll().
    CPHShell* shell = static_cast<CPHShell*>(obj);
    const u32 age_ms = Device.dwTimeGlobal - shell->m_ragdoll_since_ms;
    if (age_ms < static_cast<u32>(ph_console::ph_corpse_sleep_ms))
    {
        shell->m_sleep_calm_steps = 0;
        return false;
    }
    IPhysicsShellHolder* holder = shell->PhysicsRefObject();
    if (!holder)
    {
        shell->m_sleep_calm_steps = 0;
        return false; // нет привязки к игровому объекту - не трогаем
    }
    Fvector to_cam;
    to_cam.sub(holder->ObjectPosition(), StepCameraPosition()); // snapshot: DoRender() may be overriding the live camera
    const float far_dist_sq = ph_console::ph_corpse_sleep_far_dist * ph_console::ph_corpse_sleep_far_dist;
    if (to_cam.square_magnitude() <= far_dist_sq)
    {
        shell->m_sleep_calm_steps = 0;
        return false;
    }
    // After an explosion the elements fly apart and ODE pulls them back to the joints over the next steps
    // (fast corrective motion). Disabling during that window froze the ragdoll mid-air or with metres-long
    // limbs/neck forever. Distance/age are checked first: these walk all elements/joints of the shell.
    const float max_stretch = ph_console::ph_corpse_sleep_max_stretch;
    if (max_stretch > 0.f && shell->get_MaxJointStretchSq() > max_stretch * max_stretch)
    {
        shell->m_sleep_calm_steps = 0;
        return false;
    }
    const float max_vel = ph_console::ph_corpse_sleep_max_vel;
    if (max_vel > 0.f && shell->get_MaxElementLinearVelSq() > max_vel * max_vel)
    {
        shell->m_sleep_calm_steps = 0;
        return false;
    }
    // The top of a flight (plans/optimization_mt/38-frozen-particles.md): a corpse an explosion threw up has every
    // element slower than max_vel for 2 * max_vel / g seconds around the apex (~0.2 s at 1 m/s), the joints already
    // pulled together - both guards pass, and Disable() hung it in the air for good (nothing wakes a far force-slept
    // corpse but another hit). Gravity keeps changing the velocity of a body in flight, so it cannot stay under the
    // threshold longer than that: require the guards to hold for 1.5 times this time in a row. A corpse at rest passes
    // them on every substep and sleeps ~0.3 s later than before.
    if (max_vel > 0.f && m_gravity > 0.f && fixed_step > 0.f)
    {
        const float apex_time = 2.f * max_vel / m_gravity;
        const int need = std::clamp(iCeil(1.5f * apex_time / fixed_step), 1, 255);
        if (shell->m_sleep_calm_steps < need)
        {
            ++shell->m_sleep_calm_steps;
            if (shell->m_sleep_calm_steps < need)
                return false;
        }
    }
    return true;
}

void CPHWorld::SleepCorpses()
{
    // Called after ReinitMerged() (see Step()) - deactivate()'s VERIFY2(m_island.IsActive()) only holds
    // once Unmerge() has run for this object this step.
    const float max_stretch = ph_console::ph_corpse_sleep_max_stretch;
    const float max_vel = ph_console::ph_corpse_sleep_max_vel;
    for (CPHObject* obj : m_corpses_to_sleep)
    {
        CPHShell* shell = static_cast<CPHShell*>(obj);
        // ShouldForceSleepCorpse() ran before this substep's solve, but Disable() freezes the pose AFTER it. A hit or an
        // explosion queued before the step (impulses go into the force accumulators: applyImpulseTrace, ExplosionHit)
        // is invisible to that check - velocities and joints are still calm - and is integrated by the solve: the
        // elements of a light limb get up to default_l_limit (150 m/s = 3 m per 20 ms step), each in its own random
        // direction (ExplosionHit). Disabling right then froze the corpse in the air with metres-long "stick" limbs
        // until the next explosion (a force-slept corpse ignores ragdoll contacts and is one-sided for items and NPCs).
        // Typical case: an old far corpse woken by an explosion was re-slept after exactly one step. Re-check the same
        // guards on the state that is actually frozen; a rejected corpse stays active and is retried every step.
        if ((max_stretch > 0.f && shell->get_MaxJointStretchSq() > max_stretch * max_stretch) ||
            (max_vel > 0.f && shell->get_MaxElementLinearVelSq() > max_vel * max_vel))
        {
            shell->m_sleep_calm_steps = 0; // the series starts over
            PERF_INC(ph_corpse_sleep_post_reject);
            continue;
        }
        shell->Disable();
        shell->m_force_slept = true;
        PERF_INC(ph_corpse_force_slept);
    }
    m_corpses_to_sleep.clear();
}

void CPHWorld::CheckActiveCorpses()
{
    // Stretched ragdolls (plans/optimization_mt/21-physics-step.md, 2026-10-15). Runs on the frame step after
    // ReinitMerged() and SleepCorpses() (Disable() needs the island unmerged), over the ragdolls that were active in this
    // substep's collide phase.
    const u32 step = static_cast<u32>(m_steps_num);
    const u32 now = Device.dwTimeGlobal;

    // Watchdog: a ragdoll whose joints stay pulled apart (anchor gap > fix_dist on fix_hits checks in a row) is put
    // back together around its root element and stopped. An explosion stretches a ragdoll for a few substeps only
    // (the joint ERP pulls it back); a ragdoll wedged in the level (a body on the far side of a thin mesh, see
    // CollideStatic) stays torn and at the velocity cap for good. The check walks the joints: every 4th substep per
    // shell, every substep while an element is at the cap. fix_max_repairs repairs within fix_window_ms -> sleep.
    constexpr float fix_dist = 0.5f;
    constexpr u8 fix_hits = 10;
    constexpr u8 fix_max_repairs = 3;
    constexpr u32 fix_window_ms = 5000;
    const float cap = 0.95f * default_l_limit;
    const float cap_sq = cap * cap;

    // physics/corpse_near/awake_old: the active ragdolls older than ph_corpse_sleep_ms (0 = the corpse sleep is off).
    const u32 min_age_ms = static_cast<u32>(ph_console::ph_corpse_sleep_ms);
    u32 awake_old = 0;

    for (CPHObject* obj : m_corpses_active)
    {
        CPHShell* shell = static_cast<CPHShell*>(obj); // cbClassRagDoll is only ever set on a CPHShell
        if (shell->m_force_slept)
            continue; // SleepCorpses() has just put it to sleep
        if (!shell->is_active())
            continue;
        const bool at_cap = shell->get_MaxElementLinearVelSq() >= cap_sq;
        if (at_cap)
            PERF_INC(ph_corpse_stretch_vel_cap);
        if (at_cap || ((step + static_cast<u32>(reinterpret_cast<size_t>(shell) >> 6)) & 3u) == 0)
        {
            if (shell->get_MaxJointStretchSq() > fix_dist * fix_dist)
            {
                if (shell->m_stretch_hits == 0)
                    PERF_INC(ph_corpse_stretch_detected);
                if (++shell->m_stretch_hits >= fix_hits)
                {
                    shell->m_stretch_hits = 0;
                    if (shell->m_stretch_repairs == 0 || now - shell->m_stretch_repair_since_ms > fix_window_ms)
                    {
                        shell->m_stretch_repairs = 0;
                        shell->m_stretch_repair_since_ms = now;
                    }
                    shell->RepairJointStretch();
                    shell->spatial_move();
                    PERF_INC(ph_corpse_stretch_repaired);
                    if (++shell->m_stretch_repairs >= fix_max_repairs)
                    {
                        // Keeps tearing (wedged for good): stop simulating it, in the repaired pose.
                        shell->m_stretch_repairs = 0;
                        shell->Disable();
                        shell->m_force_slept = true;
                        PERF_INC(ph_corpse_stretch_gave_up);
                        continue;
                    }
                }
            }
            else
                shell->m_stretch_hits = 0;
        }

        if (min_age_ms != 0 && now - shell->m_ragdoll_since_ms >= min_age_ms)
            ++awake_old;
    }
    m_corpses_awake_old = awake_old;
    m_corpses_active.clear();
}

u32 CPHWorld::CalcNumSteps(u32 dTime)
{
    if (dTime < m_frame_time * 1000)
        return 0;
    u32 res = iCeil((float(dTime) - m_frame_time * 1000) / (fixed_step * 1000));
    //	if (dTime < fixed_step*1000) return 0;
    //	u32 res = iFloor((float(dTime) / 1000 / fixed_step)+0.5f);
    return res;
};

void CPHWorld::FrameStep(dReal step)
{
    if (IsFreezed())
        return;

    VERIFY(_valid(step));
    step *= phTimefactor;
    // compute contact joints and forces

    // step+=astep;

    // const  dReal k_p=24000000.f;//550000.f;///1000000.f;
    // const dReal k_d=400000.f;
    u32 it_number;
    float frame_time = m_frame_time;
    frame_time += step;
// m_frame_sum+=step;
#ifdef DEBUG
    if (debug_output().ph_dbg_draw_mask().test(phDbgDrawObjectStatistics))
    {
        static float dbg_iterations = 0.f;
        dbg_iterations = dbg_iterations * 0.9f + step / fixed_step * 0.1f;
        b_processing = true;
        debug_output().DBG_OutText("phys steps per frame %2.1f", dbg_iterations);
        b_processing = false;
    }
#endif
    if (!(frame_time < fixed_step))
    {
        it_number = iFloor(frame_time / fixed_step);
        frame_time -= it_number * fixed_step;
        // Anti death-spiral: frame_time already drained the full backlog above, so capping it_number
        // here DISCARDS the excess simulated time (physics runs slightly slow under extreme load instead
        // of spiraling: slow frame -> more substeps -> slower frame). 0 = uncapped (legacy) for A/B.
        if (ph_console::ph_max_substeps > 0 && it_number > u32(ph_console::ph_max_substeps))
        {
            // it_number before the clamp is otherwise lost: ph_substeps below reports only what actually ran,
            // so without this there is no way to tell a 1-step clamp from a 50-step death-spiral clamp.
            PERF_ADD(ph_substeps_discarded, it_number - u32(ph_console::ph_max_substeps));
            it_number = u32(ph_console::ph_max_substeps);
            PERF_INC(ph_substeps_clipped);
        }
        PERF_ADD(ph_substeps, it_number);
        m_previous_frame_time = m_frame_time;
        m_frame_time = frame_time;
        b_frame_mark = !b_frame_mark;
    }
    else
    {
        m_frame_time = frame_time;
        return;
    }
// for(UINT i=0;i<(m_reduce_delay+1);++i)
#ifdef DEBUG
    debug_output().DBG_DrawFrameStart();
    debug_output().DBG_DrawStatBeforeFrameStep();
#endif
    b_processing = true;
    // m_step_thread_id / m_step_running are owned by KickPhysicsOverlap()/WaitPhysicsStep() on the main
    // thread (they span the whole Kick..Wait window, not just this function).

    start_time = Device.dwTimeGlobal; // - u32(m_frame_time*1000);
    if (ph_console::g_bDebugDumpPhysicsStep && it_number > 20)
        Msg("!!! TOO MANY PHYSICS STEPS PER FRAME = %d !!!", it_number);
    for (u32 i = 0; i < it_number; ++i)
    {
        if (i == 0 && xray::perf::g_perf_metrics_active)
        {
            u32 n_actor = 0, n_ai = 0, n_ragdoll = 0, n_vehicle = 0, n_item = 0, n_static = 0, n_other = 0;
            for (PH_OBJECT_I it = m_objects.begin(); it != m_objects.end(); ++it)
            {
                CPHObject* obj = *it;
                const CPHObject::ECastType tp = obj->CastType();
                if (tp == CPHObject::tpCharacter)
                {
                    CPHCharacter* ch = static_cast<CPHCharacter*>(obj);
                    if (ch->CastActorCharacter())
                        ++n_actor;
                    else if (ch->CastAICharacter())
                        ++n_ai;
                    else
                        ++n_other;
                }
                else if (CPHCollideValidator::IsRagDollObject(*obj))
                    ++n_ragdoll;
                else if (tp == CPHObject::tpStaticShell)
                    ++n_static;
                else if (tp == CPHObject::tpShell)
                {
                    IPhysicsShellHolder* holder = static_cast<CPHShell*>(obj)->PhysicsRefObject();
                    IGameObject* go = holder ? holder->IObject() : nullptr;
                    if (go && go->cast_holder_custom())
                        ++n_vehicle;
                    else if (holder && holder->IsInventoryItem())
                        ++n_item;
                    else
                        ++n_other;
                }
                else
                    ++n_other;
            }
            PERF_ADD(ph_obj_actor, n_actor);
            PERF_ADD(ph_obj_ai, n_ai);
            PERF_ADD(ph_obj_ragdoll, n_ragdoll);
            PERF_ADD(ph_obj_vehicle, n_vehicle);
            PERF_ADD(ph_obj_item, n_item);
            PERF_ADD(ph_obj_static, n_static);
            PERF_ADD(ph_obj_other, n_other);
            xray::perf::SetGauge(xray::perf::Metric::ph_update_objects, m_update_objects.count());
            xray::perf::SetGauge(xray::perf::Metric::ph_recently_disabled, m_recently_disabled_objects.count());
            xray::perf::SetGauge(xray::perf::Metric::ph_frozen, m_freezed_objects.count());
            m_frame_island_max_nb = 0;
            m_frame_island_max_nj = 0;
        }
        {
            PERF_SCOPE(ph_step_substep); // Ф0: avg = cost of one substep, independent of the frame length
            Step();
        }
        if (i == 0 && xray::perf::g_perf_metrics_active)
            xray::perf::SetGauge(xray::perf::Metric::ph_island_batch, static_cast<s64>(m_island_solve_batch.size()));
    }
    if (xray::perf::g_perf_metrics_active)
    {
        xray::perf::SetGauge(xray::perf::Metric::ph_island_max_nb, static_cast<s64>(m_frame_island_max_nb));
        xray::perf::SetGauge(xray::perf::Metric::ph_island_max_nj, static_cast<s64>(m_frame_island_max_nj));
        xray::perf::SetGauge(xray::perf::Metric::ph_corpse_near_awake_old, static_cast<s64>(m_corpses_awake_old));
    }
    b_processing = false;
#ifdef DEBUG
    debug_output().DBG_DrawStatAfterFrameStep();
#endif
}

void CPHWorld::AddObject(CPHObject* object)
{
    m_objects.push_back(object);
    // xr_list <CPHObject*> ::iterator i= m_objects.end();
    // return (--m_objects.end());
};
void CPHWorld::AddRecentlyDisabled(CPHObject* object) { m_recently_disabled_objects.push_back(object); }
void CPHWorld::RemoveFromRecentlyDisabled(PH_OBJECT_I i) { m_recently_disabled_objects.erase(i); }
void CPHWorld::AddUpdateObject(CPHUpdateObject* object)
{
    //.	if(object->IsFreezed())m_freezed_update_objects.erase(i);
    m_update_objects.push_back(object);
}

void CPHWorld::RemoveUpdateObject(CPHUpdateObject* object)
{
    for (PH_UPDATE_OBJECT_I it = m_update_objects.begin(), e = m_update_objects.end(); it != e; ++it)
    {
        if (*it == object)
        {
            m_update_objects.erase(it);
            return;
        }
    }
}
void CPHWorld::RemoveObject(PH_OBJECT_I i) { m_objects.erase((i)); };
void CPHWorld::AddFreezedObject(CPHObject* obj) { m_freezed_objects.push_back(obj); }
void CPHWorld::RemoveFreezedObject(PH_OBJECT_I i) { m_freezed_objects.erase(i); }
void CPHWorld::Freeze()
{
    R_ASSERT2(!b_world_freezed, "already freezed!!!");
    m_freezed_objects.move_items(m_objects);

    PH_OBJECT_I iter = m_freezed_objects.begin(), e = m_freezed_objects.end();

    for (; e != iter; ++iter)
        (*iter)->FreezeContent();

    m_freezed_update_objects.move_items(m_update_objects);

    b_world_freezed = true;
}
void CPHWorld::UnFreeze()
{
    R_ASSERT2(b_world_freezed, "is not freezed!!!");
    PH_OBJECT_I iter = m_freezed_objects.begin(), e = m_freezed_objects.end();
    for (; e != iter; ++iter)
        (*iter)->UnFreezeContent();

    m_objects.move_items(m_freezed_objects);

    m_update_objects.move_items(m_freezed_update_objects);
    b_world_freezed = false;
}
bool CPHWorld::IsFreezed() { return b_world_freezed; }
void CPHWorld::CutVelocity(float l_limit, float a_limit)
{
    PH_OBJECT_I i_object;
    for (i_object = m_objects.begin(); m_objects.end() != i_object;)
    {
        CPHObject* obj = (*i_object);
        obj->CutVelocity(l_limit, a_limit);
        ++i_object;
    }
}
void CPHWorld::NetRelcase(CPhysicsShell* s)
{
    CPHReqComparerHasShell c(s);
    m_commander->remove_calls_threadsafety(&c);
    m_script_commander->remove_calls_threadsafety(&c);

    PH_UPDATE_OBJECT_I i_update_object;
    for (i_update_object = m_update_objects.begin(); m_update_objects.end() != i_update_object;)
    {
        CPHUpdateObject* obj = (*i_update_object);
        ++i_update_object;
        obj->NetRelcase(s);
        // obj->PhTune(fixed_step);
    }
}

void CPHWorld::AddCall(CPHCondition* c,CPHAction* a)
{
    // GAME_RENDER_OVERLAP_PLAN Phase 3: this is the sole Lua entry point (physics_world():add_call(),
    // PHWorldScript.cpp) reaching m_commander, which is drained from inside Step() on CPHWorld's
    // dedicated physics thread - a lua_State must never be touched from there. Lua-wrapping calls go to
    // m_script_commander instead, drained on the main thread after the physics join (once per frame that
    // stepped, rather than once per substep as before - same as level.add_call granularity).
    if (c->touches_script() || a->touches_script())
    {
        m_script_commander->add_call_threadsafety(c, a);
        return;
    }
    m_commander->add_call_threadsafety(c, a);
}

u16 CPHWorld::ObjectsNumber() { return m_objects.count(); }
u16 CPHWorld::UpdateObjectsNumber() { return m_update_objects.count(); }
void CPHWorld::GetState(V_PH_WORLD_STATE& state)
{
    state.clear();
    PH_OBJECT_I i_object;
    for (i_object = m_objects.begin(); m_objects.end() != i_object;)
    {
        CPHObject* obj = (*i_object);
        const u16 els = obj->get_elements_number();
        for (u16 i = 0; els > i; ++i)
        {
            std::pair<CPHSynchronize*, SPHNetState> s;
            s.first = obj->get_element_sync(i);
            s.first->get_State(s.second);
            state.push_back(s);
        }
        ++i_object;
    }
}

void CPHWorld::StepNumIterations(int num_it) { dWorldSetQuickStepNumIterations(NULL, num_it); }
