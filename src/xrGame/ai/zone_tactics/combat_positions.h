#pragma once

namespace zone_tactics
{
struct PositionLimits
{
    float radius, step, spacing2, floorDelta, close, range, weapon;
    bool valid() const
    {
        return radius >= 2 && radius <= 12 && step >= 2 && step <= radius &&
            spacing2 >= 1 && spacing2 <= step * step && floorDelta >= 0.3f && floorDelta <= 2 &&
            close >= 5 && close <= 25 && range >= close && range <= 150 && weapon >= close && weapon <= range;
    }
};

struct PositionSearch
{
    u32 from;
    Fvector origin, actor, anchor, target;
    PositionLimits limits;

    template <typename Project, typename Emit>
    void around(const Fvector& hit, const Fvector& aim, Project project, Emit emit) const
    {
        Fvector dir;
        dir.set(aim.x - hit.x, 0.f, aim.z - hit.z);
        if (dir.magnitude() < 0.1f)
            return;
        dir.normalize_safe();
        // Match Lua vector:set: round once after applying both offsets.
        static constexpr double offsets[][2] = {{0., 1.1}, {0., 0.6}, {0.7, 0.9}, {-0.7, 0.9}};
        for (const auto& pair : offsets)
        {
            Fvector delta;
            delta.set(float(hit.x - dir.z * pair[0] - dir.x * pair[1]), hit.y,
                float(hit.z + dir.x * pair[0] - dir.z * pair[1]));
            delta.sub(origin);
            const float length = delta.magnitude();
            if (length <= 0.35f)
                continue;
            delta.normalize_safe();
            emit(project(from, delta, length), "obstacle");
        }
    }

    template <typename Project, typename Emit>
    void flanks(Project project, Emit emit) const
    {
        const double dx = double(target.x) - actor.x, dz = double(target.z) - actor.z;
        const double length = sqrt(dx * dx + dz * dz);
        if (length < 1.)
            return;
        const double side = (double(actor.x) - anchor.x) * dz - (double(actor.z) - anchor.z) * dx;
        const double k = (side < 0 ? -1. : 1.) / length;
        Fvector dir;
        dir.set(float(k * dz), 0.f, float(-k * dx));
        emit(project(from, dir, limits.step), "flank");
        dir.mul(-1.f);
        emit(project(from, dir, limits.step), "flank");
    }

    // Reservations, dynamic blockers and animation clearance are checked at use time.
    pcstr reject(const Fvector& q, bool smart) const
    {
        const Fvector& start = smart ? origin : actor;
        const float d2 = q.distance_to_sqr(start);
        const float radius = limits.radius + (smart ? 0.f : 1.f);
        if (d2 > radius * radius || (!smart && d2 < 1.f))
            return "reject_radius";
        const double dy = double(q.y) - start.y;
        if (!smart || fabs(dy) > 0.4)
        {
            const double dx = double(q.x) - start.x, dz = double(q.z) - start.z;
            if (fabs(dy) > limits.floorDelta || (smart && dy * dy > 0.04 * (dx * dx + dz * dz)))
                return "reject_floor";
        }
        if (q.distance_to_sqr(anchor) < limits.spacing2)
            return "reject_spacing";
        const float enemy = q.distance_to_sqr(target);
        if (enemy < limits.close * limits.close || enemy > limits.weapon * limits.weapon)
            return "reject_range";
        return nullptr;
    }
};
} // namespace zone_tactics
