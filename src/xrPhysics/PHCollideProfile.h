#pragma once

#include "xrCore/Profiling/PerfMetrics.hpp"

// Compile instrumentation only in a dedicated diagnostic build. Even
// disabled TLS checks in the per-contact loop can affect frame time.
#if XR_PERF_METRICS && defined(XR_PH_COLLIDE_PROFILE)
#define PH_COLLIDE_PROFILING 1
// Only the dedicated world's ph_collide loop opens a sample. Frozen-world
// steps, TryPosition, and unrelated work on other threads have no root.
namespace ph_collide_profile
{
using xray::perf::Ticks;
enum Domain { Object, NPC, Other, Mesh, Ray, Domains };
enum Part
{
    Total, Broad, Box, Filter, Rays, Pairs, Static, Near, Notify, Merge, Wake,
    Geometry, Apply, Surface, Callbacks, Init, Attach, Primitive, Refill, Walk, Finish, Parts
};

struct Row
{
    u32 calls{}, units{};
    u64 total{}, self{};
};

struct Window
{
    Row rows[Domains][Parts]{};
    u32 first{}, frames{}, visited{}, initial{}, steps{}, sampled{};
    bool detail{};
};

struct Timer
{
    static inline thread_local Timer* top = nullptr;
    Timer* parent;
    Window* window;
    Domain domain;
    Part part;
    u64 start;
    u64 child;

    explicit Timer(Part id, Domain group = Object, Window* root = nullptr)
        : parent(top), window(root ? root : (parent ? parent->window : nullptr))
    {
        if (!window)
            return;
        if ((id == Surface || id == Notify || id == Merge || id == Wake || id == Primitive ||
                id == Refill || id == Walk) && !window->detail)
        {
            window = nullptr;
            return;
        }
        domain = parent && group == Object ? parent->domain : group;
        part = id;
        child = 0;
        top = this;
        start = Ticks();
    }

    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;

    void units(u32 value)
    {
        if (window)
            window->rows[domain][part].units += value;
    }

    // One timestamp for adjacent stages. Charge nested time only to the
    // innermost active stage in the self column, even on early returns.
    void close(u64 now)
    {
        const u64 elapsed = now - start;
        Row& row = window->rows[domain][part];
        ++row.calls;
        row.total += elapsed;
        row.self += elapsed - child;
        if (parent)
            parent->child += elapsed;
    }

    void next(Part id)
    {
        if (!window)
            return;
        const u64 now = Ticks();
        close(now);
        part = id;
        start = now;
        child = 0;
    }

    ~Timer()
    {
        if (window)
        {
            close(Ticks());
            top = parent;
        }
    }
};
} // namespace ph_collide_profile

#define PH_COLLIDE_TIME(var, part) ph_collide_profile::Timer var(ph_collide_profile::part)
#define PH_COLLIDE_NEXT(var, part) var.next(ph_collide_profile::part)
#define PH_COLLIDE_UNITS(var, n) var.units(static_cast<u32>(n))
#else
#define PH_COLLIDE_PROFILING 0
#define PH_COLLIDE_TIME(var, part) ((void)0)
#define PH_COLLIDE_NEXT(var, part) ((void)0)
#define PH_COLLIDE_UNITS(var, n) ((void)0)
#endif
