#include "stdafx.h"
#include "ISpatial.h"
#include "xrCore/_fbox.h"
#include "xrCore/FTimer.h"
#include <cstring>
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
#include "xrCore/Threading/TaskManager.hpp"
#endif

#if defined(XR_ARCHITECTURE_X86) || defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_E2K) || defined(XR_ARCHITECTURE_PPC64)
#include <xmmintrin.h>
#elif defined(XR_ARCHITECTURE_ARM) || defined(XR_ARCHITECTURE_ARM64)
#include "sse2neon/sse2neon.h"
#elif defined(XR_ARCHITECTURE_RISCV)
#include "sse2rvv/sse2rvv.h"
#else
#error Add your platform here
#endif

extern Fvector c_spatial_offset[8];

namespace
{
// Strict AABB-AABB test matching Fbox::intersect semantics.
// Returns true if boxes intersect or touch.
ICF bool aabb_intersect_sse(
    const Fvector& aMin, const Fvector& aMax, const Fvector& bMin, const Fvector& bMax)
{
    const __m128 amin = _mm_set_ps(0.f, aMin.z, aMin.y, aMin.x);
    const __m128 amax = _mm_set_ps(0.f, aMax.z, aMax.y, aMax.x);
    const __m128 bmin = _mm_set_ps(0.f, bMin.z, bMin.y, bMin.x);
    const __m128 bmax = _mm_set_ps(0.f, bMax.z, bMax.y, bMax.x);

    // No intersection if amax < bmin or bmax < amin on any axis.
    const __m128 c1 = _mm_cmplt_ps(amax, bmin);
    const __m128 c2 = _mm_cmplt_ps(bmax, amin);
    const __m128 c = _mm_or_ps(c1, c2);
    return _mm_movemask_ps(c) == 0;
}
} // namespace

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
namespace
{
using NearTree = ISpatial_DB::FireConeTree;

struct NearQuery
{
    u32 key, frame;
    Fvector point;
    float range;
};

struct NearPlan
{
    struct Visit
    {
        u32 index, first, end, next;
    };
    struct Candidate
    {
        Fvector low, high;
        u32 slot;
    };
    xr_vector<Visit> visits;
    xr_vector<Candidate> ordered;
    Fvector low, high;
};

struct NearBatch
{
    static constexpr u32 lanes = 4;
    std::shared_ptr<const NearTree> tree;
    xr_vector<NearQuery> inputs;
    xr_vector<NearPlan> plans;
    std::atomic<u32> completed[lanes]{};
    std::atomic<bool> stop{};
    unsigned fp{};
};

struct NearStats
{
    u32 frames{}, queued{}, ready{}, errors{}, compared{}, rejected{}, outside{}, absent{}, late{};
    u32 queries[2]{}, misses[2]{}, applied[2]{}, skipped{}, live{}, candidates{}, reused{};
    u64 submit{}, retire{}, apply{}, reference{};
    u32 age[3]{};
};

struct NearHistory
{
    // One prediction per (owner ID, consumer). Identity is a scheduling hint
    // only. Recycled IDs still have to pass the geometric and branch checks.
    u32 slots[2 * 65536]{};
    u32 frame{};
    xr_vector<NearQuery> requests;
    std::shared_ptr<NearBatch> batch, spare;
    ISpatial_DB* active{};
    NearStats stats;
    bool verify{}, reject{};
};
thread_local std::unique_ptr<NearHistory> history;
}
#endif

template <bool b_first>
class box_walker
{
public:
    u32 mask;
    __m128 bmin, bmax;

    // Keep the original center +/- radius operations, including rounding at
    // touching faces. The fourth lane holds the radius and is never tested.
    ICF unsigned outside_axes(__m128 center, __m128 radius) const
    {
        const __m128 before = _mm_cmplt_ps(_mm_add_ps(center, radius), bmin);
        const __m128 after = _mm_cmplt_ps(bmax, _mm_sub_ps(center, radius));
        return _mm_movemask_ps(_mm_or_ps(before, after)) & 7;
    }

    ICF unsigned child_mask(const Fvector& center, float child_radius) const
    {
        // Each axis has just two possible child centers. Keep both rounded operations of
        // the node test. Folding center +/- r +/- 2r together can lose touching faces.
        const __m128 c = _mm_set_ps(0.f, center.z, center.y, center.x);
        const __m128 r = _mm_set1_ps(child_radius);
        const __m128 extent = _mm_set1_ps(2 * child_radius);
        const unsigned low = outside_axes(_mm_sub_ps(c, r), extent);
        const unsigned high = outside_axes(_mm_add_ps(c, r), extent);

        // Octant bits 0,1,2 select the high half of x,y,z (c_spatial_offset).
        // A failed low test requires that bit set. A failed high test requires it clear.
        static constexpr u8 require_high[] = {0xff, 0xaa, 0xcc, 0x88, 0xf0, 0xa0, 0xc0, 0x80};
        static constexpr u8 require_low[] = {0xff, 0x55, 0x33, 0x11, 0x0f, 0x05, 0x03, 0x01};
        return require_high[low] & require_low[high];
    }
    xr_vector<ISpatial*>* out;

public:
    box_walker(xr_vector<ISpatial*>* _out, u32 _mask, const Fvector& _center, const Fvector& _size)
    {
        mask = _mask;
        Fbox box;
        box.setb(_center, _size);
        Fvector center;
        box.getcenter(center);
        const __m128 c = _mm_set_ps(0.f, center.z, center.y, center.x);
        const __m128 r = _mm_set_ps(0.f, _size.z, _size.y, _size.x);
        bmin = _mm_sub_ps(c, r);
        bmax = _mm_add_ps(c, r);
        out = _out;
    }

    void walk(ISpatial_NODE* N, Fvector& n_C, float n_R)
    {
        if (!outside_axes(_mm_set_ps(0.f, n_C.z, n_C.y, n_C.x), _mm_set1_ps(2 * n_R)))
            visit(N, n_C, n_R);
    }

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    // Keep every constraint on the path to the item. A smaller live box
    // must pass the original octant tests even on rounded, touching faces.
    static Fvector maximum(const Fvector& a, const Fvector& b)
    {
        return Fvector().set(std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z));
    }

    static Fvector minimum(const Fvector& a, const Fvector& b)
    {
        return Fvector().set(std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z));
    }

    static void prepare(const NearTree& tree, u32 index, NearPlan& plan, Fvector low, Fvector high)
    {
        const auto& node = tree.nodes[index];
        const float extent = 2 * node.radius;
        low = maximum(low, Fvector().sub(node.center, extent));
        high = minimum(high, Fvector().add(node.center, extent));
        if (!aabb_intersect_sse(low, high, plan.low, plan.high))
            return;

        const u32 visit = u32(plan.visits.size());
        plan.visits.push_back({index, u32(plan.ordered.size()), 0, 0});
        for (u32 i = node.first; i < node.first + node.count; ++i)
        {
            const auto& item = tree.items[i];
            if (!item.collidable)
                continue;
            const auto& s = item.sphere;
            const auto lo = maximum(low, Fvector().sub(s.P, s.R));
            const auto hi = minimum(high, Fvector().add(s.P, s.R));
            if (aabb_intersect_sse(lo, hi, plan.low, plan.high))
                plan.ordered.push_back({lo, hi, i});
        }
        for (u32 child = index + 1; child < node.next; child = tree.nodes[child].next)
            prepare(tree, child, plan, low, high);
        plan.visits[visit].end = u32(plan.ordered.size());
        plan.visits[visit].next = u32(plan.visits.size());
    }

    void apply(ISpatial_NODE* node, const Fvector& center, float radius, const NearTree& tree,
        const NearPlan& plan, u32 cursor, NearStats& stats)
    {
        const auto& span = plan.visits[cursor];
        const auto& old = tree.branches[span.index];
        if (old.address != node)
        {
            visit(node, center, radius);
            ++stats.live;
            return;
        }
        if (old.revision < ISpatial_NODE::FireWriter &&
            node->fireRevision.load(std::memory_order_acquire) == old.revision)
        {
            ++stats.skipped;
            stats.candidates += span.end - span.first;
            for (u32 i = span.first; i < span.end; ++i)
            {
                const auto& item = plan.ordered[i];
                const auto& lo = item.low;
                const auto& hi = item.high;
                const auto before = _mm_cmplt_ps(_mm_set_ps(0.f, hi.z, hi.y, hi.x), bmin);
                const auto after = _mm_cmplt_ps(bmax, _mm_set_ps(0.f, lo.z, lo.y, lo.x));
                if (!_mm_movemask_ps(_mm_or_ps(before, after)))
                {
                    out->push_back(tree.handles[item.slot]);
                    ++stats.reused;
                }
            }
            return;
        }

        // Recompute only dirty nodes. Match children by octant so a new or
        // deleted sibling cannot change either the slot or emission order.
        ++stats.live;
        test_items(node);
        const float half = radius / 2;
        const unsigned children = child_mask(center, half);
        u32 child = cursor + 1;
        for (u32 i = 0; i < 8; ++i)
        {
            auto* next = node->children[i];
            if (!next || !(children & (1u << i)))
                continue;
            Fvector c;
            c.mad(center, c_spatial_offset[i], half);
            while (child < span.next && tree.branches[plan.visits[child].index].octant < i)
                child = plan.visits[child].next;
            if (child < span.next && tree.branches[plan.visits[child].index].octant == i)
                apply(next, c, half, tree, plan, child, stats);
            else
                visit(next, c, half);
        }
    }
#endif

private:
    void test_items(ISpatial_NODE* N)
    {
        for (size_t i = 0; i < N->items.size(); ++i)
        {
            SpatialData& sd = N->itemData(i);
            if (0 == (sd.type & mask))
                continue;

            static_assert(sizeof(Fsphere) == sizeof(__m128) && offsetof(Fsphere, R) == 3 * sizeof(float));
            __m128 sphere;
            std::memcpy(&sphere, &sd.sphere, sizeof(sphere));
            if (outside_axes(sphere, _mm_shuffle_ps(sphere, sphere, _MM_SHUFFLE(3, 3, 3, 3))))
                continue;

            out->push_back(N->items[i]);
            if constexpr (b_first)
                return;
        }
    }

    void visit(ISpatial_NODE* N, const Fvector& n_C, float n_R)
    {
        test_items(N);
        if constexpr (b_first)
        {
            if (!out->empty())
                return;
        }
        const float c_R = n_R / 2;
        const unsigned children = child_mask(n_C, c_R);
        for (u32 octant = 0; octant < 8; ++octant)
        {
            if (!N->children[octant] || !(children & (1u << octant)))
                continue;
            Fvector c_C;
            c_C.mad(n_C, c_spatial_offset[octant], c_R);
            visit(N->children[octant], c_C, c_R);
            if constexpr (b_first)
            {
                if (!out->empty())
                    return;
            }
        }
    }
};

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
void ISpatial_DB::begin_neighbours(std::shared_ptr<const FireConeTree> tree)
{
    ZoneScopedN("UpdateCL/neighbours_submit");
    const auto start = xray::perf::Ticks();
    if (!history)
        history = std::make_unique<NearHistory>();
    auto& h = *history;
    if (h.active)
        h.active->end_neighbours();
    h.active = this;
    h.verify = strstr(Core.Params, "-ucl_near_verify") != nullptr;
    h.reject = strstr(Core.Params, "-ucl_near_reject") != nullptr;
    ++h.stats.frames;
    // Staggered updates need not issue the same query on consecutive frames.
    // Compact the history before publishing it. During UpdateCL new keys only
    // append, so the existing indices stay valid until the batch retires.
    ++h.frame;
    u32 count = 0;
    for (const auto& q : h.requests)
    {
        if (h.frame - q.frame > 3)
        {
            h.slots[q.key] = 0;
            continue;
        }
        h.requests[count++] = q;
        h.slots[q.key] = count;
    }
    h.requests.resize(count);
    if (!tree || !count || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount())
        return;

    auto work = h.spare ? std::move(h.spare) : std::make_shared<NearBatch>();
    h.batch = work;
    work->tree = std::move(tree);
    work->fp = _mm_getcsr() & 0xffc0u;
    work->stop.store(false, std::memory_order_relaxed);
    for (auto& completed : work->completed)
        completed.store(0, std::memory_order_relaxed);
    work->inputs = h.requests;
    if (work->plans.size() < count)
        work->plans.resize(count);
    h.stats.queued += u32(work->inputs.size());
    for (u32 lane = 0; lane < NearBatch::lanes && lane < work->inputs.size(); ++lane)
    {
        TaskScheduler->AddTask([work, lane]
        {
            ZoneScopedN("UpdateCL/prepare_neighbours");
            if (xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker ||
                (_mm_getcsr() & 0xffc0u) != work->fp)
                return;
            for (u32 i = lane; i < work->inputs.size(); i += NearBatch::lanes)
            {
                if (work->stop.load(std::memory_order_relaxed))
                    break;
                const auto& q = work->inputs[i];
                auto& plan = work->plans[i];
                plan.visits.clear();
                plan.ordered.clear();
                // Envelope only. The live, rounded box must fit on every axis.
                const float extent = q.range + 0.75f;
                plan.low.sub(q.point, extent);
                plan.high.add(q.point, extent);
                box_walker<false>::prepare(*work->tree, 0, plan, plan.low, plan.high);
                work->completed[lane].store(i + 1, std::memory_order_release);
            }
        });
    }
    h.stats.submit += xray::perf::Ticks() - start;
}

void ISpatial_DB::note_neighbour(u16 id, bool obstacle, const Fvector& point, float range)
{
    if (!history || history->active != this || !(range > 0) || !_valid(range) || !_valid(point))
        return;
    auto& h = *history;
    ++h.stats.queries[obstacle];
    const u32 key = id * 2u + obstacle;
    auto& seen = h.slots[key];
    if (!seen)
    {
        h.requests.push_back({key, h.frame, point, range});
        seen = u32(h.requests.size());
    }
    else if (h.requests[seen - 1].frame != h.frame || range > h.requests[seen - 1].range)
        h.requests[seen - 1] = {key, h.frame, point, range};
}

bool ISpatial_DB::prepared_neighbours(xr_vector<ISpatial*>& result, u16 id, bool obstacle,
    const Fvector& point, float range)
{
    if (!history || history->active != this)
        return false;
    ZoneScopedN("UpdateCL/apply_neighbours");
    auto& h = *history;
    auto& stats = h.stats;
    ++stats.misses[obstacle];
    const auto& work = h.batch;
    const u32 job = h.slots[id * 2u + obstacle];
    if (!work || !job || job > work->inputs.size() || (_mm_getcsr() & 0xffc0u) != work->fp)
    {
        ++stats.absent;
        return false;
    }
    const u32 i = job - 1;
    if (work->completed[i % NearBatch::lanes].load(std::memory_order_acquire) < job)
    {
        ++stats.late;
        return false;
    }
    const auto& plan = work->plans[i];
    const Fvector size = Fvector().set(range, range, range);
    box_walker<false> walker(&result, STYPE_COLLIDEABLE, point, size);
    const auto& lo = plan.low;
    const auto& hi = plan.high;
    if (plan.visits.empty() || !(range > 0) || !_valid(point) || !_valid(range) ||
        _mm_movemask_ps(_mm_cmplt_ps(walker.bmin, _mm_set_ps(0.f, lo.z, lo.y, lo.x))) ||
        _mm_movemask_ps(_mm_cmplt_ps(_mm_set_ps(0.f, hi.z, hi.y, hi.x), walker.bmax)))
    {
        ++stats.outside;
        return false;
    }
    const auto& tree = *work->tree;
    const auto& root = tree.nodes.front();
    auto lock = SpatialLockShared(rw);
    if (!m_root || tree.branches.front().address != m_root || root.radius != m_bounds ||
        std::memcmp(&root.center, &m_center, sizeof(m_center)) != 0 ||
        walker.outside_axes(_mm_set_ps(0.f, m_center.z, m_center.y, m_center.x), _mm_set1_ps(2 * m_bounds)))
    {
        ++stats.outside;
        return false;
    }
    result.clear();
    const auto start = h.verify ? xray::perf::Ticks() : 0;
    walker.apply(m_root, m_center, m_bounds, tree, plan, 0, stats);
    if (h.verify)
    {
        stats.apply += xray::perf::Ticks() - start;
        thread_local xr_vector<ISpatial*> reference;
        reference.clear();
        box_walker<false> serial(&reference, STYPE_COLLIDEABLE, point, size);
        const auto referenceStart = xray::perf::Ticks();
        serial.walk(m_root, m_center, m_bounds);
        stats.reference += xray::perf::Ticks() - referenceStart;
        ++stats.compared;
        if (reference != result)
        {
            ++stats.errors;
            return false;
        }
    }
    ++stats.age[h.frame - work->inputs[i].frame - 1];
    if (h.reject)
    {
        ++stats.rejected;
        return false;
    }
    ++stats.applied[obstacle];
    SpatialIncQBox();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_box_db0, xray::perf::Metric::spatial_q_box_db1);
    PERF_ADD(spatial_q_box_results, result.size());
    return true;
}

void ISpatial_DB::end_neighbours(bool closing)
{
    if (closing)
    {
        if (history && history->batch)
            history->batch->stop.store(true, std::memory_order_relaxed);
        history.reset();
        return;
    }
    if (!history || history->active != this)
        return;
    ZoneScopedN("UpdateCL/neighbours_retire");
    const auto start = xray::perf::Ticks();
    auto& h = *history;
    auto& s = h.stats;
    h.active = nullptr;
    if (h.batch)
    {
        h.batch->stop.store(true, std::memory_order_relaxed);
        u32 ready = 0;
        for (u32 lane = 0; lane < NearBatch::lanes; ++lane)
        {
            const auto done = h.batch->completed[lane].load(std::memory_order_acquire);
            if (done)
                ready += 1 + (done - 1) / NearBatch::lanes;
        }
        s.ready += ready;
        // Only reuse a batch after all task closures have released it.
        // Late tasks own the old storage until they observe cancellation.
        if (ready == h.batch->inputs.size() && h.batch.use_count() == 1)
        {
            h.batch->tree.reset();
            h.spare = std::move(h.batch);
        }
        else
            h.batch.reset();
    }
    s.retire += xray::perf::Ticks() - start;
    if (s.frames >= 32 || s.errors)
    {
        const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
        Msg("* [ucl_near] frames=%u queued=%u ready=%u neighbours=%u obstacles=%u miss_n=%u miss_o=%u "
            "apply_n=%u apply_o=%u absent=%u late=%u outside=%u rejected=%u compared=%u errors=%u "
            "skipped=%u live=%u candidates=%u reused=%u submit_us=%.3f retire_us=%.3f "
            "age1=%u age2=%u age3=%u apply_us=%.3f reference_us=%.3f",
            s.frames, s.queued, s.ready, s.queries[0], s.queries[1], s.misses[0], s.misses[1],
            s.applied[0], s.applied[1], s.absent, s.late, s.outside, s.rejected, s.compared, s.errors,
            s.skipped, s.live, s.candidates, s.reused, us(s.submit), us(s.retire),
            s.age[0], s.age[1], s.age[2], us(s.apply), us(s.reference));
        s = {};
    }
}
#endif

template <bool b_first>
class sphere_walker
{
public:
    u32 mask;
    Fvector center;
    float radius;
    xr_vector<ISpatial*>* out;

public:
    sphere_walker(xr_vector<ISpatial*>* _out, u32 _mask, const Fvector& _center, const float _radius)
    {
        mask = _mask;
        center = _center;
        radius = _radius;
        out = _out;
    }

    void walk(ISpatial_NODE* N, Fvector& n_C, float n_R)
    {
        // Conservative node cull using the sphere's AABB.
        const float n_vR = 2 * n_R;
        Fvector node_min, node_max;
        node_min.set(n_C.x - n_vR, n_C.y - n_vR, n_C.z - n_vR);
        node_max.set(n_C.x + n_vR, n_C.y + n_vR, n_C.z + n_vR);
        Fvector sphere_min, sphere_max;
        sphere_min.set(center.x - radius, center.y - radius, center.z - radius);
        sphere_max.set(center.x + radius, center.y + radius, center.z + radius);
        if (!aabb_intersect_sse(node_min, node_max, sphere_min, sphere_max))
            return;

        // test items using exact sphere-sphere test
        for (size_t i = 0; i < N->items.size(); ++i)
        {
            SpatialData& sd = N->itemData(i);
            if (0 == (sd.type & mask))
                continue;

            Fvector& sC = sd.sphere.P;
            float sR = sd.sphere.R;
            const float radius_sum = radius + sR;
            if (center.distance_to_sqr(sC) > radius_sum * radius_sum)
                continue;

            out->push_back(N->items[i]);
            if constexpr (b_first)
                return;
        }

        // recurse
        float c_R = n_R / 2;
        for (u32 octant = 0; octant < 8; octant++)
        {
            if (0 == N->children[octant])
                continue;
            Fvector c_C;
            c_C.mad(n_C, c_spatial_offset[octant], c_R);
            walk(N->children[octant], c_C, c_R);
            if constexpr (b_first)
            {
                if (!out->empty())
                    return;
            }
        }
    }
};

void ISpatial_DB::q_box(xr_vector<ISpatial*>& R, u32 _o, u32 _mask, const Fvector& _center, const Fvector& _size)
{
    SpatialIncQBox();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_box_db0, xray::perf::Metric::spatial_q_box_db1);
    PERF_HOT_ZONE("q_box");
    auto shlock = SpatialLockShared(rw);
    xray::perf::ScopedTime timed(xray::perf::Metric::spatial_q_box_time);
#if XR_PERF_METRICS
    {
        thread_local u32 sample = 0;
        if ((++sample & 7u) != 0)
            timed.active = false;
    }
#endif
    {
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        R.clear();
        if (_o & O_ONLYFIRST)
        {
            box_walker<true> W(&R, _mask, _center, _size);
            W.walk(m_root, m_center, m_bounds);
        }
        else
        {
            box_walker<false> W(&R, _mask, _center, _size);
            W.walk(m_root, m_center, m_bounds);
        }
    }
    PERF_ADD(spatial_q_box_results, R.size());
}

void ISpatial_DB::q_sphere(
    xr_vector<ISpatial*>& R, u32 _o, u32 _mask, const Fvector& _center, const float _radius)
{
    SpatialIncQSphere();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_sphere_db0, xray::perf::Metric::spatial_q_sphere_db1);
    PERF_HOT_ZONE("q_sphere");
    PERF_SCOPE(spatial_q_sphere_time);
    auto shlock = SpatialLockShared(rw);
    {
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        R.clear();
        if (_o & O_ONLYFIRST)
        {
            sphere_walker<true> W(&R, _mask, _center, _radius);
            W.walk(m_root, m_center, m_bounds);
        }
        else
        {
            sphere_walker<false> W(&R, _mask, _center, _radius);
            W.walk(m_root, m_center, m_bounds);
        }
    }
    PERF_ADD(spatial_q_sphere_results, R.size());
}
