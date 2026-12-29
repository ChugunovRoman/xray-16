#pragma once

namespace zone_tactics
{
struct Obstacle
{
    Fvector point;
    float distance;
};

struct Scan
{
    Obstacle hits[2]{};
    unsigned count = 0;
    unsigned rays = 0;
};

// The caller supplies a horizontal unit vector and a static solid ray query.
template <typename Ray>
Scan scan_obstacles(const Fvector& origin, const Fvector& forward, float radius, Ray ray)
{
    static constexpr float bearings[][2] = {
        {-0.382683432f, -0.923879533f},
        {0.000000000f, -1.000000000f},
        {0.382683432f, -0.923879533f},
        {0.707106781f, -0.707106781f},
        {0.923879533f, -0.382683432f},
        {1.000000000f, 0.000000000f},
        {0.923879533f, 0.382683432f},
        {0.707106781f, 0.707106781f},
        {0.382683432f, 0.923879533f},
        {0.000000000f, 1.000000000f},
        {-0.382683432f, 0.923879533f},
    };
    Scan result;
    Fvector eye = origin, waist = origin;
    eye.y += 1.5f;
    waist.y += 0.82f;
    Obstacle candidates[11];
    unsigned count = 0;
    unsigned nearest = 0;
    for (const auto& b : bearings)
    {
        Fvector direction;
        direction.set(forward.x * b[0] - forward.z * b[1], 0.f, forward.z * b[0] + forward.x * b[1]);
        ++result.rays;
        float d = ray(eye, direction, radius + 1.f);
        if (d < 0.f)
        {
            ++result.rays;
            d = ray(waist, direction, radius + 1.f);
        }
        if (d < 0.35f)
            continue;
        candidates[count].point.mad(origin, direction, d);
        candidates[count].distance = d;
        if (count && d < candidates[nearest].distance)
            nearest = count;
        ++count;
    }
    if (!count)
        return result;

    // Compare against the final nearest hit so a later ray cannot invalidate separation.
    result.hits[0] = candidates[nearest];
    result.count = 1;
    for (unsigned i = 0; i < count; ++i)
    {
        if (candidates[i].point.distance_to_sqr(result.hits[0].point) >= 1.f &&
            (result.count == 1 || candidates[i].distance < result.hits[1].distance))
        {
            result.hits[1] = candidates[i];
            result.count = 2;
        }
    }
    return result;
}
} // namespace zone_tactics
