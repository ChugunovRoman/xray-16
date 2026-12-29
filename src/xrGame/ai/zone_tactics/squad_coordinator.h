#pragma once
#include <chrono>
#include <list>
#include <unordered_map>

namespace zone_tactics
{
struct Fighter
{
    Fvector position, contact;
    u32 id, target;
    double score, range;
    bool sees;
    bool travelling = false, resting = false;
};

struct Pair
{
    int lead = -1, wing = -1;
    double cost = 0.;
};

// Only the lead may report a target to a blind wing. Separate sectors
// require independent visual contact. Preserve squad order on equal costs.
inline Pair choose_pair(const Fighter* members, int count, double radius, double close,
    u32 oldLead, u32 oldWing, u32 focus)
{
    Pair best;
    for (int i = 0; i < count; ++i)
    {
        const auto& a = members[i];
        if (!a.sees)
            continue;
        for (int j = 0; j < count; ++j)
        {
            const auto& b = members[j];
            if (a.id == b.id)
                continue;
            if (!b.sees)
            {
                if (b.target != a.target)
                    continue;
                const double dist = b.position.distance_to_sqr(a.contact);
                if (dist < close * close || dist > b.range * b.range)
                    continue;
            }
            const double separation = a.position.distance_to_sqr(b.position);
            if (separation > radius * radius)
                continue;
            double cost = a.score + sqrt(separation) * 0.25;
            if (b.target != a.target)
                cost += 10.;
            if (oldLead == a.id)
                cost -= 10.;
            if (oldWing == b.id)
                cost -= 5.;
            if (focus == a.target)
                cost -= 5.;
            if (count > 2)
            {
                // A moving fighter must not be reassigned to stationary fire.
                // Keep the active bound, then prefer a rested rear guard.
                if (a.travelling)
                    continue;
                if (b.travelling)
                    cost -= 1000.;
                else if (b.resting)
                    cost += 200.;
                else if (b.target == a.target)
                    cost -= .5 * sqrt(b.position.distance_to_sqr(a.contact));
            }
            if (best.lead < 0 || cost < best.cost)
                best = {i, j, cost};
        }
    }
    return best;
}
} // namespace zone_tactics

namespace zone_tactics
{
// Session-local IDs only. Erase pending work before an ID can be reused.
class SquadQueue
{
    struct State
    {
        u32 touched = 0, planned = 0, witness = 65535;
        bool queued = false, started = false;
    };
    std::unordered_map<u32, State> groups;
    std::list<u32> pending;
    using Clock = std::chrono::steady_clock;
    Clock::time_point start;
    u32 remaining = 0, sweep = 0;
    bool serving = false;

public:
    void remove(u32 id)
    {
        auto i = groups.find(id);
        if (i == groups.end())
            return;
        if (i->second.queued)
            pending.remove(id);
        groups.erase(i);
    }

    u32 report(u32 id, u32 npc, u32 now, u32 interval, bool retry)
    {
        if (id >= 65535 || npc >= 65535)
            return 0;
        auto& g = groups[id];
        g.touched = now;
        if (g.queued)
            return 0;
        if (g.started && now - g.planned < interval)
        {
            if (!retry || g.witness == 65535 || g.witness == npc)
                return 0;
            g.witness = 65535;
        }
        else
            g.witness = npc;
        g.queued = true;
        pending.push_back(id);
        return u32(pending.size());
    }

    void begin(u32 limit)
    {
        remaining = limit > 4 ? 4 : limit;
        serving = false;
    }

    int take(u32 now)
    {
        if (!remaining || pending.empty())
            return -1;
        const auto current = Clock::now();
        if (serving && current - start >= std::chrono::microseconds(500))
            return -1;
        if (!serving)
            start = current;
        serving = true;
        --remaining;
        const auto id = pending.front();
        pending.pop_front();
        auto& g = groups.at(id);
        g.queued = false;
        g.started = true;
        g.planned = now;
        return int(id);
    }

    template<class Callback>
    void expire(u32 now, u32 ttl, Callback expired)
    {
        if (now - sweep < 1000)
            return;
        sweep = now;
        for (auto i = groups.begin(); i != groups.end();)
        {
            const auto id = i->first;
            const bool stale = now - i->second.touched >= ttl;
            ++i;
            if (stale)
            {
                remove(id);
                expired(id);
            }
        }
    }
};
}
