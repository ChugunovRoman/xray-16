#pragma once

#include <mutex>
#include <unordered_map>

namespace zone_tactics
{
// A moving order can overlap its own animated seat until the NPC enters.
// The seat and side step outlive the order until server removal is confirmed.
class PositionReservations
{
    struct Cell
    {
        u32 order = 0, owner = 0, deadline = 0;
        u32 cover = 0, seat = 0, step = 0, coverOwner = 0;
        bool pinned = false;
    };
    std::unordered_map<u32, Cell> cells;
    std::mutex guard;
    u32 serial = 0, sweep = 0;

    u32 next()
    {
        if (!++serial)
            ++serial;
        return serial;
    }

    static bool expired(const Cell& c, u32 now)
    {
        return c.order && now - c.deadline < 0x80000000u;
    }

    void collect(u32 now)
    {
        if (now - sweep < 5000)
            return;
        sweep = now;
        for (auto i = cells.begin(); i != cells.end();)
        {
            if (expired(i->second, now))
                i->second.order = 0;
            if (!i->second.order && !i->second.cover)
                i = cells.erase(i);
            else
                ++i;
        }
    }

    bool available(u32 vid, u32 owner, u32 order, u32 now) const
    {
        const auto i = cells.find(vid);
        if (i == cells.end())
            return true;
        const auto& c = i->second;
        return !c.cover && (!c.order || expired(c, now) || (c.order == order && c.owner == owner));
    }

    void clearCover(u32 vid, u32 token)
    {
        auto i = cells.find(vid);
        if (i == cells.end() || i->second.cover != token)
            return;
        i->second.cover = 0;
        i->second.pinned = false;
        if (!i->second.order)
            cells.erase(i);
    }

public:
    void reset()
    {
        std::lock_guard<std::mutex> lock(guard);
        cells.clear();
        sweep = 0;
        // Never restart the token sequence when the level changes.
    }

    bool free(u32 vid, u32 owner, u32 now)
    {
        std::lock_guard<std::mutex> lock(guard);
        const auto i = cells.find(vid);
        return i == cells.end() || !i->second.order || i->second.owner == owner || expired(i->second, now);
    }

    bool occupied(u32 vid, u32 except)
    {
        std::lock_guard<std::mutex> lock(guard);
        const auto i = cells.find(vid);
        return i != cells.end() && i->second.cover && i->second.cover != except;
    }

    u32 claim(u32 vid, u32 owner, u32 ttl, u32 now)
    {
        std::lock_guard<std::mutex> lock(guard);
        collect(now);
        if (!ttl || ttl > 10000 || owner >= 65535 || !available(vid, owner, 0, now))
            return 0;
        auto& c = cells[vid];
        c.owner = owner;
        c.deadline = now + ttl;
        return c.order = next();
    }

    bool renew(u32 vid, u32 token, u32 ttl, u32 now)
    {
        std::lock_guard<std::mutex> lock(guard);
        auto i = cells.find(vid);
        if (!token || !ttl || ttl > 10000 || i == cells.end() || i->second.order != token || expired(i->second, now))
            return false;
        i->second.deadline = now + ttl;
        return true;
    }

    u32 cover(u32 seat, u32 step, u32 owner, u32 order, u32 now)
    {
        std::lock_guard<std::mutex> lock(guard);
        collect(now);
        if (owner >= 65535 || !available(seat, owner, order, now) || !available(step, owner, order, now))
            return 0;
        const u32 token = next();
        for (u32 v : {seat, step})
        {
            auto& c = cells[v];
            if (expired(c, now))
                c.order = 0;
            c.cover = token;
            c.coverOwner = owner;
            c.seat = seat;
            c.step = step;
        }
        return token;
    }

    bool pin(u32 seat, u32 owner, u32 token)
    {
        std::lock_guard<std::mutex> lock(guard);
        auto i = cells.find(seat);
        if (!token || i == cells.end())
            return false;
        auto& c = i->second;
        if (c.pinned || c.seat != seat || c.cover != token || c.coverOwner != owner)
            return false;
        c.pinned = true;
        return true;
    }

    bool release(u32 vid, u32 token, bool server = false)
    {
        std::lock_guard<std::mutex> lock(guard);
        auto i = cells.find(vid);
        if (!token || i == cells.end())
            return false;
        auto& c = i->second;
        if (c.order == token)
        {
            c.order = 0;
            if (!c.cover)
                cells.erase(i);
            return true;
        }
        if (c.cover != token || c.seat != vid || c.pinned != server)
            return false;
        const u32 step = c.step;
        if (step != vid)
            clearCover(step, token);
        clearCover(vid, token);
        return true;
    }
};

void reset_position_reservations();
} // namespace zone_tactics
