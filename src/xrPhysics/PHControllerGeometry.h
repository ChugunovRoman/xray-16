#pragma once

#include "dcylinder/dCylinder.h"
#include "ode/ode/src/collision_transform.h"
#include <ode/odemath.h>
#include <atomic>
#include <memory>

// Shared value representation and contact order for the initial position
// probe and the world step. Only the owner calls readShape and matches.
namespace ph_controller
{
constexpr u32 parts = 4;
enum Kind : u32 { Sphere, TransformedSphere, Cylinder };

struct Part
{
    dReal bounds[6];
    dVector3 position;
    dReal radius;
    Kind kind;
};

struct Shape
{
    Part part[parts];
    dMatrix3 rotation;
    dReal length;
};

static_assert(sizeof(Shape) == sizeof(dReal) * (parts * 12 + 13));

// The live references never enter a job. Resolve them again after near_callback.
struct Live
{
    dGeomID geom[parts];
    dBodyID body;
};

// Validation follows the same traversal as capture. Compare bounds first:
// a moved neighbour usually fails before we need the first child geometry.
template <bool validate>
inline bool visitShape(dGeomID geom, Shape& shape, Live& live, const Shape* expected)
{
    if (!geom || geom->type != dSimpleSpaceClass || geom->body)
        return false;
    auto* space = static_cast<dxSpace*>(geom);
    if (space->count != parts || space->lock_count)
        return false;
    u32 spheres = 0, cylinders = 0;
    auto* g = space->first;
    for (u32 i = 0; i < parts; ++i, g = g->next)
    {
        if (!g || !g->body || g->parent_space != space || (g->gflags & (GEOM_AABB_BAD | GEOM_ENABLED)) != GEOM_ENABLED ||
            g->category_bits != ~0ul || g->collide_bits != ~0ul)
            return false;
        if (!i)
            live.body = g->body;
        if (g->body != live.body)
            return false;
        live.geom[i] = g;
        auto& p = shape.part[i];
        if constexpr (validate)
        {
            if (std::memcmp(expected->part[i].bounds, g->aabb, sizeof(p.bounds)))
                return false;
        }
        else
            std::memcpy(p.bounds, g->aabb, sizeof(p.bounds));
        dGeomID child = g;
        const dReal* center = g->pos;
        if (g->type == dGeomTransformClass)
        {
            auto* t = static_cast<dxGeomTransform*>(g);
            child = t->obj;
            if (!t->infomode || !child || child->body || child->parent_space)
                return false;
            center = t->final_pos;
            if (child->type == dCylinderClassUser)
            {
                if (++cylinders > 1)
                    return false;
                p.kind = Cylinder;
                dGeomCylinderGetParams(child, &p.radius, &shape.length);
                if constexpr (validate)
                {
                    if (std::memcmp(&expected->length, &shape.length, sizeof(shape.length)) ||
                        std::memcmp(expected->rotation, t->final_R, sizeof(shape.rotation)))
                        return false;
                }
                else
                    std::memcpy(shape.rotation, t->final_R, sizeof(shape.rotation));
            }
            else if (child->type == dSphereClass)
            {
                p.kind = TransformedSphere;
                p.radius = dGeomSphereGetRadius(child);
            }
            else
                return false;
        }
        else if (g->type == dSphereClass)
        {
            ++spheres;
            p.kind = Sphere;
            p.radius = dGeomSphereGetRadius(child);
        }
        else
            return false;
        if constexpr (validate)
        {
            const auto& saved = expected->part[i];
            if (saved.kind != p.kind || std::memcmp(&saved.radius, &p.radius, sizeof(p.radius)) ||
                std::memcmp(saved.position, center, 3 * sizeof(dReal)))
                return false;
        }
        else
        {
            std::memcpy(p.position, center, 3 * sizeof(dReal));
            p.position[3] = 0;
        }
    }
    return !g && cylinders == 1 && spheres == 1;
}

inline bool readShape(dGeomID geom, Shape& shape, Live& live)
{
    return visitShape<false>(geom, shape, live, nullptr);
}

// Only physics owners may access Live. Workers receive a value copy of Shape.
struct Registration
{
    std::atomic<bool> alive{true};
    u64 revision{}; // Only the physics owner observes writes.
};

struct Stamp
{
    std::shared_ptr<Registration> registration;
    u64 revision{};
    Live live{};
};

struct StepShape
{
    Stamp stamp;
    dGeomID space{};
};
enum class Reader : u32 { Probe, Step };
bool useGeometryCache();
bool captureStep(dGeomID geom, Shape& shape, StepShape& saved);
bool validateStep(dGeomID geom, const Shape& shape, const StepShape& saved, Live& live);

inline bool matchesShape(dGeomID geom, const Shape& expected, Live& live)
{
    Shape scratch;
    return visitShape<true>(geom, scratch, live, &expected);
}

struct Hit
{
    dReal position[3], normal[3], depth;
    u32 first, second;
};
struct Pair
{
    u32 other, begin, end;
};
struct Row
{
    xr_vector<Pair> pairs;
    xr_vector<Hit> hits;
};

// Each controller has one cylinder, three spheres and no user AABB hooks
// on the four outer geoms. The worker uses only value inputs and private contacts.
template <bool emptyOnly>
inline bool scanPair(const Shape& a, const Shape& b, Row& row)
{
    // Equal simple spaces visit the second list outside and the first inside.
    for (u32 j = 0; j < parts; ++j)
    {
        const auto& y = b.part[j];
        for (u32 i = 0; i < parts; ++i)
        {
            const auto& x = a.part[i];
            if (x.bounds[0] > y.bounds[1] || x.bounds[1] < y.bounds[0] ||
                x.bounds[2] > y.bounds[3] || x.bounds[3] < y.bounds[2] ||
                x.bounds[4] > y.bounds[5] || x.bounds[5] < y.bounds[4])
                continue;
            // The cylinder pair emits up to three contacts, the other pairs one.
            dContactGeom contacts[8];
            bool reverse = false;
            int count;
            if (x.kind == Cylinder && y.kind == Cylinder)
            {
                // In this ODE fork the second transform and the self-class
                // user collider each reverse the arguments and normals once.
                count = PhCylinderPair(x.position, a.rotation, x.radius, a.length, y.position, b.rotation,
                    y.radius, b.length, 8, contacts, sizeof(dContactGeom));
            }
            else if (x.kind == Cylinder)
                count = PhCylinderSphere(x.position, a.rotation, x.radius, a.length, y.position, y.radius, contacts);
            else if (y.kind == Cylinder)
            {
                reverse = true;
                count = PhCylinderSphere(y.position, b.rotation, y.radius, b.length, x.position, x.radius, contacts);
            }
            else
            {
                // Preserve ODE's contact point even at coincident sphere centers.
                reverse = y.kind == TransformedSphere;
                const Part& first = reverse ? y : x;
                const Part& second = reverse ? x : y;
                // Match the arithmetic in ODE collision_util.cpp (not exported).
                const dReal distance = dDISTANCE(first.position, second.position);
                const dReal sum = first.radius + second.radius;
                if (distance > sum)
                    continue;
                if constexpr (emptyOnly)
                    return false;
                auto& c = contacts[0];
                if (distance <= 0)
                {
                    std::memcpy(c.pos, first.position, 3 * sizeof(dReal));
                    c.normal[0] = 1;
                    c.normal[1] = c.normal[2] = 0;
                    c.depth = sum;
                }
                else
                {
                    const dReal scale = dRecip(distance);
                    const dReal offset = REAL(0.5) * (second.radius - first.radius - distance);
                    for (int k = 0; k < 3; ++k)
                    {
                        c.normal[k] = (first.position[k] - second.position[k]) * scale;
                        c.pos[k] = first.position[k] + c.normal[k] * offset;
                    }
                    c.depth = sum - distance;
                }
                count = 1;
            }
            if constexpr (emptyOnly)
            {
                if (count != 0)
                    return false;
                continue;
            }
            for (int k = 0; k < count; ++k)
            {
                const auto& c = contacts[k];
                Hit hit;
                hit.first = i;
                hit.second = j;
                hit.depth = c.depth;
                for (u32 axis = 0; axis < 3; ++axis)
                {
                    hit.position[axis] = c.pos[axis];
                    hit.normal[axis] = reverse ? -c.normal[axis] : c.normal[axis];
                }
                row.hits.push_back(hit);
            }
        }
    }
    return true;
}

inline void preparePair(const Shape& a, const Shape& b, Row& row)
{
    scanPair<false>(a, b, row);
}

inline void writeContacts(dGeomID a, const Row& row, const Pair& pair, const Live& left, const Live& right,
    dContact* out)
{
    const int count = int(pair.end - pair.begin);
    // Preserve dxSimpleSpace::collide2's only persistent effect on clean AABBs.
    auto* inner = static_cast<dxSpace*>(a);
    if (inner->first->gflags & GEOM_DIRTY)
        inner->cleanGeoms();
    for (int k = 0; k < count; ++k)
    {
        const auto& h = row.hits[pair.begin + k];
        auto& c = out[k].geom;
        c.g1 = left.geom[h.first];
        c.g2 = right.geom[h.second];
        std::memcpy(c.pos, h.position, sizeof(h.position));
        std::memcpy(c.normal, h.normal, sizeof(h.normal));
        c.depth = h.depth;
    }
}

inline bool matches(const Row& row, const Pair& pair, const Live& left, const Live& right,
    const dContact* out, int n)
{
    bool equal = n == int(pair.end - pair.begin);
    for (int k = 0; equal && k < n; ++k)
    {
        const auto& h = row.hits[pair.begin + k];
        const auto& c = out[k].geom;
        equal = c.g1 == left.geom[h.first] && c.g2 == right.geom[h.second] &&
            !std::memcmp(c.pos, h.position, sizeof(h.position)) &&
            !std::memcmp(c.normal, h.normal, sizeof(h.normal)) && !std::memcmp(&c.depth, &h.depth, sizeof(h.depth));
    }
    return equal;
}
} // namespace ph_controller
