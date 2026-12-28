////////////////////////////////////////////////////////////////////////////
//	Module 		: memory_manager.cpp
//	Created 	: 02.10.2001
//  Modified 	: 19.11.2003
//	Author		: Dmitriy Iassenev
//	Description : Memory manager
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "sound_perception.h"
#include <tracy/Tracy.hpp>
#include "memory_manager.h"
#include "visual_memory_manager.h"
#include "sound_memory_manager.h"
#include "hit_memory_manager.h"
#include "enemy_manager.h"
#include "item_manager.h"
#include "danger_manager.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/stalker/ai_stalker_impl.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "memory_space_impl.h"
#include "xrAICore/Navigation/ai_object_location.h"
#include "xrAICore/Navigation/level_graph.h"
#include "xrEngine/profiler.h"
#include "agent_enemy_manager.h"
#include "script_game_object.h"
#include "Actor.h"
#include "npc_cpp_profile.h"
#include "xrCore/Profiling/PerfMetrics.hpp"

#include "xrCore/Threading/TaskManager.hpp"
#include "xrEngine/Engine.h"
#include "Level.h"

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
bool use_enemy_conditions()
{
    static const bool enabled = strstr(Core.Params, "-enemy_batch") || strstr(Core.Params, "-enemy_verify") ||
        (!strstr(Core.Params, "-no_pseq_defaults") && !strstr(Core.Params, "-no_enemy_batch"));
    return enabled;
}

namespace
{
struct EnemyInput
{
    Fvector point;
    u32 stamp;
    u16 id;
};

struct EnemyResult
{
    bool expired;
    int band;
    bool monsterBlocked;
};

EnemyResult classify_enemy(const Fvector& origin, const EnemyInput& input, u32 now)
{
    const float d = origin.distance_to_sqr(input.point);
    const auto age = s64(now) - input.stamp;
    // The Lua age test has an unconditional 60s bound, including for the actor.
    return {age < -60000 || age > 60000,
        d > 40000.f ? 3 : d > 5625.f ? 2 : d > 3600.f ? 1 : 0,
        std::abs(double(origin.y) - input.point.y) > 30.0 || d > 4900.f};
}

struct EnemyCounts
{
    u32 batches{}, remote{}, candidates{}, memory{}, range{}, late{}, stale{}, checked{};
};
thread_local EnemyCounts counts;

struct CandidateCounts
{
    u32 jobs{}, remote{}, records{}, selected{}, switched{}, covered{}, applied{}, invalidated{}, checked{}, live{};
};
thread_local CandidateCounts candidateCounts;

struct CandidateList
{
    xr_vector<squad_mask_type> masks;
    xr_vector<u32> offsets;
    u64 revision{};
    u32 next{};
    bool consuming{}, invalid{}, verify{};

    bool begin(u32 budget)
    {
        static const bool enabled = strstr(Core.Params, "-memory_candidates") != nullptr;
        if (!enabled)
            return false;
        static const bool shadow = strstr(Core.Params, "-memory_candidates_verify") != nullptr;
        verify = shadow;
        revision = MemorySpace::candidateRevision;
        masks.reserve(budget);
        offsets.reserve(budget);
        return true;
    }

    // Only the worker appends offsets. Never sort or deduplicate: a cursor
    // wrap and repeated observations are part of the original scan.
    void prepare(squad_mask_type mask)
    {
        ZoneScopedN("NonRT/MemoryCandidates");
        for (u32 i = 0; i < masks.size(); ++i)
            if (masks[i] & mask)
                offsets.push_back(i);
    }

    // The game thread processes the prefix without waiting. After publication
    // skip its already committed offsets once. A callback can edit a later
    // record in the shared list: resume the live scan at the uncommitted tail.
    bool available(u32 position, const std::atomic_bool& ready, bool sameSize)
    {
        if (masks.empty() || invalid)
            return false;
        if (!sameSize || revision != MemorySpace::candidateRevision)
        {
            invalid = true;
            ++candidateCounts.invalidated;
            return false;
        }
        if (!consuming)
        {
            if (!ready.load(std::memory_order_acquire))
                return false;
            next = u32(std::lower_bound(offsets.begin(), offsets.end(), position) - offsets.begin());
            consuming = true;
            ++candidateCounts.switched;
            candidateCounts.covered += u32(masks.size()) - position;
        }
        return true;
    }

    static u32 advance(u32 index, u32 gap, u32 count)
    {
        const u32 tail = count - index;
        return gap < tail ? index + gap : (gap - tail) % count;
    }

    void finish(bool remote, squad_mask_type mask) const
    {
        if (masks.empty())
            return;
        auto& stats = candidateCounts;
        stats.remote += remote;
        stats.records += u32(masks.size());
        stats.selected += u32(offsets.size());
        if (verify)
        {
            u32 j = 0;
            for (u32 i = 0; i < masks.size(); ++i)
            {
                if (!_flags<squad_mask_type>{masks[i]}.test(mask))
                    continue;
                if (j >= offsets.size() || offsets[j++] != i)
                    Msg("! [memory_candidates] order mismatch");
            }
            if (j != offsets.size())
                Msg("! [memory_candidates] count mismatch");
            stats.checked += u32(masks.size());
        }
        if (++stats.jobs == 256)
        {
            Msg("* [memory_candidates] jobs=%u remote=%u records=%u selected=%u switched=%u covered=%u applied=%u invalidated=%u checked=%u live=%u",
                stats.jobs, stats.remote, stats.records, stats.selected, stats.switched, stats.covered,
                stats.applied, stats.invalidated, stats.checked, stats.live);
            stats = {};
        }
    }
};

struct EnemyBatch
{
    Fvector origin;
    u32 now{}, fp{};
    xr_vector<EnemyInput> inputs;
    xr_vector<EnemyResult> results;
    std::atomic_bool ready{false};
    bool remote{}, compatible{};
    Task* task{};
    CandidateList candidates;
    squad_mask_type memberMask{};

    template <class T>
    void start(const CAI_Stalker& npc, const xr_vector<T>& objects, u32 index, u32 budget, squad_mask_type mask)
    {
        if (budget < 16 || !TaskScheduler || !TaskScheduler->GetPoolWorkersCount() ||
            xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Game)
            return;

        origin = npc.Position();
        now = Device.dwTimeGlobal;
        fp = _mm_getcsr() & 0xffc0u;
        // Walk only the scheduled slice. The worker receives values, never object references.
        const bool buildList = candidates.begin(budget);
        memberMask = mask;
        inputs.reserve(budget);
        for (u32 n = 0; n < budget; ++n)
        {
            const auto& record = objects[index];
            const IGameObject* target = nullptr;
            if (buildList)
            {
                candidates.masks.push_back(record.m_enabled ? record.m_squad_mask.get() : 0);
                // Masked records may be awaiting relcase. Use the live registry
                // for positions instead of dereferencing a skipped memory pointer.
                if (record.m_enabled)
                    target = Level().Objects.net_Find(record.m_object_id);
            }
            else if (record.m_enabled && record.m_squad_mask.test(mask))
                target = record.m_object;
            if (target)
                inputs.push_back({target->Position(), record.m_level_time, record.m_object_id});
            else
                inputs.push_back({origin, 0, u16(-1)});
            if (++index == objects.size())
                index = 0;
        }
        results.resize(budget);
        const auto caller = std::this_thread::get_id();
        task = &TaskScheduler->AddTask([this, caller] {
            ZoneScopedN("NonRT/EnemyConditions");
            remote = caller != std::this_thread::get_id();
            compatible = fp == (_mm_getcsr() & 0xffc0u);
            if (candidates.masks.empty())
            {
                for (size_t i = 0; i < inputs.size(); ++i)
                    results[i] = classify_enemy(origin, inputs[i], now);
            }
            else
            {
                candidates.prepare(memberMask);
                for (u32 i : candidates.offsets)
                    results[i] = classify_enemy(origin, inputs[i], now);
            }
            ready.store(true, std::memory_order_release);
        });
    }

    ~EnemyBatch()
    {
        if (!task)
            return;
        TaskScheduler->Wait(*task);
        std::atomic_thread_fence(std::memory_order_acquire);
        candidates.finish(remote, memberMask);
        counts.remote += remote;
        counts.candidates += u32(inputs.size());
        if (++counts.batches == 256)
        {
            static const bool report = strstr(Core.Params, "-pseq_stats") || strstr(Core.Params, "-enemy_verify") ||
                strstr(Core.Params, "-enemy_batch");
            if (report)
                Msg("* [enemy_conditions] jobs=%u remote=%u candidates=%u memory=%u range=%u late=%u stale=%u checked=%u",
                    counts.batches, counts.remote, counts.candidates, counts.memory, counts.range,
                    counts.late, counts.stale, counts.checked);
            counts = {};
        }
    }
};

} // namespace

// The scheduler is the sole owner of its heap here. Traverse the smallest
// deadlines without popping or calling any virtual scheduling methods.
struct NonRTMemoryPreview
{
    static constexpr u32 limit = 8;
    static u32 peek(IGameObject** output)
    {
        const auto& scheduler = ::Engine.Sheduler;
        const auto& heap = scheduler.ItemsUrgent;
        if (heap.empty() || scheduler.m_was_loading)
            return 0;

        constexpr u32 visits = limit * 2;
        size_t frontier[visits + 1]{};
        u32 pending = 1, count = 0;
        std::lock_guard guard(scheduler.m_registration_lock);
        for (u32 n = 0; pending && count < limit && n < visits; ++n)
        {
            u32 best = 0;
            for (u32 i = 1; i < pending; ++i)
                if (heap[frontier[i]].dwTimeForExecute < heap[frontier[best]].dwTimeForExecute)
                    best = i;
            const size_t index = frontier[best];
            const auto& item = heap[index];
            if (item.dwTimeForExecute >= Device.dwTimeGlobal)
                break;
            frontier[best] = frontier[--pending];
            for (size_t child = index * 2 + 1; child < heap.size() && child <= index * 2 + 2; ++child)
                frontier[pending++] = child;

            if (!item.Object || !item.GameObject)
                continue;
            const auto& queue = scheduler.Registration;
            if (std::none_of(queue.begin(), queue.end(),
                    [&](const auto& reg) { return !reg.OP && reg.Object == item.Object; }))
                output[count++] = item.GameObject;
        }
        return count;
    }
};

namespace
{
struct MemoryPreview
{
    EnemyBatch data;
    u16 owner{};
    u32 ends[3]{};
    bool used{};
    xr_vector<u32> index;

    template <class T>
    void append(const xr_vector<T>& records, u32 sense)
    {
        for (const auto& r : records)
        {
            // Resolve the cached ID on the game thread. No memory-list pointer
            // escapes this snapshot, including entries waiting for relcase.
            const auto* target = Level().Objects.net_Find(r.m_object_id);
            if (target && !target->getDestroy())
                data.inputs.push_back({target->Position(), r.m_level_time, r.m_object_id});
        }
        ends[sense] = u32(data.inputs.size());
    }

    bool capture(CAI_Stalker& npc)
    {
        auto& m = npc.memory();
        const auto& visual = m.visual().objects();
        const auto& sound = m.sound().objects();
        const auto& hit = m.hit().objects();
        const auto size = visual.size() + sound.size() + hit.size();
        if (size > 2048 || (visual.size() < 16 && sound.size() < 16 && hit.size() < 16))
            return false;
        owner = npc.ID();
        used = false;
        data.origin = npc.Position();
        data.now = Device.dwTimeGlobal;
        data.fp = _mm_getcsr() & 0xffc0u;
        data.ready.store(false, std::memory_order_relaxed);
        data.inputs.clear();
        data.inputs.reserve(size);
        append(visual, 0);
        append(sound, 1);
        append(hit, 2);
        return !data.inputs.empty();
    }

    size_t locate(u16 id) const
    {
        const size_t mask = index.size() - 1;
        size_t slot = (u32(id) * 2654435761u) & mask;
        while (index[slot] && data.inputs[index[slot] - 1].id != id)
            slot = (slot + 1) & mask;
        return slot;
    }

    void prepare()
    {
        size_t capacity = 32;
        while (capacity < data.inputs.size() * 2)
            capacity *= 2;
        index.assign(capacity, 0);
        data.results.resize(data.inputs.size());
        data.compatible = data.fp == (_mm_getcsr() & 0xffc0u);
        // Keep the first record of each sense and the most recent of those
        // three timestamps. Live memory_time remains authoritative at use.
        u32 first = 0;
        for (u32 end : ends)
        {
            for (u32 i = first; i < end; ++i)
            {
                auto& input = data.inputs[i];
                auto& entry = index[locate(input.id)];
                if (entry)
                {
                    if (entry - 1 >= first)
                        continue;
                    input.stamp = std::max(input.stamp, data.inputs[entry - 1].stamp);
                }
                entry = i + 1;
                data.results[i] = classify_enemy(data.origin, input, data.now);
            }
            first = end;
        }
        data.ready.store(true, std::memory_order_release);
    }
};

struct PreviewStats
{
    u32 frames{}, snapshots{}, used{}, slices{}, misses{}, remote{}, done{}, accepted{}, stale{}, checked{};
    u32 refreshed{};
    u64 submit{}, join{}, worker{}, overlap{};
};
thread_local PreviewStats previewStats;

struct PreviewGroup
{
    MemoryPreview npcs[NonRTMemoryPreview::limit / 2];
    u32 count{};
    Task* task{};
    bool remote{};
    u64 start{}, finish{};
};
struct PreviewFrame
{
    PreviewGroup groups[2];
    u64 logicStart{};
    u32 frame{};
    bool active{}, published{};
};
thread_local PreviewFrame preview;

MemoryPreview* prepared_memory(const CAI_Stalker& npc)
{
    if (!preview.published || preview.frame != Device.dwFrame)
        return nullptr;
    for (auto& group : preview.groups)
        for (u32 i = 0; i < group.count; ++i)
        {
            auto& slot = group.npcs[i];
            if (slot.owner == npc.ID() && slot.data.ready.load(std::memory_order_acquire))
            {
                previewStats.used += !slot.used;
                slot.used = true;
                ++previewStats.slices;
                return &slot;
            }
        }
    return nullptr;
}
} // namespace

void BeginMemoryPreview()
{
    static const bool enabled = strstr(Core.Params, "-memory_early") != nullptr;
    if (!enabled || !use_enemy_conditions() || Device.dwPrecacheFrame || !TaskScheduler ||
        !TaskScheduler->GetPoolWorkersCount() || !Device.IsGameRenderOverlapFrame() ||
        xray::perf::CurrentThreadKind() != xray::perf::ThreadKind::Game)
        return;
    ZoneScopedN("NonRT/MemorySnapshot");
    const auto start = xray::perf::Ticks();
    IGameObject* candidates[NonRTMemoryPreview::limit];
    const auto n = NonRTMemoryPreview::peek(candidates);
    preview.frame = Device.dwFrame;
    preview.active = true;
    preview.published = false;
    for (auto& group : preview.groups)
        group.count = 0;
    for (u32 i = 0; i < n; ++i)
    {
        auto* npc = smart_cast<CAI_Stalker*>(candidates[i]);
        if (!npc || npc->getDestroy() || !npc->g_Alive())
            continue;
        auto& group = preview.groups[i % 2];
        if (group.npcs[group.count].capture(*npc))
            ++group.count;
    }
    const auto caller = std::this_thread::get_id();
    for (auto& group : preview.groups)
    {
        if (!group.count)
            continue;
        previewStats.snapshots += group.count;
        group.task = &TaskScheduler->AddTask([work = &group, caller] {
            ZoneScopedN("NonRT/MemoryPreview");
            work->start = xray::perf::Ticks();
            work->remote = std::this_thread::get_id() != caller;
            for (u32 j = 0; j < work->count; ++j)
                work->npcs[j].prepare();
            work->finish = xray::perf::Ticks();
        });
    }
    preview.logicStart = xray::perf::Ticks();
    previewStats.submit += preview.logicStart - start;
}

void EndMemoryPreview()
{
    if (!preview.active)
        return;
    ZoneScopedN("NonRT/MemoryPreviewJoin");
    const auto end = xray::perf::Ticks();
    auto& stats = previewStats;
    for (auto& group : preview.groups)
    {
        if (!group.count)
            continue;
        TaskScheduler->Wait(*group.task);
        std::atomic_thread_fence(std::memory_order_acquire);
        stats.worker += group.finish - group.start;
        if (group.remote)
        {
            stats.remote += group.count;
            stats.done += group.finish <= end ? group.count : 0;
            const auto from = std::max(group.start, preview.logicStart);
            const auto to = std::min(group.finish, end);
            if (to > from)
                stats.overlap += to - from;
        }
    }
    preview.published = true;
    stats.join += xray::perf::Ticks() - end;
}

void ReleaseMemoryPreview()
{
    if (!preview.active)
        return;
    preview.published = false;
    preview.active = false;
    auto& s = previewStats;
    if (++s.frames == 64)
    {
        using xray::perf::TicksToMilliseconds;
        Msg("* [memory_early] frames=%u snapshots=%u used=%u slices=%u misses=%u remote=%u done=%u accepted=%u stale=%u checked=%u refreshed=%u submit_ms=%.3f join_ms=%.3f worker_ms=%.3f overlap_ms=%.3f",
            s.frames, s.snapshots, s.used, s.slices, s.misses, s.remote, s.done, s.accepted, s.stale, s.checked, s.refreshed,
            TicksToMilliseconds(s.submit), TicksToMilliseconds(s.join), TicksToMilliseconds(s.worker),
            TicksToMilliseconds(s.overlap));
        s = {};
    }
}

namespace
{
// Nested callbacks must not consume the next candidate or leak a result into another manager.
struct EnemyScope;
thread_local const EnemyScope* currentEnemy{};
struct EnemyScope
{
    const EnemyScope* previous = currentEnemy;
    const EnemyBatch& batch;
    u32 index;
    const CAI_Stalker* owner;
    const CEntityAlive* target;

    bool early;
    EnemyScope(const EnemyBatch& b, u32 i, const CAI_Stalker* o, const CEntityAlive* t, const MemoryPreview* slot)
        : batch(slot ? slot->data : b), index(i), owner(o), target(t), early(slot != nullptr)
    {
        if (slot)
        {
            const u32 entry = slot->index[slot->locate(t->ID())];
            if (!entry)
            {
                ++previewStats.misses;
                currentEnemy = nullptr;
                return;
            }
            index = entry - 1;
        }
        currentEnemy = early || b.task ? this : nullptr;
    }
    ~EnemyScope() { currentEnemy = previous; }
};
} // namespace

// Called only at the two original Lua decision points. A miss returns no values.
int enemy_conditions(lua_State* L)
{
    const auto* scope = currentEnemy;
    if (!scope || !lua_isnumber(L, 1) || !lua_isnumber(L, 2) ||
        lua_tointeger(L, 1) != scope->owner->ID() || lua_tointeger(L, 2) != scope->target->ID())
        return 0;
    const auto& batch = scope->batch;
    if (!batch.ready.load(std::memory_order_acquire))
    {
        ++counts.late;
        return 0;
    }
    // A formerly excluded record may have become eligible in a callback.
    if (!scope->early && batch.candidates.invalid)
        return 0;
    const auto& input = batch.inputs[scope->index];
    if (input.id != scope->target->ID())
        return 0;
    const auto& result = batch.results[scope->index];
    static const bool verify = strstr(Core.Params, "-enemy_verify") != nullptr;
    if (lua_gettop(L) >= 3)
    {
        // Another sense can hold a newer observation. Retain the authoritative lookup.
        const u32 stamp = scope->owner->memory().memory_time(scope->target);
        // A contact written by this frame's sensory update has age zero.
        // Discard the old age decision even if it would have agreed.
        const bool refreshed = scope->early && stamp != input.stamp && stamp == batch.now;
        if (lua_tonumber(L, 3) != batch.now || (stamp != input.stamp && !refreshed))
        {
            if (scope->early)
                ++previewStats.stale;
            else
                ++counts.stale;
            return 0;
        }
        if (refreshed)
            ++previewStats.refreshed;
        else if (scope->early)
            ++previewStats.accepted;
        else
            ++counts.memory;
        const bool expired = !refreshed && result.expired;
        lua_pushboolean(L, expired);
        lua_pushboolean(L, verify);
        // For non-actor targets only, this is the next live read in the script. Keep
        // short-circuit order and use the exact game_object:has_info implementation.
        if (!expired && input.id && lua_type(L, 4) == LUA_TSTRING)
        {
            const char* info = lua_tostring(L, 4);
            lua_pushboolean(L, scope->owner->lua_game_object()->HasInfo(info) ||
                scope->target->lua_game_object()->HasInfo(info));
            return 3;
        }
        return 2;
    }
    const auto& a = scope->owner->Position();
    const auto& b = scope->target->Position();
    if (!batch.compatible || (_mm_getcsr() & 0xffc0u) != batch.fp ||
        memcmp(&a, &batch.origin, sizeof(Fvector)) || memcmp(&b, &input.point, sizeof(Fvector)))
    {
        if (scope->early)
            ++previewStats.stale;
        else
            ++counts.stale;
        return 0;
    }
    if (scope->early)
        ++previewStats.accepted;
    else
        ++counts.range;
    lua_pushinteger(L, result.band);
    lua_pushboolean(L, result.monsterBlocked);
    lua_pushboolean(L, verify);
    return 3;
}

int enemy_conditions_check(lua_State* L)
{
    if (currentEnemy && currentEnemy->early)
        ++previewStats.checked;
    else
        ++counts.checked;
    if (!lua_toboolean(L, 1))
        Msg("! [enemy_conditions] mismatch");
    return 0;
}
#endif

CMemoryManager::CMemoryManager(CEntityAlive* entity_alive, CSound_UserDataVisitor* visitor)
{
    VERIFY(entity_alive);
    m_object = smart_cast<CCustomMonster*>(entity_alive);
    m_stalker = smart_cast<CAI_Stalker*>(m_object);

    if (m_stalker)
        m_visual = xr_new<CVisualMemoryManager>(m_stalker);
    else
        m_visual = xr_new<CVisualMemoryManager>(m_object);

    m_sound = xr_new<CSoundMemoryManager>(m_object, m_stalker, visitor);
    m_hit = xr_new<CHitMemoryManager>(m_object, m_stalker);
    m_enemy = xr_new<CEnemyManager>(m_object);
    m_item = xr_new<CItemManager>(m_object);
    m_danger = xr_new<CDangerManager>(m_object);
}

CMemoryManager::~CMemoryManager()
{
    xr_delete(m_visual);
    xr_delete(m_sound);
    xr_delete(m_hit);
    xr_delete(m_enemy);
    xr_delete(m_item);
    xr_delete(m_danger);
}

void CMemoryManager::Load(LPCSTR section)
{
    sound().Load(section);
    hit().Load(section);
    enemy().Load(section);
    item().Load(section);
    danger().Load(section);
}

void CMemoryManager::reinit()
{
    visual().reinit();
    sound().reinit();
    hit().reinit();
    enemy().reinit();
    item().reinit();
    danger().reinit();
}

void CMemoryManager::reload(LPCSTR section)
{
    visual().reload(section);
    sound().reload(section);
    hit().reload(section);
    enemy().reload(section);
    item().reload(section);
    danger().reload(section);
}

#ifdef _DEBUG
extern bool g_enemy_manager_second_update;
#endif // _DEBUG

namespace
{
constexpr u32 STALKER_MEMORY_VISUAL_COMBAT_BUDGET = 12;
constexpr u32 STALKER_MEMORY_SOUND_COMBAT_BUDGET = 8;
constexpr u32 STALKER_MEMORY_HIT_COMBAT_BUDGET = 6;
constexpr float STALKER_MEMORY_FULL_COLLECT_NEAR_DIST_SQR = 55.f * 55.f;

template <typename TStage>
IC void add_profile_counter(const TStage stage, const u64 start_qpc)
{
    if (!npc_cpp_profile::enabled())
        return;

    npc_cpp_profile::add(stage, CPU::QPC() - start_qpc);
}

IC u32 effective_memory_collect_budget(
    const bool limited_mode, const u32 object_count, const u32 budget, const float lod_multiplier)
{
    if (!limited_mode || !object_count)
        return object_count;

    const u32 scaled_budget = u32(_max(1.0f, budget * lod_multiplier));
    return _min(object_count, scaled_budget);
}

IC bool should_force_full_memory_collect(const CAI_Stalker* stalker, const bool registered_in_combat)
{
    if (!stalker)
        return false;

    if (!registered_in_combat && !stalker->memory().enemy().selected() && !stalker->memory().danger().selected())
        return false;

    CActor* actor = smart_cast<CActor*>(Level().CurrentEntity());
    if (!actor)
        return false;

    return stalker->Position().distance_to_sqr(actor->Position()) <= STALKER_MEMORY_FULL_COLLECT_NEAR_DIST_SQR;
}

IC const CEntityAlive* living_hostile_entity(const CCustomMonster& self, const IGameObject* obj)
{
    if (!obj)
        return nullptr;

    const CEntityAlive* entity_alive = smart_cast<const CEntityAlive*>(obj);
    if (!entity_alive || !entity_alive->g_Alive())
        return nullptr;

    if ((entity_alive->spatial.type & STYPE_VISIBLEFORAI) != STYPE_VISIBLEFORAI)
        return nullptr;

    if (self.ID() == entity_alive->ID() || !self.is_relation_enemy(entity_alive))
        return nullptr;

    return entity_alive;
}
} // namespace

void CMemoryManager::update_enemies(const bool& registered_in_combat)
{
#ifdef _DEBUG
    g_enemy_manager_second_update = false;
#endif // _DEBUG
    {
        ZoneNamedN(___tracy_ue_pass1, "CMemoryManager::update_enemies/first_pass", true);
        enemy().update();
    }

    // npc_agent_distribute_min_ms (agent_enemy_manager.cpp): an enemy the last distribution of the group did not know
    // lifts the interval for the members that wait for an assignment
    if (m_stalker && registered_in_combat && npc_agent_distribute_min_ms > 0 && enemy().selected())
        m_stalker->agent_manager().enemy().on_member_enemy_selected(enemy().selected());

    if (m_stalker && (!enemy().selected() || (smart_cast<const CAI_Stalker*>(enemy().selected()) &&
                                                 smart_cast<const CAI_Stalker*>(enemy().selected())->wounded())) &&
        registered_in_combat)
    {
        {
            ZoneNamedN(___tracy_ue_dist, "CMemoryManager::update_enemies/distribute_enemies", true);
            m_stalker->agent_manager().enemy().distribute_enemies_from_memory();
        }

        {
            ZoneNamedN(___tracy_ue_recol, "CMemoryManager::update_enemies/re_collect_combat", true);
            if (visual().enabled())
                update(visual().objects(), true, false, m_visual_update_cursor, STALKER_MEMORY_VISUAL_COMBAT_BUDGET);

            update(sound().objects(), true, false, m_sound_update_cursor, STALKER_MEMORY_SOUND_COMBAT_BUDGET);
            update(hit().objects(), true, false, m_hit_update_cursor, STALKER_MEMORY_HIT_COMBAT_BUDGET);
        }

#ifdef _DEBUG
        g_enemy_manager_second_update = true;
#endif // _DEBUG
        {
            ZoneNamedN(___tracy_ue_pass2, "CMemoryManager::update_enemies/second_pass", true);
            enemy().update();
        }
    }
}

void CMemoryManager::update(float time_delta)
{
    ZoneScopedN("CMemoryManager::update");
    START_PROFILE("Memory Manager")

    {
        ZoneNamedN(___tracy_mm_visual, "CMemoryManager::update/visual", true);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemoryVisualUpdate);
        PERF_SCOPE(ai_mem_visual);
        visual().update(time_delta);
    }
    {
        ZoneNamedN(___tracy_mm_sound, "CMemoryManager::update/sound", true);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemorySoundUpdate);
        PERF_SCOPE(ai_mem_sound);
        sound().update();
    }
    {
        ZoneNamedN(___tracy_mm_hit, "CMemoryManager::update/hit", true);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemoryHitUpdate);
        PERF_SCOPE(ai_mem_hit);
        hit().update();
    }

    bool registered_in_combat = false;
    {
        ZoneNamedN(___tracy_mm_combat, "CMemoryManager::update/combat_flags", true);
        if (m_stalker)
            registered_in_combat = m_stalker->agent_manager().member().registered_in_combat(m_stalker);
    }
    const bool process_items = !registered_in_combat && !enemy().selected();
    const bool limited_collect_mode =
        (registered_in_combat || !!enemy().selected()) && !should_force_full_memory_collect(m_stalker, registered_in_combat);

    // Distance-based multiplier for combat memory budgets; near/combat NPCs stay at 1.0.
    const float lod_multiplier = m_stalker ? m_stalker->memory_collect_budget_multiplier() : 1.0f;

    // update enemies and items
    {
        ZoneNamedN(___tracy_mm_reset, "CMemoryManager::update/reset_enemy_item", true);
        enemy().reset();
        item().reset();
    }

    {
        ZoneNamedN(___tracy_mm_collect, "CMemoryManager::update/collect", true);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemoryCollectObjects);
        PERF_SCOPE(ai_mem_collect);
        if (visual().enabled())
            update(visual().objects(), true, process_items, m_visual_update_cursor,
                effective_memory_collect_budget(limited_collect_mode, visual().objects().size(), STALKER_MEMORY_VISUAL_COMBAT_BUDGET, lod_multiplier));

        update(sound().objects(), registered_in_combat ? true : false, process_items, m_sound_update_cursor,
            effective_memory_collect_budget(limited_collect_mode, sound().objects().size(), STALKER_MEMORY_SOUND_COMBAT_BUDGET, lod_multiplier));
        update(hit().objects(), registered_in_combat ? true : false, process_items, m_hit_update_cursor,
            effective_memory_collect_budget(limited_collect_mode, hit().objects().size(), STALKER_MEMORY_HIT_COMBAT_BUDGET, lod_multiplier));
    }

    {
        ZoneNamedN(___tracy_mm_upd_en, "CMemoryManager::update/update_enemies", true);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemoryUpdateEnemies);
        PERF_SCOPE(ai_mem_enemies);
        update_enemies(registered_in_combat);
    }
    if (process_items)
    {
        ZoneNamedN(___tracy_mm_item, "CMemoryManager::update/item", true);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemoryItemUpdate);
        PERF_SCOPE(ai_mem_item);
        item().update();
    }
    {
        ZoneNamedN(___tracy_mm_danger, "CMemoryManager::update/danger", true);
        NPC_CPP_PROFILE_SCOPE(ENpcCppProfileStage::StalkerMemoryDangerUpdate);
        PERF_SCOPE(ai_mem_danger);
        danger().update();
    }
    if (m_stalker && SoundPerception::Enabled())
        SoundPerception::SelectionChanged(sound());

    STOP_PROFILE
}

void CMemoryManager::enable(const IGameObject* object, bool enable)
{
    visual().enable(object, enable);
    sound().enable(object, enable);
    hit().enable(object, enable);
}

template <typename T>
void CMemoryManager::update(const xr_vector<T>& objects, bool add_enemies, bool add_items, u32& cursor, u32 budget)
{
    const bool profile_enabled = npc_cpp_profile::enabled();
    const u64 total_start_qpc = profile_enabled ? CPU::QPC() : 0;
    ENpcCppProfileStage collect_stage = ENpcCppProfileStage::StalkerMemoryCollectObjects;

    if constexpr (std::is_same_v<T, CVisibleObject>)
        collect_stage = ENpcCppProfileStage::StalkerMemoryCollectVisualObjects;
    else if constexpr (std::is_same_v<T, CSoundObject>)
        collect_stage = ENpcCppProfileStage::StalkerMemoryCollectSoundObjects;
    else if constexpr (std::is_same_v<T, CHitObject>)
        collect_stage = ENpcCppProfileStage::StalkerMemoryCollectHitObjects;

    squad_mask_type mask = m_stalker ? m_stalker->agent_manager().member().mask(m_stalker) : 0;
    const u32 object_count = objects.size();
    if (!object_count || !budget)
    {
        add_profile_counter(collect_stage, total_start_qpc);
        return;
    }

    if (cursor >= object_count)
        cursor %= object_count;

    const u32 slot_budget = _min(budget, object_count);
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    EnemyBatch batch;
    MemoryPreview* slot = nullptr;
    if (m_stalker && add_enemies && use_enemy_conditions() && slot_budget >= 16)
    {
        slot = prepared_memory(*m_stalker);
        if (!slot)
            batch.start(*m_stalker, objects, cursor, slot_budget, mask);
    }
#endif
    u32 index = cursor;
    u32 enemy_checks = 0;
    const bool skip_stalker_items = add_items && !!m_stalker;
    for (u32 i = 0; i < slot_budget; ++i)
    {
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        auto& plan = batch.candidates;
        if (plan.available(i, batch.ready, objects.size() == object_count))
        {
            const u32 offset = plan.next < plan.offsets.size() ? plan.offsets[plan.next] : slot_budget;
            if (plan.verify)
            {
                if (offset < i || CandidateList::advance(index, offset - i, object_count) !=
                    (u64(cursor) + offset) % object_count)
                    Msg("! [memory_candidates] cursor mismatch");
                const auto& record = objects[index];
                const bool expected = record.m_enabled && record.m_squad_mask.test(mask);
                if (expected != (offset == i) || (expected && batch.inputs[i].id != u16(-1) &&
                    record.m_object_id != batch.inputs[i].id))
                    Msg("! [memory_candidates] live mismatch");
                ++candidateCounts.live;
                plan.next += offset == i;
            }
            else
            {
                // Both the offset and cursor count skipped records, including
                // the trailing gap after the last accepted observation.
                index = CandidateList::advance(index, offset - i, object_count);
                if (offset == slot_budget)
                    break;
                i = offset;
                ++plan.next;
                ++candidateCounts.applied;
            }
        }
        if (plan.invalid && index >= objects.size())
        {
            if (objects.empty())
            {
                index = 0;
                break;
            }
            index %= u32(objects.size());
        }
#endif
        const T& object = objects[index];
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        if (!plan.consuming || plan.invalid || plan.verify)
#endif
        {
            if (!object.m_enabled || (m_stalker && !object.m_squad_mask.test(mask)))
                goto advance_cursor;
        }

        if (profile_enabled)
        {
            const u64 start_qpc = CPU::QPC();
            danger().add(object);
            npc_cpp_profile::add(ENpcCppProfileStage::StalkerMemoryCollectDangerAdd, CPU::QPC() - start_qpc);
        }
        else
        {
            danger().add(object);
        }

        if (add_enemies)
        {
            const CEntityAlive* entity_alive = living_hostile_entity(*m_object, object.m_object);
            if (entity_alive)
            {
                ++enemy_checks;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
                EnemyScope scope(batch, i, m_stalker, entity_alive, slot);
#endif
                bool added_enemy = false;
                if (profile_enabled)
                {
                    const u64 start_qpc = CPU::QPC();
                    added_enemy = enemy().add(entity_alive);
                    npc_cpp_profile::add(ENpcCppProfileStage::StalkerMemoryCollectEnemyAdd, CPU::QPC() - start_qpc);
                }
                else
                {
                    added_enemy = enemy().add(entity_alive);
                }

                if (added_enemy)
                    goto advance_cursor;
            }
        }

        if (skip_stalker_items)
        {
            const CAI_Stalker* stalker = smart_cast<const CAI_Stalker*>(object.m_object);
            if (stalker)
                goto advance_cursor;
        }

        if (add_items && object.m_object)
        {
            if (profile_enabled)
            {
                const u64 start_qpc = CPU::QPC();
                item().add(object.m_object);
                npc_cpp_profile::add(ENpcCppProfileStage::StalkerMemoryCollectItemAdd, CPU::QPC() - start_qpc);
            }
            else
            {
                item().add(object.m_object);
            }
        }

advance_cursor:
        ++index;
        if (index == object_count)
            index = 0;
    }

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (!batch.candidates.masks.empty() && !batch.candidates.invalid &&
        index != (u64(cursor) + slot_budget) % object_count)
        Msg("! [memory_candidates] final cursor mismatch");
#endif
    cursor = index;

    // When a combat budget truncates a crowded memory list (friendlies, corpses, weapons),
    // continue scanning the remaining slots for living hostile entities up to `slot_budget`
    // enemy checks so surviving enemies are never starved behind friendlies/items.
    if (add_enemies && slot_budget < object_count && enemy_checks < slot_budget)
    {
        for (u32 i = slot_budget; i < object_count && enemy_checks < slot_budget; ++i)
        {
            if (index >= objects.size())
            {
                if (objects.empty())
                    break;
                index %= u32(objects.size());
            }
            const T& object = objects[index];
            if (object.m_enabled && (!m_stalker || object.m_squad_mask.test(mask)))
            {
                const CEntityAlive* entity_alive = living_hostile_entity(*m_object, object.m_object);
                if (entity_alive)
                {
                    ++enemy_checks;
                    auto call_add_enemy = [&]()
                    {
                        if (profile_enabled)
                        {
                            const u64 start_qpc = CPU::QPC();
                            enemy().add(entity_alive);
                            npc_cpp_profile::add(
                                ENpcCppProfileStage::StalkerMemoryCollectEnemyAdd, CPU::QPC() - start_qpc);
                        }
                        else
                        {
                            enemy().add(entity_alive);
                        }
                    };
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
                    if (slot)
                    {
                        EnemyScope scope(batch, 0u, m_stalker, entity_alive, slot);
                        call_add_enemy();
                    }
                    else
#endif
                    {
                        call_add_enemy();
                    }
                }
            }

            ++index;
            if (index == object_count)
                index = 0;
        }
    }
    add_profile_counter(collect_stage, total_start_qpc);
}

CMemoryInfo CMemoryManager::memory(const IGameObject* object) const
{
    CMemoryInfo result;
    if (!this->object().g_Alive())
        return (result);

    u32 level_time = 0;
    const CGameObject* game_object = smart_cast<const CGameObject*>(object);
    VERIFY(game_object);
    squad_mask_type mask = m_stalker ? m_stalker->agent_manager().member().mask(m_stalker) : squad_mask_type(-1);

    {
        xr_vector<CVisibleObject>::const_iterator I =
            std::find(visual().objects().begin(), visual().objects().end(), object_id(object));
        if (visual().objects().end() != I)
        {
            (CMemoryObject<CGameObject>&)result = (CMemoryObject<CGameObject>&)(*I);
            [[maybe_unused]] const bool isVisible = result.visible((*I).visible(mask)); // XXX: this may be wrong, maybe code author wanted to SET visibility, not GET???
            result.m_visual_info = true;
            level_time = (*I).m_level_time;
            VERIFY(result.m_object);
        }
    }

    {
        xr_vector<CSoundObject>::const_iterator I =
            std::find(sound().objects().begin(), sound().objects().end(), object_id(object));
        if ((sound().objects().end() != I) && (level_time < (*I).m_level_time))
        {
            (CMemoryObject<CGameObject>&)result = (CMemoryObject<CGameObject>&)(*I);
            result.m_sound_info = true;
            level_time = (*I).m_level_time;
            VERIFY(result.m_object);
        }
    }

    {
        xr_vector<CHitObject>::const_iterator I =
            std::find(hit().objects().begin(), hit().objects().end(), object_id(object));
        if ((hit().objects().end() != I) && (level_time < (*I).m_level_time))
        {
            (CMemoryObject<CGameObject>&)result = (CMemoryObject<CGameObject>&)(*I);
            result.set_object(game_object);
            result.m_hit_info = true;
            VERIFY(result.m_object);
        }
    }

    return (result);
}

u32 CMemoryManager::memory_time(const IGameObject* object) const
{
    u32 result = 0;
    if (!this->object().g_Alive())
        return (0);

    [[maybe_unused]] auto game_object = smart_cast<const CGameObject*>(object);
    VERIFY(game_object);

    const u16 id = object_id(object);
    {
        xr_vector<CVisibleObject>::const_iterator I =
            std::find(visual().objects().begin(), visual().objects().end(), id);
        if (visual().objects().end() != I)
            result = (*I).m_level_time;
    }

    {
        xr_vector<CSoundObject>::const_iterator I =
            std::find(sound().objects().begin(), sound().objects().end(), id);
        if ((sound().objects().end() != I) && (result < (*I).m_level_time))
            result = (*I).m_level_time;
    }

    {
        xr_vector<CHitObject>::const_iterator I =
            std::find(hit().objects().begin(), hit().objects().end(), id);
        if ((hit().objects().end() != I) && (result < (*I).m_level_time))
            result = (*I).m_level_time;
    }

    return (result);
}

Fvector CMemoryManager::memory_position(const IGameObject* object) const
{
    u32 time = 0;
    Fvector result = Fvector().set(0.f, 0.f, 0.f);
    if (!this->object().g_Alive())
        return (result);

    [[maybe_unused]] auto game_object = smart_cast<const CGameObject*>(object);
    VERIFY(game_object);

    {
        xr_vector<CVisibleObject>::const_iterator I =
            std::find(visual().objects().begin(), visual().objects().end(), object_id(object));
        if (visual().objects().end() != I)
        {
            time = (*I).m_level_time;
            result = (*I).m_object_params.m_position;
        }
    }

    {
        xr_vector<CSoundObject>::const_iterator I =
            std::find(sound().objects().begin(), sound().objects().end(), object_id(object));
        if ((sound().objects().end() != I) && (time < (*I).m_level_time))
        {
            time = (*I).m_level_time;
            result = (*I).m_object_params.m_position;
        }
    }

    {
        xr_vector<CHitObject>::const_iterator I =
            std::find(hit().objects().begin(), hit().objects().end(), object_id(object));
        if ((hit().objects().end() != I) && (time < (*I).m_level_time))
        {
            time = (*I).m_level_time;
            result = (*I).m_object_params.m_position;
        }
    }

    return (result);
}

void CMemoryManager::remove_links(IGameObject* object)
{
    if (!object)
        return;

    // The visual/sound/hit lists are NOT owned by this member: CGroupHierarchyHolder creates one
    // set per group and every member points at it through set_squad_objects(). Whether this
    // particular member is alive therefore says nothing about whether the shared list holds a
    // pointer to the object being destroyed - and a pointer left behind outlives the member that
    // put it there. It then surfaces as an access violation in object_id() the moment anything
    // walks the list, typically in a freshly spawned NPC that inherited the group's list and had
    // a script ask it npc:see(actor) straight away.
    // The old g_Alive() test guarded the real problem, which is that the pointer can be null for a
    // member that is not registered in a group. That is now checked where it belongs, in each of
    // the three managers.
    visual().remove_links(object);
    sound().remove_links(object);
    hit().remove_links(object);

    danger().remove_links(object);
    enemy().remove_links(object);
    item().remove_links(object);
    if (m_stalker && SoundPerception::Enabled())
        SoundPerception::SelectionChanged(sound());
}

// R1 (32-frame-spikes.md; CAI_Stalker::net_RelcaseBatch): remove_links for every object of the
// batch, each list walked once. Same managers in the same order; each of them gives the same result as its
// remove_links called for every batch object (see there).
void CMemoryManager::remove_links_batch(const RelcaseBatch& batch)
{
    visual().remove_links_batch(batch);
    sound().remove_links_batch(batch);
    hit().remove_links_batch(batch);

    danger().remove_links_batch(batch);
    enemy().remove_links_batch(batch);
    item().remove_links_batch(batch);
    if (m_stalker && SoundPerception::Enabled())
        SoundPerception::SelectionChanged(sound());
}

void CMemoryManager::on_restrictions_change()
{
    if (!m_object->g_Alive())
        return;

    //	danger().on_restrictions_change	();
    //	enemy().on_restrictions_change	();
    item().on_restrictions_change();
}

void CMemoryManager::make_object_visible_somewhen(const CEntityAlive* enemy)
{
    squad_mask_type mask = stalker().agent_manager().member().mask(&stalker());
    MemorySpace::CVisibleObject* obj = visual().visible_object(enemy);
    //	if (obj) {
    //		Msg						("------------------------------------------------------");
    //		Msg						("[%6d] make_object_visible_somewhen [%s] =
    //%x",Device.dwTimeGlobal,*enemy->cName(),obj->m_squad_mask.get());
    //	}
    //	LogStackTrace				("-------------make_object_visible_somewhen-------------");
    bool prev = obj ? obj->visible(mask) : false;
    visual().add_visible_object(enemy, .001f, true);
    MemorySpace::CVisibleObject* obj1 = object().memory().visual().visible_object(enemy);
    VERIFY(obj1);
    //	if (obj1)
    //		Msg						("[%6d] make_object_visible_somewhen [%s] =
    //%x",Device.dwTimeGlobal,*enemy->cName(),obj1->m_squad_mask.get());
    obj1->visible(mask, prev);
    SoundPerception::Changed(visual().objects(), *obj1);
}

void CMemoryManager::save(NET_Packet& packet) const
{
    visual().save(packet);
    sound().save(packet);
    hit().save(packet);
    danger().save(packet);
}

void CMemoryManager::load(IReader& packet)
{
    visual().load(packet);
    sound().load(packet);
    hit().load(packet);
    danger().load(packet);
}

// we do this due to the limitation of client spawn manager
// should be revisited from the acrhitectural point of view
void CMemoryManager::on_requested_spawn(IGameObject* object)
{
    visual().on_requested_spawn(object);
    sound().on_requested_spawn(object);
    hit().on_requested_spawn(object);
}
