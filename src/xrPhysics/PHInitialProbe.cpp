#include "StdAfx.h"
#include "Physics.h"

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
#include "PHControllerGeometry.h"
#include "xrCore/Threading/ParallelFor.hpp"
#include "xrEngine/device.h"
#include "xrCore/Threading/TaskManager.hpp"
#include <mutex>
#include <unordered_map>
#include <xmmintrin.h>

extern CPHWorld* ph_world;

namespace ph_initial
{
using namespace ph_controller;
namespace
{
constexpr u32 lanes = 4;
constexpr u32 maxPairs = 96;
struct Bounds
{
    dReal low[3], high[3];
    u32 index;
    bool scheduled;
};

// A registration outlives the space while the owner retains its stamp.
// Workers receive shapes and indices only, never ODE pointers.
struct Batch
{
    xr_vector<Shape> shapes;
    xr_vector<Fvector> velocities;
    xr_vector<Bounds> order;
    xr_vector<Row> output;
    std::atomic<u32> completed[lanes]{};
    std::atomic<bool> stop{};
    bool emptyOnly{};
    dReal maxWidth{};
    unsigned fp{};
};

struct ShadowStats
{
    u32 frames{}, registered{}, captured{}, trials{}, covered{}, initialEqual{}, decisionEqual{}, positionEqual{};
    u32 serialPairs{}, compared{}, exact{}, missing{}, changedSelf{}, changedOther{}, earlier{}, orderDiff{}, setDiff{};
    u64 snapshot{}, compute{}, verify{}, narrow{};
};
thread_local ShadowStats totals;
struct Trial
{
    u32 slot{}, actual{};
    bool changed{}, unordered{};
};
thread_local Trial trial;

struct Stats
{
    u32 stepCalls{}, stepApplied{}, stepHits{};
    u32 frames{}, probes{}, seen{}, shapes{}, rows{}, ready{}, pairs{}, predicted{}, calls{};
    u32 absent{}, late{}, stale{}, applied{}, contacts{}, empty{}, compared{}, rejected{}, errors{};
    u32 liveChecked{}, liveMismatch{};
    u32 fastHits{}, fallback{};
    u32 checked{}, unsafe{}, conservative{}, staleBoth{}, changed{}, unsupported{}, pendingLocal{};
    u64 revisionCost{}, fullCost{}, stampCost{};
    u64 capture{}, submit{}, retire{}, validate{}, reference{};
};

struct State
{
    struct Recent
    {
        u32 last{}, owner{}, slot{};
        bool queried{};
        u32 tested{u32(-1)};
        Stamp stamp;
    };
    std::unordered_map<uintptr_t, Recent> lookup;
    xr_vector<uintptr_t> keys;
    std::shared_ptr<Batch> current, spare;
    u32 frame{u32(-1)};
    Stats stats;
    bool verify{}, reject{};
};
thread_local std::unique_ptr<State> state;
thread_local dGeomID probing = nullptr;

bool emptyFilter()
{
    static const bool on = strstr(Core.Params, "-ucl_probe_empty") != nullptr;
    return on;
}

bool shadowEnabled()
{
    static const bool on = strstr(Core.Params, "-ucl_probe_shadow") != nullptr;
    return on;
}

bool fastEnabled()
{
    static const bool on = !shadowEnabled() && strstr(Core.Params, "-ucl_probe_fast") != nullptr;
    return on;
}

bool movingShadow()
{
    static const bool on = strstr(Core.Params, "-move_shadow") != nullptr;
    return on;
}

bool enabled()
{
    static const bool on = !strstr(Core.Params, "-no_ucl_probe") &&
        (movingShadow() || shadowEnabled() || fastEnabled() || emptyFilter() || strstr(Core.Params, "-ucl_probe_batch") || strstr(Core.Params, "-ucl_probe_verify"));
    return on;
}

// Keys in the three-frame history are hints, never pointers to dereference.
// Only the live registry can supply spaces during capture. Removal precedes
// destruction of any child. No lock is held during jobs or contact callbacks.
std::mutex registryLock;
struct Geometry
{
    Shape shape{};
    Live live{};
    u64 revision{};
    Reader source{};
    bool valid{};
};

bool cacheShadow()
{
    static const bool on = strstr(Core.Params, "-npc_geom_shadow") != nullptr;
    return on;
}

bool cacheEnabled()
{
    static const bool on = cacheShadow() || strstr(Core.Params, "-npc_geom_reuse");
    return on;
}

struct Entry
{
    dSpaceID space{};
    std::shared_ptr<Registration> token;
    std::unique_ptr<Geometry> geometry;
};
std::unordered_map<uintptr_t, Entry> registry;

u64 observe(dGeomID geom, Registration& stamp, Stats& stats)
{
    if (geom->gflags & GEOM_REV_PENDING)
    {
        geom->gflags &= ~GEOM_REV_PENDING;
        ++stamp.revision;
        ++stats.changed;
    }
    return stamp.revision;
}

// Called under registryLock after readShape has validated all four parts.
void snapshot(const Entry& entry, const Live& live, Stamp& stamp, Stats& stats)
{
    if (!entry.token || !(entry.space->gflags & GEOM_REV_TRACKED))
    {
        ++stats.unsupported;
        stamp = {};
        return;
    }
    // SetBox can leave cached world poses stale until each wrapper recomputes its AABB.
    for (auto* part : live.geom)
        if (part->gflags & GEOM_REV_LOCAL)
        {
            ++stats.pendingLocal;
            stamp = {};
            return;
        }
    if (stamp.registration != entry.token)
        stamp.registration = entry.token;
    stamp.revision = observe(entry.space, *entry.token, stats);
    stamp.live = live;
}

bool resolveLive(dGeomID geom, const Stamp& expected, Stats& stats, Live& live)
{
    const auto& token = expected.registration;
    if (!token || !token->alive.load(std::memory_order_acquire) || !(geom->gflags & GEOM_REV_TRACKED) ||
        observe(geom, *token, stats) != expected.revision || static_cast<dxSpace*>(geom)->lock_count)
        return false;
    live = expected.live;
    return true;
}

bool sameLive(const Live& a, const Live& b)
{
    return a.body == b.body && std::equal(a.geom, a.geom + parts, b.geom);
}

// registryLock protects the registration and its cache across owner handoffs.
// The caller must also own the physics phase, as for readShape.
bool readRegistered(Entry& entry, Shape& shape, Live& live, Reader reader)
{
    auto* space = entry.space;
    if (!entry.geometry || !entry.token || !(space->gflags & GEOM_REV_TRACKED))
        return readShape(space, shape, live);

    struct Counts
    {
        u32 reads{}, hits{}, refreshed{}, blocked{}, errors{}, from[2]{};
    };
    static Counts counters[2];
    auto& count = counters[static_cast<u32>(reader)];
    auto& cached = *entry.geometry;
    if (space->gflags & GEOM_REV_PENDING)
    {
        space->gflags &= ~GEOM_REV_PENDING;
        ++entry.token->revision;
    }
    const auto revision = entry.token->revision;
    const bool hit = cached.valid && cached.revision == revision && !space->lock_count;
    bool ok = true;
    if (hit && !cacheShadow())
    {
        shape = cached.shape;
        live = cached.live;
    }
    else
    {
        ok = readShape(space, shape, live);
        if (hit && (!ok || !sameLive(cached.live, live) || std::memcmp(&cached.shape, &shape, sizeof(shape))))
        {
            ++count.errors;
            Msg("! [npc_geom_diff] reader=%u revision=%llu", static_cast<u32>(reader),
                static_cast<unsigned long long>(revision));
            cached.valid = false;
        }
    }
    if (hit)
    {
        ++count.hits;
        ++count.from[static_cast<u32>(cached.source)];
    }
    else
    {
        cached.valid = false;
        if (ok && std::none_of(live.geom, live.geom + parts,
                [](dGeomID part) { return part->gflags & GEOM_REV_LOCAL; }))
        {
            cached = {shape, live, revision, reader, true};
            ++count.refreshed;
        }
        else
            ++count.blocked;
    }
    if (++count.reads == 8192 || count.errors)
    {
        Msg("* [npc_geom] reader=%u reads=%u hits=%u refresh=%u blocked=%u probe=%u step=%u errors=%u",
            static_cast<u32>(reader), count.reads, count.hits, count.refreshed, count.blocked,
            count.from[0], count.from[1], count.errors);
        count = {};
    }
    return ok;
}

void capture(State& owner, Batch& batch)
{
    std::lock_guard guard(registryLock);
    if (movingShadow())
    {
        totals.registered += u32(registry.size());
        for (const auto& entry : registry)
        {
            auto& recent = owner.lookup[entry.first];
            recent.last = recent.owner = owner.frame;
            recent.queried = true;
        }
    }
    for (auto it = owner.lookup.begin(); it != owner.lookup.end();)
    {
        auto& recent = it->second;
        const auto key = it->first;
        const auto liveSpace = registry.find(key);
        if (owner.frame - recent.last > 3 || liveSpace == registry.end())
        {
            it = owner.lookup.erase(it);
            continue;
        }
        ++it;
        recent.slot = 0;
        ++owner.stats.seen;
        Shape shape{};
        Live live;
        if (!readRegistered(liveSpace->second, shape, live, Reader::Probe))
            continue;
        Bounds box{};
        box.scheduled = recent.queried && owner.frame - recent.owner <= 3;
        box.index = u32(batch.shapes.size());
        for (u32 axis = 0; axis < 3; ++axis)
        {
            box.low[axis] = shape.part[0].bounds[axis * 2];
            box.high[axis] = shape.part[0].bounds[axis * 2 + 1];
            for (u32 k = 1; k < parts; ++k)
            {
                box.low[axis] = std::min(box.low[axis], shape.part[k].bounds[axis * 2]);
                box.high[axis] = std::max(box.high[axis], shape.part[k].bounds[axis * 2 + 1]);
            }
        }
        if (!_valid(box.low[0]) || !_valid(box.high[0]))
            continue;
        batch.maxWidth = std::max(batch.maxWidth, box.high[0] - box.low[0]);
        owner.keys.push_back(key);
        batch.shapes.push_back(shape);
        if (movingShadow())
        {
            const auto* v = dBodyGetLinearVel(live.body);
            batch.velocities.emplace_back().set(v[0], v[1], v[2]);
        }
        if (shadowEnabled() || fastEnabled())
        {
            const auto start = shadowEnabled() ? xray::perf::Ticks() : 0;
            snapshot(liveSpace->second, live, recent.stamp, owner.stats);
            if (shadowEnabled())
                owner.stats.stampCost += xray::perf::Ticks() - start;
        }
        batch.order.push_back(box);
    }
}

void run(const std::shared_ptr<Batch>& batch, u32 lane)
{
    ZoneScopedN("TryPosition/worker_contacts");
    if ((!movingShadow() && xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker) ||
        (_mm_getcsr() & 0xffc0u) != batch->fp)
        return;
    const auto& order = batch->order;
    u32 start = 0;
    for (u32 i = lane; i < order.size(); i += lanes)
    {
        if (batch->stop.load(std::memory_order_relaxed))
            return;
        auto& row = batch->output[i];
        row.pairs.clear();
        row.hits.clear();
        const auto& a = order[i];
        if (!a.scheduled)
        {
            batch->completed[lane].store(i + 1, std::memory_order_release);
            continue;
        }
        // Include neighbours inside the broadphase margin. Missing rows
        // and truncated searches never imply separation.
        const dReal pad = batch->emptyOnly ? dReal(0.02) : dReal(0);
        while (start < i && order[start].low[0] + batch->maxWidth + pad < a.low[0])
            ++start;
        u32 tested = 0;
        for (u32 j = start; j < order.size() && order[j].low[0] <= a.high[0] + pad; ++j)
        {
            const auto& b = order[j];
            if (i == j || b.high[0] + pad < a.low[0] || b.high[1] + pad < a.low[1] || b.low[1] > a.high[1] + pad ||
                b.high[2] + pad < a.low[2] || b.low[2] > a.high[2] + pad)
                continue;
            if (tested++ >= maxPairs)
                break;
            const auto& first = batch->shapes[a.index];
            const auto& second = batch->shapes[b.index];
            if (batch->emptyOnly)
            {
                // Only an explicit empty pair can bypass the live narrow phase.
                // Keep both directions separate, including after callbacks.
                if (scanPair<true>(first, second, row))
                    row.pairs.push_back({j, 0, 0});
                continue;
            }
            const auto begin = u32(row.hits.size());
            preparePair(first, second, row);
            row.pairs.push_back({j, begin, u32(row.hits.size())});
        }
        batch->completed[lane].store(i + 1, std::memory_order_release);
    }
}

void launch(State& owner)
{
    ZoneScopedN("TryPosition/capture");
    const auto start = xray::perf::Ticks();
    owner.frame = Device.dwFrame;
    owner.keys.clear();
    ++owner.stats.frames;
    auto batch = owner.spare ? std::move(owner.spare) : std::make_shared<Batch>();
    batch->emptyOnly = emptyFilter();
    batch->stop.store(false, std::memory_order_relaxed);
    for (auto& n : batch->completed)
        n.store(0, std::memory_order_relaxed);
    batch->shapes.clear();
    batch->velocities.clear();
    batch->order.clear();
    batch->maxWidth = 0;
    batch->fp = _mm_getcsr() & 0xffc0u;
    capture(owner, *batch);
    const auto size = u32(batch->order.size());
    owner.stats.shapes += size;
    std::sort(batch->order.begin(), batch->order.end(),
        [](const Bounds& a, const Bounds& b) { return a.low[0] < b.low[0]; });
    for (u32 i = 0; i < size; ++i)
        owner.lookup.at(owner.keys[batch->order[i].index]).slot = i + 1;
    if (batch->output.size() < size)
        batch->output.resize(size);
    owner.current = batch;
    const auto captured = xray::perf::Ticks();
    owner.stats.capture += captured - start;
    if (movingShadow())
    {
        totals.snapshot += captured - start;
        totals.captured += size;
        ++totals.frames;
        if (size)
            xr_parallel_for(TaskRange<u32>(0, lanes, 1), true, [batch](const TaskRange<u32>& range)
            {
                for (u32 i = range.begin(); i < range.end(); ++i)
                    run(batch, i);
            });
        totals.compute += xray::perf::Ticks() - captured;
        return;
    }
    for (u32 lane = 0; lane < lanes && lane < size; ++lane)
        TaskScheduler->AddTask([batch, lane] { run(batch, lane); });
    owner.stats.submit += xray::perf::Ticks() - captured;
}

} // namespace
} // namespace ph_initial

bool ph_controller::useGeometryCache()
{
    return ph_initial::cacheEnabled();
}

bool ph_controller::captureStep(dGeomID geom, Shape& shape, StepShape& saved)
{
    using namespace ph_initial;
    Live live{};
    std::lock_guard guard(registryLock);
    const auto it = registry.find(reinterpret_cast<uintptr_t>(geom));
    if (it == registry.end())
        return readShape(geom, shape, live);
    auto& entry = it->second;
    if (!readRegistered(entry, shape, live, Reader::Step))
        return false;
    if (entry.geometry && entry.geometry->valid)
    {
        saved.space = geom;
        saved.stamp = {entry.token, entry.geometry->revision, live};
    }
    return true;
}

bool ph_controller::validateStep(dGeomID geom, const Shape& shape, const StepShape& saved, Live& live)
{
    using namespace ph_initial;
    const auto& token = saved.stamp.registration;
    const bool hit = saved.space == geom && token && token->alive.load(std::memory_order_acquire) &&
        (geom->gflags & (GEOM_REV_PENDING | GEOM_REV_TRACKED)) == GEOM_REV_TRACKED &&
        token->revision == saved.stamp.revision && !static_cast<dxSpace*>(geom)->lock_count;
    if (hit && !cacheShadow())
    {
        live = saved.stamp.live;
        return true;
    }
    const bool valid = matchesShape(geom, shape, live);
    if (hit && (!valid || !sameLive(live, saved.stamp.live)))
        Msg("! [npc_geom_diff] contact");
    return valid;
}

namespace ph_initial
{
// Called in CollideIntoGroup after near_callback, before the first contact action.
// The original broadphase and reinit_single still see the entire ordered overlap.
static thread_local bool localStep;

// Private profiling bridge. All jobs finish here, before any live movement.
XRPHYSICS_API void beginMoveShadow()
{
    if (!movingShadow() || !ph_world || ph_world->IsStepRunningOnOtherThread() ||
        ph_world->Processing() || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount())
        return;
    if (!state)
        state = std::make_unique<State>();
    if (state->frame == Device.dwFrame)
        return;
    retire(false);
    if (totals.frames >= 32)
    {
        const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
        const auto& t = totals;
        Msg("* [move_shadow] frames=%u registered=%u captured=%u trials=%u covered=%u initial_equal=%u "
            "decision_equal=%u position_equal=%u serial_pairs=%u compared=%u exact=%u missing=%u self_changed=%u "
            "other_changed=%u earlier=%u order_diff=%u set_diff=%u snapshot_us=%.2f compute_us=%.2f verify_us=%.2f narrow_us=%.2f",
            t.frames, t.registered, t.captured, t.trials, t.covered, t.initialEqual, t.decisionEqual, t.positionEqual,
            t.serialPairs, t.compared, t.exact, t.missing, t.changedSelf, t.changedOther, t.earlier, t.orderDiff,
            t.setDiff, us(t.snapshot), us(t.compute), us(t.verify), us(t.narrow));
        totals = {};
    }
    launch(*state);
}

static void comparePair(dGeomID a, dGeomID b, const dContact* out, int n)
{
    auto& t = totals;
    ++t.serialPairs;
    const auto to = state->lookup.find(reinterpret_cast<uintptr_t>(b));
    if (!trial.slot || to == state->lookup.end() || !to->second.slot)
    {
        ++t.missing;
        trial.changed |= n != 0;
        return;
    }
    const auto& batch = *state->current;
    const u32 i = trial.slot - 1, j = to->second.slot - 1;
    const auto& row = batch.output[i];
    const auto it = std::find_if(row.pairs.begin(), row.pairs.end(), [j](const Pair& p) { return p.other == j; });
    Live left{}, right{};
    const bool own = matchesShape(a, batch.shapes[batch.order[i].index], left);
    const bool other = matchesShape(b, batch.shapes[batch.order[j].index], right);
    t.changedSelf += !own;
    t.changedOther += !other;
    t.earlier += !other && to->second.tested == state->frame;
    ++t.compared;
    const bool equal = own && other && (it == row.pairs.end() ? !n : matches(row, *it, left, right, out, n));
    t.exact += equal;
    trial.changed |= !equal;
    if (n)
    {
        const auto rank = std::count_if(row.pairs.begin(), it, [](const Pair& p) { return p.end != p.begin; });
        trial.unordered |= u32(rank) != trial.actual;
        ++trial.actual;
    }
}

// A contact veto and an unobstructed target are hypotheses, never solver results.
void finishShadow(dGeomID geom, const Fvector& start, const Fvector& target, const Fvector& end, bool blocked, bool ok)
{
    if (!state || !state->current || state->frame != Device.dwFrame)
        return;
    const auto tick = xray::perf::Ticks();
    ++totals.trials;
    if (trial.slot)
    {
        state->lookup.at(reinterpret_cast<uintptr_t>(geom)).tested = state->frame;
        const auto& row = state->current->output[trial.slot - 1];
        const u32 hits = u32(std::count_if(row.pairs.begin(), row.pairs.end(), [](const Pair& p) { return p.end != p.begin; }));
        ++totals.covered;
        totals.initialEqual += bool(hits) == blocked;
        totals.decisionEqual += !hits == ok;
        totals.positionEqual += (hits ? start : target).similar(end, EPS_L);
        totals.orderDiff += trial.unordered;
        totals.setDiff += trial.changed || hits != trial.actual;
    }
    totals.verify += xray::perf::Ticks() - tick;
}

int contacts(dGeomID a, dGeomID b, dContact* out, int limit)
{
    if (!probing || probing != a || !state)
        return -1;
    if (movingShadow())
    {
        const auto start = xray::perf::Ticks();
        const int n = dCollide(a, b, limit, &out[0].geom, sizeof(dContact));
        const auto tick = xray::perf::Ticks();
        totals.narrow += tick - start;
        comparePair(a, b, out, n);
        totals.verify += xray::perf::Ticks() - tick;
        return n;
    }
    ZoneScopedN("TryPosition/apply_contacts");
    auto& owner = *state;
    auto& stats = owner.stats;
    ++stats.calls;
    stats.stepCalls += localStep;
    const auto& batch = owner.current;
    auto& from = owner.lookup[reinterpret_cast<uintptr_t>(a)];
    from.last = from.owner = owner.frame;
    from.queried = true;
    auto& to = owner.lookup[reinterpret_cast<uintptr_t>(b)];
    to.last = owner.frame;
    if (!batch || !from.slot || !to.slot || !batch->order[from.slot - 1].scheduled ||
        (_mm_getcsr() & 0xffc0u) != batch->fp)
    {
        ++stats.absent;
        return -1;
    }
    const u32 i = from.slot - 1;
    if (batch->completed[i % lanes].load(std::memory_order_acquire) <= i)
    {
        ++stats.late;
        return -1;
    }
    const auto& row = batch->output[i];
    const auto it = std::find_if(row.pairs.begin(), row.pairs.end(), [&](const Pair& p) { return p.other + 1 == to.slot; });
    if (it == row.pairs.end() || it->end - it->begin >= u32(limit))
    {
        ++stats.absent;
        return -1;
    }
    // Predict before full validation. Never use a prediction to emit contacts.
    const bool shadow = shadowEnabled();
    Live cachedLeft, cachedRight;
    bool predicted = false;
    const auto predict = [&]
    {
        const auto before = xray::perf::Ticks();
        predicted = resolveLive(a, from.stamp, stats, cachedLeft) &&
            resolveLive(b, to.stamp, stats, cachedRight) && cachedLeft.body != cachedRight.body;
        stats.revisionCost += xray::perf::Ticks() - before;
    };
    // Alternate which check touches the live geometry first.
    if (shadow && (stats.checked & 1))
        predict();
    const u64 start = (owner.verify || shadow) ? xray::perf::Ticks() : 0;
    Live left, right;
    const auto& first = batch->shapes[batch->order[i].index];
    const auto& second = batch->shapes[batch->order[it->other].index];
    // A changed revision can still describe an identical pose after rollback.
    // Preserve the full comparison for every miss, including unsupported spaces.
    const bool fast = fastEnabled();
    const bool hit = fast && resolveLive(a, from.stamp, stats, left) &&
        resolveLive(b, to.stamp, stats, right) && left.body != right.body;
    if (fast)
        ++(hit ? stats.fastHits : stats.fallback);
    const bool valid = hit ||
        (matchesShape(a, first, left) && matchesShape(b, second, right) && left.body != right.body);
    const auto elapsed = (owner.verify || shadow) ? xray::perf::Ticks() - start : 0;
    if (shadow)
    {
        if (!(stats.checked & 1))
            predict();
        stats.fullCost += elapsed;
        ++stats.checked;
        stats.conservative += !predicted && valid;
        stats.staleBoth += !predicted && !valid;
        bool mismatch = false;
        if (predicted && valid)
        {
            ++stats.liveChecked;
            mismatch = !sameLive(left, cachedLeft) || !sameLive(right, cachedRight);
            stats.liveMismatch += mismatch;
        }
        if (predicted && (!valid || mismatch))
        {
            if (++stats.unsafe == 1)
                Msg("! [probe_shadow] unsafe frame=%u slots=%u,%u", owner.frame, i, it->other);
        }
    }
    if (!valid)
    {
        ++stats.stale;
        return -1;
    }
    const int count = int(it->end - it->begin);
    if (owner.verify)
    {
        stats.validate += elapsed;
        const auto serial = xray::perf::Ticks();
        const int n = dCollide(a, b, limit, &out[0].geom, sizeof(dContact));
        stats.reference += xray::perf::Ticks() - serial;
        ++stats.compared;
        if (!matches(row, *it, left, right, out, n))
        {
            ++stats.errors;
            return n;
        }
    }
    if (owner.reject)
    {
        ++stats.rejected;
        return -1;
    }
    writeContacts(a, row, *it, left, right, out);
    ++stats.applied;
    if (localStep)
    {
        ++stats.stepApplied;
        stats.stepHits += count;
    }
    stats.contacts += count;
    stats.empty += count == 0;
    return count;
}

void registerSpace(dSpaceID space)
{
    if ((!enabled() && !cacheEnabled()) || !space)
        return;
    std::lock_guard guard(registryLock);
    const auto key = reinterpret_cast<uintptr_t>(space);
    auto& entry = registry[key];
    entry.space = space;
    if ((shadowEnabled() || fastEnabled() || cacheEnabled()) && (space->gflags & GEOM_REV_CAPABLE))
    {
        if (!entry.token)
            entry.token = std::make_shared<Registration>();
        if (cacheEnabled() && !entry.geometry)
            entry.geometry = std::make_unique<Geometry>();
        space->gflags |= GEOM_REV_TRACKED;
    }
}

void forgetSpace(dSpaceID space)
{
    if ((!enabled() && !cacheEnabled()) || !space)
        return;
    std::lock_guard guard(registryLock);
    const auto it = registry.find(reinterpret_cast<uintptr_t>(space));
    if (it == registry.end())
        return;
    if (it->second.token)
    {
        it->second.token->alive.store(false, std::memory_order_release);
        space->gflags &= ~(GEOM_REV_TRACKED | GEOM_REV_PENDING);
    }
    registry.erase(it);
}

Scope::Scope(dGeomID owner) : previousStep(localStep), previous(probing)
{
    localStep = false;
    probing = nullptr;
    if (movingShadow())
    {
        trial = {};
        if (state && state->current && state->frame == Device.dwFrame)
        {
            probing = owner;
            const auto it = state->lookup.find(reinterpret_cast<uintptr_t>(owner));
            if (it != state->lookup.end() && it->second.slot)
            {
                const u32 i = it->second.slot - 1;
                if (state->current->completed[i % lanes].load(std::memory_order_acquire) > i &&
                    state->current->output[i].pairs.size() < maxPairs)
                    trial.slot = i + 1;
            }
        }
        return;
    }
    if (!enabled() || xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Main || !ph_world ||
        ph_world->IsStepRunningOnOtherThread() || ph_world->Processing() || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount())
        return;
    if (!state)
    {
        state = std::make_unique<State>();
        state->verify = strstr(Core.Params, "-ucl_probe_verify") != nullptr;
        state->reject = strstr(Core.Params, "-ucl_probe_reject") != nullptr;
    }
    if (state->frame != Device.dwFrame)
    {
        retire(false);
        launch(*state);
    }
    if (state->current)
    {
        probing = owner;
        ++state->stats.probes;
    }
}

void Scope::beginSteps() { localStep = true; }
Scope::~Scope() { probing = previous; localStep = previousStep; }

void retire(bool closing)
{
    if (closing)
    {
        std::lock_guard guard(registryLock);
        for (auto& entry : registry)
            if (entry.second.token)
                entry.second.token->alive.store(false, std::memory_order_release);
        registry.clear();
    }
    if (!state)
        return;
    if (closing)
    {
        if (state->current)
            state->current->stop.store(true, std::memory_order_relaxed);
        state.reset();
        return;
    }
    if (!state->current)
        return;
    ZoneScopedN("TryPosition/retire");
    const auto start = xray::perf::Ticks();
    auto& batch = state->current;
    auto& s = state->stats;
    batch->stop.store(true, std::memory_order_relaxed);
    const auto total = u32(batch->order.size());
    for (const auto& entry : batch->order)
        s.rows += entry.scheduled;
    u32 done = 0;
    for (u32 lane = 0; lane < lanes; ++lane)
    {
        const u32 end = batch->completed[lane].load(std::memory_order_acquire);
        for (u32 i = lane; i < end; i += lanes)
        {
            ++done;
            if (!batch->order[i].scheduled)
                continue;
            ++s.ready;
            s.pairs += u32(batch->output[i].pairs.size());
            s.predicted += u32(batch->output[i].hits.size());
        }
    }
    if (done == total && batch.use_count() == 1)
        state->spare = std::move(batch);
    else
        batch.reset();
    s.retire += xray::perf::Ticks() - start;
    if (s.frames >= 32 || s.errors || s.unsafe)
    {
        const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
        if (s.stepCalls)
            Msg("* [wcb_contacts] calls=%u applied=%u hits=%u", s.stepCalls, s.stepApplied, s.stepHits);
        Msg("* [ucl_probe] frames=%u probes=%u seen=%u shapes=%u rows=%u ready=%u pairs=%u predicted=%u "
            "calls=%u absent=%u late=%u stale=%u applied=%u contacts=%u empty=%u compared=%u rejected=%u errors=%u "
            "capture_us=%.3f submit_us=%.3f retire_us=%.3f validate_us=%.3f reference_us=%.3f",
            s.frames, s.probes, s.seen, s.shapes, s.rows, s.ready, s.pairs, s.predicted, s.calls, s.absent, s.late,
            s.stale, s.applied, s.contacts, s.empty, s.compared, s.rejected, s.errors, us(s.capture),
            us(s.submit), us(s.retire), us(s.validate), us(s.reference));
        if (shadowEnabled())
            Msg("* [probe_shadow] end=%u frames=%u checked=%u unsafe=%u conservative=%u staleBoth=%u changed=%u "
                "unsupported=%u pendingLocal=%u liveChecked=%u liveMismatch=%u revision_us=%.3f full_us=%.3f stamp_us=%.3f",
                state->frame, s.frames, s.checked, s.unsafe, s.conservative, s.staleBoth, s.changed,
                s.unsupported, s.pendingLocal, s.liveChecked, s.liveMismatch, us(s.revisionCost), us(s.fullCost), us(s.stampCost));
        if (fastEnabled())
            Msg("* [probe_fast] end=%u hits=%u fallback=%u", state->frame, s.fastHits, s.fallback);
        s = {};
    }
}
} // namespace ph_initial
#endif
