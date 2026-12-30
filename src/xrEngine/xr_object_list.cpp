#include "stdafx.h"
#include "IGame_Level.h"
#include "IGame_Persistent.h"

#include "xrSheduler.h"
#include "xr_object_list.h"

#include "xr_object.h"
#include "xrCore/net_utils.h"

#include "CustomHUD.h"
#include "GameFont.h"
#include "PerformanceAlert.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"

#include "xrCommon/xr_unordered_map.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <typeinfo>

#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
#include <xmmintrin.h>
#endif

#include <xrCore/Threading/ParallelFor.hpp>
#include <xrCore/Threading/TaskManager.hpp>

// 32-frame-spikes.md, see xr_object.h
ENGINE_API u32 ol_relcase_noop_skipped = 0;
// 37-destroy-relcase-smooth.md, see xr_object.h
ENGINE_API u32 ol_relcase_noop_script_skipped = 0;

namespace
{
// R2: the pointer hash bits of the relcase batch (RelcaseBatch::ptr_bits); set for a batch and cleared right after it
u64 s_relcase_ptr_bits[RelcaseBatch::kPtrBits / 64] = {};

#if XR_PERF_METRICS
// 39-ucl-stalker-spike.md: was the main thread computing or standing still in a long UpdateCL? A batch of the UpdateCL
// loop (ol_Batch256, up to 256 objects) is timed twice: by the wall clock (Ticks) and by the CPU time of the main
// thread (ThreadCpuTicks: QueryThreadCycleTime, the same TSC units). wall - cpu = the time main was off the CPU inside
// the batch: preempted by the OS, suspended by an attached debugger (any debug event of any thread stops the whole
// process), a hard page fault, a kernel wait. It goes to objects/update/offcpu (calls = batches).
// An UpdateCL longer than kUclStallMs, or a batch off the CPU that long, gives one log line and the same Tracy message
// on the main thread (at the end of the batch):
//   ! [ucl-stall] ucl=<the longest UpdateCL of the batch>ms obj=... sect=... id=... cls=... | batch [b,e)/n
//     wall=..ms cpu=..ms offcpu=..ms frame=N
// offcpu ~ ucl: main was not running (Tracy context switches, a run without the debugger); cpu ~ wall: the object
// computed that long (its subzones in Tracy say where). Cost: two ThreadCpuTicks per batch (~9 batches a frame in a
// fight), a compare per object; only with perf_metrics on.
constexpr double kUclStallMs = 20.0;
constexpr u32 kUclStallLinesPerWindow = 10; // per 5 s, the rest is counted and named in the next printed line

struct UclStallState
{
    u64 limit_ticks{0}; // kUclStallMs in Ticks() inside a timed batch, 0 outside (SingleUpdate does not look then)
    u64 top_ticks{0}; // the longest UpdateCL of the batch that passed the limit
    string512 top{}; // its object (name, section, ID, class), written only when the limit is passed
    u32 window_start_ms{0};
    u32 window_lines{0};
    u32 window_dropped{0};
};
UclStallState s_ucl_stall; // main thread only (SingleUpdate, dispatch_singleupdate_workload)

void NoteUclStall(const IGameObject* O, u64 ucl_ticks) noexcept
{
    if (!s_ucl_stall.limit_ticks || ucl_ticks < s_ucl_stall.limit_ticks || ucl_ticks <= s_ucl_stall.top_ticks)
        return;
    s_ucl_stall.top_ticks = ucl_ticks;
    xray::perf::DescribeSpikeObject<IGameObject>(O, s_ucl_stall.top, sizeof(s_ucl_stall.top));
}

class UclStallBatch
{
    u64 m_t0{0};
    u64 m_cpu0{0};
    u32 m_begin;
    u32 m_end;
    u32 m_total;
    bool m_active;

public:
    UclStallBatch(u32 begin, u32 end, u32 total) noexcept
        : m_begin(begin), m_end(end), m_total(total), m_active(xray::perf::g_perf_metrics_active)
    {
        if (!m_active)
            return;
        const double ms_per_gtick = xray::perf::TicksToMilliseconds(1000000000ull); // ms in 1e9 ticks
        s_ucl_stall.limit_ticks = ms_per_gtick > 0.0 ? u64(kUclStallMs * 1e9 / ms_per_gtick) : 0;
        s_ucl_stall.top_ticks = 0;
        s_ucl_stall.top[0] = 0;
        m_cpu0 = xray::perf::ThreadCpuTicks();
        m_t0 = xray::perf::Ticks();
    }

    ~UclStallBatch() noexcept
    {
        if (!m_active)
            return;
        const u64 wall = xray::perf::Ticks() - m_t0;
        const u64 cpu1 = xray::perf::ThreadCpuTicks();
        const u64 cpu = cpu1 > m_cpu0 ? cpu1 - m_cpu0 : 0;
        // no thread CPU time on this platform (ThreadCpuTicks 0): nothing to tell
        const u64 offcpu = cpu1 && wall > cpu ? wall - cpu : 0;
        xray::perf::AddTimeSlow(xray::perf::Metric::ol_upd_offcpu, offcpu);
        const u64 limit = s_ucl_stall.limit_ticks;
        s_ucl_stall.limit_ticks = 0;
        if (!limit || (s_ucl_stall.top_ticks < limit && offcpu < limit))
            return;

        const u32 now_ms = CPU::GetTicks();
        if (now_ms - s_ucl_stall.window_start_ms >= 5000)
        {
            s_ucl_stall.window_start_ms = now_ms;
            s_ucl_stall.window_lines = 0;
        }
        if (++s_ucl_stall.window_lines > kUclStallLinesPerWindow)
        {
            ++s_ucl_stall.window_dropped;
            return;
        }
        string32 dropped{};
        if (s_ucl_stall.window_dropped)
        {
            xr_sprintf(dropped, " (+%u not logged)", s_ucl_stall.window_dropped);
            s_ucl_stall.window_dropped = 0;
        }
        string32 ucl{};
        if (s_ucl_stall.top_ticks)
            xr_sprintf(ucl, "%.1fms", xray::perf::TicksToMilliseconds(s_ucl_stall.top_ticks));
        else
            xr_strcpy(ucl, "-");
        string1024 line;
        xr_sprintf(line, "! [ucl-stall] ucl=%s %s | batch [%u,%u)/%u wall=%.1fms cpu=%.1fms offcpu=%.1fms frame=%u%s",
            ucl, s_ucl_stall.top[0] ? s_ucl_stall.top : "obj=-", m_begin, m_end, m_total,
            xray::perf::TicksToMilliseconds(wall), xray::perf::TicksToMilliseconds(cpu),
            xray::perf::TicksToMilliseconds(offcpu), Device.dwFrame, dropped);
        Msg("%s", line);
        TracyMessage(line, xr_strlen(line));
    }

    UclStallBatch(const UclStallBatch&) = delete;
    UclStallBatch& operator=(const UclStallBatch&) = delete;
};
#endif

// 28-plan.md S1/S4 (-ucl_workers): the UpdateCL dispatcher. On by default since the final review: the walk over the workload
// is the serial one unless the worker half passes its gates; -ucl_workers 0 restores the old serial path exactly,
// -ucl_workers_verify adds the order/invariant checks and logs the counters.
// S4: the per-position worker kind is decided in the already parallel PreUpdateCL pass (IGameObject::UclWorkerClassify,
// read-only). A tile task of pipeline_chunk positions runs the worker half - the whole UpdateCL of the object in place
// (IGameObject::UclWorkerUpdate) with a thread-local UclWorkerScope that turns the owner-only effects into events in the
// per-position slots. The drain walks the positions in order: a worker position applies its events at its own position
// (the order of the serial walk), every other position is the serial SingleUpdate.
enum UclKind : u8
{
    ucl_owner = 0, // the whole UpdateCL is the owner's (SingleUpdate in the drain)
    ucl_worker = 1, // the whole UpdateCL ran on a task worker in the phase; its events are applied in the drain
};

// The experimental keys of the 13-28 experiments that own the same stalker state (job/equipment, animation frames, world
// intents, compute/gate/due LOD, pseq/oh/ff batches): the worker path stays off then, every position is the owner's.
bool ucl_worker_path_blocked()
{
    static const bool blocked = []()
    {
        pcstr p = Core.Params;
        if (!p)
            return false;
        for (pcstr k : { "-stalker_job", "-wcb_anim", "-npc_world_intents", "-ucl_compute", "-ucl_gate", "-ucl_due",
                 "-pseq", "-oh_", "-ff_", "-skeleton_ray_batch" })
        {
            if (strstr(p, k))
                return true;
        }
        return false;
    }();
    return blocked;
}

struct UclWorkersFlags
{
    bool enabled{true}; // on by default; -ucl_workers 0 restores the old serial path
    bool verify{}; // -ucl_workers_verify
    bool worker_path{}; // enabled, no blocking experimental key: the worker half of the tiles is on
};

const UclWorkersFlags& ucl_workers_flags()
{
    static const UclWorkersFlags flags = []() -> UclWorkersFlags
    {
        UclWorkersFlags f;
        pcstr params = Core.Params;
        if (!params)
            return f;
        for (pcstr p = strstr(params, "-ucl_workers"); p; p = strstr(p + 1, "-ucl_workers"))
        {
            pcstr after = p + xr_strlen("-ucl_workers");
            if (*after == ' ' || *after == '\t')
            {
                while (*after == ' ' || *after == '\t')
                    ++after;
                f.enabled = *after == '1';
            }
            else if (0 == strncmp(after, "_verify", 7))
            {
                pcstr v = after + 7;
                while (*v == ' ' || *v == '\t')
                    ++v;
                f.verify = *v != '0';
            }
        }
        f.worker_path = f.enabled && !ucl_worker_path_blocked();
        return f;
    }();
    return flags;
}


} // namespace
// The thread-local worker scope of the tile task (28-plan.md S4): set around IGameObject::UclWorkerUpdate of one object.
namespace
{
thread_local UclWorkerScope* tl_ucl_worker_scope = nullptr;
}

// 28-plan.md S5 fixes: the scope is restored by the destructor, so an exception thrown out of UclWorkerUpdate (a
// xrDebug::Fatal, a script callback) can not leave the freed scope of a tile object installed on the thread
struct UclScopeGuard
{
    UclWorkerScope* prev;
    explicit UclScopeGuard(UclWorkerScope* s) noexcept : prev(tl_ucl_worker_scope) { tl_ucl_worker_scope = s; }
    ~UclScopeGuard() { tl_ucl_worker_scope = prev; }
    UclScopeGuard(const UclScopeGuard&) = delete;
    UclScopeGuard& operator=(const UclScopeGuard&) = delete;
};

// 28-plan.md final fix (S5): the worker half of UpdateCL must not enter TaskManager::Wait - a nested Wait would run the
// other tiles of the phase reentrantly on main (the own queue) or steal foreign work on a worker. TaskManager::Wait and
// WaitOwnQueue check the thread mark of the guard and fail loudly.
struct UclWorkerHalfGuard
{
    UclWorkerHalfGuard() noexcept { TaskManager::EnterUclWorkerHalf(); }
    ~UclWorkerHalfGuard() { TaskManager::LeaveUclWorkerHalf(); }
    UclWorkerHalfGuard(const UclWorkerHalfGuard&) = delete;
    UclWorkerHalfGuard& operator=(const UclWorkerHalfGuard&) = delete;
};

ENGINE_API UclWorkerScope* ucl_worker_scope() { return tl_ucl_worker_scope; }

ENGINE_API bool ucl_worker_event(u8 kind, float x, float y, float z, float f)
{
    UclWorkerScope* const s = tl_ucl_worker_scope;
    if (!s)
        return false;
    if (s->count >= s->max_count)
    {
        // S5 fixes: a lost event is never silent - the scope counts it, the tile moves the count into the dispatcher
        // state, main reports the object in the log after the join and verify counts it as an error
        ++s->overflow;
        return false;
    }
    UclWorkerEvent& e = s->events[s->count++];
    e.kind = kind;
    e.x = x;
    e.y = y;
    e.z = z;
    e.f = f;
    return true;
}

ENGINE_API CRandom& ucl_worker_random()
{
    UclWorkerScope* const s = tl_ucl_worker_scope;
    return s ? s->rng : ::Random;
}

namespace
{
// 28-plan.md S5 fixes: the worker safety net of the movement gate (CMovementManager::ucl_worker_forced_kinematic /
// move_along_path_body). A running count, reported by the dispatcher on main and by verify; 0 on the normal path
std::atomic<u32> s_ucl_kick{0};
u32 s_ucl_kick_reported = 0;
} // namespace

ENGINE_API void ucl_worker_note_kick()
{
    s_ucl_kick.fetch_add(1, std::memory_order_relaxed);
}

namespace
{

// One workload position of the phase plan: its position, the kind of the root and the flag of the child, order
// independent (XOR) so the tile tasks may add it in any order. The drain counts the same records in the position
// order - -ucl_workers_verify compares the two. The child flag is the one after the tile (a child whose own gate said
// no in the tile clears it there, before this record is taken: see UclTileTask).
IC u64 ucl_record(u32 pos, u8 kind, u8 child) noexcept
{
    return (u64(pos + 1) * 0x9E3779B97F4A7C15ull) ^ (u64(kind) << 56) ^ (u64(child) << 48);
}

constexpr u32 ucl_event_fallback = 0x80000000u; // event_counts[pos]: the tile gate said no before any write -> serial path

struct UclPhaseState
{
    std::atomic<u64> planned{0}; // verify: XOR of the records of all positions, by the tile tasks
    std::atomic<u32> tiles_done{0}; // verify: tiles the tasks ran
    std::atomic<u32> updated{0}; // worker objects that ran (added to stats.Updated after the join)
    std::atomic<u32> fallback{0}; // tile candidates whose gate said no (owner in the drain)
    std::atomic<u32> events{0}; // events recorded by the worker tasks
    std::atomic<u32> overflow{0}; // event slot overflows (verify: an error)
    u32 tiles{};
    bool verify{};
};

// One tile of the phase: the positions [tile * chunk, min(n, + chunk)). A ucl_worker position runs the whole UpdateCL of
// its object in place on this worker with its own scope (the event slots of the position) and marks it updated
// The root object of a workload position (the position's object when it has no parent).
IC IGameObject* ucl_root_of(IGameObject* O) noexcept
{
    return O->H_Parent() ? O->H_Root() : O;
}

// (SetUpdateFrame) so a child's SingleUpdate recursion in the drain never runs the parent a second time.
struct UclTileTask
{
    IGameObject** b;
    const u8* kind;
    u8* child_kind; // S5: the position's own object is a child of a worker root and runs its own UpdateCL here
    UclPhaseState* state;
    UclWorkerEvent* events;
    u32* event_counts;
    u32* child_counts;
    u32* overflow_counts; // S5 fixes: per position and slot set, the events lost to a full slot set (0 normally)
    u32* scope_frames; // verify: UclWorkerScope::frame of the slot set of a position
    u16* scope_ids; // verify: UclWorkerScope::id of the slot set of a position (the object of the drain check)
    u32 n;
    u32 chunk;

    void operator()(u32 tile) const
    {
        ZoneScopedN("ol_UclTile");
        const u32 first = tile * chunk;
        const u32 last = std::min(first + chunk, n);
        u64 planned = 0;
        u32 updated = 0;
        for (u32 pos = first; pos < last; ++pos)
        {
            const u8 k = kind[pos];
            const bool child_w = child_kind && child_kind[pos];
            if (k == ucl_worker || child_w)
            {
                // the two scopes of a position: the root's events first, then the child's (its own slot set)
                UclWorkerEvent* const slot_events = events + size_t(pos) * ucl_worker_event_slots * 2;
                if (k == ucl_worker)
                {
                    IGameObject* const O = b[pos];
                    IGameObject* const root = ucl_root_of(O); // the root's UpdateCL runs here, at the earliest position of its subtree
                    UclWorkerScope scope;
                    scope.events = slot_events;
                    scope.count = 0;
                    scope.max_count = ucl_worker_event_slots;
                    scope.frame = Device.dwFrame;
                    scope.id = root->ID();
                    scope.overflow = 0;
                    // The object's own generator for the frame (the shared ::Random stays main's)
                    scope.rng.seed(s32((Device.dwFrame * 2654435761u) ^ (u32(root->ID()) * 40503u)));
                    bool done;
                    {
                        const UclScopeGuard guard(&scope); // RAII: the thread scope is restored even on an exception
                        const UclWorkerHalfGuard half; // final fix: TaskManager::Wait from the worker half is caught
                        done = root->UclWorkerUpdate();
                    }
                    if (done)
                    {
                        root->SetUpdateFrame(Device.dwFrame);
                        event_counts[pos] = scope.count;
                        overflow_counts[pos * 2] = scope.overflow;
                        state->events.fetch_add(scope.count, std::memory_order_relaxed);
                        state->overflow.fetch_add(scope.overflow, std::memory_order_relaxed);
                        if (state->verify)
                        {
                            scope_frames[pos * 2] = scope.frame;
                            scope_ids[pos * 2] = scope.id;
                        }
                        ++updated;
                    }
                    else
                    {
                        // the gate said no before any write: the drain runs the serial SingleUpdate for this position
                        event_counts[pos] = ucl_event_fallback;
                        state->fallback.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                if (child_w)
                {
                    // 28-plan.md S5: the child object of the worker root at this position runs its own UpdateCL here, in its
                    // own position order, with its own scope (the second event slot set)
                    IGameObject* const C = b[pos];
                    UclWorkerScope scope;
                    scope.events = slot_events + ucl_worker_event_slots;
                    scope.count = 0;
                    scope.max_count = ucl_worker_event_slots;
                    scope.frame = Device.dwFrame;
                    scope.id = C->ID();
                    scope.overflow = 0;
                    scope.rng.seed(s32((Device.dwFrame * 2654435761u) ^ (u32(C->ID()) * 40503u)));
                    bool done;
                    {
                        const UclScopeGuard guard(&scope);
                        const UclWorkerHalfGuard half; // final fix: TaskManager::Wait from the worker half is caught
                        done = C->UclWorkerUpdate();
                    }
                    if (done)
                    {
                        C->SetUpdateFrame(Device.dwFrame);
                        child_counts[pos] = scope.count;
                        overflow_counts[pos * 2 + 1] = scope.overflow;
                        state->events.fetch_add(scope.count, std::memory_order_relaxed);
                        state->overflow.fetch_add(scope.overflow, std::memory_order_relaxed);
                        if (state->verify)
                        {
                            scope_frames[pos * 2 + 1] = scope.frame;
                            scope_ids[pos * 2 + 1] = scope.id;
                        }
                        ++updated;
                    }
                    else
                    {
                        // the tile gate said no before any write (the child ran earlier in another tile): the drain runs
                        // the serial SingleUpdate for this position, the flag is cleared for the drain and the plan hash
                        child_counts[pos] = ucl_event_fallback;
                        child_kind[pos] = 0;
                        state->fallback.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            // S5 fixes: the record after the position (the child flag a failed child gate cleared in this tile is in
            // the hash the drain will count)
            if (state->verify)
                planned ^= ucl_record(pos, k, child_kind ? child_kind[pos] : 0);
        }
        state->updated.fetch_add(updated, std::memory_order_relaxed);
        if (state->verify)
        {
            state->planned.fetch_xor(planned, std::memory_order_relaxed);
            state->tiles_done.fetch_add(1, std::memory_order_relaxed);
        }
    }
};

// 28-plan.md S1/S4/S5 fixes (-ucl_workers_verify): the order and worker checks of the phase against the drain, printed
// every 128 frames: the plan hash (positions, kinds and child flags of the tile tasks against the drained positions),
// the tile count, the hook batches, the worker objects/fallbacks, the events by kind, the failed post-checks of the
// worker objects (every worker position, also the ones with no event at all), the bad events, the slot overflows, the
// stats.Updated accounting and the movement safety net (kick). Every mismatch is a failure: besides the accumulated
// counters it prints a "! [ucl_verify] FAIL" line (the first 8 of a session). The stats.Updated accounting is a
// consistency check only (final fix): `updated` is the delta of stats.Updated over the walk, `updated_accounted` is
// the workers the tiles counted plus the increments of the serial drain measured on the same counter - both sides
// come from the same increments, so it does not catch a lost or a doubled UpdateCL by itself (the plan hash and the
// per-position check_worker: UclWorkerCheckState, GetUpdateFrame, scope frame/id cover those); it catches a change of
// stats.Updated outside the drain's serial_update
struct UclVerifyStat
{
    u32 frames{};
    u64 tiles{};
    u64 positions{};
    u32 bad_tiles{};
    u32 bad_hash{};
    u32 bad_hooks{};
    u32 bad_state{};
    u32 bad_event{};
    u32 bad_overflow{};
    u32 bad_updated{};
    u32 bad_kick{};
    u32 fail_lines{};
    u64 worker{};
    u64 fallback{};
    u64 events{};
    u64 event_overflow{};
    u64 event_bad{};
    u64 state_bad{};
    u64 kick{};
    u64 updated{};
    u64 event_kind[ucl_event_count]{};
};
UclVerifyStat s_ucl_verify;

void ucl_verify_report(u64 planned, u64 drained, u32 objects, u32 tiles, u32 tiles_done, u32 positions, u32 batches,
    u32 batches_expected, u32 worker, u32 fallback, u32 events, u32 overflow, u32 state_bad, u32 event_bad, u32 kick,
    u32 updated, u32 updated_accounted) noexcept
{
    UclVerifyStat& v = s_ucl_verify;
    ++v.frames;
    v.tiles += tiles;
    v.positions += positions;
    v.worker += worker;
    v.fallback += fallback;
    v.events += events;
    v.event_overflow += overflow;
    v.state_bad += state_bad;
    v.event_bad += event_bad;
    v.kick += kick;
    v.updated += updated;
    const bool tiles_bad = tiles_done != tiles || !tiles;
    const bool hash_bad = planned != drained || positions != objects;
    const bool hooks_bad = batches != batches_expected;
    const bool updated_bad = updated != updated_accounted;
    if (tiles_bad)
        ++v.bad_tiles;
    if (hash_bad)
        ++v.bad_hash;
    if (hooks_bad)
        ++v.bad_hooks;
    if (state_bad)
        ++v.bad_state;
    if (event_bad)
        ++v.bad_event;
    if (overflow)
        ++v.bad_overflow;
    if (kick)
        ++v.bad_kick;
    if (updated_bad)
        ++v.bad_updated;
    if ((tiles_bad || hash_bad || hooks_bad || updated_bad || state_bad || event_bad || overflow || kick) &&
        ++v.fail_lines <= 8)
    {
        Msg("! [ucl_verify] FAIL frame=%u objects=%u tiles_done=%u/%u planned=%016llx drained=%016llx positions=%u "
            "batches=%u/%u state_bad=%u event_bad=%u overflow=%u kick=%u updated=%u/%u",
            Device.dwFrame, objects, tiles_done, tiles, static_cast<unsigned long long>(planned),
            static_cast<unsigned long long>(drained), positions, batches, batches_expected, state_bad, event_bad,
            overflow, kick, updated, updated_accounted);
    }
    if (v.frames % 128 != 0)
        return;
    Msg("* [ucl_verify] frames=%u objects=%u tiles=%llu positions=%llu tiles_done_mismatch=%u hash_mismatch=%u "
        "hooks_batches_mismatch=%u state_bad_mismatch=%u event_bad_mismatch=%u overflow_mismatch=%u "
        "updated_mismatch=%u kick_mismatch=%u worker=%llu fallback=%llu events=%llu event_overflow=%llu event_bad=%llu "
        "state_bad=%llu kick=%llu ev_handler=%llu ev_sound=%llu ev_danger=%llu ev_spatial=%llu ev_set_pos=%llu "
        "ev_disable=%llu ev_char_vel=%llu ev_step=%llu planned=%016llx drained=%016llx",
        v.frames, objects, v.tiles, v.positions, v.bad_tiles, v.bad_hash, v.bad_hooks, v.bad_state, v.bad_event,
        v.bad_overflow, v.bad_updated, v.bad_kick, v.worker, v.fallback, v.events, v.event_overflow, v.event_bad,
        v.state_bad, v.kick, v.event_kind[ucl_event_object_handler], v.event_kind[ucl_event_sound_player],
        v.event_kind[ucl_event_danger_sound], v.event_kind[ucl_event_spatial_move], v.event_kind[ucl_event_set_position],
        v.event_kind[ucl_event_disable_character], v.event_kind[ucl_event_character_velocity], v.event_kind[ucl_event_step],
        static_cast<unsigned long long>(planned), static_cast<unsigned long long>(drained));
}

// 28-plan.md S4 (-ucl_workers 1): the classification of one workload position, inside the already parallel PreUpdateCL
// pass (no extra pass, nothing on main for the gate itself). The root of the position (the position itself when it has
// no parent - a stalker; its H_Root() for a weapon/item child) is the object whose UpdateCL runs in the serial walk:
// SingleUpdate(child) recurses into the parent chain. The root's UpdateCL runs at the earliest position of its subtree
// (root_min, an epoch-packed min over the positions of the parallel pass): the gate candidate is written in kind[pos]
// and the dispatcher resolves the anchors after the pass.
std::atomic<u64> s_ucl_root_min[65536];

IC void ucl_classify(u32 pos, IGameObject* O, u8* kind, u8* child_kind) noexcept
{
    if (child_kind)
        child_kind[pos] = 0;
    if (!ucl_workers_flags().worker_path)
    {
        kind[pos] = ucl_owner;
        return;
    }
    IGameObject* const root = O->H_Parent() ? O->H_Root() : O;
    const bool ok = root->UclWorkerClassify();
    kind[pos] = ok ? 1 : 0;
    // 28-plan.md S5: a direct child of a root that runs on the worker (a held item object) runs its own UpdateCL on a
    // worker too, in its own tile position: the item's UpdateCL is the tail of CGameObject::UpdateCL (own PositionStack
    // and the crow re-arm, no parent state and no spatial DB entry), so it does not depend on the order of the root's
    // UpdateCL. The child's own gate is read-only, called here in the parallel pass; the tile repeats it before a write.
    if (ok && child_kind && O != root && O->H_Parent() == root && O->UclWorkerClassify())
        child_kind[pos] = 1;
    if (!ok)
        return;
    const u64 epoch = u64(Device.dwFrame + 1) << 32;
    std::atomic<u64>& slot = s_ucl_root_min[root->ID() & 0xffff];
    u64 cur = slot.load(std::memory_order_relaxed);
    for (;;)
    {
        if ((cur >> 32) == (epoch >> 32) && (cur & 0xffffffffull) <= pos)
            break;
        if (slot.compare_exchange_weak(cur, epoch | pos, std::memory_order_relaxed))
            break;
    }
}

// After PreUpdateCL (main, before the phase): kind[pos] = the anchor position of a worker root. A position is the anchor
// when it is the earliest position of its root's subtree; the root's whole UpdateCL runs there, as its SingleUpdate
// recursion would run it in the serial walk.
void ucl_resolve_anchors(IGameObject** b, IGameObject** e, u8* kind)
{
    const u64 epoch = u64(Device.dwFrame + 1) << 32;
    for (IGameObject** i = b; i != e; ++i)
    {
        const u32 pos = u32(i - b);
        if (!kind[pos])
            continue;
        IGameObject* const O = *i;
        IGameObject* const root = O->H_Parent() ? O->H_Root() : O;
        const u64 slot = s_ucl_root_min[root->ID() & 0xffff].load(std::memory_order_relaxed);
        kind[pos] = ((slot >> 32) == (epoch >> 32) && (slot & 0xffffffffull) == pos) ? ucl_worker : ucl_owner;
    }
}

// PreUpdateCL / PostUpdateCL of all objects are spread over the task workers (formerly obj_preupdate_mt /
// obj_postupdate_mt, on in every developer test; now permanent). Serial without a task scheduler.
// kind / child_kind (only with -ucl_workers 1, else nullptr): the classification of the positions is filled here, in
// this already parallel pass, so it costs nothing on the main thread.
void dispatch_preupdate_cl(IGameObject** b, IGameObject** e, u8* kind, u8* child_kind)
{
    if (b == e)
        return;
    if (TaskScheduler)
    {
        static const bool compute = strstr(Core.Params, "-ucl_compute") != nullptr ||
            strstr(Core.Params, "-wcb_anim") != nullptr;
        if (compute)
        {
            ZoneScopedN("ol_UpdateCL/Prepare");
            const auto count = u32(e - b);
            xr_parallel_for(TaskRange<u32>(0, count, 128), [b, kind, child_kind](const TaskRange<u32>& range)
            {
                ZoneScopedN("ol_UpdateCL/Compute");
                ZoneValue(range.end() - range.begin());
                for (u32 i = range.begin(); i != range.end(); ++i)
                {
                    b[i]->PreUpdateCL();
                    if (kind)
                        ucl_classify(i, b[i], kind, child_kind);
                }
            });
            return;
        }
        xr_parallel_for(TaskRange(b, e), [&](const TaskRange<IGameObject**>& range)
        {
            for (IGameObject** i = range.begin(); i != range.end(); ++i)
            {
                (*i)->PreUpdateCL();
                if (kind)
                    ucl_classify(u32(i - b), *i, kind, child_kind);
            }
        });
    }
    else
    {
        for (IGameObject** i = b; i != e; ++i)
        {
            (*i)->PreUpdateCL();
            if (kind)
                ucl_classify(u32(i - b), *i, kind, child_kind);
        }
    }
}

template <class Vec>
void dispatch_postupdate_vec(Vec& vec, bool sleeping_flag)
{
    const size_t n = vec.size();
    if (!n)
        return;
    if (TaskScheduler)
    {
        xr_parallel_for(TaskRange(size_t(0), n), [&](const TaskRange<size_t>& range)
        {
            for (size_t i = range.begin(); i != range.end(); ++i)
                vec[i]->PostUpdateCL(sleeping_flag);
        });
    }
    else
    {
        for (auto& o : vec)
            o->PostUpdateCL(sleeping_flag);
    }
}

} // namespace

class fClassEQ
{
    CLASS_ID cls;

public:
    fClassEQ(CLASS_ID C) : cls(C){};
    IC bool operator()(IGameObject* O) { return cls == O->GetClassId(); }
};
#ifdef DEBUG
ENGINE_API BOOL debug_destroy = true;
#endif

// 32-frame-spikes.md, the parallel relcase: relcase_first_visit of the parallel phase
// (CObjectList::relcase_run_deferred).
// An insert-only open addressing set of container pointers: linear probing, an empty slot is taken by a CAS. A taken
// slot is never freed during the phase, so every later probe for a container finds it: exactly one caller gets true,
// as with the serial set. Seeded with the containers the serial active pass visited, the new ones are given back to it
// after the phase. Sized for at most half load (the seed + the 3 group lists of each put off stalker); if it is ever
// full anyway, the rest goes through a locked vector (found in neither = not visited).
struct CObjectList::RelcaseVisitedSet
{
    std::unique_ptr<std::atomic<const void*>[]> slots;
    std::unique_ptr<u32[]> used; // the indices of the taken slots, in the order taken; used_count of them are valid
    std::atomic<u32> used_count{0};
    u32 capacity = 0; // a power of two
    u32 shift = 64;
    std::mutex overflow_lock;
    xr_vector<const void*> overflow;

    void reserve(size_t entries)
    {
        u32 bits = 10;
        while (bits < 30 && (size_t(1) << bits) < entries * 2)
            ++bits;
        const u32 new_capacity = u32(1) << bits;
        if (new_capacity <= capacity)
            return;
        VERIFY(used_count.load(std::memory_order_relaxed) == 0);
        slots.reset(new std::atomic<const void*>[new_capacity]);
        for (u32 i = 0; i < new_capacity; ++i)
            slots[i].store(nullptr, std::memory_order_relaxed);
        used.reset(new u32[new_capacity]);
        capacity = new_capacity;
        shift = 64 - bits;
    }

    // true if `container` was not in the set (it is now)
    bool insert(const void* container)
    {
        const u32 mask = capacity - 1;
        u32 i = u32((u64(reinterpret_cast<uintptr_t>(container)) * 0x9E3779B97F4A7C15ull) >> shift);
        for (u32 probes = 0; probes < capacity; ++probes, i = (i + 1) & mask)
        {
            const void* current = slots[i].load(std::memory_order_acquire);
            if (current == container)
                return false;
            if (current)
                continue;
            if (slots[i].compare_exchange_strong(current, container, std::memory_order_acq_rel, std::memory_order_acquire))
            {
                used[used_count.fetch_add(1, std::memory_order_relaxed)] = i;
                return true;
            }
            if (current == container) // another thread took this slot for the same container
                return false;
        }
        std::lock_guard<std::mutex> lock(overflow_lock);
        if (std::find(overflow.begin(), overflow.end(), container) != overflow.end())
            return false;
        overflow.push_back(container);
        return true;
    }

    // after the phase (no other thread inside): empties the set, the slots taken from `from` on go to `to`
    void drain(u32 from, xr_vector<const void*>& to)
    {
        const u32 count = used_count.load(std::memory_order_relaxed);
        for (u32 k = 0; k < count; ++k)
        {
            std::atomic<const void*>& slot = slots[used[k]];
            if (k >= from)
                to.push_back(slot.load(std::memory_order_relaxed));
            slot.store(nullptr, std::memory_order_relaxed);
        }
        used_count.store(0, std::memory_order_relaxed);
        to.insert(to.end(), overflow.begin(), overflow.end());
        overflow.clear();
    }
};

namespace
{
// The parallel relcase: fewer put off parts / Vision callbacks than this run on the calling thread (the tasks would cost
// more than they save); the grains - ~1-2 us per stalker, ~0.5-1 us per Vision callback: ~50-100 us per task
constexpr size_t relcase_parallel_min = 64;
constexpr size_t relcase_parallel_grain = 48;
constexpr size_t relcase_parallel_cb_grain = 96;
} // namespace

void CObjectList::DumpStatistics(IGameFont& font, IPerformanceAlert* alert)
{
    stats.FrameEnd();
    float engineTotal = Device.GetStats().EngineTotal.result;
    float percentage = 100.0f * stats.Update.result / engineTotal;
    font.OutNext("Objects:      %2.2fms, %2.1f%%", stats.Update.result, percentage);
    font.OutNext("- crow:       %d", stats.Crows);
    font.OutNext("- active:     %d", stats.Active);
    font.OutNext("- total:      %d", stats.Total);
    if (alert && stats.Update.result > 3.0f)
        alert->Print(font, "UpdateCL  > 3ms:  %3.1f", stats.Update.result);
}

CObjectList::CObjectList()
{
    statsFrame = u32(-1);
    ZeroMemory(map_NETID, 0xffff * sizeof(IGameObject*));
    ZeroMemory(m_destroy_origin, sizeof(m_destroy_origin));
    ZeroMemory(m_relcase_id_marks, sizeof(m_relcase_id_marks));
    std::fill(std::begin(m_relcase_visited_recent), std::end(m_relcase_visited_recent), nullptr);
    // +1: reserved slot for threads that are NOT a registered TaskManager worker but can still legitimately
    // reach o_crow() - today that was CPHWorld::m_physics_thread (Threading::RunThread()) before it
    // registered itself as a worker; now it registers on its first step and gets a slot of its own below
    // GetMaxWorkersCount() (09-physics-earlier-parallel.md, B8). get_crows() maps any out-of-range
    // GetCurrentWorkerID() to this slot instead of indexing out of bounds (GetCurrentWorkerID() default-inits to
    // size_t(-1) for an unknown thread - VERIFY below catches it in DEBUG, but silently reads/writes far out of
    // bounds in Release).
    // GetMaxWorkersCount(), not GetWorkersCount(): the game/render overlap "Game" thread registers itself as a
    // worker only on its first frame (after this constructor), and its ID must not land on the reserved slot.
    m_secondary_crows.resize(TaskScheduler->GetMaxWorkersCount() + 1);
}

CObjectList::~CObjectList()
{
    R_ASSERT(objects_active.empty());
    R_ASSERT(objects_sleeping.empty());
    R_ASSERT(destroy_queue.empty());
    //. R_ASSERT ( map_NETID.empty() );
    xr_delete(m_relcase_visited_mt);
}

IGameObject* CObjectList::FindObjectByName(shared_str name)
{
    for (auto& it : objects_active)
        if (it->cName().equal(name))
            return it;

    for (auto& it : objects_sleeping)
        if (it->cName().equal(name))
            return it;

    return nullptr;
}
IGameObject* CObjectList::FindObjectByName(pcstr name) { return FindObjectByName(shared_str(name)); }
IGameObject* CObjectList::FindObjectByCLS_ID(CLASS_ID cls)
{
    {
        Objects::iterator O = std::find_if(objects_active.begin(), objects_active.end(), fClassEQ(cls));
        if (O != objects_active.end())
            return *O;
    }
    {
        Objects::iterator O = std::find_if(objects_sleeping.begin(), objects_sleeping.end(), fClassEQ(cls));
        if (O != objects_sleeping.end())
            return *O;
    }

    return NULL;
}

bool CObjectList::o_remove(Objects& v, IGameObject* O)
{
    Objects::iterator _i = std::find(v.begin(), v.end(), O);
    VERIFY(_i != v.end());
    // Release safety: never erase(end()) — that memmoves a garbage-sized range -> AV. Hit in heavy combat
    // when an object is sleep/activate-requested while already moved out of this list (e.g. double
    // ObjectProcessingDeactivate from a physics shell coming to rest). Returning false here also stops the
    // caller from double-adding O to the other list (which would leave a stale duplicate). Debug VERIFY
    // above still flags the underlying double-move.
    if (_i == v.end())
        return false;
    v.erase(_i);
    return true;
    //. Msg("---o_remove[%s][%d]", O->cName().c_str(), O->ID() );
}

void CObjectList::o_activate(IGameObject* O)
{
    VERIFY(O && O->processing_enabled());
    if (!o_remove(objects_sleeping, O))
        return; // already active (not in sleeping list) -> do not duplicate it in objects_active
    objects_active.push_back(O);
    PERF_CROW_SRC(xray::perf::crow::OlAct);
    O->MakeMeCrow();
}
void CObjectList::o_sleep(IGameObject* O)
{
    VERIFY(O && !O->processing_enabled());
    if (!o_remove(objects_active, O))
        return; // already sleeping (not in active list) -> do not duplicate it in objects_sleeping
    objects_sleeping.push_back(O);
    PERF_CROW_SRC(xray::perf::crow::OlSleep);
    O->MakeMeCrow();
}

void CObjectList::SingleUpdate(IGameObject* O)
{
    PERF_INC(ol_upd_visits); // 26-framemove-game-next.md: objects/update/* - the walk around ucl/*
    if (Device.dwFrame == O->GetUpdateFrame())
    {
        PERF_INC(ol_upd_skip_done);
#ifdef DEBUG
// if (O->getDestroy())
// Msg ("- !!!processing_enabled ->destroy_queue.push_back %s[%d] frame [%d]",O->cName().c_str(), O->ID(),
// Device.dwFrame);
#endif // #ifdef DEBUG

        return;
    }

    if (!O->processing_enabled())
    {
        PERF_INC(ol_upd_skip_disabled);
#ifdef DEBUG
// if (O->getDestroy())
// Msg ("- !!!processing_enabled ->destroy_queue.push_back %s[%d] frame [%d]",O->cName().c_str(), O->ID(),
// Device.dwFrame);
#endif // #ifdef DEBUG

        return;
    }

    if (auto* parent = O->H_Parent())
        SingleUpdate(parent);
    stats.Updated++;
    O->SetUpdateFrame(Device.dwFrame);

    // Msg ("[%d][0x%08x]IAmNotACrowAnyMore (CObjectList::SingleUpdate)", Device.dwFrame, dynamic_cast<void*>(O));

    {
        ZoneScopedN("ol_ObjUpdateCL");
        // P19b: the actor's own items (the weapon in hands, detector...) apart - ucl/actor_item, spikes with the CPU time
        const bool perf_on = xray::perf::g_perf_metrics_active || xray::perf::SpikeActive();
        auto* const parent = perf_on ? O->H_Parent() : nullptr;
        const bool actor_item = parent && parent->cast_actor();
        // P19 spike logger (perf_spike_us): one UpdateCL longer than the threshold; the actor always with the CPU time
        PERF_SPIKE_OBJECT_CPU("ucl", O, xray::perf::SpikeActive() && (actor_item || O->cast_actor()));
        if (xray::perf::g_perf_metrics_active)
        {
            using M = xray::perf::Metric;
#if XR_PERF_METRICS
            const u64 classify_t0 = xray::perf::Ticks(); // objects/update/classify: the cast chain below
#endif
            M metric = M::ucl_other;
            if (O->cast_actor())
                metric = M::ucl_actor;
            else if (actor_item)
                metric = M::ucl_actor_item;
            else if (O->cast_stalker())
                metric = M::ucl_stalker;
            else if (O->cast_base_monster())
                metric = M::ucl_monster;
            else if (O->cast_custom_monster())
                metric = M::ucl_custom_monster;
            else if (O->cast_weapon())
                metric = M::ucl_weapon;
            else if (O->cast_artefact())
                metric = M::ucl_artefact;
            else if (O->cast_inventory_item())
                metric = M::ucl_item;
            else if (O->cast_custom_zone())
                metric = M::ucl_zone;
            else if (O->cast_restrictor())
                metric = M::ucl_restrictor;
            else if (O->cast_physics_shell_holder())
                metric = M::ucl_psh;
#if XR_PERF_METRICS
            xray::perf::AddTimeSlow(M::ol_upd_classify, xray::perf::Ticks() - classify_t0);
            // ucl/* as ScopedTime did, and the time for the [ucl-stall] line of the batch (39-ucl-stalker-spike.md)
            const u64 ucl_t0 = xray::perf::Ticks();
            O->UpdateCL();
            const u64 ucl_ticks = xray::perf::Ticks() - ucl_t0;
            xray::perf::AddTimeSlow(metric, ucl_ticks);
            NoteUclStall(O, ucl_ticks);
#else
            xray::perf::ScopedTime ucl_time(metric);
            O->UpdateCL();
#endif
        }
        else
            O->UpdateCL();
    }

    VERIFY3(O->GetDbgUpdateFrame() == Device.dwFrame, "Broken sequence of calls to 'UpdateCL'", O->cName().c_str());
#if 0 // ndef DEBUG
    __try
    {
#endif
    if (O->H_Parent() && (O->H_Parent()->getDestroy() || O->H_Root()->getDestroy()))
    {
        // Push to destroy-queue if it isn't here already
        Msg("! ERROR: incorrect destroy sequence for object[%d:%s], section[%s], parent[%d:%s]", O->ID(), O->cName().c_str(),
            O->cNameSect().c_str(), O->H_Parent()->ID(), O->H_Parent()->cName().c_str());
    }
#if 0 // ndef DEBUG
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        IGameObject* parent_obj = O->H_Parent();
        IGameObject* root_obj = O->H_Root();
        Msg ("! ERROR: going to crush: [%d:%s], section[%s], parent_obj_addr[0x%08x], root_obj_addr[0x%08x]",O->ID(),O->cName().c_str(),*O->cNameSect(), *((u32*)&parent_obj), *((u32*)&root_obj));
        if (parent_obj)
        {
            __try
            {
                Msg("! Parent object: [%d:%s], section[%s]",
                    parent_obj->ID(),
                    parent_obj->cName().c_str(),
                    parent_obj->cNameSect().c_str());

            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Msg("! Failed to get parent object info.");
            }
        }
        if (root_obj)
        {
            __try
            {
                Msg("! Root object: [%d:%s], section[%s]",
                    root_obj->ID(),
                    root_obj->cName().c_str(),
                    root_obj->cNameSect().c_str());
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Msg("! Failed to get root object info.");
            }
        }
        R_ASSERT(false);
    } //end of __except
#endif

#ifdef DEBUG
// if (O->getDestroy())
// Msg ("- !!!processing_enabled ->destroy_queue.push_back %s[%d] frame [%d]",O->cName().c_str(), O->ID(),
// Device.dwFrame);
#endif // #ifdef DEBUG
}

namespace
{
// Stack lifetime includes the ordered walk. The game module registers only
// immutable work during begin(). Reentrant walks have their own fence.
struct ObjectUpdateGraph
{
    std::atomic<u32> pending{0}, remote{0};
    size_t owner{};
    u32 batches{};
    void join()
    {
        if (!batches)
            return;
        ZoneScopedN("ol_Graph/Join");
        TaskScheduler->HelpUntil([this] { return pending.load(std::memory_order_acquire) == 0; });
        static u32 frames, submitted, offThread;
        submitted += batches;
        offThread += remote.load(std::memory_order_relaxed);
        if (++frames == 32)
        {
            Msg("* [ol_graph] batches=%u remote=%u", submitted, offThread);
            frames = submitted = offThread = 0;
        }
        batches = 0;
    }
    ~ObjectUpdateGraph() { join(); }
};
thread_local ObjectUpdateGraph* registeringGraph{};
}

void CObjectList::submit_snapshot_jobs(u32 count, void (*compute)(u32, u32))
{
    auto* graph = registeringGraph;
    if (!graph || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount() || count < 64)
    {
        compute(0, count);
        return;
    }
    ZoneScopedN("ol_Graph/Submit");
    graph->owner = TaskManager::GetCurrentWorkerID();
    constexpr u32 grain = 32;
    for (u32 first = 0; first < count; first += grain)
    {
        const u32 last = std::min(first + grain, count);
        ++graph->batches;
        ++graph->pending;
        TaskScheduler->AddTask([graph, first, last, compute]
        {
            ZoneScopedN("ol_Graph/Compute");
            ZoneValue(last - first);
            compute(first, last);
            if (TaskManager::GetCurrentWorkerID() != graph->owner)
                ++graph->remote;
            graph->pending.fetch_sub(1, std::memory_order_acq_rel);
        });
    }
}

void CObjectList::dispatch_singleupdate_workload(IGameObject** b, IGameObject** e, const u8* kind_in, u8* child_kind_in)
{
    const u32 n = u32(e - b);
    if (!n)
        return;

    // SingleUpdate -> UpdateCL must stay on the main thread: game/AI/scripts/physics are not MT-safe.
    // Warm the cache line with the vtable pointer before SingleUpdate's first
    // virtual call. Do not follow parents or move callbacks across chunk boundaries.
    // 28-plan.md S4/S5 (-ucl_workers 1): the per-position event slots of the worker objects (scratch reused across
    // frames on main; a reentrant walk falls back to the serial path for this call). Two slot sets per position: the
    // root's events, then the child's own (S5). Every other position is the old walk.
    static xr_vector<UclWorkerEvent> s_events;
    static xr_vector<u32> s_event_counts;
    static xr_vector<u32> s_child_counts;
    static xr_vector<u32> s_overflow_counts; // S5 fixes: per position and slot set, the events a full slot set lost
    static xr_vector<u32> s_scope_frames; // verify: UclWorkerScope::frame of the slot set of a position
    static xr_vector<u16> s_scope_ids; // verify: UclWorkerScope::id of the slot set of a position
    static bool s_scratch_busy = false;
    // S5 fixes: the scratch flag is released by the destructor, so an exception in the drain (a Lua callback of an
    // owner's UpdateCL, xrDebug::Fatal) can not leave the worker path off for the rest of the session
    // Final fix: the destructor restores the previous value, so a reentrant call that saw the flag set (it runs the
    // serial path) does not clear the busy state of the outer call - a third nested call would otherwise take the
    // scratch path over the outer call's live s_events
    struct ScratchBusyGuard
    {
        bool& busy;
        bool prev;
        explicit ScratchBusyGuard(bool& b) noexcept : busy(b), prev(b) { busy = true; }
        ~ScratchBusyGuard() { busy = prev; }
        ScratchBusyGuard(const ScratchBusyGuard&) = delete;
        ScratchBusyGuard& operator=(const ScratchBusyGuard&) = delete;
    };
    const bool use_kind = kind_in != nullptr && !s_scratch_busy;
    const u8* const kind = use_kind ? kind_in : nullptr;
    u8* const child_kind = use_kind ? child_kind_in : nullptr; // the tile clears the flag when its gate says no
    UclWorkerEvent* events = nullptr;
    u32* event_counts = nullptr;
    u32* child_counts = nullptr;
    u32* overflow_counts = nullptr;
    u32* scope_frames = nullptr;
    u16* scope_ids = nullptr;
    if (use_kind)
    {
        const size_t want_events = size_t(n) * ucl_worker_event_slots * 2;
        if (s_events.size() < want_events)
            s_events.resize(want_events);
        if (s_event_counts.size() < n)
            s_event_counts.resize(n);
        if (s_child_counts.size() < n)
            s_child_counts.resize(n);
        if (s_overflow_counts.size() < size_t(n) * 2)
            s_overflow_counts.resize(size_t(n) * 2);
        if (s_scope_frames.size() < size_t(n) * 2)
            s_scope_frames.resize(size_t(n) * 2);
        if (s_scope_ids.size() < size_t(n) * 2)
            s_scope_ids.resize(size_t(n) * 2);
        events = s_events.data();
        event_counts = s_event_counts.data();
        child_counts = s_child_counts.data();
        overflow_counts = s_overflow_counts.data();
        scope_frames = s_scope_frames.data();
        scope_ids = s_scope_ids.data();
        memset(event_counts, 0, size_t(n) * sizeof(u32));
        memset(child_counts, 0, size_t(n) * sizeof(u32));
        memset(overflow_counts, 0, size_t(n) * 2 * sizeof(u32));
    }
    // S5 fixes: the scratch flag is held from here to the end of the function by the guard (every exit path, exceptions
    // included) - after the reentrancy check above
    ScratchBusyGuard scratch_guard(s_scratch_busy);
    const bool verify = kind != nullptr && ucl_workers_flags().verify;
    u64 drain_hash = 0; // -ucl_workers_verify: the drain side of the phase plan hash
    u32 drain_positions = 0;
    u32 drain_state_bad = 0; // -ucl_workers_verify: failed post-checks of the worker objects
    u32 drain_event_bad = 0; // -ucl_workers_verify: bad events (kind, payload, the scope of another frame or object)
    u32 drain_serial_updated = 0; // -ucl_workers_verify: the increments of stats.Updated the serial SingleUpdate of the drain made
    const auto check_worker = [verify, &drain_state_bad, scope_frames, scope_ids](IGameObject* O, u32 pos, u32 slot)
    {
        if (!verify)
            return;
        // S5 fixes: every worker position, one that recorded no event at all included. The post-check of the object,
        // its update mark of this frame and the slot set it was filled from: the frame and the object of the tile's
        // scope (UclWorkerScope::frame/id) must be this frame and this very object
        bool ok = O->UclWorkerCheckState() && O->GetUpdateFrame() == Device.dwFrame;
        if (ok && (scope_frames[pos * 2 + slot] != Device.dwFrame || scope_ids[pos * 2 + slot] != O->ID()))
            ok = false;
        if (ok)
            return;
        ++drain_state_bad;
        if (drain_state_bad <= 4)
            Msg("! [ucl_verify] worker state bad frame=%u id=%u pos=%u slot=%u", Device.dwFrame, u32(O->ID()), pos, slot);
    };
    const auto drain_worker = [verify, &drain_event_bad](IGameObject* O, const UclWorkerEvent* ev, u32 count, u32 pos)
    {
        const u16 id = O->ID();
        for (u32 i = 0; i < count; ++i)
        {
            const UclWorkerEvent& e = ev[i];
            if (e.kind >= ucl_event_count)
            {
                ++drain_event_bad;
                if (drain_event_bad <= 4)
                    Msg("! [ucl_verify] worker event bad kind frame=%u id=%u pos=%u kind=%u", Device.dwFrame, u32(id),
                        pos, u32(e.kind));
                continue;
            }
            if (verify)
            {
                s_ucl_verify.event_kind[e.kind]++;
                if (!(e.x == e.x) || !(e.y == e.y) || !(e.z == e.z) || !(e.f == e.f))
                {
                    ++drain_event_bad;
                    if (drain_event_bad <= 4)
                        Msg("! [ucl_verify] worker event bad payload frame=%u id=%u pos=%u kind=%u", Device.dwFrame,
                            u32(id), pos, u32(e.kind));
                    continue;
                }
            }
            O->UclWorkerApplyEvent(e);
        }
    };
    // -ucl_workers_verify: the drain side of the stats.Updated accounting (consistency only: the same increments are
    // compared on both sides, see ucl_verify_report - not an independent count of the UpdateCL runs)
    const auto serial_update = [this, verify, &drain_serial_updated](IGameObject* O)
    {
        if (!verify)
        {
            SingleUpdate(O);
            return;
        }
        const u32 before = stats.Updated;
        SingleUpdate(O);
        drain_serial_updated += stats.Updated - before;
    };
    const auto drain_range = [this, b, kind, child_kind, events, event_counts, child_counts, &drain_hash, &drain_positions,
                                 &drain_worker, &check_worker, &serial_update](IGameObject** first, IGameObject** last)
    {
        if (!kind)
        {
            for (auto** it = first; it != last; ++it)
            {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
                if (last - it > 2)
                    _mm_prefetch(reinterpret_cast<const char*>(it[2]), _MM_HINT_T0);
#endif
                SingleUpdate(*it);
            }
            return;
        }
        for (auto** it = first; it != last; ++it)
        {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
            if (last - it > 2)
                _mm_prefetch(reinterpret_cast<const char*>(it[2]), _MM_HINT_T0);
#endif
            const u32 pos = u32(it - b);
            const bool cw = child_kind && child_kind[pos];
            drain_hash ^= ucl_record(pos, kind[pos], cw ? 1 : 0);
            ++drain_positions;
            const UclWorkerEvent* const ev = events + size_t(pos) * ucl_worker_event_slots * 2;
            bool serial_done = false;
            if (kind[pos] == ucl_worker)
            {
                // the root's UpdateCL already ran on a worker in the phase: the owner applies its events at this position
                const u32 count = event_counts[pos];
                if (!(count & ucl_event_fallback))
                {
                    IGameObject* const root = ucl_root_of(*it);
                    check_worker(root, pos, 0); // also for the positions with no events
                    if (count)
                        drain_worker(root, ev, count, pos);
                    if (root != *it && !cw)
                    {
                        serial_update(*it); // a child at the root's anchor position: its own UpdateCL after the root's
                        serial_done = true;
                    }
                }
                else
                {
                    // the tile gate said no before any write: the serial path; a child at this position that ran on a
                    // worker on its own (cw) leaves only the root to the owner, its events follow below
                    IGameObject* const root = ucl_root_of(*it);
                    if (root != *it && cw)
                        serial_update(root);
                    else
                    {
                        serial_update(*it);
                        serial_done = true;
                    }
                }
            }
            if (serial_done)
                continue;
            if (cw)
            {
                // 28-plan.md S5: the child's own UpdateCL ran on a worker in the phase: apply its events at its position
                const u32 ccount = child_counts[pos];
                if (!(ccount & ucl_event_fallback))
                {
                    check_worker(*it, pos, 1);
                    if (ccount)
                        drain_worker(*it, ev + ucl_worker_event_slots, ccount, pos);
                    continue;
                }
            }
            if (kind[pos] != ucl_worker)
                serial_update(*it);
        }
    };
    constexpr u32 object_profile_batch = 256;
    // Pipelined bones prepass (update_batch_hooks): the bones of the objects a finished chunk is done with are computed
    // on the workers while main goes on with the next chunks; a single chunk has nothing to overlap with. Chunks are
    // smaller than the profile batches: an object is handed over at most a chunk after its UpdateCL, and the tail left
    // to the prepass (the last chunk) is short. A divisor of object_profile_batch.
    static const u32 pipeline_chunk = strstr(Core.Params, "-ucl_chunk128") ? 128 : 64;
#if XR_PERF_METRICS
    static const bool detail = strstr(Core.Params, "-ucl_hooks_stats") != nullptr;
    const auto now = []() -> u64 { return detail ? xray::perf::Ticks() : 0; };
    const u64 startTicks = now();
    u64 batchesTicks = 0;
#endif
    ObjectUpdateGraph graph;
    auto* previous = registeringGraph;
    registeringGraph = &graph;
    const UpdateBatchHooks hooks = update_batch_hooks;
    const bool pipeline = hooks.begin && hooks.batch_done && hooks.end && n > pipeline_chunk &&
        hooks.begin(b, e, pipeline_chunk);
    registeringGraph = previous;
#if XR_PERF_METRICS
    const u64 beginTicks = now();
#endif

    // 28-plan.md S1/S4 (-ucl_workers 1): the dispatcher phase. One task per tile of pipeline_chunk objects - the same
    // chunks the walk and the update_batch_hooks use - as the children of one root task, joined by
    // TaskScheduler->WaitOwnQueue: the own queue (the tiles still there are executed on main, inside the join, so the
    // phase is partly main's work - see objects/update/ucl_phase) and pieces of the root task, never another thread's
    // work (S5 fixes: the fallback steal is gone), and no barrier of the render's PreRender task (it is submitted
    // before FrameMove and awaited by the render, not here).
    // S4: the tile task runs the whole UpdateCL of the ucl_worker objects of its positions in place (the per-position
    // scope turns the owner-only effects into events); the owner objects are only walked for the verify plan hash.
    const bool phase_on = kind != nullptr;
    u32 phase_tiles = 0;
    u32 phase_tiles_done = 0;
    u32 phase_batches = 0;
    u64 phase_planned = 0;
    u32 phase_updated = 0;
    u32 phase_fallback = 0;
    u32 phase_events = 0;
    u32 phase_overflow = 0;
    u32 phase_kick = 0;
    const u32 updated_before = stats.Updated; // -ucl_workers_verify: the stats.Updated accounting of the whole walk
    const u32 kick_before = s_ucl_kick.load(std::memory_order_relaxed);
    if (phase_on)
    {
        ZoneScopedN("ol_UclPhase");
        PERF_SCOPE(ol_ucl_phase);
        UclPhaseState state;
        state.verify = verify;
        phase_tiles = (n + pipeline_chunk - 1) / pipeline_chunk;
        state.tiles = phase_tiles;
        UclTileTask task{};
        task.b = b;
        task.kind = kind;
        task.child_kind = child_kind;
        task.state = &state;
        task.events = events;
        task.event_counts = event_counts;
        task.child_counts = child_counts;
        task.overflow_counts = overflow_counts;
        task.scope_frames = scope_frames;
        task.scope_ids = scope_ids;
        task.n = n;
        task.chunk = pipeline_chunk;
        Task& root = TaskManager::CreateTask([]() noexcept {});
        for (u32 tile = 0; tile < phase_tiles; ++tile)
        {
            // WaitOwnQueue below keeps the shared task data alive until every tile finishes.
            TaskManager::PushTask(TaskManager::CreateTask(root, [&task, tile]() { task(tile); }));
        }
        TaskManager::PushTask(root);
        TaskScheduler->WaitOwnQueue(root);
        phase_updated = state.updated.load(std::memory_order_relaxed);
        phase_fallback = state.fallback.load(std::memory_order_relaxed);
        phase_events = state.events.load(std::memory_order_relaxed);
        phase_overflow = state.overflow.load(std::memory_order_relaxed);
        stats.Updated += phase_updated; // the worker objects are updated: one visit each, as SingleUpdate counted them
        if (verify)
        {
            phase_tiles_done = state.tiles_done.load(std::memory_order_relaxed);
            phase_planned = state.planned.load(std::memory_order_relaxed);
        }
    }
    phase_kick = s_ucl_kick.load(std::memory_order_relaxed) - kick_before;
    if (phase_kick && s_ucl_kick.load(std::memory_order_relaxed) != s_ucl_kick_reported)
    {
        // S5 fixes: the worker movement safety net fired - visible in every run, not only under verify
        s_ucl_kick_reported = s_ucl_kick.load(std::memory_order_relaxed);
        Msg("! [ucl_kick] worker movement safety net fired: frame=%u total=%u (the kinematic branch was taken instead of "
            "the nearest query / ODE)", Device.dwFrame, s_ucl_kick_reported);
    }
    if (phase_overflow && overflow_counts)
    {
        // S5 fixes: a lost event is reported here on main (never from a worker thread), with the object whose slot set
        // was full
        u32 lines = 0;
        for (u32 pos = 0; pos < n && lines < 8; ++pos)
        {
            for (u32 slot = 0; slot < 2 && lines < 8; ++slot)
            {
                const u32 lost = overflow_counts[pos * 2 + slot];
                if (!lost)
                    continue;
                ++lines;
                IGameObject* const O = slot ? b[pos] : ucl_root_of(b[pos]);
                Msg("! [ucl_overflow] event slots full frame=%u id=%u pos=%u slot=%u lost=%u slots=%u", Device.dwFrame,
                    u32(O->ID()), pos, slot, lost, ucl_worker_event_slots);
            }
        }
    }

    const auto drain = [&]()
    {
        u32 chunk_index = 0;
        for (IGameObject** batch_b = b; batch_b < e; batch_b += std::min(object_profile_batch, u32(e - batch_b)))
        {
            ZoneScopedN("ol_Batch256");
            IGameObject** batch_e = batch_b + std::min(object_profile_batch, u32(e - batch_b));
            ZoneTextF("[%u,%u) / %u", u32(batch_b - b), u32(batch_e - b), n);
#if XR_PERF_METRICS
            UclStallBatch ucl_stall(u32(batch_b - b), u32(batch_e - b), n); // [ucl-stall], objects/update/offcpu
#endif

            if (!pipeline)
            {
                ZoneScopedN("ol_SingleUpdate");
                drain_range(batch_b, batch_e);
                continue;
            }
            for (IGameObject** chunk_b = batch_b; chunk_b < batch_e; chunk_b += pipeline_chunk, ++chunk_index)
            {
                IGameObject** chunk_e = chunk_b + pipeline_chunk;
                if (chunk_e > batch_e)
                    chunk_e = batch_e;
                {
                    ZoneScopedN("ol_SingleUpdate");
                    drain_range(chunk_b, chunk_e);
                }
                if (chunk_e != e)
                {
#if XR_PERF_METRICS
                    const u64 before = now();
#endif
                    hooks.batch_done(chunk_index);
                    if (verify)
                        ++phase_batches;
#if XR_PERF_METRICS
                    batchesTicks += now() - before;
#endif
                }
            }
        }
    };
    if (phase_on)
    {
        ZoneScopedN("ol_UclDrain");
        PERF_SCOPE(ol_ucl_drain);
        drain();
    }
    else
        drain();
#if XR_PERF_METRICS
    const u64 endTicks = now();
#endif
    graph.join();
    if (pipeline)
        hooks.end();
    if (verify)
    {
        const u32 chunks = (n + pipeline_chunk - 1) / pipeline_chunk;
        // S5 fixes: the strengthen checks - state_bad and event_bad as failures, the slot overflow, the movement safety
        // net, and the stats.Updated accounting: the delta of the whole walk against the workers the tiles counted plus
        // the increments the serial drain made (a consistency check of the counter, not an independent count - see
        // ucl_verify_report)
        ucl_verify_report(phase_planned, drain_hash, n, phase_tiles, phase_tiles_done, drain_positions, phase_batches,
            pipeline && chunks ? chunks - 1 : 0, phase_updated, phase_fallback, phase_events, phase_overflow,
            drain_state_bad, drain_event_bad, phase_kick, stats.Updated - updated_before,
            phase_updated + drain_serial_updated);
    }
#if XR_PERF_METRICS
    if (detail)
    {
        const auto ms = xray::perf::TicksToMilliseconds;
        Msg("* [ucl_hooks] frame=%u active=%u begin=%.6f batches=%.6f end=%.6f walk=%.6f",
            Device.dwFrame, u32(pipeline), ms(beginTicks - startTicks), ms(batchesTicks),
            ms(now() - endTicks), ms(endTicks - beginTicks - batchesTicks));
    }
#endif
}

void CObjectList::clear_crow_vec(Objects& o)
{
    for (auto& it : o)
    {
        // Msg ("[%d][0x%08x]IAmNotACrowAnyMore (clear_crow_vec)", Device.dwFrame, dynamic_cast<void*>(it));
        it->IAmNotACrowAnyMore();
    }
    o.clear();
}

void CObjectList::Update(bool bForce)
{
    ZoneScopedN("ol_Update");

    if (statsFrame != Device.dwFrame)
    {
        statsFrame = Device.dwFrame;
        stats.FrameStart();
    }

    {
        ZoneScopedN("ol_MergeCrows");
        PERF_SCOPE(ol_upd_prepare);
        for (auto& crows_list : m_secondary_crows)
        {
            m_primary_crows.insert(m_primary_crows.end(), crows_list.cbegin(), crows_list.cend());
            crows_list.clear();
        }
    }

    if (!Device.Paused() || bForce)
    {
        ZoneScopedN("ol_UpdateCL");

        // Clients
        if (Device.fTimeDelta > EPS_S || bForce)
        {
            // Select Crow-Mode
            stats.Updated = 0;

#if 0
            std::sort (m_own_crows.begin(), m_own_crows.end());
            m_own_crows.erase (
                std::unique(
                    m_own_crows.begin(),
                    m_own_crows.end()
                ),
                m_own_crows.end()
            );
#else
#ifdef DEBUG
            std::sort(m_primary_crows.begin(), m_primary_crows.end());
            VERIFY(std::adjacent_find(m_primary_crows.begin(), m_primary_crows.end()) == m_primary_crows.end());
#endif // ifdef DEBUG
#endif

            stats.Crows = m_primary_crows.size();
            xray::perf::SetGauge(xray::perf::Metric::objects_crows, static_cast<s64>(stats.Crows));
            Objects* workload;
            if (!psDeviceFlags.test(rsDisableObjectsAsCrows))
                workload = &m_primary_crows;
            else
            {
                workload = &objects_active;
                clear_crow_vec(m_primary_crows);
            }

            stats.Update.Begin();
            stats.Active = objects_active.size();
            stats.Total = objects_active.size() + objects_sleeping.size();

            u32 const objects_count = workload->size();
            IGameObject** objects = (IGameObject**)xr_alloca(objects_count * sizeof(IGameObject*));
            {
                ZoneScopedN("ol_CopyWorkload");
                PERF_SCOPE(ol_upd_prepare);
                std::copy(workload->begin(), workload->end(), objects);
            }

            m_primary_crows.clear();

            IGameObject** b = objects;
            IGameObject** e = objects + objects_count;
            // -ucl_workers 1 (28-plan.md S1): the dispatcher state of the frame. The per-position worker kind is filled in
            // the already parallel PreUpdateCL (no extra pass, nothing on main). With the key off (or no task workers)
            // kind stays nullptr and both calls are the serial ones, bit for bit the old path.
            u8* ucl_kind = nullptr;
            // 28-plan.md S5: the per-position flag of the child objects of a worker root (their own UpdateCL on a worker)
            u8* ucl_child_kind = nullptr;
            if (ucl_workers_flags().worker_path && TaskScheduler && TaskScheduler->GetWorkersCount() > 1)
            {
                static const bool logged = []()
                {
                    Msg("* [ucl_workers] UpdateCL dispatcher phase on: verify=%u", u32(ucl_workers_flags().verify));
                    return true;
                }();
                (void)logged;
                if (objects_count)
                {
                    ucl_kind = (u8*)xr_alloca(objects_count);
                    ucl_child_kind = (u8*)xr_alloca(objects_count);
                }
            }
            {
                ZoneScopedN("ol_ResetCrowFlags");
                PERF_SCOPE(ol_upd_prepare);
                for (IGameObject** i = b; i != e; ++i)
                {
                    (*i)->IAmNotACrowAnyMore();
                    (*i)->SetCrowUpdateFrame(u32(-1));
                }
            }

            {
                ZoneScopedN("ol_PreUpdateCL");
                PERF_SCOPE(ol_upd_pre);
                dispatch_preupdate_cl(b, e, ucl_kind, ucl_child_kind);
                if (ucl_kind && ucl_workers_flags().worker_path)
                    ucl_resolve_anchors(b, e, ucl_kind);
            }
            {
                ZoneScopedN("ol_SingleUpdate");
                PERF_SCOPE(ol_upd_single);
                ZoneValue(objects_count);
                dispatch_singleupdate_workload(b, e, ucl_kind, ucl_child_kind);
            }

            //--#SM+#-- PostUpdateCL для всех клиентских объектов [for crowed and non-crowed]
            {
                ZoneScopedN("ol_PostUpdate_active");
                PERF_SCOPE(ol_upd_post);
                dispatch_postupdate_vec(objects_active, false);
            }

            {
                ZoneScopedN("ol_PostUpdate_sleep");
                PERF_SCOPE(ol_upd_post);
                dispatch_postupdate_vec(objects_sleeping, true);
            }

            stats.Update.End();
            xray::perf::SetGauge(xray::perf::Metric::objects_updated, static_cast<s64>(stats.Updated));
        }
    }

    // Destroy
    if (!destroy_queue.empty())
        process_destroy_queue();
}

#if XR_PERF_METRICS
namespace
{
// P17 (plans/optimization_mt/12-relcase.md): relcase report of perf_metrics (log bit), printed by the first frame with a
// destroy after 5 s: what the relcase pass costs per class of the receiving object and what was destroyed (section,
// class, who asked for it). CObjectList::Update only (main thread), so no locks.
struct RelcaseClassStat
{
    pcstr name{};
    u64 ticks{};
    u64 objects{};
    u64 pairs{};
};

struct RelcaseSectionStat
{
    shared_str section;
    pcstr class_name{};
    u32 count{};
    u32 children{};
    u32 by_origin[CObjectList::destroy_origin_count]{};
};

constexpr pcstr relcase_origin_names[CObjectList::destroy_origin_count] = {
    "unknown", "engine", "lua", "plugin", "switch", "server"};

xr_unordered_map<const std::type_info*, RelcaseClassStat> s_relcase_classes;
xr_unordered_map<const void*, RelcaseSectionStat> s_relcase_sections;
u32 s_relcase_window_start_ms = 0;
u32 s_relcase_frames = 0;
u32 s_relcase_destroyed = 0;
u32 s_relcase_children = 0;
u32 s_relcase_origins[CObjectList::destroy_origin_count]{};

bool relcase_report_enabled()
{
    return xray::perf::g_perf_metrics_active && (xray::perf::g_perf_metrics & 2) != 0;
}

pcstr relcase_class_name(const std::type_info& type)
{
    pcstr name = type.name();
    if (0 == strncmp(name, "class ", 6))
        return name + 6;
    if (0 == strncmp(name, "struct ", 7))
        return name + 7;
    return name;
}

// Time of one receiving object's relcase (all destroyed objects), by its most derived class.
void relcase_profile_object(const IGameObject* object, u64 ticks, u32 pairs)
{
    const std::type_info* type = &typeid(*object);
    RelcaseClassStat& entry = s_relcase_classes[type];
    if (!entry.name)
        entry.name = relcase_class_name(*type);
    entry.ticks += ticks;
    ++entry.objects;
    entry.pairs += pairs;
}

void relcase_note_destroyed(const IGameObject* object, u8 origin)
{
    const shared_str& section = object->cNameSect();
    RelcaseSectionStat& entry = s_relcase_sections[section.c_str()];
    if (!entry.class_name)
    {
        entry.section = section;
        entry.class_name = relcase_class_name(typeid(*object));
    }
    const u8 kind = origin & ~CObjectList::destroy_origin_child;
    const u8 index = kind < CObjectList::destroy_origin_count ? kind : u8(CObjectList::destroy_origin_unknown);
    ++entry.count;
    ++entry.by_origin[index];
    ++s_relcase_origins[index];
    ++s_relcase_destroyed;
    if (origin & CObjectList::destroy_origin_child)
    {
        ++entry.children;
        ++s_relcase_children;
    }
}

void relcase_report_flush(u32 now_ms)
{
    const u32 elapsed_ms = now_ms - s_relcase_window_start_ms;
    Msg("* relcase window=%ums destroy_frames=%u destroyed=%u (engine=%u lua=%u plugin=%u switch=%u server=%u "
        "unknown=%u; destroyed with the parent=%u)",
        elapsed_ms, s_relcase_frames, s_relcase_destroyed, s_relcase_origins[CObjectList::destroy_origin_engine],
        s_relcase_origins[CObjectList::destroy_origin_lua], s_relcase_origins[CObjectList::destroy_origin_plugin],
        s_relcase_origins[CObjectList::destroy_origin_switch], s_relcase_origins[CObjectList::destroy_origin_server],
        s_relcase_origins[CObjectList::destroy_origin_unknown], s_relcase_children);

    xr_vector<const RelcaseClassStat*> classes;
    classes.reserve(s_relcase_classes.size());
    u64 total_ticks = 0;
    for (const auto& [type, entry] : s_relcase_classes)
    {
        classes.push_back(&entry);
        total_ticks += entry.ticks;
    }
    std::sort(classes.begin(), classes.end(),
        [](const RelcaseClassStat* a, const RelcaseClassStat* b) { return a->ticks > b->ticks; });
    Msg("*   relcase/receivers total=%.2fms classes=%u (top 10 by time; avg per receiving object and per object x "
        "destroyed pair)",
        xray::perf::TicksToMilliseconds(total_ticks), static_cast<u32>(classes.size()));
    for (size_t i = 0; i < classes.size() && i < 10; ++i)
    {
        const RelcaseClassStat& entry = *classes[i];
        const double ms = xray::perf::TicksToMilliseconds(entry.ticks);
        Msg("*     %s total=%.2fms objects=%llu pairs=%llu avg=%.2fus/object %.3fus/pair", entry.name, ms,
            entry.objects, entry.pairs, entry.objects ? ms * 1000.0 / double(entry.objects) : 0.0,
            entry.pairs ? ms * 1000.0 / double(entry.pairs) : 0.0);
    }

    xr_vector<const RelcaseSectionStat*> sections;
    sections.reserve(s_relcase_sections.size());
    for (const auto& [key, entry] : s_relcase_sections)
        sections.push_back(&entry);
    std::sort(sections.begin(), sections.end(),
        [](const RelcaseSectionStat* a, const RelcaseSectionStat* b) { return a->count > b->count; });
    Msg("*   relcase/destroyed sections=%u (top 10)", static_cast<u32>(sections.size()));
    for (size_t i = 0; i < sections.size() && i < 10; ++i)
    {
        const RelcaseSectionStat& entry = *sections[i];
        string256 origins{};
        for (u32 o = 0; o < CObjectList::destroy_origin_count; ++o)
        {
            if (!entry.by_origin[o])
                continue;
            string32 part;
            xr_sprintf(part, " %s=%u", relcase_origin_names[o], entry.by_origin[o]);
            xr_strcat(origins, part);
        }
        Msg("*     %s [%s] x%u%s with_parent=%u", entry.section.c_str(), entry.class_name, entry.count, origins,
            entry.children);
    }

    s_relcase_classes.clear();
    s_relcase_sections.clear();
    s_relcase_window_start_ms = now_ms;
    s_relcase_frames = 0;
    s_relcase_destroyed = 0;
    s_relcase_children = 0;
    std::fill(std::begin(s_relcase_origins), std::end(s_relcase_origins), 0u);
}
} // namespace
#endif // XR_PERF_METRICS

// The destroy phase of Update(): every object drops its links to the objects destroyed this frame (net_Relcase), then
// the sound scene, the relcase callbacks (Feel::Touch / Feel::Vision ...) and the HUD, then the objects are destroyed.
// Always batched: one net_RelcaseBatch per object instead of vanilla's net_Relcase per object x destroyed object
// (P17, plans/optimization_mt/12-relcase.md).
void CObjectList::process_destroy_queue()
{
    ZoneScopedN("ol_Destroy_relcase");
    // 37-destroy-relcase-smooth.md: the whole destroy phase, max_frame = the tallest one (the Tracy zone above)
    PERF_SCOPE(relcase_total);
    flush_destroy_child_scan(); // B1: the children of the queued objects join the queue
    // 50n: the frame spike report - the objects destroyed (count) and the whole destroy phase with the relcase (time)
    const xray::perf::FrameEventScope destroy_frame_event(xray::perf::frame_event::Destroy, true,
        static_cast<u32>(destroy_queue.size()));
#if XR_PERF_METRICS
    // P19 spike logger: the whole destroy phase (relcase + net_Destroy) of a frame, detail = its size
    struct RelcaseSpikeInfo
    {
        u32 destroyed, active, sleeping, callbacks;
    };
    const RelcaseSpikeInfo spike_info{static_cast<u32>(destroy_queue.size()), static_cast<u32>(objects_active.size()),
        static_cast<u32>(objects_sleeping.size()), static_cast<u32>(m_relcase_callbacks.size())};
    const xray::perf::SpikeDescribeFn describe_spike = [](const void* ctx, char* buf, size_t size) {
        const auto* info = static_cast<const RelcaseSpikeInfo*>(ctx);
        xr_sprintf(buf, size, "destroyed=%u active=%u sleeping=%u callbacks=%u", info->destroyed,
            info->active, info->sleeping, info->callbacks);
    };
    PERF_SPIKE_NAMED(relcase_spike, "objects/relcase", &spike_info, describe_spike, true);
#endif
    ZoneTextF("%u destroyed x %u active + %u sleeping, %u callbacks",
        static_cast<u32>(destroy_queue.size()), static_cast<u32>(objects_active.size()),
        static_cast<u32>(objects_sleeping.size()), static_cast<u32>(m_relcase_callbacks.size()));
    PERF_ADD(ol_destroy, destroy_queue.size());
    PERF_ADD(ol_destroy_active, objects_active.size());
    PERF_ADD(ol_destroy_sleeping, objects_sleeping.size());
    PERF_ADD(ol_destroy_cb, m_relcase_callbacks.size());
    PERF_INC(ol_relcase_frames);

    // Who asked for each destruction (origin table, see destroy_origin_note): read once here and forgotten, so that
    // a later object with the same ID starts clean.
#if XR_PERF_METRICS
    const bool report = relcase_report_enabled();
    if (report)
        ++s_relcase_frames;
#endif
#ifdef TRACY_ENABLE
    string1024 tracy_sections{};
    const bool tracy_text = TracyIsConnected;
#endif
    for (IGameObject* O : destroy_queue)
    {
        const u16 id = O->ID();
        const u8 origin = destroy_origin(id);
        if (id < 0xffff)
            m_destroy_origin[id] = destroy_origin_unknown;
#if XR_PERF_METRICS
        if (report)
            relcase_note_destroyed(O, origin);
#endif
#ifdef TRACY_ENABLE
        if (tracy_text && xr_strlen(tracy_sections) + 80 < sizeof(tracy_sections))
        {
            string128 part;
            xr_sprintf(part, "%s%s(%u%s)", tracy_sections[0] ? " " : "", O->cNameSect().c_str(),
                u32(origin & ~destroy_origin_child), (origin & destroy_origin_child) ? "c" : "");
            xr_strcat(tracy_sections, part);
        }
#endif
    }
#ifdef TRACY_ENABLE
    // section(origin) per destroyed object: 0 unknown, 1 engine, 2 lua, 3 plugin, 4 switch, 5 server; "c" = with parent
    if (tracy_text && tracy_sections[0])
        ZoneText(tracy_sections, xr_strlen(tracy_sections));
#endif

    // destroy_queue may grow while its objects are relcased (a callback destroying something else): relcase the
    // new part as a batch of its own instead of leaving it out
    for (size_t done = 0; done < destroy_queue.size();)
    {
        flush_destroy_child_scan(); // B1: the children of the part a callback queued
        m_relcase_objects.assign(destroy_queue.begin() + done, destroy_queue.end());
        done = destroy_queue.size();

        m_relcase_sorted.assign(m_relcase_objects.begin(), m_relcase_objects.end());
        std::sort(m_relcase_sorted.begin(), m_relcase_sorted.end());
        for (IGameObject* O : m_relcase_objects)
            m_relcase_id_marks[O->ID()] = 1;

        RelcaseBatch batch;
        batch.objects = m_relcase_objects.data();
        batch.count = static_cast<u32>(m_relcase_objects.size());
        batch.sorted = m_relcase_sorted.data();
        batch.id_marks = m_relcase_id_marks;
        // R2 / the callback scan (32-frame-spikes.md): the prefilter of contains(), cleared with the ID marks
        for (const IGameObject* O : m_relcase_objects)
        {
            const u32 h = RelcaseBatch::ptr_hash(O);
            s_relcase_ptr_bits[h >> 6] |= u64(1) << (h & 63);
        }
        batch.ptr_bits = s_relcase_ptr_bits;

        relcase_objects_batch(batch);
        {
            ZoneScopedN("ol_Destroy_sound");
            PERF_SCOPE(ol_relcase_sound);
            for (u32 it = batch.count; it-- > 0;)
                g_pGameLevel->Sound->object_relcase(batch.objects[it]);
        }
        relcase_callbacks_batch(batch);

        for (IGameObject* O : m_relcase_objects)
            m_relcase_id_marks[O->ID()] = 0;
        for (const IGameObject* O : m_relcase_objects)
        {
            const u32 h = RelcaseBatch::ptr_hash(O);
            s_relcase_ptr_bits[h >> 6] &= ~(u64(1) << (h & 63));
        }
    }
    m_relcase_objects.clear();
    m_relcase_sorted.clear();

    {
        ZoneScopedN("ol_Destroy_net");
        PERF_SCOPE(ol_relcase_net);
        for (int it = destroy_queue.size() - 1; it >= 0; it--)
        {
            IGameObject* O = destroy_queue[it];
// Msg ("Object [%x]", O);
#ifdef DEBUG
            if (debug_destroy)
                Msg("Destroying object[%x][%x] [%d][%s] frame[%d]", dynamic_cast<void*>(O), O, O->ID(), O->cName().c_str(),
                    Device.dwFrame);
#endif // DEBUG
            // 37-destroy-relcase-smooth.md: net_Destroy (~54 us an object in the offline wave) split from the
            // unregister + delete; the zone names the object (section) in Tracy
            {
                ZoneScopedN("ol_net_Destroy_obj");
#ifdef TRACY_ENABLE
                if (TracyIsConnected)
                    ZoneText(O->cNameSect().c_str(), O->cNameSect().size());
#endif
                PERF_SCOPE(relcase_net_destroy_call);
                O->net_Destroy();
            }
            {
                ZoneScopedN("ol_Destroy_free");
                PERF_SCOPE(relcase_net_free);
                Destroy(O);
            }
        }
    }
    destroy_queue.clear();
    // B1: a setDestroy during the net_Destroy calls above would leave a stale scan index into the cleared queue
    m_destroy_child_scan_from = destroy_child_scan_none;

#if XR_PERF_METRICS
    if (report)
    {
        const u32 now_ms = CPU::GetTicks();
        if (!s_relcase_window_start_ms)
            s_relcase_window_start_ms = now_ms;
        else if (now_ms - s_relcase_window_start_ms >= 5000)
            relcase_report_flush(now_ms);
    }
#endif
}

// P17: one net_RelcaseBatch per active and sleeping object. Containers shared by several objects
// (group memory lists, agent managers) are cleaned of the whole batch by the first object that reaches them
// (relcase_first_visit), see CVisualMemoryManager::remove_links and others in xrGame.
void CObjectList::relcase_objects_batch(const RelcaseBatch& batch)
{
    m_relcase_visited.clear();
    std::fill(std::begin(m_relcase_visited_recent), std::end(m_relcase_visited_recent), nullptr);
    m_relcase_visited_recent_pos = 0;
    m_relcase_batch = &batch;
    // The parallel relcase (32-frame-spikes.md, always on): objects may put off their own part (relcase_defer_parallel)
    // while the active pass runs; the stamp tells them apart from the previous batch (0 is "never")
    if (++m_relcase_batch_stamp == 0)
        m_relcase_batch_stamp = 1;
    m_relcase_deferred.clear();
    m_relcase_parallel_accepting = true;
#if XR_PERF_METRICS
    const bool report = relcase_report_enabled();
#endif
    // by index: nothing here is meant to change the lists, but an index never dangles if something does
    [[maybe_unused]] const u32 skipped_before = ol_relcase_noop_skipped; // counted by CGameObject (xrGame)
    [[maybe_unused]] const u32 script_skipped_before = ol_relcase_noop_script_skipped; // 37-destroy-relcase-smooth.md
    {
        ZoneScopedN("ol_Destroy_relcase_act");
        PERF_SCOPE(ol_relcase_act);
        {
            // Everything of the active pass but the put off parts (with the relcase report the stalkers' time there is
            // the shared part only)
            PERF_SCOPE(relcase_serial_tail);
            for (size_t i = 0; i < objects_active.size(); ++i)
            {
                IGameObject* O = objects_active[i];
#if XR_PERF_METRICS
                const u64 t0 = report ? xray::perf::Ticks() : 0;
                O->net_RelcaseBatch(batch);
                if (report)
                    relcase_profile_object(O, xray::perf::Ticks() - t0, batch.count);
#else
                O->net_RelcaseBatch(batch);
#endif
            }
        }
        // the parts put off in the active pass run here, before the sleeping pass
        m_relcase_parallel_accepting = false;
        if (!m_relcase_deferred.empty())
            relcase_run_deferred(batch);
    }
    [[maybe_unused]] const u32 skipped_active = ol_relcase_noop_skipped;
    PERF_ADD(relcase_active_skipped, skipped_active - skipped_before);
    {
        ZoneScopedN("ol_Destroy_relcase_sleep");
        PERF_SCOPE(ol_relcase_sleep);
        // 37-destroy-relcase-smooth.md (always on since 2026-10-18, see plan 41): the sleeping stalkers (the corpses
        // mostly) put off their own part as in the active pass, it runs right after this pass. The same argument as
        // there: each part touches only the lists of its stalker and reaches the group lists through
        // relcase_first_visit (seeded with all that the serial passes and the first parallel phase visited); the
        // classes of this pass that stay serial (monsters, zones, explosives, boxes, script zones) do not read the
        // stalkers' own lists, so they may run before those parts. A stalker already put off in the active pass (a
        // callback moved it here) does not put off again (the batch stamp). The sound, the callbacks and the HUD run
        // after the parts, as before.
        m_relcase_parallel_accepting = true;
        for (size_t i = 0; i < objects_sleeping.size(); ++i)
        {
            IGameObject* O = objects_sleeping[i];
#if XR_PERF_METRICS
            const u64 t0 = report ? xray::perf::Ticks() : 0;
            O->net_RelcaseBatch(batch);
            if (report)
                relcase_profile_object(O, xray::perf::Ticks() - t0, batch.count);
#else
            O->net_RelcaseBatch(batch);
#endif
        }
        m_relcase_parallel_accepting = false;
        if (!m_relcase_deferred.empty())
        {
            PERF_ADD(relcase_sleep_deferred, m_relcase_deferred.size());
            PERF_SCOPE(relcase_sleep_parallel_wall);
            relcase_run_deferred(batch);
        }
    }
    PERF_ADD(relcase_sleeping_skipped, ol_relcase_noop_skipped - skipped_active);
    PERF_ADD(relcase_script_noop_skipped, ol_relcase_noop_script_skipped - script_skipped_before);
    m_relcase_batch = nullptr;
}

void CObjectList::relcase_defer_parallel(void* context, RELCASE_DEFERRED_FN fn, RELCASE_DEFERRED_FN finish)
{
    VERIFY(m_relcase_parallel_accepting && context && fn);
    m_relcase_deferred.push_back({context, fn, finish});
}

// The parallel relcase: the own parts the active pass put off (CAI_Stalker::net_RelcaseBatchOwn), right after it.
// Every part touches only its object's lists; the group memory lists shared by several objects go to the first one
// that reaches them through relcase_first_visit, here the lock free set seeded with what the active pass visited (a
// monster of the same group may have cleaned a list already). The order of the parts does not matter (each list is
// cleaned of the whole batch, nothing is re-selected), so the result is the one of the serial pass with these parts at
// the end of the active list. A small batch of parts runs here, in order, with the serial set.
// M1 (37-destroy-relcase-smooth.md): then the finish of every part that has one, on this thread, in the order the parts
// were put off - after the phase, so it sees all the lists of the batch cleaned (the group ones included).
void CObjectList::relcase_run_deferred(const RelcaseBatch& batch)
{
    {
        ZoneScopedN("ol_Destroy_relcase_parallel");
        PERF_SCOPE(relcase_parallel_wall);
        const size_t count = m_relcase_deferred.size();
        PERF_ADD(relcase_parallel_tasks, count);
        if (count < relcase_parallel_min || !TaskScheduler)
        {
            for (const RelcaseDeferred& deferred : m_relcase_deferred)
                deferred.fn(deferred.context, batch);
        }
        else
        {
            if (!m_relcase_visited_mt)
                m_relcase_visited_mt = xr_new<RelcaseVisitedSet>();
            RelcaseVisitedSet& visited = *m_relcase_visited_mt;
            visited.reserve(m_relcase_visited.size() + 3 * count + 16);
            for (const void* container : m_relcase_visited)
                visited.insert(container);
            const u32 seeded = visited.used_count.load(std::memory_order_relaxed);

            // read by the workers: written before the tasks are added and after they all finished
            m_relcase_parallel_phase = true;
            const RelcaseDeferred* const deferred = m_relcase_deferred.data();
            xr_parallel_for(TaskRange<size_t>(0, count, relcase_parallel_grain),
                [deferred, &batch](const TaskRange<size_t>& range)
            {
                for (size_t i = range.begin(); i != range.end(); ++i)
                    deferred[i].fn(deferred[i].context, batch);
            });
            m_relcase_parallel_phase = false;

            // the sleeping pass may still visit containers: it must see the ones visited here
            visited.drain(seeded, m_relcase_visited);
        }
    }
    {
        ZoneScopedN("ol_Destroy_relcase_finish");
        for (const RelcaseDeferred& deferred : m_relcase_deferred)
        {
            if (deferred.finish)
                deferred.finish(deferred.context, batch);
        }
    }
    m_relcase_deferred.clear();
}

// P17: the relcase callbacks get the batch at once when they can take it (Feel::Vision), the others
// one call per destroyed object as before; the HUD once per destroyed object - vanilla called it once per callback
// and destroyed object (thousands of identical calls), the result is the same.
void CObjectList::relcase_callbacks_batch(const RelcaseBatch& batch)
{
    ZoneScopedN("ol_Destroy_callbacks");
    PERF_SCOPE(ol_relcase_cb);
    // Snapshot: a callback may destroy another object whose ~pure_relcase calls relcase_unregister() (see above).
    // A member reused from batch to batch (~3500 entries, P17b): no allocation per frame with a destroy; this function
    // is not re-entered (only process_destroy_queue calls it, callbacks do not run the object list update).
    m_relcase_callbacks_snapshot.assign(m_relcase_callbacks.begin(), m_relcase_callbacks.end());
    // The parallel relcase (32-frame-spikes.md): the batch callbacks that only drop their own pointers (Feel::Vision, see
    // pure_relcase) run first, on the task workers - nothing runs between the snapshot and them, and none of them reads
    // what another one or a serial callback changes; the others after them, serially in the snapshot order. Few of
    // them - all serially.
    bool parallel_done = false;
    if (TaskScheduler)
    {
        m_relcase_callbacks_parallel.clear();
        for (const SRelcasePair& pair : m_relcase_callbacks_snapshot)
        {
            if (pair.m_BatchParallel && pair.m_BatchCallback)
                m_relcase_callbacks_parallel.push_back(pair);
        }
        const size_t count = m_relcase_callbacks_parallel.size();
        if (count >= relcase_parallel_min)
        {
            ZoneScopedN("ol_Destroy_callbacks_parallel");
            PERF_SCOPE(relcase_cb_parallel_wall);
            PERF_ADD(relcase_cb_parallel_tasks, count);
            PERF_ADD(ol_relcase_cb_calls, count);
            const SRelcasePair* const pairs = m_relcase_callbacks_parallel.data();
            xr_parallel_for(TaskRange<size_t>(0, count, relcase_parallel_cb_grain),
                [pairs, &batch](const TaskRange<size_t>& range)
            {
                for (size_t i = range.begin(); i != range.end(); ++i)
                    pairs[i].m_BatchCallback(batch);
            });
            parallel_done = true;
        }
        m_relcase_callbacks_parallel.clear();
    }
    for (const SRelcasePair& pair : m_relcase_callbacks_snapshot)
    {
        if (pair.m_BatchCallback)
        {
            if (parallel_done && pair.m_BatchParallel)
                continue;
            pair.m_BatchCallback(batch);
            PERF_INC(ol_relcase_cb_calls);
            continue;
        }
        for (u32 it = 0; it < batch.count; ++it)
            pair.m_Callback(batch.objects[it]);
        PERF_ADD(ol_relcase_cb_calls, batch.count);
    }
    m_relcase_callbacks_snapshot.clear();
    PERF_SCOPE(relcase_cb_hud); // 32-frame-spikes.md: the HUD part of objects/relcase/callbacks
    for (u32 it = 0; it < batch.count; ++it)
        g_pGameLevel->pHUD->net_Relcase(batch.objects[it]);
    PERF_ADD(ol_relcase_hud_calls, batch.count);
}

bool CObjectList::relcase_first_visit(const void* container)
{
    // The parallel relcase: the parallel phase of relcase_run_deferred (any thread)
    if (m_relcase_parallel_phase)
        return m_relcase_visited_mt->insert(container);
    // the members of one group come one after another for every destroyed object: most calls hit the last few keys
    for (const void* recent : m_relcase_visited_recent)
    {
        if (recent == container)
            return false;
    }
    m_relcase_visited_recent[m_relcase_visited_recent_pos++ % std::size(m_relcase_visited_recent)] = container;
    if (std::find(m_relcase_visited.begin(), m_relcase_visited.end(), container) != m_relcase_visited.end())
        return false;
    m_relcase_visited.push_back(container);
    return true;
}

void CObjectList::net_Register(IGameObject* O)
{
    R_ASSERT(O);
    R_ASSERT(O->ID() < 0xffff);

    map_NETID[O->ID()] = O;
    m_destroy_origin[O->ID()] = destroy_origin_unknown; // P17: forget an origin noted for an earlier object with this ID
    //. map_NETID.insert(std::make_pair(O->ID(),O));
    // Msg ("-------------------------------- Register: %s",O->cName());
}

void CObjectList::net_Unregister(IGameObject* O)
{
    // R_ASSERT (O->ID() < 0xffff);
    if (O->ID() < 0xffff) // demo_spectator can have 0xffff
        map_NETID[O->ID()] = NULL;
    /*
     xr_map<u32,IGameObject*>::iterator it = map_NETID.find(O->ID());
     if ((it!=map_NETID.end()) && (it->second == O)) {
     // Msg ("-------------------------------- Unregster: %s",O->cName());
     map_NETID.erase(it);
     }
     */
}

int g_Dump_Export_Obj = 0;

u32 CObjectList::net_Export(NET_Packet* _Packet, u32 start, u32 max_object_size)
{
    if (g_Dump_Export_Obj)
        Msg("---- net_export --- ");

    NET_Packet& Packet = *_Packet;
    u32 position;
    for (; start < objects_active.size() + objects_sleeping.size(); start++)
    {
        IGameObject* P =
            (start < objects_active.size()) ? objects_active[start] : objects_sleeping[start - objects_active.size()];
        if (P->net_Relevant() && !P->getDestroy())
        {
            Packet.w_u16(u16(P->ID()));
            Packet.w_chunk_open8(position);
            // Msg ("cl_export: %d '%s'",P->ID(),*P->cName());
            P->net_Export(Packet);

#ifdef DEBUG
            {
                u32 size = u32(Packet.w_tell() - position) - sizeof(u8);
                if (size >= 256)
                {
                    xrDebug::Fatal(DEBUG_INFO, "Object [%s][%d] exceed network-data limit\n size=%d, Pend=%d, Pstart=%d",
                    P->cName().c_str(), P->ID(), size, Packet.w_tell(), position);
                }
            }
#endif
            if (g_Dump_Export_Obj)
            {
                u32 size = u32(Packet.w_tell() - position) - sizeof(u8);
                Msg("* %s : %d", P->cNameSect().c_str(), size);
            }
            Packet.w_chunk_close8(position);
            // if (0==(--count))
            // break;
            if (max_object_size >= (NET_PacketSizeLimit - Packet.w_tell()))
                break;
        }
    }
    if (g_Dump_Export_Obj)
        Msg("------------------- ");
    return start + 1;
}

int g_Dump_Import_Obj = 0;

void CObjectList::net_Import(NET_Packet* Packet)
{
    if (g_Dump_Import_Obj)
        Msg("---- net_import --- ");

    while (!Packet->r_eof())
    {
        u16 ID;
        Packet->r_u16(ID);
        u8 size;
        Packet->r_u8(size);
        IGameObject* P = net_Find(ID);
        if (P)
        {
            u32 rsize = Packet->r_tell();

            P->net_Import(*Packet);

            if (g_Dump_Import_Obj)
                Msg("* %s : %d - %d", P->cNameSect().c_str(), size, Packet->r_tell() - rsize);
        }
        else
            Packet->r_advance(size);
    }

    if (g_Dump_Import_Obj)
        Msg("------------------- ");
}

/*
IGameObject* CObjectList::net_Find(u16 ID)
{

xr_map<u32,IGameObject*>::iterator it = map_NETID.find(ID);
return (it==map_NETID.end())?0:it->second;
}
*/
void CObjectList::Load()
{
    R_ASSERT(/*map_NETID.empty() &&*/ objects_active.empty() && destroy_queue.empty() && objects_sleeping.empty());
}

void CObjectList::Unload()
{
    ZoneScoped;

    if (objects_sleeping.size() || objects_active.size())
        Msg("! objects-leaked: %d", objects_sleeping.size() + objects_active.size());

    // Destroy objects
    while (objects_sleeping.size())
    {
        IGameObject* O = objects_sleeping.back();
        Msg("! [%x] s[%4d]-[%s]-[%s]", O, O->ID(), O->cNameSect().c_str(), O->cName().c_str());
        O->setDestroy(true);
        flush_destroy_child_scan(); // B1: its children are marked right away, as before

#ifdef DEBUG
        if (debug_destroy)
            Msg("Destroying object [%d][%s]", O->ID(), O->cName().c_str());
#endif
        O->net_Destroy();
        Destroy(O);
    }
    while (objects_active.size())
    {
        IGameObject* O = objects_active.back();
        Msg("! [%x] a[%4d]-[%s]-[%s]", O, O->ID(), O->cNameSect().c_str(), O->cName().c_str());
        O->setDestroy(true);
        flush_destroy_child_scan(); // B1: its children are marked right away, as before

#ifdef DEBUG
        if (debug_destroy)
            Msg("Destroying object [%d][%s]", O->ID(), O->cName().c_str());
#endif
        O->net_Destroy();
        Destroy(O);
    }

    // Unload() destroys objects directly; setDestroy(true) above pushed them into destroy_queue.
    // Clear the queue so ~CObjectList() assertion (destroy_queue.empty()) does not fail.
    destroy_queue.clear();
    m_destroy_child_scan_from = destroy_child_scan_none;
}

IGameObject* CObjectList::Create(pcstr name)
{
    IGameObject* O = g_pGamePersistent->ObjectPool.create(name);
    // Msg("CObjectList::Create [%x]%s", O, name);
    objects_sleeping.push_back(O);
    return O;
}

void CObjectList::Destroy(IGameObject* game_obj)
{
    if (nullptr == game_obj)
        return;
    net_Unregister(game_obj);

    {
        // Always remove the object from list of own crows. The object may be not a crow.
        auto iter = std::find(m_primary_crows.begin(), m_primary_crows.end(), game_obj);
        if (iter != m_primary_crows.end())
            m_primary_crows.erase(iter);

        for (auto& crows_list : m_secondary_crows)
        {
            auto iter = std::find(crows_list.begin(), crows_list.end(), game_obj);
            if (iter != crows_list.end())
                crows_list.erase(iter);
        }
    }

    // Remove the object from list of active objects if the object is active,
    // either remove it from list of sleeping objects if it is sleeping
    // and throw fatal error if the object is neither active nor sleeping
    // 37-destroy-relcase-smooth.md: the linear find + erase of the lists (objects/net_free/lists)
    {
        ZoneScopedN("ol_Destroy_lists");
        PERF_SCOPE(ol_destroy_lists);
        auto iter = std::find(objects_active.begin(), objects_active.end(), game_obj);
        if (iter != objects_active.end())
        {
            // this object is active, so remove it from the list
            objects_active.erase(iter);
            // check that the object does not belong to list of sleeping object too
            VERIFY(std::find(objects_sleeping.begin(), objects_sleeping.end(), game_obj) == objects_sleeping.end());
        }
        else
        {
            iter = std::find(objects_sleeping.begin(), objects_sleeping.end(), game_obj);
            if (iter == objects_sleeping.end())
                FATAL("! Unregistered object being destroyed");
            objects_sleeping.erase(iter);

        }
    }

    ZoneScopedN("ol_Destroy_pool");
    PERF_SCOPE(ol_destroy_pool);
    g_pGamePersistent->ObjectPool.destroy(game_obj);
}

void CObjectList::relcase_register(RELCASE_CALLBACK cb, int* ID)
{
#ifdef DEBUG
    RELCASE_CALLBACK_VEC::iterator It = std::find(m_relcase_callbacks.begin(), m_relcase_callbacks.end(), cb);
    VERIFY(It == m_relcase_callbacks.end());
#endif
    *ID = m_relcase_callbacks.size();
    m_relcase_callbacks.push_back(SRelcasePair(ID, cb));
}

void CObjectList::relcase_register(RELCASE_CALLBACK cb, RELCASE_BATCH_CALLBACK batch_cb, int* ID)
{
    relcase_register(cb, batch_cb, ID, false);
}

void CObjectList::relcase_register(RELCASE_CALLBACK cb, RELCASE_BATCH_CALLBACK batch_cb, int* ID, bool batch_parallel)
{
#ifdef DEBUG
    RELCASE_CALLBACK_VEC::iterator It = std::find(m_relcase_callbacks.begin(), m_relcase_callbacks.end(), cb);
    VERIFY(It == m_relcase_callbacks.end());
#endif
    *ID = m_relcase_callbacks.size();
    m_relcase_callbacks.push_back(SRelcasePair(ID, cb, batch_cb, batch_parallel));
}

void CObjectList::relcase_unregister(int* ID)
{
    VERIFY(m_relcase_callbacks[*ID].m_ID == ID);
    m_relcase_callbacks[*ID] = m_relcase_callbacks.back();
    *m_relcase_callbacks.back().m_ID = *ID;
    m_relcase_callbacks.pop_back();
}

void CObjectList::dump_list(Objects& v, pcstr reason)
{
#ifdef DEBUG
    for (auto& it : v)
        Msg("%x - name [%s] ID[%d] parent[%s] getDestroy()=[%s]", it, it->cName().c_str(), it->ID(),
        it->H_Parent() ? it->H_Parent()->cName().c_str() : "", it->getDestroy() ? "yes" : "no");
#endif // #ifdef DEBUG
}

bool CObjectList::dump_all_objects()
{
    dump_list(destroy_queue, "destroy_queue");
    dump_list(objects_active, "objects_active");
    dump_list(objects_sleeping, "objects_sleeping");
    dump_list(m_primary_crows, "m_own_crows");
    for (auto& crows_list : m_secondary_crows)
    {
        dump_list(crows_list, "m_other_crows");
    }
    return false;
}

void CObjectList::register_object_to_destroy(IGameObject* object_to_destroy)
{
    VERIFY(!registered_object_to_destroy(object_to_destroy));
    // Msg("CObjectList::register_object_to_destroy [%x]", object_to_destroy);
    destroy_queue.push_back(object_to_destroy);

    // B1 (30-game-events.md, always on since 2026-10-18): flush_destroy_child_scan looks for its children, one walk for
    // all the objects queued until then
    if (m_destroy_child_scan_from == destroy_child_scan_none)
        m_destroy_child_scan_from = destroy_queue.size() - 1;
}

// 30-game-events.md, B1: the walk of register_object_to_destroy for all objects queued
// since the last call at once. A live object whose parent is one of them is destroyed with the same message as before;
// it joins the queue, so the next round looks for its own children (grandchildren) until no new one is found.
void CObjectList::flush_destroy_child_scan()
{
    if (m_destroy_child_scan_from == destroy_child_scan_none)
        return;
    ZoneScopedN("ol_destroy_child_scan");
    PERF_SCOPE(ol_destroy_child_scan);
    while (m_destroy_child_scan_from < destroy_queue.size())
    {
        xr_vector<const IGameObject*>& parents = m_destroy_child_scan_parents;
        parents.assign(destroy_queue.begin() + m_destroy_child_scan_from, destroy_queue.end());
        m_destroy_child_scan_from = destroy_queue.size();
        std::sort(parents.begin(), parents.end());
        PERF_ADD(ol_destroy_child_scan_objects, objects_active.size() + objects_sleeping.size());
        // setDestroy below only appends to destroy_queue (B1): the object lists do not change
        const auto scan = [&](const Objects& objects) {
            for (IGameObject* O : objects)
            {
                if (O->getDestroy())
                    continue;
                IGameObject* parent = O->H_Parent();
                // every queued object has getDestroy() set: a cheap filter before the search
                if (!parent || !parent->getDestroy() || !std::binary_search(parents.begin(), parents.end(), parent))
                    continue;
                Msg("setDestroy called, but not-destroyed child found parent[%d] child[%d]", parent->ID(), O->ID(),
                    Device.dwFrame);
                O->setDestroy(true);
            }
        };
        scan(objects_active);
        scan(objects_sleeping);
    }
    m_destroy_child_scan_parents.clear();
    m_destroy_child_scan_from = destroy_child_scan_none;
}

IC CObjectList::Objects& CObjectList::get_crows()
{
    const size_t list_id = TaskScheduler->GetCurrentWorkerID();
    // Not a registered TaskManager worker (today: CPHWorld's dedicated physics thread, reachable via
    // NearCallback -> EnableObject -> activate -> o_activate -> MakeMeCrow during Collide()) - route to the
    // one reserved extra slot (see the +1 in CObjectList::CObjectList()) instead of indexing out of bounds.
    if (list_id >= m_secondary_crows.size() - 1)
        return m_secondary_crows.back();
    return m_secondary_crows[list_id];
}

void CObjectList::o_crow(IGameObject* O)
{
    Objects& crows = get_crows();
    VERIFY(std::find(crows.begin(), crows.end(), O) == crows.end());
    crows.push_back(O);

    O->SetCrowUpdateFrame(Device.dwFrame);
}

#ifdef DEBUG
bool CObjectList::registered_object_to_destroy(const IGameObject* object_to_destroy) const
{
    return (std::find(destroy_queue.begin(), destroy_queue.end(), object_to_destroy) != destroy_queue.end());
}
#endif // DEBUG
