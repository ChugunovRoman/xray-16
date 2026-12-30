#pragma once

#include <cstring>

namespace zone_tactics
{
// Static surfaces only. Never retain a collider result or a level pointer.
struct CoverSurface
{
    float distance = -1.f;
    bool tree = false;
};

struct GeometryCache
{
    struct Entry
    {
        Fvector start, direction;
        float range = 0.f;
        CoverSurface hit;
    };

    static constexpr unsigned capacity = 512;
    Entry entries[capacity]{};
    unsigned generation = 0;

    static unsigned bits(float value)
    {
        unsigned word;
        static_assert(sizeof(word) == sizeof(value));
        std::memcpy(&word, &value, sizeof(word));
        return word;
    }

    Entry& slot(const Fvector& p, const Fvector& d)
    {
        unsigned h = bits(p.x) * 31u + bits(p.y);
        h = h * 31u + bits(p.z);
        h = h * 31u + bits(d.x);
        h = h * 31u + bits(d.y);
        h = h * 31u + bits(d.z);
        h ^= h >> 16;
        h *= 0x7feb352du;
        return entries[(h ^ (h >> 15)) % capacity];
    }

    static bool same(const Fvector& a, const Fvector& b)
    {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    }

    static bool lookup(const Entry& e, const Fvector& start, const Fvector& dir, float range, CoverSurface& out)
    {
        if (!e.range || !same(e.start, start) || !same(e.direction, dir))
            return false;
        // A miss only proves the tested segment empty. A nearest hit also
        // answers longer rays. Recast near a changed endpoint to avoid BVH rounding.
        if (range != e.range)
        {
            if (e.hit.distance < 0.f && range > e.range)
                return false;
            if (e.hit.distance >= 0.f && fabsf(e.hit.distance - range) <= EPS_L)
                return false;
        }
        out = e.hit.distance > range ? CoverSurface{} : e.hit;
        return true;
    }
};

void begin_geometry_cache();
void end_geometry_cache();
} // namespace zone_tactics
