#pragma once
#include <algorithm>
#include <cmath>

namespace npc_surface
{
constexpr float probe_margin = .35f;
constexpr float start_height_error = .4f;
constexpr float continued_height_error = start_height_error + probe_margin;
// A ladder link of the AI map: a segment of the route that climbs more than this, steeper than 45 degrees.
constexpr float ladder_rise = 1.f;
// A walker that stopped on a ladder link is left there while it stays within this distance of that place.
constexpr float ladder_hold_error = .1f;
// A cell found by height this far under the walker's own plane may be the storey below: look for a nearer one above.
constexpr float storey_gap = .5f;
// A walker that collisions hold this close in xz to the next point of his path, for this long (s), under or over it:
// CMovementManager::held_at_travel_point().
constexpr float held_point_distance = .05f;
constexpr float held_point_time = .25f;

inline float correction(float delta, float time_delta)
{
    const float max_step = std::min(.2f, 3.f * time_delta);
    return std::clamp(delta, -max_step, max_step);
}

// Small terrain corrections only. Large falls, jumps and animation root motion belong to their existing owners.
inline bool align(float ai_floor, float surface, float time_delta, float& y, bool continuing = false)
{
    if (!std::isfinite(ai_floor) || !std::isfinite(surface) || !std::isfinite(y) ||
        !std::isfinite(time_delta) || time_delta <= 0.f || std::abs(surface - ai_floor) > probe_margin ||
        std::abs(y - ai_floor) > (continuing ? continued_height_error : start_height_error))
        return false;
    const float target = surface + .01f;
    const float delta = target - y;
    if (std::abs(delta) <= .02f && y >= surface)
        return false;
    y += correction(delta, time_delta);
    return true;
}

inline unsigned visible_ik_interval(unsigned configured, bool stalker, bool actor_present, bool offscreen, float dist_sqr)
{
    // Refresh slow combat IK once per second nearby; retain any pre-existing faster cadence.
    return stalker && actor_present && !offscreen && std::isfinite(dist_sqr) && dist_sqr >= 0.f && dist_sqr <= 400.f ?
        std::min(configured, 1000u) : configured;
}
} // namespace npc_surface
