#include "stdafx.h"
#include "ISpatial.h"
#include "Frustum.h"
#include "xrCore/_fbox.h"
#include "xrCore/FTimer.h"

#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
#include <xmmintrin.h>
#endif

#if defined(XR_ARCHITECTURE_X64) && !defined(__FMA__) && !defined(__AVX2__) && !defined(__FAST_MATH__)
#include <emmintrin.h>
#define XR_FRUSTUM_SSE2_NODES
#endif

extern Fvector c_spatial_offset[8];

class frustum_walker
{
public:
    u32 mask;
    const CFrustum* F;
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
    __m128 nx, ny, nz, d;

    // The fire cone has four sides and a far plane. The item test only
    // consumes the rejection bit, not the mask for subsequent children.
    ICF bool outsideCone(const Fsphere& s, u32 active) const
    {
        const __m128 x = _mm_mul_ps(nx, _mm_set1_ps(s.P.x));
        const __m128 y = _mm_mul_ps(ny, _mm_set1_ps(s.P.y));
        const __m128 z = _mm_mul_ps(nz, _mm_set1_ps(s.P.z));
        const __m128 dist = _mm_add_ps(_mm_add_ps(_mm_add_ps(x, y), z), d);
        const int outside = _mm_movemask_ps(_mm_cmpgt_ps(dist, _mm_set1_ps(s.R)));
        return (outside & active) || ((active & 16u) && F->planes[4].classify(s.P) > s.R);
    }
#endif
#ifdef XR_FRUSTUM_SSE2_NODES
    __m128 negX, negY, negZ;

    // Same corner selection as frustum_aabb_remap, one side plane per lane.
    static ICF __m128 corner(__m128 high, float lo, float hi)
    {
        return _mm_or_ps(_mm_and_ps(high, _mm_set1_ps(hi)), _mm_andnot_ps(high, _mm_set1_ps(lo)));
    }

    ICF __m128 classifyCorner(const Fvector& lo, const Fvector& hi) const
    {
        const __m128 x = _mm_mul_ps(nx, corner(negX, lo.x, hi.x));
        const __m128 y = _mm_mul_ps(ny, corner(negY, lo.y, hi.y));
        const __m128 z = _mm_mul_ps(nz, corner(negZ, lo.z, hi.z));
        return _mm_add_ps(_mm_add_ps(_mm_add_ps(x, y), z), d);
    }

    ICF bool outsideNode(const Fbox& box, u32& active) const
    {
        if (active & 15u)
        {
            const __m128 nearest = classifyCorner(box.vMin, box.vMax);
            if (active & _mm_movemask_ps(_mm_cmpgt_ps(nearest, _mm_setzero_ps())))
                return true;
            const __m128 farthest = classifyCorner(box.vMax, box.vMin);
            active &= ~u32(_mm_movemask_ps(_mm_cmple_ps(farthest, _mm_setzero_ps())));
        }
        if (active & 16u)
        {
            const auto result = F->AABB_OverlapPlane(F->planes[4], box.data());
            if (result == fcvNone)
                return true;
            if (result == fcvFully)
                active &= ~16u;
        }
        return false;
    }
#endif
    xr_vector<ISpatial*>* out;

public:
    frustum_walker(xr_vector<ISpatial*>* _out, u32 _mask, const CFrustum* _F)
    {
        mask = _mask;
        F = _F;
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
        if (F->p_count == 5)
        {
            const auto* p = F->planes;
            nx = _mm_set_ps(p[3].n.x, p[2].n.x, p[1].n.x, p[0].n.x);
            ny = _mm_set_ps(p[3].n.y, p[2].n.y, p[1].n.y, p[0].n.y);
            nz = _mm_set_ps(p[3].n.z, p[2].n.z, p[1].n.z, p[0].n.z);
            d = _mm_set_ps(p[3].d, p[2].d, p[1].d, p[0].d);
#ifdef XR_FRUSTUM_SSE2_NODES
            const __m128i ids = _mm_set_epi32(p[3].aabb_overlap_id, p[2].aabb_overlap_id,
                p[1].aabb_overlap_id, p[0].aabb_overlap_id);
            const auto high = [ids](int bit)
            {
                const __m128i b = _mm_set1_epi32(bit);
                return _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(ids, b), b));
            };
            negX = high(4);
            negY = high(2);
            negZ = high(1);
#endif
        }
#endif
        out = _out;
    }
    void walk(ISpatial_NODE* N, Fvector& n_C, float n_R, u32 fmask)
    {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
        if (F->p_count == 5)
            return traverse<true>(N, n_C, n_R, fmask);
#endif
        traverse<false>(N, n_C, n_R, fmask);
    }

private:
    template <bool cone>
    void traverse(ISpatial_NODE* N, Fvector& n_C, float n_R, u32 fmask)
    {
        // box
        float n_vR = 2 * n_R;
        Fbox BB;
        BB.set(n_C.x - n_vR, n_C.y - n_vR, n_C.z - n_vR, n_C.x + n_vR, n_C.y + n_vR, n_C.z + n_vR);
#ifdef XR_FRUSTUM_SSE2_NODES
        if constexpr (cone)
        {
            if (outsideNode(BB, fmask))
                return;
        }
        else
#endif
        {
            if (fcvNone == F->testAABB(BB.data(), fmask))
                return;
        }

        // test items
        for (size_t i = 0; i < N->items.size(); ++i)
        {
#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
            if (i + 8 < N->items.size())
                _mm_prefetch(reinterpret_cast<const char*>(N->item_data[i + 8]), _MM_HINT_T0);
#endif
            SpatialData& sd = N->itemData(i);
            if (0 == (sd.type & mask))
                continue;

#if defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_X86)
            if constexpr (cone)
            {
                if (fmask && outsideCone(sd.sphere, fmask))
                    continue;
            }
            else
#endif
            {
                u32 tmask = fmask;
                if (fcvNone == F->testSphere(sd.sphere.P, sd.sphere.R, tmask))
                    continue;
            }

            out->push_back(N->items[i]);
        }

        // recurse
        float c_R = n_R / 2;
        for (u32 octant = 0; octant < 8; octant++)
        {
            if (0 == N->children[octant])
                continue;
            Fvector c_C;
            c_C.mad(n_C, c_spatial_offset[octant], c_R);
            traverse<cone>(N->children[octant], c_C, c_R, fmask);
        }
    }
};

void ISpatial_DB::q_frustum(xr_vector<ISpatial*>& R, u32 _o, u32 _mask, const CFrustum& _frustum)
{
    SpatialIncQFrustum();
    SpatialIncDb(db_index, xray::perf::Metric::spatial_q_frustum_db0, xray::perf::Metric::spatial_q_frustum_db1);
    PERF_HOT_ZONE("q_frustum");
    PERF_SCOPE(spatial_q_frustum_time);
    auto shlock = SpatialLockShared(rw);
    {
        ScopeStatTimer scope(Stats.Query, query_stats_lock);
        R.clear();
        frustum_walker W(&R, _mask, &_frustum);
        W.walk(m_root, m_center, m_bounds, _frustum.getMask());
    }
    PERF_ADD(spatial_q_frustum_results, R.size());
}
