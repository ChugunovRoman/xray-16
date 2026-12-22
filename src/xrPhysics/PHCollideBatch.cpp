#include "StdAfx.h"
#include "Physics.h"
#include "PHCollideBatch.h"

#if PH_BATCH_CHECK
#include "PHControllerGeometry.h"
#include "PHCharacter.h"
#include "xrEngine/IGame_Persistent.h"
#include "xrCore/Threading/TaskManager.hpp"
#include <unordered_map>
#include <xmmintrin.h>

namespace
{
using namespace ph_controller;
using xray::perf::Ticks;
constexpr u32 lanes = 4;
constexpr u32 grain = 8;
constexpr u32 missing = u32(-1);

struct Options
{
    bool verify, boxes, contacts, apply, reject;
};

const Options& options()
{
    static const Options flags = []
    {
        const auto has = [](const char* flag) { return strstr(Core.Params, flag) != nullptr; };
        const bool verify = has("-ph_batch_verify");
        const bool both = has("-ph_batch_apply");
        const bool boxes = both || has("-ph_batch_box");
        const bool contacts = both || has("-ph_batch_contacts");
        const bool apply = boxes || contacts;
        return Options{verify, boxes || (!apply && verify), contacts || (!apply && verify), apply,
            has("-ph_batch_reject")};
    }();
    return flags;
}

// Membership changes are tracked under the spatial DB lock. Refreshing
// registered bounds inside the same node is normally lock-free. In batch
// mode writers can still run concurrently, but snapshots exclude them.
std::shared_mutex boundsMutex;
std::atomic<u64> boundsRevision{};

struct Location
{
    const ISpatial_NODE* node;
    u32 index;
};

struct Node
{
    Fsphere bounds;
    u32 first, end, next;
};
struct Item
{
    Fsphere sphere;
    u32 query;
};
struct Query
{
    Fvector center, half;
    u32 shape;
};
struct Answer
{
    xr_vector<u32> slots;
    Row geometry;
    u64 boxTicks, pairTicks;
};
struct Batch
{
    xr_vector<Node> nodes;
    xr_vector<Item> items;
    xr_vector<Query> queries;
    xr_vector<Shape> shapes;
    xr_vector<Answer> answers;
    std::unique_ptr<std::atomic<u32>[]> completed;
    std::atomic<u32> next{};
    u32 capacity{}, initial{};
    std::atomic<bool> stop{};
    unsigned fp;
    bool pairs{}, profile{};
};

struct Stats
{
    u32 steps{}, active{}, queries{}, shapes{}, items{}, nodes{}, ready{}, predicted{};
    u32 appliedBox{}, appliedPair{}, rejectedBox{}, rejectedPair{}, invalid{}, referenceBoxes{}, referencePairs{};
    u32 boxes{}, late{}, extra{}, boxChecks{}, boxHits{}, boxErrors{}, moved{};
    u32 pairs{}, newPair{}, noShape{}, absent{}, delayed{}, stale{}, compared{}, points{}, empty{}, errors{};
    u64 inputs{}, snapshot{}, submit{}, boxCheck{}, pairCheck{}, retire{}, boxCpu{}, pairCpu{};
};

// Used solely on the physics thread. Recent keys help schedule sleepers.
// Never convert a key back to a pointer or hand it to the pool.
struct Hint
{
    u64 seen{};
    u32 index = missing;
};
struct Owner
{
    std::unordered_map<uintptr_t, Hint> indices;
    xr_vector<Location> locations;
    // Keep ODE handles on the owner, outside the immutable worker batch.
    xr_vector<StepShape> saved;
    const ISpatial_NODE* root{};
    u64 revision{}, bounds{};
    qResultVec reference;
    std::shared_ptr<Batch> current, spare;
    Stats stats;
    u64 serial{};
};
thread_local std::unique_ptr<Owner> owner;
thread_local PHCollideBatch::PairScope* livePair = nullptr;

uintptr_t key(ISpatial* object) { return reinterpret_cast<uintptr_t>(object); }

u32 findQuery(ISpatial* object)
{
    auto& hint = owner->indices[key(object)];
    hint.seen = owner->serial;
    return hint.index;
}

bool npc(CPHObject* body)
{
    return body->CastType() == CPHObject::tpCharacter && static_cast<CPHCharacter*>(body)->CastAICharacter();
}

// Flatten the tree once, in exactly the pre-order of box_walker<false>.
// Do not carry a spatial handle out of the read lock into a worker.
void capture(Batch& batch, const ISpatial_NODE& node, const Fvector& center, float radius)
{
    const u32 index = u32(batch.nodes.size());
    Fsphere bounds;
    bounds.set(center, radius * 2.f);
    batch.nodes.push_back({bounds, u32(batch.items.size()), 0, 0});
    for (u32 slot = 0; slot < node.items.size(); ++slot)
    {
        ISpatial* spatial = node.items[slot];
        const auto& data = spatial->GetSpatialData();
        if (!(data.type & STYPE_PHYSIC))
            continue;
        if (options().boxes)
            owner->locations.push_back({&node, slot});
        if (!batch.pairs)
        {
            batch.items.push_back({data.sphere, missing});
            continue;
        }
        auto it = owner->indices.find(key(spatial));
        if (it != owner->indices.end() && it->second.index == missing)
        {
            // A sleeping controller can be woken by an earlier contact.
            // Re-resolve its inputs from the current tree under the lock.
            auto* body = smart_cast<CPHObject*>(spatial);
            if (body && npc(body))
                it->second.index = PHCollideBatch::captureQuery(body);
        }
        batch.items.push_back({data.sphere, it == owner->indices.end() ? missing : it->second.index});
    }
    batch.nodes[index].end = u32(batch.items.size());
    const float half = radius * 0.5f;
    for (u32 i = 0; i < 8; ++i)
    {
        if (!node.children[i])
            continue;
        Fvector child;
        child.set(center.x + (i & 1 ? half : -half), center.y + (i & 2 ? half : -half),
            center.z + (i & 4 ? half : -half));
        capture(batch, *node.children[i], child, half);
    }
    batch.nodes[index].next = u32(batch.nodes.size());
}

// Preserve the two rounding steps of the original setb/getcenter and
// the inclusive cube tests on both octants and bounding spheres.
void queryBox(const Batch& batch, const Query& query, Answer& answer)
{
    Fbox box;
    box.setb(query.center, query.half);
    Fvector c;
    box.getcenter(c);
    const Fvector low = Fvector().sub(c, query.half);
    const Fvector high = Fvector().add(c, query.half);
    const auto bmin = _mm_set_ps(0.f, low.z, low.y, low.x);
    const auto bmax = _mm_set_ps(0.f, high.z, high.y, high.x);
    const auto outside = [&](const Fsphere& sphere)
    {
        __m128 point;
        static_assert(sizeof(point) == sizeof(sphere) && offsetof(Fsphere, R) == 12);
        std::memcpy(&point, &sphere, sizeof(point));
        const auto radius = _mm_shuffle_ps(point, point, 0xff);
        const auto before = _mm_cmplt_ps(_mm_add_ps(point, radius), bmin);
        const auto after = _mm_cmplt_ps(bmax, _mm_sub_ps(point, radius));
        return (_mm_movemask_ps(_mm_or_ps(before, after)) & 7) != 0;
    };
    answer.slots.clear();
    for (u32 i = 0; i < batch.nodes.size();)
    {
        const auto& node = batch.nodes[i];
        if (outside(node.bounds))
        {
            i = node.next;
            continue;
        }
        for (u32 j = node.first; j < node.end; ++j)
        {
            const auto& sphere = batch.items[j].sphere;
            if (!outside(sphere))
                answer.slots.push_back(j);
        }
        ++i;
    }
}

void predict(const Batch& batch, u32 index, Answer& answer)
{
    auto& row = answer.geometry;
    row.pairs.clear();
    row.hits.clear();
    const auto& a = batch.queries[index];
    if (a.shape == missing)
        return;
    for (u32 slot : answer.slots)
    {
        const u32 j = batch.items[slot].query;
        // The live pass clears st_dirty in list order. Sleepers are
        // appended in tree order here, so try both directions among them.
        if (j == missing || j == index || (j < index && j < batch.initial))
            continue;
        const auto& b = batch.queries[j];
        constexpr float margin = 0.02f; // CPHObject::CollideDynamicsBroadphase
        if (b.shape == missing ||
            _abs(a.center.x - b.center.x) > a.half.x + b.half.x + margin ||
            _abs(a.center.y - b.center.y) > a.half.y + b.half.y + margin ||
            _abs(a.center.z - b.center.z) > a.half.z + b.half.z + margin)
            continue;
        const u32 begin = u32(row.hits.size());
        preparePair(batch.shapes[a.shape], batch.shapes[b.shape], row);
        row.pairs.push_back({j, begin, u32(row.hits.size())});
    }
}

void run(const std::shared_ptr<Batch>& batch)
{
    ZoneScopedN("ph_batch/worker");
    if (xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Worker ||
        (_mm_getcsr() & 0xffc0u) != batch->fp)
        return;
    const u32 size = u32(batch->queries.size());
    for (;;)
    {
        const u32 begin = batch->next.fetch_add(grain, std::memory_order_relaxed);
        if (begin >= size)
            return;
        const u32 end = std::min(begin + grain, size);
        for (u32 i = begin; i < end; ++i)
        {
            if (batch->stop.load(std::memory_order_relaxed))
                return;
            auto& answer = batch->answers[i];
            const u64 start = batch->profile ? Ticks() : 0;
            queryBox(*batch, batch->queries[i], answer);
            const u64 middle = batch->profile ? Ticks() : 0;
            if (batch->pairs)
                predict(*batch, i, answer);
            answer.boxTicks = middle - start;
            answer.pairTicks = batch->profile ? Ticks() - middle : 0;
            batch->completed[begin / grain].store(i + 1, std::memory_order_release);
        }
    }
}

bool ready(const Batch& batch, u32 index)
{
    return batch.completed[index / grain].load(std::memory_order_acquire) > index;
}
} // namespace

void PHCollideBatch::refreshBounds(CPHObject* body)
{
    // Registration already holds the exclusive DB lock and bumps the
    // membership revision on insert. Do not take a second lock there.
    if (!body->spatial.node_ptr || !options().boxes)
    {
        body->get_spatial_params();
        return;
    }
    std::shared_lock guard(boundsMutex);
    body->get_spatial_params();
    boundsRevision.fetch_add(1, std::memory_order_relaxed);
}

u32 PHCollideBatch::captureQuery(CPHObject* body)
{
    auto& batch = owner->current;
    Query query{body->spatial.sphere.P, body->AABB, missing};
    if (batch->pairs && npc(body))
    {
        Shape shape{};
        Live live;
        StepShape saved;
        const bool cache = useGeometryCache();
        if (cache ? captureStep(body->dSpacedGeom(), shape, saved) :
                    readShape(body->dSpacedGeom(), shape, live))
        {
            query.shape = u32(batch->shapes.size());
            batch->shapes.push_back(shape);
            if (cache)
                owner->saved.push_back(std::move(saved));
        }
    }
    batch->queries.push_back(query);
    return u32(batch->queries.size() - 1);
}

PHCollideBatch::PHCollideBatch(bool frameStep, PH_OBJECT_STORAGE& objects, u64 serial)
{
    const auto& mode = options();
    if ((!mode.boxes && !mode.contacts) || !frameStep || running || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount())
        return;

    ZoneScopedN("ph_batch/capture");
    const u64 start = Ticks();
    if (!owner)
        owner = std::make_unique<Owner>();
    auto& state = *owner;
    auto& stats = state.stats;
    state.serial = serial;
    ++stats.steps;
    stats.active += u32(objects.count());
    for (auto it = state.indices.begin(); it != state.indices.end();)
    {
        if (serial - it->second.seen > 3)
            it = state.indices.erase(it);
        else
        {
            it->second.index = missing;
            ++it;
        }
    }
    state.locations.clear();
    auto batch = state.spare ? std::move(state.spare) : std::make_shared<Batch>();
    batch->stop.store(false, std::memory_order_relaxed);
    state.current = batch;
    batch->pairs = mode.contacts;
    batch->profile = mode.verify;
    batch->next.store(0, std::memory_order_relaxed);
    batch->fp = _mm_getcsr() & 0xffc0u;
    batch->items.clear();
    batch->nodes.clear();
    batch->queries.clear();
    batch->shapes.clear();
    state.saved.clear();

    auto& db = g_pGamePersistent->SpatialSpacePhysic;
    auto lock = SpatialLockShared(db.query_rw_mutex());
    std::unique_lock boundsLock(boundsMutex);
    state.root = db.m_root;
    static const bool track = Spatial::trackFireBranches(Core.Params);
    state.revision = track && state.root ? state.root->fireRevision.load(std::memory_order_acquire) :
        ISpatial_NODE::FireWriter;
    state.bounds = boundsRevision.load(std::memory_order_relaxed);

    // Only characters and shells have exact, initialized spatial half extents.
    for (auto it = objects.begin(); it != objects.end(); ++it)
    {
        CPHObject* body = *it;
        if (!body->spatial.node_ptr || (body->CastType() != CPHObject::tpCharacter &&
            body->CastType() != CPHObject::tpShell))
            continue;

        state.indices[key(body)] = {serial, captureQuery(body)};
    }
    const u64 inputs = Ticks();
    batch->initial = u32(batch->queries.size());
    if (batch->initial)
    {
        ZoneScopedN("ph_batch/tree");
        if (db.m_root)
            capture(*batch, *db.m_root, db.m_center, db.m_bounds);
    }
    boundsLock.unlock();
    lock.unlock();
    stats.items += u32(batch->items.size());
    stats.nodes += u32(batch->nodes.size());
    const u32 size = u32(batch->queries.size());
    stats.queries += size;
    stats.shapes += u32(batch->shapes.size());
    if (batch->answers.size() < size)
        batch->answers.resize(size);
    const u32 chunks = (size + grain - 1) / grain;
    if (batch->capacity < chunks)
    {
        batch->completed = std::make_unique<std::atomic<u32>[]>(chunks);
        batch->capacity = chunks;
    }
    for (u32 i = 0; i < chunks; ++i)
        batch->completed[i].store(0, std::memory_order_relaxed);

    const u64 submit = Ticks();
    for (u32 lane = 0; lane < lanes && lane < chunks; ++lane)
        TaskScheduler->AddTask([batch] { run(batch); });
    static const bool wakeAll = !strstr(Core.Params, "-ph_batch_no_wake");
    if (wakeAll && chunks >= lanes)
        TaskScheduler->WakeAllWorkers();
    stats.inputs += inputs - start;
    stats.snapshot += submit - inputs;
    stats.submit += Ticks() - submit;
    useBoxes = mode.boxes;
    useContacts = mode.contacts;
    running = started = true;
}

bool PHCollideBatch::tryBox(CPHObject* object, qResultVec& result)
{
    auto& state = *owner;
    const auto& batch = *state.current;
    auto& stats = state.stats;
    ++stats.boxes;
    const u32 i = findQuery(object);
    if (i == missing)
    {
        ++stats.extra;
        return false;
    }
    if (!ready(batch, i))
    {
        ++stats.late;
        return false;
    }

    auto& db = g_pGamePersistent->SpatialSpacePhysic;
    const auto& mode = options();
    const u64 start = mode.verify ? Ticks() : 0;
    const auto& query = batch.queries[i];
    const auto& slots = batch.answers[i].slots;
    {
        // Only resolve live slots while holding the same read lock as q_box.
        // Never dereference a remembered node until the entire tree matches.
        auto lock = SpatialLockShared(db.query_rw_mutex());
        std::unique_lock boundsLock(boundsMutex);
        if (!db.m_root || state.root != db.m_root || state.revision >= ISpatial_NODE::FireWriter ||
            db.m_root->fireRevision.load(std::memory_order_acquire) != state.revision ||
            boundsRevision.load(std::memory_order_relaxed) != state.bounds)
        {
            ++stats.invalid;
            return false;
        }
        if ((_mm_getcsr() & 0xffc0u) != batch.fp || !object->spatial.node_ptr ||
            std::memcmp(&object->spatial.sphere.P, &query.center, sizeof(Fvector)) ||
            std::memcmp(&object->AABB, &query.half, sizeof(Fvector)))
        {
            ++stats.moved;
            return false;
        }
        if (mode.reject)
        {
            ++stats.rejectedBox;
            return false;
        }
        result.clear();
        result.reserve(slots.size());
        for (u32 slot : slots)
        {
            const auto& location = state.locations[slot];
            result.push_back(location.node->items[location.index]);
        }
    }
    ++stats.boxChecks;
    stats.boxHits += u32(result.size());
    if (mode.verify)
    {
        stats.boxCheck += Ticks() - start;
        db.q_box(state.reference, 0, STYPE_PHYSIC, object->spatial.sphere.P, object->AABB);
        ++stats.referenceBoxes;
        const bool same = state.reference == result;
        if (!same && ++stats.boxErrors == 1)
            Msg("! [ph_batch_box_diff] step=%llu row=%u live=%u prepared=%u",
                static_cast<unsigned long long>(state.serial), i, u32(state.reference.size()), u32(result.size()));
        if (!same || !mode.apply)
        {
            result.swap(state.reference);
            return true;
        }
    }
    ++stats.appliedBox;
    return true;
}

PHCollideBatch::PairScope::PairScope(CPHObject* a, CPHObject* b)
    : previous(livePair), first(a), second(b)
{
    if (contacts())
        livePair = npc(a) && npc(b) ? this : nullptr;
}

PHCollideBatch::PairScope::~PairScope()
{
    livePair = previous;
}

// Called after near_callback. A negative result asks the caller to run
// dCollide. Zero is a valid prepared answer and must not trigger a retry.
int PHCollideBatch::tryContacts(dGeomID a, dGeomID b, dContact* out, int limit)
{
    if (!livePair || a != livePair->first->dSpacedGeom() || b != livePair->second->dSpacedGeom())
        return -1;
    const auto& batch = *owner->current;
    auto& stats = owner->stats;
    ++stats.pairs;
    const u32 i = findQuery(livePair->first);
    const u32 j = findQuery(livePair->second);
    if (i == missing || j == missing)
    {
        ++stats.newPair;
        return -1;
    }
    const u32 first = batch.queries[i].shape, second = batch.queries[j].shape;
    if (first == missing || second == missing)
    {
        ++stats.noShape;
        return -1;
    }
    if (!ready(batch, i))
    {
        ++stats.delayed;
        return -1;
    }
    const auto& mode = options();
    const u64 start = mode.verify ? Ticks() : 0;
    const auto& row = batch.answers[i].geometry;
    const auto it = std::find_if(row.pairs.begin(), row.pairs.end(), [j](const Pair& p) { return p.other == j; });
    if (it == row.pairs.end())
    {
        ++stats.absent;
        return -1;
    }
    const auto valid = [&](dGeomID geom, u32 index, Live& live)
    {
        if (useGeometryCache())
            return validateStep(geom, batch.shapes[index], owner->saved[index], live);
        Shape current{};
        return readShape(geom, current, live) && !std::memcmp(&current, &batch.shapes[index], sizeof(Shape));
    };
    Live left, right;
    if ((_mm_getcsr() & 0xffc0u) != batch.fp || it->end - it->begin >= u32(limit) ||
        !valid(a, first, left) || !valid(b, second, right) || left.body == right.body)
    {
        ++stats.stale;
        return -1;
    }
    if (mode.reject)
    {
        ++stats.rejectedPair;
        return -1;
    }
    const int count = int(it->end - it->begin);
    ++stats.compared;
    stats.empty += count == 0;
    stats.points += u32(count);
    if (mode.verify)
    {
        stats.pairCheck += Ticks() - start;
        const int n = dCollide(a, b, limit, &out[0].geom, sizeof(dContact));
        ++stats.referencePairs;
        const bool equal = matches(row, *it, left, right, out, n);
        if (!equal && ++stats.errors == 1)
            Msg("! [ph_batch_pair_diff] step=%llu first=%u second=%u live=%d prepared=%u",
                static_cast<unsigned long long>(owner->serial), i, j, n, it->end - it->begin);
        if (!equal || !mode.apply)
            return n;
    }
    writeContacts(a, row, *it, left, right, out);
    ++stats.appliedPair;
    return count;
}

PHCollideBatch::~PHCollideBatch()
{
    if (!started)
        return;

    ZoneScopedN("ph_batch/retire");
    useBoxes = useContacts = running = false;
    const u64 start = Ticks();
    auto& batch = owner->current;
    auto& s = owner->stats;
    batch->stop.store(true, std::memory_order_relaxed);
    u32 done = 0;
    for (u32 begin = 0; begin < batch->queries.size(); begin += grain)
    {
        const u32 end = batch->completed[begin / grain].load(std::memory_order_acquire);
        for (u32 i = begin; i < end; ++i)
        {
            ++done;
            const auto& result = batch->answers[i];
            s.predicted += u32(result.geometry.pairs.size());
            s.boxCpu += result.boxTicks;
            s.pairCpu += result.pairTicks;
        }
    }
    s.ready += done;
    // Do not wait, nor reuse storage that a late lane might still own.
    if (done == batch->queries.size() && batch.use_count() == 1)
        owner->spare = std::move(batch);
    else
        batch.reset();
    s.retire += Ticks() - start;

    if (s.steps == 64 || s.errors || s.boxErrors)
    {
        const auto us = [](u64 value) { return xray::perf::TicksToMilliseconds(value) * 1000.; };
        Msg("* [ph_batch] steps=%u active=%u queries=%u shapes=%u nodes=%u items=%u ready=%u predicted=%u "
            "boxes=%u extra=%u late=%u moved=%u checked=%u hits=%u box_errors=%u "
            "pairs=%u new_pair=%u no_shape=%u delayed=%u absent=%u stale=%u compared=%u empty=%u points=%u errors=%u "
            "applied_box=%u applied_pair=%u reject_box=%u reject_pair=%u invalid=%u ref_box=%u ref_pair=%u "
            "inputs_us=%.3f tree_us=%.3f submit_us=%.3f boxes_us=%.3f pairs_us=%.3f retire_us=%.3f "
            "worker_box_us=%.3f worker_pair_us=%.3f",
            s.steps, s.active, s.queries, s.shapes, s.nodes, s.items, s.ready, s.predicted,
            s.boxes, s.extra, s.late, s.moved, s.boxChecks, s.boxHits, s.boxErrors,
            s.pairs, s.newPair, s.noShape, s.delayed, s.absent, s.stale, s.compared, s.empty, s.points, s.errors,
            s.appliedBox, s.appliedPair, s.rejectedBox, s.rejectedPair, s.invalid, s.referenceBoxes, s.referencePairs,
            us(s.inputs), us(s.snapshot), us(s.submit), us(s.boxCheck), us(s.pairCheck), us(s.retire),
            us(s.boxCpu), us(s.pairCpu));
        s = {};
    }
}
#endif
