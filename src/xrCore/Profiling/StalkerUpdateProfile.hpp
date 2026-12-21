#pragma once

#include "xrCore/Profiling/PerfMetrics.hpp"

#if XR_PERF_METRICS
#include <cstring>

// Opt-in sampling of an entire UpdateCL and its local TryPosition probes.
// The two DLLs need no shared state: sample the same (frame, object) pair
// independently. Do not consume game RNG or retain any object pointers.
namespace xray::perf::stalker_cl
{
enum Domain { Game, Physics };
enum class Part
{
    Total, Lod, LodWeapon, LodGuards, Skip, Handler, DangerSound, Inherited, Support, Sight, Look, Steps, Effector,
    Delta, Base, Spatial, Crow, Matrix, Sound, Net, PositionAnim, Movement, Select, ApplyNet, AnimControl,
    Tracks, Callbacks, ScriptGlobal, HeadTorso, Legs, PathUpdate, Doors, Dynamic, Static,
    Query, StaticNearby, StaticFilter, StaticTest, Process, Rebuild, Idle, IdleCalc, Ground, Floor, PathPosition,
    Nearest, Collision, Try, Failed, Kinematic, Hit,
    Initial, Step, Broad, Box, Narrow, Collide, Solve, Publish, Reset, Count
};

struct Row
{
    const char* name = nullptr;
    u32 calls = 0;
    u64 total = 0;
    u64 self = 0;
    u64 initial = 0;
    u32 initialCalls = 0;
};

struct Window
{
    Row rows[static_cast<unsigned>(Part::Count)]{};
    u32 first = 0, last = 0, frames = 0, calls = 0;

    void advance(const char* tag, u32 frame, u32 rate)
    {
        if (calls && frame == last)
            return;
        if (calls && frame / 32 != first / 32)
        {
            for (const Row& row : rows)
                if (row.calls)
                    Msg("* [%s] first=%u last=%u frames=%u rate=%u entries=%u part=%s n=%u ms=%.6f self=%.6f first_n=%u first_ms=%.6f",
                        tag, first, last, frames, rate, calls, row.name, row.calls,
                        TicksToMilliseconds(row.total), TicksToMilliseconds(row.self),
                        row.initialCalls, TicksToMilliseconds(row.initial));
            *this = {};
        }
        if (!calls)
            first = frame;
        last = frame;
        ++frames;
    }
};

inline u32 SampleRate()
{
    static const u32 rate = std::strstr(Core.Params, "-ucl_stalker_profile_all") ? 1u :
        (std::strstr(Core.Params, "-ucl_stalker_profile") ? 8u : 0u);
    return rate;
}

template <Domain D>
class Scope
{
    static inline thread_local Scope* top = nullptr;
    static inline thread_local Window window;
    Scope* parent;
    Row* row;
    u64 start;
    u64 children;
    bool initial;

    void begin(Part id, const char* name)
    {
        row = &window.rows[static_cast<unsigned>(id)];
        row->name = name;
        // Only the first DoCollideObj runs before this probe has changed
        // the character's velocity and position. Keep later steps separate.
        if constexpr (D == Physics)
            initial = id == Part::Initial || (parent && parent->initial);
        children = 0;
        top = this;
        start = Ticks();
    }

public:
    // The disabled path reads no clock and does not invoke object accessors.
    template <class GetId>
    Scope(u32 rate, GetId getId) : parent(top), row(nullptr)
    {
        if (!rate || parent)
            return;
        u32 frame;
        const u32 id = getId(frame);
        if (id == u32(-1))
            return;
        window.advance(D == Game ? "stalker_cl" : "stalker_ph", frame, rate);
        ++window.calls;
        u32 key = id ^ (frame * 0x9e3779b9u);
        key = (key ^ (key >> 16)) * 0x7feb352du;
        key = (key ^ (key >> 15)) * 0x846ca68bu;
        if (((key ^ (key >> 16)) & (rate - 1)) == 0)
            begin(Part::Total, "Total");
    }

    Scope(Part id, const char* name) : parent(top), row(nullptr)
    {
        if (parent)
            begin(id, name);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

    ~Scope()
    {
        if (!row)
            return;
        const u64 time = Ticks() - start;
        top = parent;
        if (parent)
            parent->children += time;
        ++row->calls;
        row->total += time;
        row->self += time - children;
        if constexpr (D == Physics)
        {
            if (initial)
            {
                ++row->initialCalls;
                row->initial += time;
            }
        }
    }
};
} // namespace xray::perf::stalker_cl

#define UCL_PROFILE_ROOT(domain, id) \
    xray::perf::stalker_cl::Scope<xray::perf::stalker_cl::domain> uclRoot( \
        xray::perf::stalker_cl::SampleRate(), [this](u32& frame) -> u32 { frame = Device.dwFrame; return (id); })
#define UCL_PROFILE_SCOPE(domain, part) \
    xray::perf::stalker_cl::Scope<xray::perf::stalker_cl::domain> CONCATENIZE(uclStage_, __LINE__)( \
        xray::perf::stalker_cl::Part::part, #part)
#else
#define UCL_PROFILE_ROOT(domain, id)
#define UCL_PROFILE_SCOPE(domain, part)
#endif
