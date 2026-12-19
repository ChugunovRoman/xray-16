#include "stdafx.h"
#include "ISpatial.h"
#include "xrCore/_fbox.h"
#include "xrCore/FTimer.h"
#include <cstring>

#if defined(XR_ARCHITECTURE_X86) || defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_E2K) || defined(XR_ARCHITECTURE_PPC64)
#include <xmmintrin.h>
#elif defined(XR_ARCHITECTURE_ARM) || defined(XR_ARCHITECTURE_ARM64)
#include "sse2neon/sse2neon.h"
#elif defined(XR_ARCHITECTURE_RISCV)
#include "sse2rvv/sse2rvv.h"
#else
#error Add your platform here
#endif

extern Fvector c_spatial_offset[8];

namespace
{
// Strict AABB-AABB test matching Fbox::intersect semantics.
// Returns true if boxes intersect or touch.
ICF bool aabb_intersect_sse(
    const Fvector& aMin, const Fvector& aMax, const Fvector& bMin, const Fvector& bMax)
{
    const __m128 amin = _mm_set_ps(0.f, aMin.z, aMin.y, aMin.x);
    const __m128 amax = _mm_set_ps(0.f, aMax.z, aMax.y, aMax.x);
    const __m128 bmin = _mm_set_ps(0.f, bMin.z, bMin.y, bMin.x);
    const __m128 bmax = _mm_set_ps(0.f, bMax.z, bMax.y, bMax.x);

    // No intersection if amax < bmin or bmax < amin on any axis.
    const __m128 c1 = _mm_cmplt_ps(amax, bmin);
    const __m128 c2 = _mm_cmplt_ps(bmax, amin);
    const __m128 c = _mm_or_ps(c1, c2);
    return _mm_movemask_ps(c) == 0;
}
} // namespace

template <bool b_first>
class box_walker
{
public:
    u32 mask;
    __m128 bmin, bmax;

    // Keep the original center +/- radius operations, including rounding at
    // touching faces. The fourth lane holds the radius and is never tested.
    ICF unsigned outside_axes(__m128 center, __m128 radius) const
    {
        const __m128 before = _mm_cmplt_ps(_mm_add_ps(center, radius), bmin);
        const __m128 after = _mm_cmplt_ps(bmax, _mm_sub_ps(center, radius));
        return _mm_movemask_ps(_mm_or_ps(before, after)) & 7;
    }

    ICF unsigned child_mask(const Fvector& center, float child_radius) const
    {
        // Each axis has just two possible child centers. Keep both rounded operations of
        // the node test. Folding center +/- r +/- 2r together can lose touching faces.
        const __m128 c = _mm_set_ps(0.f, center.z, center.y, center.x);
        const __m128 r = _mm_set1_ps(child_radius);
        const __m128 extent = _mm_set1_ps(2 * child_radius);
        const unsigned low = outside_axes(_mm_sub_ps(c, r), extent);
        const unsigned high = outside_axes(_mm_add_ps(c, r), extent);

        // Octant bits 0,1,2 select the high half of x,y,z (c_spatial_offset).
        // A failed low test requires that bit set. A failed high test requires it clear.
        static constexpr u8 require_high[] = {0xff, 0xaa, 0xcc, 0x88, 0xf0, 0xa0, 0xc0, 0x80};
        static constexpr u8 require_low[] = {0xff, 0x55, 0x33, 0x11, 0x0f, 0x05, 0x03, 0x01};
        return require_high[low] & require_low[high];
    }
    xr_vector<ISpatial*>* out;

public:
    box_walker(xr_vector<ISpatial*>* _out, u32 _mask, const Fvector& _center, const Fvector& _size)
    {
        mask = _mask;
        Fbox box;
        box.setb(_center, _size);
        Fvector center;
        box.getcenter(center);
        const __m128 c = _mm_set_ps(0.f, center.z, center.y, center.x);
        const __m128 r = _mm_set_ps(0.f, _size.z, _size.y, _size.x);
        bmin = _mm_sub_ps(c, r);
        bmax = _mm_add_ps(c, r);
        out = _out;
    }

    void walk(ISpatial_NODE* N, Fvector& n_C, float n_R)
    {
        if (!outside_axes(_mm_set_ps(0.f, n_C.z, n_C.y, n_C.x), _mm_set1_ps(2 * n_R)))
            visit(N, n_C, n_R);
    }

private:
    void visit(ISpatial_NODE* N, const Fvector& n_C, float n_R)
    {
        // test items
        for (size_t i = 0; i < N->items.size(); ++i)
        {
            SpatialData& sd = N->itemData(i);
            if (0 == (sd.type & mask))
                continue;

            static_assert(sizeof(Fsphere) == sizeof(__m128) && offsetof(Fsphere, R) == 3 * sizeof(float));
            __m128 sphere;
            std::memcpy(&sphere, &sd.sphere, sizeof(sphere));
            if (outside_axes(sphere, _mm_shuffle_ps(sphere, sphere, _MM_SHUFFLE(3, 3, 3, 3))))
                continue;

            out->push_back(N->items[i]);
            if constexpr (b_first)
                return;
        }

        const float c_R = n_R / 2;
        const unsigned children = child_mask(n_C, c_R);
        for (u32 octant = 0; octant < 8; ++octant)
        {
            if (!N->children[octant] || !(children & (1u << octant)))
                continue;
            Fvector c_C;
            c_C.mad(n_C, c_spatial_offset[octant], c_R);
            visit(N->children[octant], c_C, c_R);
            if constexpr (b_first)
            {
                if (!out->empty())
                    return;
            }
        }
    }
};

template <bool b_first>
class sphere_walker
{
public:
    u32 mask;
    Fvector center;
    float radius;
    xr_vector<ISpatial*>* out;

public:
    sphere_walker(xr_vector<ISpatial*>* _out, u32 _mask, const Fvector& _center, const float _radius)
    {
        mask = _mask;
        center = _center;
        radius = _radius;
        out = _out;
    }

    void walk(ISpatial_NODE* N, Fvector& n_C, float n_R)
    {
        // Conservative node cull using the sphere's AABB.
        const float n_vR = 2 * n_R;
        Fvector node_min, node_max;
        node_min.set(n_C.x - n_vR, n_C.y - n_vR, n_C.z - n_vR);
        node_max.set(n_C.x + n_vR, n_C.y + n_vR, n_C.z + n_vR);
        Fvector sphere_min, sphere_max;
        sphere_min.set(center.x - radius, center.y - radius, center.z - radius);
        sphere_max.set(center.x + radius, center.y + radius, center.z + radius);
        if (!aabb_intersect_sse(node_min, node_max, sphere_min, sphere_max))
            return;

        // test items using exact sphere-sphere test
        for (size_t i = 0; i < N->items.size(); ++i)
        {
            SpatialData& sd = N->itemData(i);
            if (0 == (sd.type & mask))
                continue;

            Fvector& sC = sd.sphere.P;
            float sR = sd.sphere.R;
            const float radius_sum = radius + sR;
            if (center.distance_to_sqr(sC) > radius_sum * radius_sum)
                continue;

            out->push_back(N->items[i]);
            if constexpr (b_first)
                return;
        }

        // recurse
        float c_R = n_R / 2;
        for (u32 octant = 0; octant < 8; octant++)
        {
            if (0 == N->children[octant])
                continue;
            Fvector c_C;
            c_C.mad(n_C, c_spatial_offset[octant], c_R);
            walk(N->children[octant], c_C, c_R);
            if constexpr (b_first)
            {
                if (!out->empty())
                    return;
            }
        }
    }
};

void ISpatial_DB::q_box(xr_vector<ISpatial*>& R, u32 _o, u32 _mask, const Fvector& _center, const Fvector& _size)
{
    SpatialIncQBox();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_box_db0, xray::perf::Metric::spatial_q_box_db1);
    PERF_HOT_ZONE("q_box");
    auto shlock = SpatialLockShared(rw);
    xray::perf::ScopedTime timed(xray::perf::Metric::spatial_q_box_time);
#if XR_PERF_METRICS
    {
        thread_local u32 sample = 0;
        if ((++sample & 7u) != 0)
            timed.active = false;
    }
#endif
    {
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        R.clear();
        if (_o & O_ONLYFIRST)
        {
            box_walker<true> W(&R, _mask, _center, _size);
            W.walk(m_root, m_center, m_bounds);
        }
        else
        {
            box_walker<false> W(&R, _mask, _center, _size);
            W.walk(m_root, m_center, m_bounds);
        }
    }
    PERF_ADD(spatial_q_box_results, R.size());
}

void ISpatial_DB::q_sphere(
    xr_vector<ISpatial*>& R, u32 _o, u32 _mask, const Fvector& _center, const float _radius)
{
    SpatialIncQSphere();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_sphere_db0, xray::perf::Metric::spatial_q_sphere_db1);
    PERF_HOT_ZONE("q_sphere");
    PERF_SCOPE(spatial_q_sphere_time);
    auto shlock = SpatialLockShared(rw);
    {
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        R.clear();
        if (_o & O_ONLYFIRST)
        {
            sphere_walker<true> W(&R, _mask, _center, _radius);
            W.walk(m_root, m_center, m_bounds);
        }
        else
        {
            sphere_walker<false> W(&R, _mask, _center, _radius);
            W.walk(m_root, m_center, m_bounds);
        }
    }
    PERF_ADD(spatial_q_sphere_results, R.size());
}
