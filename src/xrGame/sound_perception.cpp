#include "pch_script.h"
#include "sound_perception.h"
#include "sound_memory_manager.h"
#include "hit_memory_manager.h"
#include "visual_memory_manager.h"
#include "enemy_manager.h"
#include "danger_manager.h"
#include "memory_manager.h"
#include "memory_space_impl.h"
#include "CustomMonster.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/stalker/ai_stalker_impl.h"
#include "Actor.h"
#include "xrCore/Threading/TaskManager.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include <tracy/Tracy.hpp>
#include <atomic>
#include <cstring>
#include <memory>

namespace SoundPerception
{
namespace
{
constexpr u32 none = u32(-1);
constexpr u16 world = u16(-1);
constexpr u32 lanes = 4;
using Mask = MemorySpace::squad_mask_type;
using xray::perf::Ticks;
using xray::perf::TicksToMilliseconds;

bool Check()
{
    static const bool enabled = strstr(Core.Params, "-sound_squads_verify") != nullptr;
    return enabled;
}

bool Same(float a, float b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }
bool Is(int type, ESoundTypes flag) { return (type & flag) == flag; }

// Only fields read by the decision cross the boundary. Center(), positions,
// level vertices and existing record metadata are filled from live objects at commit.
struct Slot
{
    u16 id;
    u32 time;
    Mask mask;
};
struct Sight
{
    u16 id;
    Mask visible;
};
struct Hearing
{
    u32 last;
    float threshold;
};
struct Tuning
{
    u32 quant;
    float decay, self, minimum, weapon, item, npc, anomaly, environment;
};
struct Listener
{
    uintptr_t key, order;
    u16 id;
    u32 group, first, team, sounds, hits, member;
    Mask mask;
    Hearing initial;
    Tuning tuning;
    bool enemy, danger;
};
// Lookup by ID is always guarded by object identity. These addresses are
// keys, never live references. The owner copies a profile once per batch.
struct Profile
{
    Listener listener{};
    uintptr_t sound = 0, hit = 0, visual = 0;
    u64 roster = 0;
};
std::unique_ptr<Profile> profiles[65536];

struct Source
{
    uintptr_t key;
    u16 id, parent;
    int type;
    u32 team;
    float noise;
    bool aliveType, stalker, enemy, danger;
};
struct RawEvent
{
    u32 listener, source;
    float power;
};
struct Input
{
    u32 listener, source, next;
    float power;
};
struct Change
{
    u32 revision = 0, index = none;
    Mask mask = 0;
    bool update = false;
};

// Only rows are read by a task. Version, pin and the registry stay on the
// owner side of the main -> GameThread -> main handoff. A detached snapshot
// survives retirement of the live list until its last batch reference drops.
template <class Row>
struct Snapshot
{
    xr_vector<Row> rows;
    u64 version = 1, pin = 0, roster = 0;
    u32 group = none;
    const std::atomic<bool>* ready = nullptr;
};

template <class Row>
struct View
{
    std::shared_ptr<Snapshot<Row>> data;
    u64 expected = 0;
    u32 revision = 0;
};

struct Command
{
    u32 event;
    Change change;
};
struct Group
{
    uintptr_t soundKey, hitKey, visualKey;
    xr_vector<u32> members;
    xr_vector<Command> writes;
    View<Sight> visible;
    View<Slot> sounds, hits;
};
struct Cursor
{
    u32 hearing = 0;
    u32 membership = 0;
};
struct Lane
{
    std::atomic<bool> ready{false};
    bool remote = false;
    u64 elapsed = 0;
};
struct Stats
{
    u32 frames, groups, listeners, events, jobs, remote;
    u32 found, late, stale, rejected, callback, threshold, seen, sounds, hits, danger;
    u32 checked, errors, invalidSound, invalidHit, invalidVisual, invalidMember, invalidHearing;
    u32 drains, reads, external;
    u32 built, reused, initialRows, reusedRows, patched, removed, detached, retired;
    u32 guards, avoidedRows, audits;
    u32 profilesRead, refreshed, publications, batches, staged, multi, largest, planned;
    u32 direct, singles, buffered, updated, appended, replaced, headChecks;
    u64 bind;
    u64 gather;
    u64 capture, worker, join;
};
Stats stats{};
void Error(const char* operation)
{
    if (++stats.errors <= 3)
        Msg("! [sound_squads] mismatch %s frame=%u errors=%u", operation, Device.dwFrame, stats.errors);
}
} // namespace

struct Plan
{
    u32 event = none, version = 0;
    Hearing before{};
    float callback = 0.f, threshold = 0.f, power = 0.f;
    bool heard = false, fakeHit = false, seen = false, store = false, shareDanger = false;
    Change hit;
    u32 command = none;
};

namespace
{
// Storage is reused only after both the task drain and the frame's GameThread join.
// No worker follows an object pointer or touches the owner's delivery map/cursors.
struct Batch
{
    u32 frame = none, now = 0, groups = 0, count = 0, mapped = 0;
    xr_vector<Group> squads;
    xr_vector<Listener> listeners;
    xr_vector<Source> sources;
    xr_vector<RawEvent> raw;
    xr_vector<Input> inputs;
    xr_vector<Plan> plans;
    xr_vector<Cursor> cursors;
    xr_vector<u32> delivery;
    Lane lane[lanes];
    bool submitted = false;
    bool delivering = false;
    bool directFirst = true;
};
Batch batch;

u64 generation = 0, nextRoster = 0;
template <class Row>
using Registry = xr_unordered_map<const void*, std::shared_ptr<Snapshot<Row>>>;
Registry<Slot> soundsByList, hitsByList;
Registry<Sight> sightsByList;

Registry<Slot>& RegistryFor(const xr_vector<MemorySpace::CSoundObject>&) { return soundsByList; }
Registry<Slot>& RegistryFor(const xr_vector<MemorySpace::CHitObject>&) { return hitsByList; }
Registry<Sight>& RegistryFor(const xr_vector<MemorySpace::CVisibleObject>&) { return sightsByList; }

template <class T>
Slot Project(const T& item) { return {item.m_object_id, item.m_level_time, item.m_squad_mask.get()}; }
Sight Project(const MemorySpace::CVisibleObject& item) { return {item.m_object_id, item.m_visible.get()}; }
bool Equal(const Slot& a, const Slot& b) { return a.id == b.id && a.time == b.time && a.mask == b.mask; }
bool Equal(const Sight& a, const Sight& b) { return a.id == b.id && a.visible == b.visible; }

template <class Row, class List>
bool Audit(const xr_vector<Row>& rows, const List& list)
{
    ++stats.audits;
    if (rows.size() == list.size() && std::equal(rows.begin(), rows.end(), list.begin(),
        [](const Row& row, const auto& item) { return Equal(row, Project(item)); }))
        return true;
    Error("snapshot");
    return false;
}

template <class Row>
void Pin(View<Row>& view, const std::shared_ptr<Snapshot<Row>>& current, const Lane& lane)
{
    // A desynchronised NPC may still reference another group's hit or sight
    // list. Treat a second reader conservatively, even if it is on this lane.
    current->ready = current->pin == generation ? nullptr : &lane.ready;
    current->pin = generation;
    view = {current, current->version, 0};
}

template <class Row, class List>
void Bind(View<Row>& view, const List& list, const Lane& lane)
{
    auto& current = RegistryFor(list)[&list];
    if (current && (current->rows.size() != list.size() || (Check() && !Audit(current->rows, list))))
    {
        if (current->rows.size() != list.size())
            Error("snapshot_size");
        ++current->version;
        current.reset();
    }
    if (!current)
    {
        current = std::make_shared<Snapshot<Row>>();
        current->rows.reserve(list.size());
        for (const auto& item : list)
            current->rows.push_back(Project(item));
        ++stats.built;
        stats.initialRows += u32(list.size());
    }
    else
    {
        ++stats.reused;
        stats.reusedRows += u32(list.size());
    }

    Pin(view, current, lane);
}

template <class Row>
Snapshot<Row>& Write(std::shared_ptr<Snapshot<Row>>& current)
{
    // Bump even on detach so no pending plan for the old list can commit.
    // The previous generation is always drained before the next capture.
    ++current->version;
    if (current->pin == generation && (!current->ready || !current->ready->load(std::memory_order_acquire)))
    {
        current = std::make_shared<Snapshot<Row>>(*current);
        ++stats.detached;
    }
    current->pin = 0;
    return *current;
}

template <class Row>
void Retire(Registry<Row>& registry, const void* key)
{
    const auto it = registry.find(key);
    if (it == registry.end())
        return;
    ++it->second->version;
    registry.erase(it);
    ++stats.retired;
}

template <class Row, class List>
bool Valid(const View<Row>& view, const List& live)
{
    if (view.expected != view.data->version || live.size() != view.data->rows.size())
        return false;
    ++stats.guards;
    stats.avoidedRows += u32(live.size());
    return !Check() || Audit(view.data->rows, live);
}

template <class Row>
void Patch(Snapshot<Row>& state, size_t index, const Row& value)
{
    if (index == state.rows.size())
        state.rows.push_back(value);
    else
        state.rows[index] = value;
    ++stats.patched;
}

// Accept has validated both the live list and the logical predecessor.
// The only intervening operation is filling this exact slot on the owner.
// A private writer may advance its own view, foreign writes never do.
template <class List>
void Commit(View<Slot>& view, const List& list, u32 index)
{
    auto& state = *view.data;
    const Slot value = Project(list[index]);
    if (index == state.rows.size() || !Equal(state.rows[index], value))
    {
        // The sound list identifies a group. A hit list can be aliased by
        // another group, in which case Write must detach the registry entry.
        if (state.pin && !state.ready)
        {
            Changed(list, list[index]);
            view.revision = none;
            return;
        }
        state.pin = 0; // Current() acquired this lane's publication.
        ++state.version;
        Patch(state, index, value);
        view.expected = state.version;
    }
    ++view.revision;
}

} // namespace

template <class T>
void Changed(const xr_vector<T>& list, const T& record)
{
    if (!Enabled())
        return;
    auto& registry = RegistryFor(list);
    const auto found = registry.find(&list);
    if (found == registry.end())
        return;
    auto& current = found->second;
    const size_t index = &record - list.data();
    const auto value = Project(record);
    const auto& rows = current->rows;
    if (index >= list.size() || (list.size() != rows.size() && !(index == rows.size() && list.size() == index + 1)))
    {
        Error("patch_size");
        Retire(registry, &list);
        return;
    }
    if (index < rows.size() && Equal(rows[index], value))
        return;
    Patch(Write(current), index, value);
}

template <class T>
void Removed(const xr_vector<T>& list, size_t index, size_t count)
{
    if (!Enabled())
        return;
    auto& registry = RegistryFor(list);
    const auto found = registry.find(&list);
    if (found == registry.end())
        return;
    if (index > list.size() || found->second->rows.size() != list.size() + count)
    {
        Error("erase_size");
        Retire(registry, &list);
        return;
    }
    auto& rows = Write(found->second).rows;
    rows.erase(rows.begin() + index, rows.begin() + index + count);
    stats.removed += u32(count);
}

template void Changed(const xr_vector<MemorySpace::CSoundObject>&, const MemorySpace::CSoundObject&);
template void Changed(const xr_vector<MemorySpace::CHitObject>&, const MemorySpace::CHitObject&);
template void Changed(const xr_vector<MemorySpace::CVisibleObject>&, const MemorySpace::CVisibleObject&);
template void Removed(const xr_vector<MemorySpace::CSoundObject>&, size_t, size_t);
template void Removed(const xr_vector<MemorySpace::CHitObject>&, size_t, size_t);
template void Removed(const xr_vector<MemorySpace::CVisibleObject>&, size_t, size_t);

void RosterChanged(const void* sounds)
{
    if (!Enabled())
        return;
    auto it = soundsByList.find(sounds);
    if (it != soundsByList.end())
        it->second->roster = ++nextRoster;
}

void Forget(const void* visible, const void* sounds, const void* hits)
{
    if (!Enabled())
        return;
    Retire(sightsByList, visible);
    Retire(soundsByList, sounds);
    Retire(hitsByList, hits);
}

void Reset()
{
    Drain();
    batch.frame = none;
    batch.count = batch.groups = batch.mapped = 0;
    batch.squads.clear();
    for (auto& profile : profiles)
        profile.reset();
    soundsByList.clear();
    hitsByList.clear();
    sightsByList.clear();
    stats = {};
}

namespace
{

void Report()
{
    if (stats.frames < 32)
        return;
    if (Check() || stats.errors || strstr(Core.Params, "-sound_job_stats"))
    {
        Msg("* [sound_delivery] frames=%u cached=%u refreshed=%u publications=%u planned=%u "
            "batches=%u staged=%u multi=%u largest=%u direct=%u singles=%u buffered=%u "
            "updated=%u appended=%u replaced=%u head_checks=%u errors=%u",
            stats.frames, stats.profilesRead, stats.refreshed, stats.publications, stats.planned,
            stats.batches, stats.staged, stats.multi, stats.largest, stats.direct, stats.singles, stats.buffered,
            stats.updated, stats.appended, stats.replaced, stats.headChecks, stats.errors);
        Msg("* [sound_squads] frames=%u groups=%u listeners=%u events=%u jobs=%u remote=%u "
            "found=%u late=%u stale=%u rejected=%u callback=%u threshold=%u seen=%u sounds=%u hits=%u "
            "danger=%u checked=%u errors=%u sound_dirty=%u hit_dirty=%u visual_dirty=%u member_dirty=%u "
            "hearing_dirty=%u drains=%u reads=%u external=%u gather_ms=%.4f capture_ms=%.4f worker_ms=%.4f join_ms=%.4f "
            "built=%u reused=%u initial_rows=%u reused_rows=%u patched=%u removed=%u detached=%u retired=%u "
            "guards=%u guarded_rows=%u audits=%u bind_ms=%.4f",
            stats.frames, stats.groups, stats.listeners, stats.events, stats.jobs, stats.remote,
            stats.found, stats.late, stats.stale, stats.rejected, stats.callback, stats.threshold,
            stats.seen, stats.sounds, stats.hits, stats.danger, stats.checked, stats.errors,
            stats.invalidSound, stats.invalidHit, stats.invalidVisual, stats.invalidMember,
            stats.invalidHearing, stats.drains, stats.reads, stats.external, TicksToMilliseconds(stats.gather),
            TicksToMilliseconds(stats.capture),
            TicksToMilliseconds(stats.worker), TicksToMilliseconds(stats.join),
            stats.built, stats.reused, stats.initialRows, stats.reusedRows, stats.patched, stats.removed,
            stats.detached, stats.retired, stats.guards, stats.avoidedRows, stats.audits, TicksToMilliseconds(stats.bind));
    }
    stats = {};
}

// A sparse set of predicted edits over the borrowed rows. Reset is O(1)
// regardless of the list length, even when a group hears nothing.
struct Journal
{
    struct Edit { u32 index; Slot value; };
    const xr_vector<Slot>* base = nullptr;
    xr_vector<Edit> edits;
    xr_vector<u32> lookup;
    u32 revision, size;

    void Begin(const View<Slot>& view)
    {
        base = &view.data->rows;
        edits.clear();
        revision = 0;
        size = u32(base->size());
    }

    u32 Find(u32 i) const
    {
        if (i >= lookup.size())
            return none;
        const u32 at = lookup[i];
        return at < edits.size() && edits[at].index == i ? at : none;
    }

    const Slot& operator[](u32 i) const
    {
        const u32 at = Find(i);
        return at == none ? (*base)[i] : edits[at].value;
    }

    void Set(u32 i, Slot value)
    {
        const u32 at = Find(i);
        if (at != none)
        {
            edits[at].value = value;
            return;
        }
        if (i >= lookup.size())
            lookup.resize(i + 1);
        lookup[i] = u32(edits.size());
        edits.push_back({i, value});
        if (i == size)
            ++size;
    }
};

// Same stable tie break as min_element, including when every entry is from now.
Change Predict(Journal& memory, u16 id, Mask mask, u32 capacity, u32 now)
{
    Change op;
    if (!capacity)
        return op;
    op.revision = memory.revision++;
    u32 index = 0;
    for (; index < memory.size && memory[index].id != id; ++index) {}
    op.update = index < memory.size;
    if (op.update)
        mask |= memory[index].mask;
    else if (index >= capacity)
    {
        index = 0;
        for (u32 i = 1; i < memory.size; ++i)
            if (memory[i].time < memory[index].time)
                index = i;
    }
    op.index = index;
    op.mask = mask;
    memory.Set(index, {id, now, mask});
    return op;
}

void Compute(u32 lane)
{
    ZoneScopedN("SoundSquad/compute");
    const u64 start = Ticks();
    Journal sounds, hits;
    for (u32 group = lane; group < batch.groups; group += batch.count)
    {
        auto& g = batch.squads[group];
        sounds.Begin(g.sounds);
        hits.Begin(g.hits);
        g.writes.clear();
        // The coordinator already ordered members by actual delivery.
        for (u32 id : g.members)
        {
            const Listener& who = batch.listeners[id];
            Hearing state = who.initial;
            const auto& t = who.tuning;
            u32 version = 0;
            // Registration prepends indices. Dispatch pops the sorted queue from its back.
            for (u32 i = who.first; i != none; i = batch.inputs[i].next)
            {
                const auto& e = batch.inputs[i];
                const auto& src = batch.sources[e.source];
                Plan p;
                p.event = i;
                p.version = version++;
                p.before = state;
                p.shareDanger = src.stalker && !who.enemy && !src.enemy && !who.danger && src.danger;
                p.callback = e.power * src.noise;
                const u32 elapsed = batch.now - state.last;
                const float decay = elapsed ? std::exp(float(elapsed) / float(t.quant) * std::log(t.decay)) : 1.f;
                p.threshold = std::max(t.self * state.threshold * decay, t.minimum);
                float power = p.callback;
                if (Is(src.type, SOUND_TYPE_WEAPON)) power *= t.weapon;
                if (Is(src.type, SOUND_TYPE_ITEM)) power *= t.item;
                if (Is(src.type, SOUND_TYPE_MONSTER)) power *= t.npc;
                if (Is(src.type, SOUND_TYPE_ANOMALY)) power *= t.anomaly;
                if (Is(src.type, SOUND_TYPE_WORLD)) power *= t.environment;
                p.power = power;
                p.heard = power >= p.threshold;
                state = {batch.now, _max(p.threshold, power)};
                if (p.heard)
                {
                    p.fakeHit = Is(src.type, SOUND_TYPE_WEAPON_SHOOTING) && src.aliveType &&
                        src.id != who.id && who.team != src.team;
                    if (p.fakeHit)
                        p.hit = Predict(hits, src.id, who.mask, who.hits, batch.now);
                    if (src.aliveType)
                    {
                        for (const Sight& s : g.visible.data->rows)
                            if (s.id == src.id)
                            {
                                p.seen = (s.visible & who.mask) != 0;
                                break;
                            }
                    }
                    p.store = !p.seen && src.id != who.id && src.parent != who.id &&
                        (src.key || !who.enemy);
                    if (p.store)
                    {
                        p.command = u32(g.writes.size());
                        g.writes.push_back({i, Predict(sounds, src.id, who.mask, who.sounds, batch.now)});
                    }
                }
                batch.plans[i] = p;
            }
        }
    }
    auto& out = batch.lane[lane];
    out.remote = TaskManager::GetCurrentWorkerID() != 0;
    out.elapsed = Ticks() - start;
    out.ready.store(true, std::memory_order_release);
}
} // namespace

struct Access
{
    static u32 MemberIndex(CAI_Stalker& npc, u32 expected = none)
    {
        // Snapshotting must not call agent_manager(), which can lazily register the NPC.
        const auto* team = Level().seniority_holder().teams()[npc.g_Team()];
        const auto* squad = team ? team->squads()[npc.g_Squad()] : nullptr;
        if (!squad)
            return none;
        const u32 index = npc.hierarchy_group();
        const CGroupHierarchyHolder* group = nullptr;
        if (index < squad->groups().size())
            group = squad->groups()[index];
        else
        {
            // group() and the parent accessors can insert on a miss.
            const auto& extra = squad->m_extra_groups;
            const auto found = extra.find(index);
            if (found != extra.end())
                group = found->second;
        }
        const auto* agent = group ? group->get_agent_manager() : nullptr;
        if (!agent)
            return none;
        const auto& members = agent->member().members();
        if (expected != none)
            return expected < members.size() && CMemberPredicate(&npc)(members[expected]) ? expected : none;
        const auto it = std::find_if(members.begin(), members.end(), CMemberPredicate(&npc));
        return it == members.end() || it - members.begin() >= 64 ? none : u32(it - members.begin());
    }

    static Tuning Read(const CSoundMemoryManager& m)
    {
        return {m.m_sound_decrease_quant, m.m_decrease_factor, m.m_self_sound_factor, m.m_min_sound_threshold,
            m.m_weapon_factor, m.m_item_factor, m.m_npc_factor, m.m_anomaly_factor, m.m_world_factor};
    }

    // Live references are borrowed only during the synchronous capture.
    struct ReadSet
    {
        IGameObject* object;
        uintptr_t order;
        u32 first;
        const CSoundMemoryManager::SOUNDS* sound = nullptr;
        const CHitMemoryManager::HITS* hit = nullptr;
        const CVisualMemoryManager::VISIBLES* visual = nullptr;
    };

    static void Gather(ReadSet& raw, Listener& who)
    {
        auto* npc = raw.object->cast_stalker();
        who.group = none;
        if (!npc || npc->getDestroy() || !npc->g_Alive())
            return;
        const auto& m = npc->memory().sound();
        const auto& h = npc->memory().hit();
        const auto& v = npc->memory().visual();
        if (m.m_stalker != npc || h.m_stalker != npc || v.m_stalker != npc ||
            !m.m_sounds || !h.m_hits || !v.m_objects || !m.m_max_sound_count || !h.m_max_hit_count ||
            !m.m_sound_decrease_quant || !(m.m_decrease_factor > 0.f) || !std::isfinite(m.m_decrease_factor))
            return;
        const u32 member = MemberIndex(*npc);
        if (member == none)
            return;
        raw.sound = m.m_sounds;
        raw.hit = h.m_hits;
        raw.visual = v.m_objects;
        who = {uintptr_t(npc), raw.order, npc->ID(), none, raw.first, u32(npc->g_Team()),
            m.m_max_sound_count, h.m_max_hit_count, member, Mask(1) << member, {m.m_last_sound_time, m.m_sound_threshold}, Read(m),
            npc->memory().enemy().selected() != nullptr, npc->memory().danger().selected() != nullptr};
    }

    static Profile* Existing(const CSoundMemoryManager& m)
    {
        auto* npc = m.m_stalker;
        if (!npc)
            return nullptr;
        auto* entry = profiles[npc->ID()].get();
        return entry && entry->listener.key == uintptr_t(npc) ? entry : nullptr;
    }

    static void UpdateHearing(const CSoundMemoryManager& m)
    {
        if (auto* entry = Existing(m))
        {
            entry->listener.initial = {m.m_last_sound_time, m.m_sound_threshold};
            ++stats.publications;
        }
    }

    static void UpdateSelection(const CSoundMemoryManager& m)
    {
        if (auto* entry = Existing(m))
        {
            entry->listener.enemy = m.m_stalker->memory().enemy().selected() != nullptr;
            entry->listener.danger = m.m_stalker->memory().danger().selected() != nullptr;
        }
    }

    static void Drop(const CSoundMemoryManager& m)
    {
        if (Existing(m))
            profiles[m.m_stalker->ID()].reset();
    }

    // Reading all three live managers is needed on a cold miss or in audit
    // mode. Neither retirement nor allocator address reuse can leave a
    // pointer to a vector to be dereferenced on a later frame.
    static bool Load(ReadSet& raw, Profile& profile)
    {
        Listener who{};
        Gather(raw, who);
        if (!raw.sound)
            return false;
        profile = {who, uintptr_t(raw.sound), uintptr_t(raw.hit), uintptr_t(raw.visual)};
        return true;
    }

    static void Capture(xr_vector<ReadSet>& raw)
    {
        const u64 start = Ticks();
        const u32 width = std::min(lanes, u32(TaskScheduler->GetPoolWorkersCount()));
        ++generation;
        for (u32 i = 0; i < width; ++i)
            batch.lane[i].ready.store(false, std::memory_order_relaxed);

        batch.listeners.resize(raw.size());
        for (u32 id = 0; id < raw.size(); ++id)
        {
            auto& r = raw[id];
            auto& who = batch.listeners[id];
            who.group = none;
            auto& slot = profiles[r.object->ID()];
            auto owner = slot ? soundsByList.find(reinterpret_cast<const void*>(slot->sound)) : soundsByList.end();
            const bool warm = slot && slot->listener.key == uintptr_t(r.object) &&
                owner != soundsByList.end() && owner->second->roster == slot->roster;
            if (!warm || Check())
            {
                Profile fresh;
                if (!Load(r, fresh))
                {
                    slot.reset();
                    continue;
                }
                if (!warm)
                {
                    if (!slot)
                        slot = std::make_unique<Profile>();
                    *slot = fresh;
                    owner = soundsByList.find(r.sound);
                    ++stats.refreshed;
                }
                else
                {
                    const auto& a = slot->listener;
                    const auto& b = fresh.listener;
                    if (a.initial.last != b.initial.last || !Same(a.initial.threshold, b.initial.threshold) ||
                        a.member != b.member || a.team != b.team || a.sounds != b.sounds || a.hits != b.hits ||
                        slot->sound != fresh.sound || slot->hit != fresh.hit || slot->visual != fresh.visual ||
                        std::memcmp(&a.tuning, &b.tuning, sizeof(Tuning)))
                    {
                        Error("listener");
                        slot.reset();
                        continue;
                    }
                    // Use the cached profile in audit mode too. Selection is
                    // a prediction guarded by live state after the visitor.
                }
            }
            if (warm)
                ++stats.profilesRead;
            u32 index;
            if (owner != soundsByList.end() && owner->second->pin == generation)
                index = owner->second->group;
            else
            {
                index = batch.groups;
                if (index == batch.squads.size())
                    batch.squads.emplace_back();
                auto& g = batch.squads[index];
                g.soundKey = slot->sound;
                g.hitKey = slot->hit;
                g.visualKey = slot->visual;
                g.members.clear();
                const auto& lane = batch.lane[index % width];
                const auto bindStart = Ticks();
                if (r.sound)
                {
                    Bind(g.sounds, *r.sound, lane);
                    Bind(g.hits, *r.hit, lane);
                    Bind(g.visible, *r.visual, lane);
                }
                else
                {
                    auto hit = hitsByList.find(reinterpret_cast<const void*>(slot->hit));
                    auto visual = sightsByList.find(reinterpret_cast<const void*>(slot->visual));
                    if (hit == hitsByList.end() || visual == sightsByList.end())
                    {
                        slot.reset();
                        continue;
                    }
                    Pin(g.sounds, owner->second, lane);
                    Pin(g.hits, hit->second, lane);
                    Pin(g.visible, visual->second, lane);
                    stats.reused += 3;
                    stats.reusedRows += u32(g.sounds.data->rows.size() + g.hits.data->rows.size() +
                        g.visible.data->rows.size());
                }
                if (!g.sounds.data->roster)
                    g.sounds.data->roster = ++nextRoster;
                g.sounds.data->group = index;
                ++batch.groups;
                stats.bind += Ticks() - bindStart;
            }
            auto& g = batch.squads[index];
            if (g.hitKey != slot->hit || g.visualKey != slot->visual)
            {
                slot.reset();
                continue;
            }
            slot->roster = g.sounds.data->roster;
            who = slot->listener;
            who.order = r.order;
            who.first = none;
            who.group = index;
            ++stats.listeners;
        }
        batch.count = std::min(batch.groups, width);
        stats.gather += Ticks() - start;
    }

    static CAI_Stalker* Owner(CSoundMemoryManager& m) { return m.m_stalker; }
    static bool ApplyThreshold(const Plan& p, CSoundMemoryManager& m, float& power);
    static bool ApplySound(const Plan& p, CSoundMemoryManager& m, const IGameObject* source,
        int type, const Fvector& position, float power);
    static bool ApplyHit(const Plan& p, CHitMemoryManager& m, const CEntityAlive* source);
};

bool Enabled()
{
    static const bool enabled = strstr(Core.Params, "-sound_squads") != nullptr;
    return enabled;
}

void Invalidate(const CSoundMemoryManager& m)
{
    if (Enabled())
        Access::Drop(m);
}

void HearingChanged(const CSoundMemoryManager& m)
{
    if (Enabled())
        Access::UpdateHearing(m);
}

void SelectionChanged(const CSoundMemoryManager& m)
{
    if (Enabled())
        Access::UpdateSelection(m);
}

// The filter task owns its children. The frame drains that tree before
// calling this function, including when dispatch took the serial path.
void Drain()
{
    if (!batch.submitted)
        return;
    for (u32 i = 0; i < batch.count; ++i)
    {
        const auto& lane = batch.lane[i];
        if (!lane.ready.load(std::memory_order_acquire))
            Error("unpublished");
        stats.remote += lane.remote;
        stats.worker += lane.elapsed;
    }
    for (u32 i = 0; i < batch.groups; ++i)
        stats.planned += u32(batch.squads[i].writes.size());
    batch.submitted = false;
}

void Start(bool directFirst)
{
    ZoneScopedN("SoundSquad/capture");
    Report();
    const u64 start = Ticks();
    const auto& events = g_pGameLevel->snd_Events;
    batch.directFirst = directFirst;
    batch.frame = Device.dwFrame;
    batch.now = Device.dwTimeGlobal;
    batch.groups = batch.mapped = 0;
    batch.listeners.clear();
    batch.sources.clear();
    batch.raw.resize(events.size());
    static xr_vector<Access::ReadSet> raw;
    raw.clear();
    raw.reserve(events.size());
    // ID is a temporary lookup key only. Every application checks object identity too.
    static u32 ids[65536];
    std::fill(std::begin(ids), std::end(ids), none);
    for (u32 i = 0; i < events.size(); ++i)
    {
        const auto& e = events[i];
        auto& input = batch.raw[i];
        input.listener = none;
        if (!i || e.event != events[i - 1].event)
        {
            Source s{};
            const auto& sound = e.source;
            s.type = sound->g_type;
            auto* object = sound->feedback ? sound->g_object : nullptr;
            s.key = uintptr_t(object);
            s.id = object_id(object);
            s.parent = object ? object_id(object->H_Parent()) : world;
            s.noise = 1.f;
            if (object && !object->getDestroy())
            {
                if (g_actor && !Is(s.type, SOUND_TYPE_WEAPON_SHOOTING) &&
                    (object == g_actor || object->H_Parent() == g_actor))
                    s.noise = g_actor->GwFactor(CActor::gwafNoise);
                if (auto* alive = object->cast_entity_alive())
                {
                    s.aliveType = true;
                    s.team = alive->g_Team();
                }
                if (auto* stalker = object->cast_stalker(); stalker && stalker->g_Alive())
                {
                    s.stalker = true;
                    s.enemy = stalker->memory().enemy().selected() != nullptr;
                    s.danger = stalker->memory().danger().selected() != nullptr;
                }
            }
            batch.sources.push_back(s);
        }
        if (!e.dest || !e.dest_object || !e.source->feedback)
            continue;
        auto& id = ids[e.dest_object->ID()];
        if (id == none)
        {
            id = u32(raw.size());
            raw.push_back({e.dest_object, uintptr_t(e.dest), none});
        }
        input = {id, u32(batch.sources.size() - 1), e.power};
        ++stats.events;
    }
    Access::Capture(raw);
    raw.clear();
    batch.submitted = true;
    ++stats.frames;
    stats.groups += batch.groups;
    stats.jobs += batch.count;
    stats.capture += Ticks() - start;
}

// The coordinator sees only captured scalars and pinned projections. Build
// the predecessor chains *after* filtering, never from dropped events.
void Prepare(Task& parent, const xr_vector<u32>& kept)
{
    batch.plans.resize(batch.raw.size());
    batch.inputs.resize(batch.raw.size());
    batch.delivery.resize(kept.size());
    batch.cursors.clear();
    batch.cursors.resize(batch.listeners.size());
    for (u32 i : kept)
    {
        const auto& raw = batch.raw[i];
        auto& e = batch.inputs[i];
        e = {raw.listener, raw.source, none, raw.power};
        if (e.listener == none)
            continue;
        auto& who = batch.listeners[e.listener];
        if (who.group == none)
            continue;
        if (who.first == none)
            batch.squads[who.group].members.push_back(e.listener);
        e.next = who.first;
        who.first = i;
    }
    for (u32 i = 0; i < batch.groups; ++i)
    {
        auto& members = batch.squads[i].members;
        std::reverse(members.begin(), members.end());
    }
    for (u32 i = 0; i < batch.count; ++i)
        TaskManager::AddTask(parent, [i] { Compute(i); });
}

bool BeginDelivery(u32 count)
{
    batch.mapped = 0;
    batch.delivering = batch.frame == Device.dwFrame && batch.count && count == batch.inputs.size();
    return batch.delivering;
}

void MapDelivery(u32 position, u32 original)
{
    batch.delivery[position] = original;
    batch.mapped = position + 1;
}

namespace
{
const Listener& Target(const Plan& p) { return batch.listeners[batch.inputs[p.event].listener]; }
const Source& Origin(const Plan& p) { return batch.sources[batch.inputs[p.event].source]; }
Cursor& Progress(const Plan& p) { return batch.cursors[batch.inputs[p.event].listener]; }

const Plan* Current(const CAI_Stalker* listener)
{
    if (!batch.delivering || !listener || batch.frame != Device.dwFrame || batch.now != Device.dwTimeGlobal || !g_pGameLevel)
        return nullptr;
    // The delegate has already been popped. A stop, relcase, cap or dedupe can
    // remove events. Never assume that the planned predecessor actually ran.
    const size_t pos = g_pGameLevel->snd_Events.size();
    if (pos >= batch.mapped)
        return nullptr;
    const u32 i = batch.delivery[pos];
    const auto& e = batch.inputs[i];
    if (e.listener == none)
        return nullptr;
    const auto& who = batch.listeners[e.listener];
    if (who.group == none || who.key != uintptr_t(listener) || who.id != listener->ID())
        return nullptr;
    if (!batch.lane[who.group % batch.count].ready.load(std::memory_order_acquire))
    {
        ++stats.late;
        return nullptr;
    }
    static const bool reject = strstr(Core.Params, "-sound_squads_reject") != nullptr;
    if (reject && (i + batch.frame) % 7 == 0)
    {
        ++stats.rejected;
        return nullptr;
    }
    return &batch.plans[i];
}

bool Member(const Plan& p, CAI_Stalker* npc)
{
    const auto& target = Target(p);
    auto& cursor = Progress(p);
    if (cursor.membership)
        return false;
    if (uintptr_t(npc) != target.key || npc->ID() != target.id ||
        Access::MemberIndex(*npc, target.member) != target.member)
    {
        ++cursor.membership;
        ++stats.invalidMember;
        if (npc)
            profiles[npc->ID()].reset();
        return false;
    }
    if (Check() && Access::MemberIndex(*npc) != target.member)
    {
        Error("membership");
        ++cursor.membership;
        return false;
    }
    return true;
}
} // namespace

const Plan* Find(CSoundMemoryManager& m, IGameObject* source, int type, float power)
{
    auto* p = Current(Access::Owner(m));
    if (!p)
        return nullptr;
    const auto& s = Origin(*p);
    if (s.key != uintptr_t(source) || s.id != object_id(source) || s.type != type ||
        !Same(batch.inputs[p->event].power, power))
    {
        ++stats.stale;
        return nullptr;
    }
    ++stats.found;
    return p;
}

bool CallbackPower(const Plan* p, float noise, float& power)
{
    if (!Same(noise, Origin(*p).noise))
        return false;
    if (Check())
    {
        ++stats.checked;
        if (!Same(power * noise, p->callback))
        {
            Error("callback");
            return false;
        }
    }
    ++stats.callback;
    power = p->callback;
    return true;
}

bool ShareDanger(CAI_Stalker& listener, CAI_Stalker& source)
{
    auto* p = Current(&listener);
    if (!p)
        return false;
    const auto& s = Origin(*p);
    // The visitor has checked the listener's selected enemy and live relation.
    // The sound user data may name someone other than the emitter.
    if (!s.stalker || s.key != uintptr_t(static_cast<IGameObject*>(&source)) || s.id != source.ID() ||
        s.enemy || source.memory().enemy().selected() || Target(*p).enemy)
        return false;
    const auto* danger = source.memory().danger().selected();
    const bool occupied = listener.memory().danger().selected() != nullptr;
    if (s.danger != bool(danger) || Target(*p).danger != occupied)
        return false;
    if (Check())
    {
        ++stats.checked;
        if (p->shareDanger != (!occupied && danger))
        {
            Error("danger");
            return false;
        }
    }
    ++stats.danger;
    if (p->shareDanger)
        listener.memory().danger().add(*danger);
    return true;
}

bool Access::ApplyThreshold(const Plan& p, CSoundMemoryManager& m, float& power)
{
    auto& cursor = Progress(p);
    const auto& t = Target(p).tuning;
    const auto live = Read(m);
    if (cursor.hearing != p.version || m.m_last_sound_time != p.before.last ||
        !Same(m.m_sound_threshold, p.before.threshold) || !Same(p.callback, power) ||
        live.quant != t.quant || !Same(live.decay, t.decay) || !Same(live.self, t.self) ||
        !Same(live.minimum, t.minimum) || !Same(live.weapon, t.weapon) || !Same(live.item, t.item) ||
        !Same(live.npc, t.npc) || !Same(live.anomaly, t.anomaly) || !Same(live.environment, t.environment))
    {
        ++stats.invalidHearing;
        return false;
    }
    if (Check())
    {
        // Use the very same scalar functions as the fallback, with no side effects on AI.
        const float threshold = m.decayed_threshold();
        const float ref = m.perceived_power(Origin(p).type, power);
        ++stats.checked;
        if (!Same(ref, p.power) || !Same(threshold, p.threshold) || (ref >= threshold) != p.heard)
        {
            Error("threshold");
            return false;
        }
    }
    ++stats.threshold;
    ++cursor.hearing;
    m.m_sound_threshold = p.threshold;
    power = p.power;
    return true;
}

bool Threshold(const Plan* p, CSoundMemoryManager& m, float& power)
{
    return Access::ApplyThreshold(*p, m, power);
}

namespace
{
// The live projection version guards external writes, including equal-size
// replacements. The separate journal revision guards skipped deliveries even
// when two writes happen to produce identical projected values.
template <class List>
bool Accept(View<Slot>& memory, const List& live, const Change& op, u16 id, Mask mask, u32 capacity, u32& dirty)
{
    if (memory.revision == none || op.index == none)
        return false;
    if (memory.revision != op.revision || !Valid(memory, live) ||
        op.index > live.size() || (op.update && op.index == live.size()))
    {
        memory.revision = none;
        ++dirty;
        return false;
    }
    if (Check())
    {
        auto it = std::find(live.begin(), live.end(), id);
        const bool update = it != live.end();
        if (update)
            mask |= it->m_squad_mask.get();
        else if (live.size() >= capacity)
            it = std::min_element(live.begin(), live.end(),
                [](const auto& a, const auto& b) { return a.m_level_time < b.m_level_time; });
        ++stats.checked;
        if (op.update != update || op.index != size_t(it - live.begin()) || op.mask != mask)
        {
            Error("slot");
            memory.revision = none;
            return false;
        }
    }
    return true;
}
} // namespace

bool Access::ApplyHit(const Plan& p, CHitMemoryManager& m, const CEntityAlive* source)
{
    const auto& who = Target(p);
    auto& group = batch.squads[who.group];
    if (!p.fakeHit || !m.m_hits || uintptr_t(m.m_hits) != group.hitKey ||
        m.m_max_hit_count != who.hits || !Member(p, m.m_stalker) ||
        source->ID() != Origin(p).id || Device.dwTimeGlobal != batch.now ||
        !Accept(group.hits, *m.m_hits, p.hit, source->ID(), who.mask, who.hits, stats.invalidHit))
        return false;
    MemorySpace::note_candidate_write();
    MemorySpace::CHitObject fresh;
    auto& list = *m.m_hits;
    auto& record = p.hit.update ? list[p.hit.index] : fresh;
    record.fill(source, m.m_object, p.hit.mask);
    record.m_amount = p.hit.update ? _max(0.f, record.m_amount) : 0.f;
    if (!p.hit.update)
    {
        if (p.hit.index == list.size())
            list.push_back(fresh);
        else
            list[p.hit.index] = fresh;
    }
    Commit(group.hits, list, p.hit.index);
    ++stats.hits;
    return true;
}

bool StoreHit(const Plan* p, CHitMemoryManager& m, const CEntityAlive* source)
{
    return Access::ApplyHit(*p, m, source);
}

namespace
{
// Only consecutive writes with no intervening observer share a batch.
// At its start there is no unpublished predecessor. Fill the actual slot
// and advance the projection once. If a second sound arrives, the live list
// already contains the first update, including its timestamp and flags.
struct Pending
{
    struct Write { u32 index; MemorySpace::CSoundObject record; };
    xr_vector<Write> writes;
    xr_vector<Slot> reference;
    CSoundMemoryManager::SOUNDS* list = nullptr;
    View<Slot>* view = nullptr;
    uintptr_t dest = 0;
    size_t size = 0;
    bool directHead = false;

    bool Empty() const { return !directHead && writes.empty(); }

    void ApplyFirst(const Change& op, const CGameObject* source, CCustomMonster* self,
        int type, const Fvector& position, float power)
    {
        auto& live = *list;
        MemorySpace::note_candidate_write();
        if (op.index == live.size())
        {
            live.emplace_back();
            ++stats.appended;
        }
        else if (!op.update)
        {
            // Eviction starts a new history. fill() writes all object and
            // sound fields, but normally carries over the slot's old time.
            static_cast<MemorySpace::SMemoryObject&>(live[op.index]) = {};
            ++stats.replaced;
        }
        else
            ++stats.updated;

        auto& record = live[op.index];
        const u32 previous = record.m_level_time;
        record.fill(source, self, ESoundTypes(type), power, op.mask);
        if (!source)
            record.m_object_params.m_position = position;
        if (Check())
        {
            ++stats.headChecks;
            if (record.m_object != source || !record.m_enabled || record.m_sound_type != ESoundTypes(type) ||
                !Same(record.m_power, power) || record.m_last_level_time != (op.update ? previous : 0) ||
                (!source && (!Same(record.m_object_params.m_position.x, position.x) ||
                    !Same(record.m_object_params.m_position.y, position.y) ||
                    !Same(record.m_object_params.m_position.z, position.z))))
                Error("direct_record");
        }
        Commit(*view, live, op.index);
        directHead = true;
        size = live.size();
        ++stats.direct;
        ++stats.sounds;
    }

    bool Stage(View<Slot>& snapshot, CSoundMemoryManager::SOUNDS& live, const Change& op,
        const Listener& who, const CGameObject* source, CCustomMonster* self,
        int type, const Fvector& position, float power)
    {
        if (snapshot.revision == none || op.index == none)
            return false;
        if (list != &live || view != &snapshot)
            Flush();
        const bool first = Empty();
        if (first)
        {
            list = &live;
            view = &snapshot;
            dest = who.order;
            size = live.size();
            if (Check())
            {
                reference.clear();
                for (const auto& r : live)
                    reference.push_back(Project(r));
            }
        }
        // The committed head is already included in snapshot.revision.
        if (op.revision != snapshot.revision + writes.size() || !Valid(snapshot, live) ||
            op.index > size || (op.update && op.index == size))
        {
            Flush();
            snapshot.revision = none;
            ++stats.invalidSound;
            return false;
        }
        if (Check())
        {
            const u16 id = object_id(source);
            auto it = std::find_if(reference.begin(), reference.end(), [id](const Slot& r) { return r.id == id; });
            const bool update = it != reference.end();
            const Mask mask = update ? who.mask | it->mask : who.mask;
            if (!update && reference.size() >= who.sounds)
                it = std::min_element(reference.begin(), reference.end(),
                    [](const Slot& a, const Slot& b) { return a.time < b.time; });
            ++stats.checked;
            if (op.index != size_t(it - reference.begin()) || update != op.update || mask != op.mask)
            {
                Error("batch_slot");
                Flush();
                snapshot.revision = none;
                return false;
            }
            if (it == reference.end())
                reference.push_back({id, batch.now, mask});
            else
                *it = {id, batch.now, mask};
        }

        if (first && batch.directFirst)
        {
            ApplyFirst(op, source, self, type, position, power);
            ++stats.staged;
            return true;
        }

        Write next{};
        next.index = op.index;
        if (op.update)
        {
            auto last = std::find_if(writes.rbegin(), writes.rend(),
                [&](const Write& previous) { return previous.index == op.index; });
            if (last == writes.rend() && op.index >= live.size())
            {
                Error("batch_index");
                return false;
            }
            next.record = last != writes.rend() ? last->record : live[op.index];
        }
        next.record.fill(source, self, ESoundTypes(type), power, op.mask);
        if (!source)
            next.record.m_object_params.m_position = position;
        writes.push_back(next);
        ++stats.buffered;
        if (op.index == size)
            ++size;
        ++stats.staged;
        return true;
    }
};
Pending pending;
} // namespace

void Flush()
{
    auto& q = pending;
    if (q.Empty())
        return;
    auto& live = *q.list;
    const u32 count = u32(q.writes.size()) + u32(q.directHead);
    ++stats.batches;
    if (count > 1)
        stats.multi += count;
    else if (q.directHead)
        ++stats.singles;
    stats.largest = std::max(stats.largest, count);
    for (const auto& write : q.writes)
    {
        MemorySpace::note_candidate_write();
        if (write.index == live.size())
            live.push_back(write.record);
        else
            live[write.index] = write.record;
        Commit(*q.view, live, write.index);
        ++stats.sounds;
    }
    if (Check() && !Audit(q.reference, live))
        Error("batch_commit");
    q.writes.clear();
    q.directHead = false;
    q.list = nullptr;
    q.view = nullptr;
}

void BeforeDelivery(const void* dest, bool visitor)
{
    // A visitor can enter arbitrary code. Ordinary sound_callback only
    // appends to the later hear queue. Immediate hits flush at add_impl.
    if (pending.Empty())
        return;
    if (!visitor)
    {
        if (pending.dest == uintptr_t(dest))
            return;
        // A different member can continue the same squad batch. No other
        // receiver may observe the pending rows, even after queue compaction.
        const auto pos = g_pGameLevel->snd_Events.size();
        if (pos < batch.mapped)
        {
            const auto& e = batch.inputs[batch.delivery[pos]];
            if (e.listener != none)
            {
                const auto& who = batch.listeners[e.listener];
                if (who.group != none && who.order == uintptr_t(dest) &&
                    &batch.squads[who.group].sounds == pending.view)
                    return;
            }
        }
    }
    Flush();
}

void EndDelivery()
{
    Flush();
    batch.delivering = false;
    batch.mapped = 0;
}

bool Access::ApplySound(const Plan& p, CSoundMemoryManager& m, const IGameObject* source,
    int type, const Fvector& position, float power)
{
    const auto& who = Target(p);
    auto& group = batch.squads[who.group];
    if (!p.heard || (!p.store && !p.seen) || !m.m_sounds ||
        uintptr_t(m.m_sounds) != group.soundKey || m.m_max_sound_count != who.sounds ||
        !Member(p, m.m_stalker) || Device.dwTimeGlobal != batch.now)
        return false;
    const auto& src = Origin(p);
    if (source && (source->ID() != src.id || source->ID() == who.id ||
        (source->H_Parent() && source->H_Parent()->ID() == who.id)))
        return false;

    const auto* entity = smart_cast<const CEntityAlive*>(source);
    auto& visual = m.m_object->memory().visual();
    if (entity)
    {
        if (group.visible.revision || uintptr_t(visual.m_objects) != group.visualKey ||
            visual.m_stalker != m.m_stalker || visual.should_ignore_object(entity) ||
            !Valid(group.visible, *visual.m_objects))
        {
            if (!group.visible.revision)
            {
                ++group.visible.revision;
                ++stats.invalidVisual;
            }
            return false;
        }
    }
    if (bool(entity) != src.aliveType)
        return false;
    if (Check())
    {
        ++stats.checked;
        if (p.seen != visual.visible_now(entity))
        {
            Error("visibility");
            return false;
        }
    }
    if (p.seen)
    {
        ++stats.seen;
        return true;
    }
    const auto* object = smart_cast<const CGameObject*>(source);
    if ((!object && source) || p.command >= group.writes.size())
        return false;
    const auto& command = group.writes[p.command];
    if (command.event != p.event)
        return false;
    return pending.Stage(group.sounds, *m.m_sounds, command.change, who, object, m.m_object,
        type, position, power);
}

bool StoreSound(const Plan* p, CSoundMemoryManager& m, const IGameObject* source,
    int type, const Fvector& position, float power)
{
    if (Access::ApplySound(*p, m, source, type, position, power))
        return true;
    Flush();
    return false;
}
} // namespace SoundPerception
