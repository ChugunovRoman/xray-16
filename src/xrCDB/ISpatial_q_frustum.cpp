#include "stdafx.h"
#include "ISpatial.h"
#include "Frustum.h"
#include "xrCore/_fbox.h"
#include "xrCore/FTimer.h"
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
#include "xrCore/Threading/TaskManager.hpp"
#endif

#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
#include <xmmintrin.h>
#endif

#if defined(XR_ARCHITECTURE_X64) && !defined(__FMA__) && !defined(__AVX2__) && !defined(__FAST_MATH__)
#include <emmintrin.h>
#define XR_FRUSTUM_SSE2_NODES
#endif

extern Fvector c_spatial_offset[8];

namespace
{
struct FrustumSnapshot
{
    struct Item
    {
        Fsphere sphere;
        u32 planes;
    };

    xr_vector<Item> items;
    xr_vector<ISpatial*> handles;
    xr_vector<u8> accepted;
    bool busy{};
};
}

class frustum_walker
{
public:
    u32 mask;
    const CFrustum* F;
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
    __m128 nx, ny, nz, d;

    // The fire cone has four sides and a far plane. The item test only
    // consumes the rejection bit, not the mask for subsequent children.
    ICF bool outsideCone(const Fsphere& s, u32 active) const
    {
        const __m128 x = _mm_mul_ps(nx, _mm_set1_ps(s.P.x));
        const __m128 y = _mm_mul_ps(ny, _mm_set1_ps(s.P.y));
        const __m128 z = _mm_mul_ps(nz, _mm_set1_ps(s.P.z));
        const __m128 dist = _mm_add_ps(_mm_add_ps(_mm_add_ps(x, y), z), d);
        const int outside = _mm_movemask_ps(_mm_cmpgt_ps(dist, _mm_set1_ps(s.R)));
        return (outside & active) || ((active & 16u) && F->planes[4].classify(s.P) > s.R);
    }
#endif
#ifdef XR_FRUSTUM_SSE2_NODES
    __m128 negX, negY, negZ;

    // Same corner selection as frustum_aabb_remap, one side plane per lane.
    static ICF __m128 corner(__m128 high, float lo, float hi)
    {
        return _mm_or_ps(_mm_and_ps(high, _mm_set1_ps(hi)), _mm_andnot_ps(high, _mm_set1_ps(lo)));
    }

    ICF __m128 classifyCorner(const Fvector& lo, const Fvector& hi) const
    {
        const __m128 x = _mm_mul_ps(nx, corner(negX, lo.x, hi.x));
        const __m128 y = _mm_mul_ps(ny, corner(negY, lo.y, hi.y));
        const __m128 z = _mm_mul_ps(nz, corner(negZ, lo.z, hi.z));
        return _mm_add_ps(_mm_add_ps(_mm_add_ps(x, y), z), d);
    }

    ICF bool outsideNode(const Fbox& box, u32& active) const
    {
        if (active & 15u)
        {
            const __m128 nearest = classifyCorner(box.vMin, box.vMax);
            if (active & _mm_movemask_ps(_mm_cmpgt_ps(nearest, _mm_setzero_ps())))
                return true;
            const __m128 farthest = classifyCorner(box.vMax, box.vMin);
            active &= ~u32(_mm_movemask_ps(_mm_cmple_ps(farthest, _mm_setzero_ps())));
        }
        if (active & 16u)
        {
            const auto result = F->AABB_OverlapPlane(F->planes[4], box.data());
            if (result == fcvNone)
                return true;
            if (result == fcvFully)
                active &= ~16u;
        }
        return false;
    }
#endif
    xr_vector<ISpatial*>* out;

    template <bool cone>
    ICF bool visibleNode(const Fvector& center, float radius, u32& planes) const
    {
        const float extent = 2 * radius;
        Fbox box;
        box.set(center.x - extent, center.y - extent, center.z - extent,
            center.x + extent, center.y + extent, center.z + extent);
#ifdef XR_FRUSTUM_SSE2_NODES
        if constexpr (cone)
            return !outsideNode(box, planes);
        else
#endif
            return fcvNone != F->testAABB(box.data(), planes);
    }

    template <bool cone, typename Sphere>
    ICF bool visible(Sphere& sphere, u32 planes) const
    {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
        if constexpr (cone)
            return !planes || !outsideCone(sphere, planes);
        else
#endif
            return fcvNone != F->testSphere(sphere.P, sphere.R, planes);
    }

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    void capture(ISpatial_NODE* node, Fvector& center, float radius, FrustumSnapshot& snapshot)
    {
        traverse<true, true>(node, center, radius, F->getMask(), &snapshot);
    }

    static constexpr size_t MinReusableItems = 8;

    template <bool shadow, bool track = false>
    static void captureTree(const ISpatial_NODE& node, const Fvector& center, float radius,
        ISpatial_DB::FireConeTree& tree, u32 octant = 0)
    {
        const auto index = u32(tree.nodes.size());
        const u32 count = shadow || node.items.size() >= MinReusableItems ? u32(node.items.size()) : 0;
        tree.nodes.push_back({center, radius, u32(tree.items.size()), count, 0});
        if constexpr (track)
            tree.branches.push_back({&node, node.fireRevision.load(std::memory_order_acquire), octant, 0});
        else if (node.items.size() >= MinReusableItems)
            tree.lookup.emplace_back(reinterpret_cast<uintptr_t>(&node), index);
        for (size_t i = 0; i < count; ++i)
        {
            const auto& data = node.itemData(i);
            const bool collidable = (data.type & STYPE_COLLIDEABLE) != 0;
            tree.items.push_back({collidable ? data.sphere : Fsphere{}, collidable});
            tree.handles.push_back(node.items[i]);
            if constexpr (track)
                tree.branches[index].collidables += collidable;
        }
        const float childRadius = radius / 2;
        for (size_t i = 0; i < 8; ++i)
        {
            if (!node.children[i])
                continue;
            Fvector childCenter;
            childCenter.mad(center, c_spatial_offset[i], childRadius);
            const auto child = u32(tree.nodes.size());
            captureTree<shadow, track>(*node.children[i], childCenter, childRadius, tree, u32(i));
            if constexpr (track)
                tree.branches[index].collidables += tree.branches[child].collidables;
        }
        // Keep ancestors for their plane masks, but omit branches with no reusable items.
        if (!shadow && !count && tree.nodes.size() == index + 1)
            tree.nodes.pop_back();
        else
            tree.nodes[index].next = u32(tree.nodes.size());
    }

    template <bool shadow>
    u32 prepareNode(const ISpatial_DB::FireConeTree& tree, ISpatial_DB::FireConeResult& result,
        u32 index, u32 planes) const
    {
        const auto& node = tree.nodes[index];
        if (!visibleNode<true>(node.center, node.radius, planes))
            return node.next;
        const u32 first = u32(result.ordered.size());
        // A fully contained subtree has no remaining planes. The live walk cannot reuse it.
        if (!shadow && !planes)
            return node.next;
        if (shadow || node.count >= MinReusableItems)
        {
            result.planes[index] = planes;
            for (u32 i = node.first; i < node.first + node.count; ++i)
            {
                const auto& item = tree.items[i];
                if (!item.collidable)
                    continue;
                const bool accepted = visible<true>(item.sphere, planes);
                result.accepted[i] = u8(accepted);
                if constexpr (shadow)
                    if (accepted)
                        result.ordered.push_back(i);
            }
        }
        u32 child = index + 1;
        while (child < node.next)
            child = prepareNode<shadow>(tree, result, child, planes);
        if constexpr (shadow)
            if (!tree.branches.empty())
                result.ranges[index] = {first, u32(result.ordered.size())};
        return node.next;
    }

    struct BranchStats
    {
        u32 queries{}, skipped{}, dirty{}, fallback{}, reused{}, emitted{};
    };

    void walkBranches(ISpatial_NODE* node, Fvector center, float radius, u32 planes, u32 index,
        const ISpatial_DB::FireConeTree& tree, const ISpatial_DB::FireConeResult& prepared, BranchStats& stats)
    {
        if (index >= tree.nodes.size() || tree.branches[index].address != node)
        {
            ++stats.fallback;
            traverse<true>(node, center, radius, planes);
            return;
        }

        const auto& branch = tree.branches[index];
        const auto& old = tree.nodes[index];
        if (branch.revision < ISpatial_NODE::FireWriter &&
            node->fireRevision.load(std::memory_order_acquire) == branch.revision)
        {
            // The read lock pins membership and order. The generation covers
            // all descendant bounds and collision flags since capture.
            const auto [begin, end] = prepared.ranges[index];
            for (u32 i = begin; i < end; ++i)
                out->push_back(tree.handles[prepared.ordered[i]]);
            ++stats.skipped;
            stats.reused += branch.collidables;
            stats.emitted += end - begin;
            return;
        }

        ++stats.dirty;
        if (!visibleNode<true>(center, radius, planes))
            return;
        for (size_t i = 0; i < node->items.size(); ++i)
        {
            const auto& data = node->itemData(i);
            if ((data.type & STYPE_COLLIDEABLE) && visible<true>(data.sphere, planes))
                out->push_back(node->items[i]);
        }

        // Match by octant, never by ordinal among nonempty children.
        u32 child = index + 1;
        const float half = radius / 2;
        for (u32 i = 0; i < 8; ++i)
        {
            if (!node->children[i])
                continue;
            while (child < old.next && tree.branches[child].octant < i)
                child = tree.nodes[child].next;
            const bool found = child < old.next && tree.branches[child].octant == i;
            Fvector c;
            c.mad(center, c_spatial_offset[i], half);
            walkBranches(node->children[i], c, half, planes, found ? child : u32(-1), tree, prepared, stats);
        }
    }

    struct Validation
    {
        u32 reused{}, changed{}, unavailable{};
    };

    void walkPrepared(ISpatial_NODE* node, const Fvector& center, float radius, u32 planes,
        const ISpatial_DB::FireConeTree& tree, const ISpatial_DB::FireConeResult& prepared,
        xr_vector<ISpatial*>* reference, Validation& validation) const
    {
        if (!visibleNode<true>(center, radius, planes))
            return;

        const ISpatial_DB::FireConeTree::Node* oldNode = nullptr;
        if (planes && node->items.size() >= MinReusableItems)
        {
            const auto key = reinterpret_cast<uintptr_t>(node);
            const auto it = std::lower_bound(tree.lookup.begin(), tree.lookup.end(), key,
                [](const auto& entry, uintptr_t address) { return entry.first < address; });
            if (it != tree.lookup.end() && it->first == key && prepared.planes[it->second] == planes &&
                tree.nodes[it->second].count == node->items.size())
                oldNode = &tree.nodes[it->second];
        }

        for (size_t i = 0; i < node->items.size(); ++i)
        {
            if (i + 8 < node->items.size())
                _mm_prefetch(reinterpret_cast<const char*>(node->item_data[i + 8]), _MM_HINT_T0);
            auto& data = node->itemData(i);
            if (!(data.type & STYPE_COLLIDEABLE))
                continue;
            auto* handle = node->items[i];
            const Fsphere sphere = data.sphere;
            bool usePrepared = false;
            size_t slot = 0;
            if (oldNode)
            {
                slot = oldNode->first + i;
                const auto& old = tree.items[slot];
                static_assert(sizeof(Fsphere) == sizeof(Fvector) + sizeof(float));
                usePrepared = tree.handles[slot] == handle && old.collidable &&
                    !memcmp(&old.sphere, &sphere, sizeof(Fsphere));
            }
            const bool serial = (!usePrepared || reference) && visible<true>(sphere, planes);
            if (usePrepared ? prepared.accepted[slot] != 0 : serial)
                out->push_back(handle);
            if (reference && serial)
                reference->push_back(handle);
            validation.reused += usePrepared;
            if (reference && !usePrepared && planes && node->items.size() >= MinReusableItems)
            {
                if (oldNode)
                    ++validation.changed;
                else
                    ++validation.unavailable;
            }
        }

        const float childRadius = radius / 2;
        for (size_t i = 0; i < 8; ++i)
        {
            if (!node->children[i])
                continue;
            Fvector childCenter;
            childCenter.mad(center, c_spatial_offset[i], childRadius);
            walkPrepared(node->children[i], childCenter, childRadius, planes, tree, prepared, reference, validation);
        }
    }
#endif

public:
    frustum_walker(xr_vector<ISpatial*>* _out, u32 _mask, const CFrustum* _F)
    {
        mask = _mask;
        F = _F;
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
        if (F->p_count == 5)
        {
            const auto* p = F->planes;
            nx = _mm_set_ps(p[3].n.x, p[2].n.x, p[1].n.x, p[0].n.x);
            ny = _mm_set_ps(p[3].n.y, p[2].n.y, p[1].n.y, p[0].n.y);
            nz = _mm_set_ps(p[3].n.z, p[2].n.z, p[1].n.z, p[0].n.z);
            d = _mm_set_ps(p[3].d, p[2].d, p[1].d, p[0].d);
#ifdef XR_FRUSTUM_SSE2_NODES
            const __m128i ids = _mm_set_epi32(p[3].aabb_overlap_id, p[2].aabb_overlap_id,
                p[1].aabb_overlap_id, p[0].aabb_overlap_id);
            const auto high = [ids](int bit)
            {
                const __m128i b = _mm_set1_epi32(bit);
                return _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(ids, b), b));
            };
            negX = high(4);
            negY = high(2);
            negZ = high(1);
#endif
        }
#endif
        out = _out;
    }
    void walk(ISpatial_NODE* N, Fvector& n_C, float n_R, u32 fmask)
    {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
        if (F->p_count == 5)
            return traverse<true>(N, n_C, n_R, fmask);
#endif
        traverse<false>(N, n_C, n_R, fmask);
    }

private:
    template <bool cone, bool captureItems = false>
    void traverse(ISpatial_NODE* N, Fvector& n_C, float n_R, u32 fmask, FrustumSnapshot* snapshot = nullptr)
    {
        if (!visibleNode<cone>(n_C, n_R, fmask))
            return;

        // test items
        for (size_t i = 0; i < N->items.size(); ++i)
        {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
            if (i + 8 < N->items.size())
                _mm_prefetch(reinterpret_cast<const char*>(N->item_data[i + 8]), _MM_HINT_T0);
#endif
            SpatialData& sd = N->itemData(i);
            if (0 == (sd.type & mask))
                continue;

            if constexpr (captureItems)
            {
                snapshot->items.push_back({sd.sphere, fmask});
                snapshot->handles.push_back(N->items[i]);
            }
            else
            {
                if (visible<cone>(sd.sphere, fmask))
                    out->push_back(N->items[i]);
            }
        }

        // recurse
        float c_R = n_R / 2;
        for (u32 octant = 0; octant < 8; octant++)
        {
            if (0 == N->children[octant])
                continue;
            Fvector c_C;
            c_C.mad(n_C, c_spatial_offset[octant], c_R);
            traverse<cone, captureItems>(N->children[octant], c_C, c_R, fmask, snapshot);
        }
    }
};

void ISpatial_DB::q_frustum(xr_vector<ISpatial*>& R, u32 _o, u32 _mask, const CFrustum& _frustum)
{
    SpatialIncQFrustum();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_frustum_db0, xray::perf::Metric::spatial_q_frustum_db1);
    PERF_HOT_ZONE("q_frustum");
    PERF_SCOPE(spatial_q_frustum_time);
    auto shlock = SpatialLockShared(rw);
    {
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        R.clear();
        frustum_walker W(&R, _mask, &_frustum);
        W.walk(m_root, m_center, m_bounds, _frustum.getMask());
    }
    PERF_ADD(spatial_q_frustum_results, R.size());
}

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
bool ISpatial_DB::q_fire_cone_snapshot(xr_vector<ISpatial*>& result, xr_vector<ISpatial*>* reference,
    u32 mask, const CFrustum& frustum)
{
    VERIFY(frustum.p_count == 5 && TaskScheduler);
    ZoneScopedN("FriendlyFireCandidates/snapshot_query");
    thread_local FrustumSnapshot threadSnapshot;
    // Capture the producing thread's buffers explicitly. Naming the TLS variable
    // inside a worker would select that worker's own scratch.
    auto& snapshot = threadSnapshot;
    if (snapshot.busy)
    {
        q_frustum(result, 0, mask, frustum);
        if (reference)
            *reference = result;
        return false;
    }
    SpatialIncQFrustum();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_frustum_db0, xray::perf::Metric::spatial_q_frustum_db1);
    PERF_SCOPE(spatial_q_frustum_time);
    struct SnapshotUse
    {
        bool& busy;
        ~SnapshotUse() { busy = false; }
    };
    snapshot.busy = true;
    const SnapshotUse use{snapshot.busy};
    snapshot.items.clear();
    snapshot.handles.clear();
    frustum_walker walker(&result, mask, &frustum);
    {
        auto lock = SpatialLockShared(rw);
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        walker.capture(m_root, m_center, m_bounds, snapshot);
    }

    const size_t count = snapshot.items.size();
    snapshot.accepted.resize(count);
    const auto classify = [&](size_t first, size_t last)
    {
        for (size_t i = first; i < last; ++i)
        {
            const auto& item = snapshot.items[i];
            snapshot.accepted[i] = walker.visible<true>(item.sphere, item.planes);
        }
    };

    bool remote = false;
    if (count >= 256 && TaskScheduler->GetPoolWorkersCount())
    {
        const auto caller = TaskManager::GetCurrentWorkerID();
        const unsigned fp = _mm_getcsr() & 0xffc0u;
        const auto middle = count / 2;
        Task& task = TaskScheduler->AddTask([&]
        {
            ZoneScopedN("FriendlyFireCandidates/worker");
            if (TaskManager::GetCurrentWorkerID() == caller || (_mm_getcsr() & 0xffc0u) != fp)
                return;
            classify(middle, count);
            remote = true;
        });
        classify(0, middle);
        TaskScheduler->Wait(task);
        if (!remote)
            classify(middle, count);
    }
    else
        classify(0, count);

    result.clear();
    if (reference)
        reference->clear();
    for (size_t i = 0; i < count; ++i)
    {
        if (snapshot.accepted[i])
            result.push_back(snapshot.handles[i]);
        if (reference && walker.visible<true>(snapshot.items[i].sphere, snapshot.items[i].planes))
            reference->push_back(snapshot.handles[i]);
    }
    PERF_ADD(spatial_q_frustum_results, result.size());
    return remote;
}

static bool capture_full_fire_tree()
{
    // The verification mode uses the compact production tree with a live serial reference.
    static const bool full = strstr(Core.Params, "-ff_candidates_early_shadow") != nullptr ||
        (strstr(Core.Params, "-oh_deps") && strstr(Core.Params, "-oh_dep_shadow"));
    return full;
}

void ISpatial_DB::capture_fire_cone_tree(FireConeTree& tree)
{
    ZoneScopedN("FriendlyFireCandidates/sequence_capture");
    tree.branches.clear();
    tree.nodes.clear();
    tree.items.clear();
    tree.handles.clear();
    tree.lookup.clear();
    {
        auto lock = SpatialLockShared(rw);
        if (m_root)
        {
            static const bool skip = strstr(Core.Params, "-ff_node_skip") &&
                (strstr(Core.Params, "-oh_recent_verify") || strstr(Core.Params, "-oh_recent_batch")) &&
                !strstr(Core.Params, "-ff_candidates_early") && !strstr(Core.Params, "-oh_deps");
            if (skip)
                frustum_walker::captureTree<true, true>(*m_root, m_center, m_bounds, tree);
            else if (capture_full_fire_tree())
                frustum_walker::captureTree<true>(*m_root, m_center, m_bounds, tree);
            else
                frustum_walker::captureTree<false>(*m_root, m_center, m_bounds, tree);
        }
    }
    std::sort(tree.lookup.begin(), tree.lookup.end());
}

void ISpatial_DB::prepare_fire_cone(const FireConeTree& tree, const CFrustum& frustum, FireConeResult& result)
{
    result.planes.assign(tree.nodes.size(), u32(-1));
    // Every collidable slot with matching planes is overwritten above. All other slots are guarded.
    result.accepted.resize(tree.items.size());
    result.ordered.clear();
    if (!tree.nodes.empty())
    {
        frustum_walker walker(nullptr, STYPE_COLLIDEABLE, &frustum);
        if (!tree.branches.empty())
            result.ranges.assign(tree.nodes.size(), {0, 0});
        if (!tree.branches.empty() || capture_full_fire_tree())
            walker.prepareNode<true>(tree, result, 0, frustum.getMask());
        else
            walker.prepareNode<false>(tree, result, 0, frustum.getMask());
    }
}

u32 ISpatial_DB::q_prepared_fire_cone(xr_vector<ISpatial*>& result, xr_vector<ISpatial*>* reference,
    const CFrustum& frustum, const FireConeTree& tree, const FireConeResult& prepared)
{
    ZoneScopedN("FriendlyFireCandidates/sequence_validate");
    SpatialIncQFrustum();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_frustum_db0, xray::perf::Metric::spatial_q_frustum_db1);
    PERF_SCOPE(spatial_q_frustum_time);
    frustum_walker::Validation validation;
    frustum_walker::BranchStats stats;
    {
        auto lock = SpatialLockShared(rw);
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        result.clear();
        if (reference)
            reference->clear();
        frustum_walker walker(&result, STYPE_COLLIDEABLE, &frustum);
        if (!tree.branches.empty())
        {
            walker.walkBranches(m_root, m_center, m_bounds, frustum.getMask(), 0, tree, prepared, stats);
            validation.reused = stats.reused;
            if (reference)
            {
                frustum_walker serial(reference, STYPE_COLLIDEABLE, &frustum);
                serial.walk(m_root, m_center, m_bounds, frustum.getMask());
            }
        }
        else
            walker.walkPrepared(m_root, m_center, m_bounds, frustum.getMask(), tree, prepared, reference, validation);
    }
    PERF_ADD(spatial_q_frustum_results, result.size());
    if (!tree.branches.empty())
    {
        static thread_local frustum_walker::BranchStats totals;
        totals.skipped += stats.skipped;
        totals.dirty += stats.dirty;
        totals.fallback += stats.fallback;
        totals.reused += stats.reused;
        totals.emitted += stats.emitted;
        if (++totals.queries == 256)
        {
            Msg("* [ff_nodes] queries=256 skipped=%u dirty=%u fallback=%u covered=%u emitted=%u",
                totals.skipped, totals.dirty, totals.fallback, totals.reused, totals.emitted);
            totals = {};
        }
    }
    else if (reference)
    {
        static thread_local frustum_walker::Validation totals;
        totals.reused += validation.reused;
        totals.changed += validation.changed;
        totals.unavailable += validation.unavailable;
        static thread_local u32 queries = 0;
        if (++queries == 256)
        {
            Msg("* [ff_early_items] queries=%u reused=%u changed=%u unavailable=%u",
                queries, totals.reused, totals.changed, totals.unavailable);
            totals = {};
            queries = 0;
        }
    }
    return validation.reused;
}
#endif
