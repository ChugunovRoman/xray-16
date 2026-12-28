#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace npc_update_cl
{
// Vanilla per-frame client update delta cap (ms). Protects continuous 60 Hz UpdateCL against single-frame hitches.
constexpr std::uint32_t kBaseClampMs = 100u;
// Jitter slack added above the scheduler's worst-case dwMax interval ((1000 + shedule.t_max) / 2) so normal frame
// scheduling jitter on off-screen online NPCs does not clip movement time.
constexpr std::uint32_t kScheduledJitterMarginMs = 75u;
// Hard ceiling (ms) on scheduled-crow UpdateCL delta: covers live stalkers/monsters at max distance (t_max = 250 ms
// -> dwMax = 625 ms, + 75 ms jitter = 700 ms) while still bounding real hitches, level loads, or long stalls.
constexpr std::uint32_t kScheduledHardCapMs = 700u;
// Maximum time step (s) passed to a single non-kinematic TryPosition() call when nearby physics objects exist.
constexpr float kMaxPhysicsStepSec = 0.10f;
// Upper sanity bound on sub-steps in move_along_path_body().
constexpr std::uint32_t kMaxPhysicsSubsteps = 16u;

struct DeltaResult
{
    std::uint32_t delta_ms{0u};
    std::uint32_t clamp_ms{kBaseClampMs};
    std::uint32_t elapsed_ms{0u};
    bool lod_after_skip{false};
};

// Computes the clamped client update delta (ms) for CCustomMonster::UpdateCL().
//
// - Continuous per-frame UpdateCL (on-screen or <= 30 m; now_frame == last_frame + 1) keeps the vanilla 100 ms hitch
//   clamp.
// - The first full UpdateCL immediately after a CAI_Stalker::TrySkipUpdateCLLod() skip keeps
//   npc_perf_ucl_lod_max_delta_ms (250 ms) and preserves existing UclLodAfterSkip* profiler metrics.
// - Off-screen online NPCs (> 30 m, AlwaysTheCrow() == false) only receive MakeMeCrow() from CGameObject::shedule_Update()
//   every 100..625 ms (xrSheduler.cpp: dwMax = (1000 + shedule.t_max) / 2). When that scheduled wake arrives on a live
//   NPC outside precache after a multi-frame gap (now_frame > last_frame + 1), raising the clamp up to
//   min((1000 + shedule_t_max) / 2 + 75, 700) ms preserves real movement time without adding extra UpdateCL calls.
inline DeltaResult compute_client_update_delta(std::uint32_t now_ms, std::uint32_t last_time_ms,
    std::uint32_t now_frame, std::uint32_t last_frame, bool alive, bool precache, bool lod_skipped_last_frame,
    int lod_max_delta_ms, std::uint32_t shedule_t_max_ms)
{
    DeltaResult result{};
    result.elapsed_ms = now_ms >= last_time_ms ? (now_ms - last_time_ms) : 0u;
    result.clamp_ms = kBaseClampMs;

    if (lod_skipped_last_frame)
    {
        const std::uint32_t lod_cap = lod_max_delta_ms > 0 ? static_cast<std::uint32_t>(lod_max_delta_ms) : 0u;
        result.clamp_ms = std::max(result.clamp_ms, lod_cap);
        result.lod_after_skip = true;
    }
    else
    {
        const bool multi_frame_gap = last_frame != 0u && now_frame > last_frame && (now_frame - last_frame) > 1u;
        if (alive && !precache && multi_frame_gap)
        {
            // Matches CSheduler::ProcessStep() in xrSheduler.cpp: dwMax = (1000 + shedule.t_max) / 2.
            const std::uint64_t sched_max_ms = (1000ull + static_cast<std::uint64_t>(shedule_t_max_ms)) / 2ull;
            const std::uint64_t allowed_ms = std::min<std::uint64_t>(
                sched_max_ms + static_cast<std::uint64_t>(kScheduledJitterMarginMs),
                static_cast<std::uint64_t>(kScheduledHardCapMs));
            result.clamp_ms = std::max(result.clamp_ms, static_cast<std::uint32_t>(allowed_ms));
        }
    }

    result.delta_ms = std::min(result.elapsed_ms, result.clamp_ms);
    return result;
}

inline std::uint32_t compute_physics_substeps(float time_delta, float max_step_sec = kMaxPhysicsStepSec)
{
    if (!std::isfinite(time_delta) || time_delta <= 0.f || !std::isfinite(max_step_sec) || max_step_sec <= 0.f)
        return 1u;
    if (time_delta <= max_step_sec)
        return 1u;
    const float steps_f = std::ceil(time_delta / max_step_sec);
    const std::uint32_t steps = steps_f >= 1.f ? static_cast<std::uint32_t>(steps_f) : 1u;
    return std::clamp(steps, 1u, kMaxPhysicsSubsteps);
}
} // namespace npc_update_cl
