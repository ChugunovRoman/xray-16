#include "stdafx.h"
#include "Feel_Vision.h"
#include "Render.h"
#include "xr_object.h"
#include "xr_collide_form.h"
#include "IGame_Level.h"
#include "IGame_Persistent.h"
#include "xrCDB/Intersect.hpp"
#include "xrCDB/xrCDB_ray_filter.h"
#include "xrMaterialSystem/GameMtlLib.h"
#include "xrMaterialSystem/GameMtlRayFilter.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrCore/Threading/TaskManager.hpp"
#include <memory>
#include <unordered_map>

ENGINE_API float npc_perf_vision_cache_pos_slack_m = 0.55f;
ENGINE_API int npc_perf_vision_rays_per_npc = 24;

namespace Feel
{

namespace
{
using Objects = xr_vector<IGameObject*>;

void sort_unique(Objects& objects)
{
    std::sort(objects.begin(), objects.end());
    objects.erase(std::unique(objects.begin(), objects.end()), objects.end());
}

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
struct VisionWork
{
    Objects sorted, previous, added, removed;
    Task* task{};
    size_t sortedSize{};
    bool published{}; // Only accessed under the vision lock.
    bool remote{};
    std::atomic_bool ready{false};
};

using WorkPtr = std::shared_ptr<VisionWork>;
thread_local bool collecting = false;
thread_local xr_vector<WorkPtr> submitted;
std::mutex pendingLock;
std::unordered_map<Vision*, WorkPtr> pending;
std::atomic_bool active{false};
bool verify = false;
std::atomic_uint checked{}, applied{}, fallback{};

// Callers hold the vision lock. Never wait here, including during parallel relcase.
// A second query, clear or destruction cancels publication without touching the worker.
WorkPtr take_work(Vision* owner, bool retain = false)
{
    if (!active.load(std::memory_order_acquire))
        return {};
    std::lock_guard guard(pendingLock);
    const auto it = pending.find(owner);
    if (it == pending.end())
        return {};
    if (retain)
        return it->second;
    WorkPtr result = std::move(it->second);
    pending.erase(it);
    return result;
}

WorkPtr resolve_work(Vision* owner, Objects& seen, bool retain = false)
{
    auto work = take_work(owner, retain);
    if (!work)
        return {};
    if (work->published)
        return work;
    if (!work->ready.load(std::memory_order_acquire))
    {
        if (retain)
            take_work(owner);
        ++fallback;
        if (!verify)
            sort_unique(seen);
        return {};
    }
    work->published = true;
    if (!verify)
        seen.swap(work->sorted);
    else if (work->sorted != seen)
        Msg("! [nonrt_vision] sort mismatch");
    return work;
}
#endif
} // namespace

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
void BeginNonRTVision()
{
    static const bool shadow = strstr(Core.Params, "-nonrt_verify") != nullptr;
    static const bool enabled = shadow || strstr(Core.Params, "-nonrt_batch") ||
        (!strstr(Core.Params, "-no_pseq_defaults") && !strstr(Core.Params, "-no_nonrt_batch"));
    collecting = enabled && TaskScheduler && TaskScheduler->GetPoolWorkersCount();
    if (collecting && !active.load())
    {
        verify = shadow;
        active.store(true, std::memory_order_release);
    }
}

void EndNonRTVision()
{
    if (!collecting)
        return;
    collecting = false;
    static u32 frames, jobs, remote, early;
    for (const auto& work : submitted)
        early += work->ready.load(std::memory_order_acquire) && work->remote;
    for (const auto& work : submitted)
    {
        TaskScheduler->Wait(*work->task);
        // Task::IsFinished uses a relaxed load of the release completion counter.
        std::atomic_thread_fence(std::memory_order_acquire);
        remote += work->remote;
        if (!verify)
            PERF_ADD(vision_query_relevant, work->sortedSize);
        ++jobs;
    }
    submitted.clear();
    if (++frames % 64 == 0)
    {
        static const bool report = strstr(Core.Params, "-nonrt_verify") || strstr(Core.Params, "-nonrt_batch") ||
            strstr(Core.Params, "-pseq_stats");
        if (report)
            Msg("* [nonrt_vision] jobs=%u remote=%u early=%u checked=%u applied=%u fallback=%u",
                jobs, remote, early, checked.exchange(0), applied.exchange(0), fallback.exchange(0));
        jobs = remote = early = 0;
    }
}
#endif

Vision::Vision(IGameObject const* owner)
    // The parallel relcase: the batch form only drops pointers from the own lists under m_vision_mtx (see there)
    : pure_relcase(&Vision::feel_vision_relcase, &Vision::feel_vision_relcase_batch, true), m_owner(owner) {}
Vision::~Vision()
{
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    take_work(this);
#endif
}
struct SFeelParam
{
    Vision* parent;
    Vision::feel_visible_Item* item;
    float vis;
    float vis_threshold;
    SFeelParam(Vision* _parent, Vision::feel_visible_Item* _item, float _vis_threshold)
        : parent(_parent), item(_item), vis(1.f), vis_threshold(_vis_threshold)
    {
    }
};
IC bool feel_vision_callback(collide::rq_result& result, LPVOID params)
{
    SFeelParam* fp = (SFeelParam*)params;
    float vis = fp->parent->feel_vision_mtl_transp(result.O, result.element);
    fp->vis *= vis;
    if (NULL == result.O && fis_zero(vis))
    {
        CDB::TRI* T = g_pGameLevel->ObjectSpace.GetStaticTris() + result.element;
        Fvector* V = g_pGameLevel->ObjectSpace.GetStaticVerts();
        fp->item->Cache.verts[0].set(V[T->verts[0]]);
        fp->item->Cache.verts[1].set(V[T->verts[1]]);
        fp->item->Cache.verts[2].set(V[T->verts[2]]);
    }
    return (fp->vis > fp->vis_threshold);
}
// 24-critical-path.md G6b. What this defers (per item, from the call graph, not timed): CEntityAlive::get_new_local_point_on_mesh =
// smart_cast to IKinematics + two passes over the hit-bone surface areas (LL_GetBoneVisible per bone) + Random;
// CEntityAlive::get_last_local_point_on_mesh = IKinematics::Bone_GetAnimPos: the model lock + BoneChain_Calculate from
// the root to the bone (CLBone = blend of all animations of each bone, 5-10 bones deep) - microseconds per living
// object; CGameObject (physics items) - a random_dir and a bbox transform. The vanilla o_new paid both for every object
// entering the frustum, though o_trace recomputes cp_LAST before each use, and with ~2000 items and a 24-ray budget
// most new items leave the frustum before their first ray (ai/vision/mesh_point_skipped).
void Vision::feel_vision_init_mesh_point(feel_visible_Item& item, bool with_last)
{
    item.mesh_point_pending = false;
    item.cp_LP = item.O->get_new_local_point_on_mesh(item.bone_id);
    if (with_last)
        item.cp_LAST = item.O->get_last_local_point_on_mesh(item.cp_LP, item.bone_id);
    PERF_INC(vision_mesh_point_lazy);
}

void Vision::feel_vision_clear()
{
    std::lock_guard<std::recursive_mutex> lock(m_vision_mtx);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    take_work(this);
#endif
    seen.clear();
    query.clear();
    diff.clear();
    m_diff_new.clear();
    m_seen_merged = false;
    feel_visible.clear();
}

void Vision::feel_vision_relcase(IGameObject* object)
{
    std::lock_guard<std::recursive_mutex> lock(m_vision_mtx);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    resolve_work(this, seen, true);
#endif
    xr_vector<IGameObject*>::iterator Io;
    Io = std::find(seen.begin(), seen.end(), object);
    if (Io != seen.end())
        seen.erase(Io);
    Io = std::find(query.begin(), query.end(), object);
    if (Io != query.end())
        query.erase(Io);
    Io = std::find(diff.begin(), diff.end(), object);
    if (Io != diff.end())
        diff.erase(Io);
    xr_vector<feel_visible_Item>::iterator Ii = feel_visible.begin(), IiE = feel_visible.end();
    for (; Ii != IiE; ++Ii)
        if (Ii->O == object)
        {
            feel_visible.erase(Ii);
            break;
        }
}

namespace
{
// R2 (32-frame-spikes.md): `list` is sorted by pointer and unique (seen / query / diff, see
// feel_vision_query and feel_vision_merge_after_frustum; relcase and clear only erase). Every batch object (ascending,
// batch.sorted) is looked up by binary search, each search starting where the previous one stopped: O(D log N) when
// none is there - the usual case. Only if one is found, the list is compacted from the first found position with the
// same predicate as before: the elements before it are not in the batch (every batch object in the list was found).
// Same result as remove_if over the whole list.
void erase_batch_sorted(xr_vector<IGameObject*>& list, const RelcaseBatch& batch)
{
    VERIFY(std::is_sorted(list.begin(), list.end()));
    auto from = list.begin();
    auto first_found = list.end();
    for (u32 i = 0; i < batch.count && from != list.end(); ++i)
    {
        IGameObject* const object = const_cast<IGameObject*>(batch.sorted[i]);
        from = std::lower_bound(from, list.end(), object);
        if (from != list.end() && *from == object)
        {
            first_found = from;
            break;
        }
    }
    if (first_found == list.end())
        return;
    list.erase(std::remove_if(first_found, list.end(),
                   [&batch](const IGameObject* object) { return batch.contains(object); }),
        list.end());
}

// 32-frame-spikes.md, the callback scan (the offline wave: ~130 destroyed objects, ~600 objects in sight of an NPC, a
// search per batch object in 3 lists of each of ~1900 NPCs cost 12-15 ms): a list not longer than 24 x the batch is
// walked once - contains() answers almost every element from the pointer hash bits (ptr_bits, set by the relcase pass
// of CObjectList), a sequential pass of ~1 ns an element; a longer list is searched as erase_batch_sorted does (a small batch).
// The first batch object found starts the same compaction as there: same result as remove_if over the whole list, in
// any order of the list.
void erase_batch_scan(xr_vector<IGameObject*>& list, const RelcaseBatch& batch)
{
    if (list.empty())
        return;
    if (!batch.ptr_bits || list.size() > static_cast<size_t>(batch.count) * 24)
    {
        erase_batch_sorted(list, batch);
        return;
    }
    const auto in_batch = [&batch](const IGameObject* object) { return batch.contains(object); };
    const auto first_found = std::find_if(list.begin(), list.end(), in_batch);
    if (first_found == list.end())
        return;
    list.erase(std::remove_if(first_found, list.end(), in_batch), list.end());
}
} // namespace

// Same result as feel_vision_relcase for every object of the batch (it removes the first match from each list, there is
// at most one): the lists only lose pointers, nothing is called back.
void Vision::feel_vision_relcase_batch(const RelcaseBatch& batch)
{
    PERF_SCOPE(relcase_cb_vision);
    std::lock_guard<std::recursive_mutex> lock(m_vision_mtx);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    resolve_work(this, seen, true);
#endif
    const size_t query_size = query.size();
    PERF_INC(relcase_vision_scan);
    erase_batch_scan(seen, batch);
    erase_batch_scan(query, batch);
    erase_batch_scan(diff, batch);
    // P17b (always): feel_visible holds exactly the objects of `query` - only feel_vision_merge_after_frustum adds to it
    // (seen - query) and removes from it (query - seen, then `seen` becomes `query`),
    // relcase drops an object from both, feel_vision_clear empties both, all under m_vision_mtx. So if no batch object
    // left `query`, none is in feel_visible, and its walk (an item of ~180 bytes per object in sight, thousands of cache
    // lines per frame over all NPCs) is skipped. The sizes must agree, otherwise it is walked as before.
    if (query.size() == query_size && feel_visible.size() == query_size)
    {
        PERF_INC(relcase_vision_visible_skips);
        return;
    }
    feel_visible.erase(std::remove_if(feel_visible.begin(), feel_visible.end(),
                           [&batch](const feel_visible_Item& item) { return batch.contains(item.O); }),
        feel_visible.end());
}

void Vision::feel_vision_query(Fmatrix& mFull, Fvector& P)
{
    std::lock_guard<std::recursive_mutex> lock(m_vision_mtx);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    take_work(this);
#endif
    CFrustum Frustum;
    Frustum.CreateFromMatrix(mFull, FRUSTUM_P_LRTB | FRUSTUM_P_FAR);

    // Traverse object database
    {
        PERF_SCOPE(stk_vision_s1_query); // 24-critical-path.md M10
        r_spatial.clear();
        SpatialCaller spatial_caller(SpatialQueryCaller::vision);
        g_pGamePersistent->SpatialSpace.q_frustum(r_spatial, 0, STYPE_VISIBLEFORAI, Frustum);
    }
    PERF_ADD(vision_query_results, r_spatial.size());

    // Determine visibility for dynamic part of scene
    PERF_SCOPE(stk_vision_s1_filter);
    seen.clear();
    m_seen_merged = false; // G6b: a fresh `seen` for the next merge
    for (u32 o_it = 0; o_it < r_spatial.size(); o_it++)
    {
        ISpatial* spatial = r_spatial[o_it];
        IGameObject* object = spatial->dcast_GameObject();
        if (object && feel_vision_isRelevant(object))
            seen.push_back(object);
    }
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (collecting && seen.size() >= 128)
    {
        auto work = std::make_shared<VisionWork>();
        work->sorted = seen;
        work->previous = query;
        const auto* owner = m_owner;
        const auto caller = std::this_thread::get_id();
        // Compare pointer values only. Relevance, NPC lifetime and visibility caches stay on the owner.
        work->task = &TaskScheduler->AddTask([work, owner, caller] {
            ZoneScopedN("NonRT/VisionSets");
            work->remote = std::this_thread::get_id() != caller;
            auto& current = work->sorted;
            auto& old = work->previous;
            sort_unique(current);
            work->sortedSize = current.size();
            std::set_difference(current.begin(), current.end(), old.begin(), old.end(), std::back_inserter(work->added));
            std::set_difference(old.begin(), old.end(), current.begin(), current.end(), std::back_inserter(work->removed));
            // The previous query excludes the owner. Keep it in sorted until the normal merge point.
            const auto self = std::lower_bound(work->added.begin(), work->added.end(), owner);
            if (self != work->added.end() && *self == owner)
                work->added.erase(self);
            work->ready.store(true, std::memory_order_release);
        });
        submitted.push_back(work);
        {
            std::lock_guard guard(pendingLock);
            pending.emplace(this, work);
        }
        if (!verify)
            return;
    }
#endif
    if (seen.size() > 1)
        sort_unique(seen);
    PERF_ADD(vision_query_relevant, seen.size());
}

// 24-critical-path.md G6b: the merge of the new frustum result (`seen`) into the tracked list (`query` / feel_visible).
// Same visible set and the same items in feel_visible in the same order as the vanilla merge (the kept ones in their
// order, then the new ones in ascending pointer order), `query` = the new `seen` without `parent`. Only the mesh point
// of a new item is chosen on its first use (feel_vision_init_mesh_point) instead of on adding it, so the random point
// (and the Random stream) differs from vanilla. Measured s2_merge 1.25 -> 0.09 ms/frame. Against vanilla:
//  - `parent`: a binary search in the sorted `seen` instead of std::remove over all of it;
//  - one merge pass over seen / query gives both differences (two set_difference before);
//  - removal: one stable remove_if over feel_visible with a binary search in the sorted `diff`; vanilla o_delete walked
//    feel_visible (~180-byte items) for each removed object and erased it, shifting the tail each time (O(n*k)).
//    Done before adding, which only appends, so the order equals vanilla o_new + o_delete. m_trace_cursor is an index
//    and is kept as is, exactly as with the vanilla erase calls (o_trace / eye_pp_s2_prepare wrap it);
//  - adding: no get_new_local_point_on_mesh / get_last_local_point_on_mesh (see feel_vision_init_mesh_point);
//  - query.swap(seen) instead of copying ~2000 pointers; m_seen_merged marks `seen` as consumed, so a merge without a
//    feel_vision_query in between is a no-op (vanilla found seen == query then).
// The caller holds m_vision_mtx (feel_vision_update*, CCustomMonster::eye_pp_s2_prepare).
void Vision::feel_vision_merge_after_frustum(IGameObject* parent)
{
    PERF_SCOPE(stk_vision_s2_merge); // 24-critical-path.md M10
    if (m_seen_merged)
        return;

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    // Between query and merge, relcase can only erase. A new query or clear cancels the entry.
    // Equal lengths therefore prove both input lists are unchanged.
    const auto work = resolve_work(this, seen);
    const bool prepared = work && parent == m_owner && seen.size() == work->sortedSize &&
        query.size() == work->previous.size() && !std::binary_search(query.begin(), query.end(), parent);
#endif
    const auto self = std::lower_bound(seen.begin(), seen.end(), parent);
    if (self != seen.end() && *self == parent)
        seen.erase(self);

    diff.clear(); // A-B = objects, that are invisible
    m_diff_new.clear(); // B-A = objects, that become visible
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (prepared && !verify)
    {
        m_diff_new.swap(work->added);
        diff.swap(work->removed);
        ++applied;
    }
    else
#endif
    {
        auto s = seen.cbegin();
        const auto s_end = seen.cend();
        auto q = query.cbegin();
        const auto q_end = query.cend();
        while (s != s_end && q != q_end)
        {
            if (*s < *q)
                m_diff_new.push_back(*s++);
            else if (*q < *s)
                diff.push_back(*q++);
            else
            {
                ++s;
                ++q;
            }
        }
        m_diff_new.insert(m_diff_new.end(), s, s_end);
        diff.insert(diff.end(), q, q_end);
    }

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (prepared && verify)
    {
        ++checked;
        if (m_diff_new != work->added || diff != work->removed)
            Msg("! [nonrt_vision] delta mismatch");
    }
#endif

    if (!diff.empty())
    {
        PERF_SCOPE(stk_vision_s2_o_delete);
        u32 never_traced = 0;
        const auto gone = [this, &never_traced](const feel_visible_Item& item) {
            if (!std::binary_search(diff.cbegin(), diff.cend(), item.O))
                return false;
            if (item.mesh_point_pending)
                ++never_traced;
            return true;
        };
        feel_visible.erase(std::remove_if(feel_visible.begin(), feel_visible.end(), gone), feel_visible.end());
        PERF_ADD(vision_o_delete, diff.size());
        PERF_ADD(vision_mesh_point_skipped, never_traced);
    }

    if (!m_diff_new.empty())
    {
        PERF_SCOPE(stk_vision_s2_o_new);
        feel_visible.reserve(feel_visible.size() + m_diff_new.size());
        for (IGameObject* O : m_diff_new)
        {
            // A new item without the mesh point (cp_LP / bone_id / cp_LAST stay zero until feel_vision_init_mesh_point);
            // Cache.verts are zeroed by ray_cache(), as vanilla o_new did.
            feel_visible.push_back(feel_visible_Item());
            feel_visible_Item& I = feel_visible.back();
            I.O = O;
            I.Cache_vis = 1.f;
            I.fuzzy = -EPS_S;
            I.mesh_point_pending = true;
        }
        PERF_ADD(vision_o_new, m_diff_new.size());
        m_diff_new.clear();
    }

    query.swap(seen);
    m_seen_merged = true;
}

void Vision::feel_vision_update(IGameObject* parent, Fvector& P, float dt, float vis_threshold)
{
    std::lock_guard<std::recursive_mutex> lock(m_vision_mtx);
    feel_vision_merge_after_frustum(parent);
    PERF_SCOPE(stk_vision_s2_rays); // 24-critical-path.md M10
    o_trace(P, dt, vis_threshold, static_cast<u32>(npc_perf_vision_rays_per_npc));
}

void Vision::feel_vision_update_staged(
    IGameObject* parent, Fvector& P, float dt, float vis_threshold, u32 trace_pass_cap)
{
    std::lock_guard<std::recursive_mutex> lock(m_vision_mtx);
    feel_vision_merge_after_frustum(parent);
    PERF_SCOPE(stk_vision_s2_rays); // 24-critical-path.md M10
    o_trace(P, dt, vis_threshold, trace_pass_cap);
}

void Vision::o_trace(Fvector& P, float dt, float vis_threshold, u32 trace_pass_cap)
{
    RQR.r_clear();

    const u32 total = static_cast<u32>(feel_visible.size());
    if (!total)
        return;

    const u32 budget = _min(total, trace_pass_cap);
    if (budget == 0)
        return;

    auto trace_item = [&](const u32 idx)
    {
        feel_visible_Item& item = feel_visible[idx];
        feel_visible_Item* I = &item;

        if (!I->O || 0 == I->O->GetCForm())
        {
            I->fuzzy = -1;
            return;
        }

        // verify relation
        // if (positive(I->fuzzy) && I->O->Position().similar(I->cp_LR_dst,lr_granularity) &&
        // P.similar(I->cp_LR_src,lr_granularity))
        // continue;

        I->cp_LR_dst = I->O->Position();
        I->cp_LR_src = P;
        if (I->mesh_point_pending) // G6b: added by the merge, the first ray at it
            feel_vision_init_mesh_point(*I, false);
        I->cp_LAST = I->O->get_last_local_point_on_mesh(I->cp_LP, I->bone_id);

        //
        Fvector D, OP = I->cp_LAST;
        D.sub(OP, P);
        if (fis_zero(D.magnitude()))
        {
            I->fuzzy = 1.f;
            return;
        }

        float f = D.magnitude() + .2f;
        if (f > fuzzy_guaranteed)
        {
            D.div(f);
            // setup feel params
            SFeelParam feel_params(this, &*I, vis_threshold);
            // check cache
            if (feel_vision_ray_cache_reuse(I->Cache, P, D, f, npc_perf_vision_cache_pos_slack_m))
            {
                // similar with previous query
                feel_params.vis = I->Cache_vis;
                // Log("cache 0");
            }
            else
            {
                float _u, _v, _range;
                // Only use cached static triangle after a successful prior query filled verts; never
                // TestRayTri on the zeros of a new item / degenerate tris (undefined + can upset collide state under load).
                bool cached_static_tri = false;
                if (I->Cache.result)
                {
                    const Fvector& va = I->Cache.verts[0];
                    const Fvector& vb = I->Cache.verts[1];
                    const Fvector& vc = I->Cache.verts[2];
                    constexpr float min_edge2 = 1e-10f;
                    cached_static_tri =
                        va.distance_to_sqr(vb) > min_edge2 && vb.distance_to_sqr(vc) > min_edge2 && vc.distance_to_sqr(va) > min_edge2;
                }
                if (cached_static_tri && CDB::TestRayTri(P, D, I->Cache.verts, _u, _v, _range, false) &&
                    (_range > 0 && _range < f))
                {
                    feel_params.vis = 0.f;
                    // Log("cache 1");
                }
                else
                {
                    // cache outdated. real query.
                    VERIFY(!fis_zero(D.magnitude()));

                    bool hit_opaque = false;
                    const CDB::MODEL* static_model = g_pGameLevel->ObjectSpace.GetStaticModel();
                    const CDB::TRI* static_tris = g_pGameLevel->ObjectSpace.GetStaticTris();
                    const Fvector* static_verts = g_pGameLevel->ObjectSpace.GetStaticVerts();
                    const u32 static_count = static_model ? static_model->get_tris_count() : 0u;
                    if (static_model && static_tris && static_verts && static_count)
                    {
                        struct FeelVisionStaticCtx
                        {
                            const CDB::TRI* tris;
                            const Fvector* verts;
                            u32 count;
                            Fvector dir;
                            Feel::Vision::feel_visible_Item* item;
                            float vis;
                            bool hit_opaque;
                        };
                        FeelVisionStaticCtx sctx{static_tris, static_verts, static_count, D, I, 1.f, false};
                        const auto filter_static = [](u32 prim_id, float /*hit_range*/, void* raw_ctx) -> bool
                        {
                            auto& c = *static_cast<FeelVisionStaticCtx*>(raw_ctx);
                            if (prim_id >= c.count)
                                return false;
                            const CDB::TRI& T = c.tris[prim_id];
                            const SGameMtl* mtl = GMLib.GetMaterialByIdx(T.material);
                            const auto res = game_mtl_ray::apply_static_vision_hit(
                                c.verts[T.verts[0]], c.verts[T.verts[1]], c.verts[T.verts[2]],
                                c.dir, mtl->Flags.get(), mtl->fShootFactor, mtl->fVisTransparencyFactor, c.vis);
                            if (res.hit_opaque)
                            {
                                c.hit_opaque = true;
                                c.item->Cache.verts[0].set(c.verts[T.verts[0]]);
                                c.item->Cache.verts[1].set(c.verts[T.verts[1]]);
                                c.item->Cache.verts[2].set(c.verts[T.verts[2]]);
                            }
                            return res.stop_ray;
                        };
                        static thread_local CDB::COLLIDER s_feel_vision_static_collider;
                        CDB::ray_query_filtered(s_feel_vision_static_collider, CDB::OPT_ONLYFIRST,
                            static_model, P, D, f, filter_static, &sctx);
                        feel_params.vis = sctx.vis;
                        hit_opaque = sctx.hit_opaque;
                    }

                    if (feel_params.vis > feel_params.vis_threshold)
                    {
                        collide::ray_defs RD_dyn(P, D, f, CDB::OPT_CULL,
                            collide::rq_target(collide::rqtObject | collide::rqtObstacle));
                        g_pGameLevel->ObjectSpace.RayQuery(RQR, RD_dyn, feel_vision_callback, &feel_params, NULL, NULL);
                    }

                    I->Cache_vis = feel_params.vis;
                    I->Cache.set(P, D, f, hit_opaque);
                    // Log("query");
                }
            }
            // No separate pass over dynamic occluders (vehicles, props) after this query: a deliberate perf
            // trade-off, NPCs see through movers a little more often.
            if (feel_params.vis < feel_params.vis_threshold)
            {
                // INVISIBLE, choose next point
                I->fuzzy -= fuzzy_update_novis * dt;
                clamp(I->fuzzy, -.5f, 1.f);
                I->cp_LP = I->O->get_new_local_point_on_mesh(I->bone_id);
            }
            else
            {
                // VISIBLE
                I->fuzzy += fuzzy_update_vis * dt;
                clamp(I->fuzzy, -.5f, 1.f);
            }
        }
        else
        {
            // VISIBLE, 'cause near
            I->fuzzy += fuzzy_update_vis * dt;
            clamp(I->fuzzy, -.5f, 1.f);
        }
    };

    if (total <= budget)
    {
        for (u32 idx = 0; idx < total; ++idx)
            trace_item(idx);
        return;
    }

    // Prioritize newly-entered frustum items (mesh_point_pending) so fresh objects aren't starved at the back
    // of feel_visible waiting for m_trace_cursor to wrap.
    constexpr u32 MAX_NEW_TRACE = 32u;
    const u32 new_cap = _min(budget, MAX_NEW_TRACE);
    u32 traced_new[MAX_NEW_TRACE];
    u32 traced_new_cnt = 0;
    u32 traced_count = 0;

    for (u32 idx = 0; idx < total && traced_new_cnt < new_cap; ++idx)
    {
        if (feel_visible[idx].mesh_point_pending)
        {
            traced_new[traced_new_cnt++] = idx;
            trace_item(idx);
            ++traced_count;
        }
    }

    if (m_trace_cursor >= total)
        m_trace_cursor = 0;

    u32 scanned = 0;
    while (traced_count < budget && scanned < total)
    {
        const u32 idx = m_trace_cursor;
        m_trace_cursor = (m_trace_cursor + 1u) % total;
        ++scanned;

        bool already_traced = false;
        for (u32 p = 0; p < traced_new_cnt; ++p)
        {
            if (traced_new[p] == idx)
            {
                already_traced = true;
                break;
            }
        }
        if (already_traced)
            continue;

        trace_item(idx);
        ++traced_count;
    }
}
};
