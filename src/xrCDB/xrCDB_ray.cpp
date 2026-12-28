#include "stdafx.h"
#pragma hdrstop // ???

#include "xrCore/_fbox.h"
#include "xrCDB.h"
#include "xrCDB_ray_filter.h"

#if defined(XR_ARCHITECTURE_X86) || defined(XR_ARCHITECTURE_X64) || defined(XR_ARCHITECTURE_E2K) || defined(XR_ARCHITECTURE_PPC64)
#include <xmmintrin.h>
#elif defined(XR_ARCHITECTURE_ARM) || defined(XR_ARCHITECTURE_ARM64)
#include "sse2neon/sse2neon.h"
#elif defined(XR_ARCHITECTURE_RISCV)
#include "sse2rvv/sse2rvv.h"
#else
#error Add your platform here
#endif

namespace CDB
{
using namespace Opcode;

struct alignas(16) vec_t : public Fvector3
{
    float pad;
};
// static vec_t	vec_c	( float _x, float _y, float _z)	{ vec_t v; v.x=_x;v.y=_y;v.z=_z;v.pad=0; return v; }

struct alignas(16) aabb_t
{
    vec_t min;
    vec_t max;
};

struct alignas(16) ray_t
{
    vec_t pos;
    vec_t inv_dir;
    vec_t fwd_dir;
};

ICF u32& uf(float& x) { return (u32&)x; }
ICF bool isect_fpu(const Fvector& min, const Fvector& max, const ray_t& ray, Fvector& coord)
{
    Fvector MaxT;
    MaxT.x = MaxT.y = MaxT.z = -1.0f;
    bool Inside = true;

    // Find candidate planes.
    if (ray.pos[0] < min[0])
    {
        coord[0] = min[0];
        Inside = FALSE;
        if (uf(ray.inv_dir[0]))
            MaxT[0] = (min[0] - ray.pos[0]) * ray.inv_dir[0]; // Calculate T distances to candidate planes
    }
    else if (ray.pos[0] > max[0])
    {
        coord[0] = max[0];
        Inside = FALSE;
        if (uf(ray.inv_dir[0]))
            MaxT[0] = (max[0] - ray.pos[0]) * ray.inv_dir[0]; // Calculate T distances to candidate planes
    }
    if (ray.pos[1] < min[1])
    {
        coord[1] = min[1];
        Inside = FALSE;
        if (uf(ray.inv_dir[1]))
            MaxT[1] = (min[1] - ray.pos[1]) * ray.inv_dir[1]; // Calculate T distances to candidate planes
    }
    else if (ray.pos[1] > max[1])
    {
        coord[1] = max[1];
        Inside = FALSE;
        if (uf(ray.inv_dir[1]))
            MaxT[1] = (max[1] - ray.pos[1]) * ray.inv_dir[1]; // Calculate T distances to candidate planes
    }
    if (ray.pos[2] < min[2])
    {
        coord[2] = min[2];
        Inside = FALSE;
        if (uf(ray.inv_dir[2]))
            MaxT[2] = (min[2] - ray.pos[2]) * ray.inv_dir[2]; // Calculate T distances to candidate planes
    }
    else if (ray.pos[2] > max[2])
    {
        coord[2] = max[2];
        Inside = FALSE;
        if (uf(ray.inv_dir[2]))
            MaxT[2] = (max[2] - ray.pos[2]) * ray.inv_dir[2]; // Calculate T distances to candidate planes
    }

    // Ray ray.pos inside bounding box
    if (Inside)
    {
        coord = ray.pos;
        return true;
    }

    // Get largest of the maxT's for final choice of intersection
    u32 WhichPlane = 0;
    if (MaxT[1] > MaxT[0])
        WhichPlane = 1;
    if (MaxT[2] > MaxT[WhichPlane])
        WhichPlane = 2;

    // Check final candidate actually inside box (if max < 0)
    if (uf(MaxT[WhichPlane]) & 0x80000000)
        return false;

    if (0 == WhichPlane)
    { // 1 & 2
        coord[1] = ray.pos[1] + MaxT[0] * ray.fwd_dir[1];
        if ((coord[1] < min[1]) || (coord[1] > max[1]))
            return false;
        coord[2] = ray.pos[2] + MaxT[0] * ray.fwd_dir[2];
        if ((coord[2] < min[2]) || (coord[2] > max[2]))
            return false;
        return true;
    }
    if (1 == WhichPlane)
    { // 0 & 2
        coord[0] = ray.pos[0] + MaxT[1] * ray.fwd_dir[0];
        if ((coord[0] < min[0]) || (coord[0] > max[0]))
            return false;
        coord[2] = ray.pos[2] + MaxT[1] * ray.fwd_dir[2];
        if ((coord[2] < min[2]) || (coord[2] > max[2]))
            return false;
        return true;
    }
    if (2 == WhichPlane)
    { // 0 & 1
        coord[0] = ray.pos[0] + MaxT[2] * ray.fwd_dir[0];
        if ((coord[0] < min[0]) || (coord[0] > max[0]))
            return false;
        coord[1] = ray.pos[1] + MaxT[2] * ray.fwd_dir[1];
        if ((coord[1] < min[1]) || (coord[1] > max[1]))
            return false;
        return true;
    }
    return false;
}

// turn those verbose intrinsics into something readable.
#define loadps(mem) _mm_load_ps((const float* const)(mem))
#define storess(ss, mem) _mm_store_ss((float* const)(mem), (ss))
#define minss _mm_min_ss
#define maxss _mm_max_ss
#define minps _mm_min_ps
#define maxps _mm_max_ps
#define mulps _mm_mul_ps
#define subps _mm_sub_ps
#define rotatelps(ps) _mm_shuffle_ps((ps), (ps), 0x39) // a,b,c,d -> b,c,d,a
#define muxhps(low, high) _mm_movehl_ps((low), (high)) // low{a,b,c,d}|high{e,f,g,h} = {c,d,g,h}

static constexpr float flt_plus_inf = std::numeric_limits<float>::infinity();
alignas(16) static constexpr float ps_cst_plus_inf[4] = { flt_plus_inf, flt_plus_inf, flt_plus_inf, flt_plus_inf },
                                   ps_cst_minus_inf[4] = { -flt_plus_inf, -flt_plus_inf, -flt_plus_inf, -flt_plus_inf };

ICF bool isect_sse(const aabb_t& box, const ray_t& ray, float& dist)
{
    // you may already have those values hanging around somewhere
    const __m128 plus_inf = loadps(ps_cst_plus_inf), minus_inf = loadps(ps_cst_minus_inf);

    // use whatever's appropriate to load.
    const __m128 box_min = loadps(&box.min), box_max = loadps(&box.max), pos = loadps(&ray.pos),
                 inv_dir = loadps(&ray.inv_dir);

    // use a div if inverted directions aren't available
    const __m128 l1 = mulps(subps(box_min, pos), inv_dir);
    const __m128 l2 = mulps(subps(box_max, pos), inv_dir);

    // the order we use for those min/max is vital to filter out
    // NaNs that happens when an inv_dir is +/- inf and
    // (box_min - pos) is 0. inf * 0 = NaN
    const __m128 filtered_l1a = minps(l1, plus_inf);
    const __m128 filtered_l2a = minps(l2, plus_inf);

    const __m128 filtered_l1b = maxps(l1, minus_inf);
    const __m128 filtered_l2b = maxps(l2, minus_inf);

    // now that we're back on our feet, test those slabs.
    __m128 lmax = maxps(filtered_l1a, filtered_l2a);
    __m128 lmin = minps(filtered_l1b, filtered_l2b);

    // unfold back. try to hide the latency of the shufps & co.
    const __m128 lmax0 = rotatelps(lmax);
    const __m128 lmin0 = rotatelps(lmin);
    lmax = minss(lmax, lmax0);
    lmin = maxss(lmin, lmin0);

    const __m128 lmax1 = muxhps(lmax, lmax);
    const __m128 lmin1 = muxhps(lmin, lmin);
    lmax = minss(lmax, lmax1);
    lmin = maxss(lmin, lmin1);

    const bool ret = _mm_comige_ss(lmax, _mm_setzero_ps()) & _mm_comige_ss(lmax, lmin);

    storess(lmin, &dist);
    // storess	(lmax, &rs.t_far);

    return ret;
}

#undef loadps
#undef storess
#undef minss
#undef maxss
#undef minps
#undef maxps
#undef mulps
#undef subps
#undef rotatelps
#undef muxhps

struct ray_visit_state
{
    detail::ray_hit_callback* on_hit;
    void* context;
    detail::RayLimit limit;
    bool stopped = false;
};

template <bool bUseSSE, bool bCull, bool bFirst, bool bNearest, bool bVisit = false, bool bFiltered = false>
class alignas(16) ray_collider
{
public:
    using Destination = std::conditional_t<bVisit, ray_visit_state, COLLIDER>;
    Destination* dest;
    TRI* tris;
    Fvector* verts;
    ray_filter_fn filter;
    void* filter_ctx;

    ray_t ray;
    float rRange;
    float rRange2;

    IC void _init(Destination* CL, Fvector* V, TRI* T, const Fvector& C, const Fvector& D, float R,
        ray_filter_fn F = nullptr, void* FCtx = nullptr)
    {
        dest = CL;
        tris = T;
        verts = V;
        filter = F;
        filter_ctx = FCtx;
        ray.pos.set(C);
        ray.inv_dir.set(1.f, 1.f, 1.f).div(D);
        ray.fwd_dir.set(D);
        rRange = R;
        rRange2 = R * R;
        if constexpr (!bUseSSE)
        {
            // for FPU - zero out inf
            if (_abs(D.x) > flt_eps)
            {
            }
            else
                ray.inv_dir.x = 0;
            if (_abs(D.y) > flt_eps)
            {
            }
            else
                ray.inv_dir.y = 0;
            if (_abs(D.z) > flt_eps)
            {
            }
            else
                ray.inv_dir.z = 0;
        }
    }

    // fpu
    ICF bool _box_fpu(const Fvector& bCenter, const Fvector& bExtents, Fvector& coord)
    {
        Fbox BB;
        BB.vMin.sub(bCenter, bExtents);
        BB.vMax.add(bCenter, bExtents);
        return isect_fpu(BB.vMin, BB.vMax, ray, coord);
    }
    // sse
    ICF bool _box_sse(const Fvector& bCenter, const Fvector& bExtents, float& dist)
    {
        aabb_t box;
        /*
            box.min.sub (bCenter,bExtents);	box.min.pad = 0;
            box.max.add	(bCenter,bExtents); box.max.pad = 0;
        */
        __m128 CN = _mm_unpacklo_ps(_mm_load_ss((float*)&bCenter.x), _mm_load_ss((float*)&bCenter.y));
        CN = _mm_movelh_ps(CN, _mm_load_ss((float*)&bCenter.z));
        __m128 EX = _mm_unpacklo_ps(_mm_load_ss((float*)&bExtents.x), _mm_load_ss((float*)&bExtents.y));
        EX = _mm_movelh_ps(EX, _mm_load_ss((float*)&bExtents.z));

        _mm_store_ps((float*)&box.min, _mm_sub_ps(CN, EX));
        _mm_store_ps((float*)&box.max, _mm_add_ps(CN, EX));

        return isect_sse(box, ray, dist);
    }

    IC bool _tri(u32* p, float& u, float& v, float& range)
    {
        Fvector edge1, edge2, tvec, pvec, qvec;
        float det, inv_det;

        // find vectors for two edges sharing vert0
        Fvector& p0 = verts[p[0]];
        Fvector& p1 = verts[p[1]];
        Fvector& p2 = verts[p[2]];
        edge1.sub(p1, p0);
        edge2.sub(p2, p0);
        // begin calculating determinant - also used to calculate U parameter
        // if determinant is near zero, ray lies in plane of triangle
        pvec.crossproduct(ray.fwd_dir, edge2);
        det = edge1.dotproduct(pvec);
        if constexpr (bCull)
        {
            if (det < EPS)
                return false;
            tvec.sub(ray.pos, p0); // calculate distance from vert0 to ray origin
            u = tvec.dotproduct(pvec); // calculate U parameter and test bounds
            if (u < 0.f || u > det)
                return false;
            qvec.crossproduct(tvec, edge1); // prepare to test V parameter
            v = ray.fwd_dir.dotproduct(qvec); // calculate V parameter and test bounds
            if (v < 0.f || u + v > det)
                return false;
            range = edge2.dotproduct(qvec); // calculate t, scale parameters, ray intersects triangle
            inv_det = 1.0f / det;
            range *= inv_det;
            u *= inv_det;
            v *= inv_det;
        }
        else
        {
            if (det > -EPS && det < EPS)
                return false;
            inv_det = 1.0f / det;
            tvec.sub(ray.pos, p0); // calculate distance from vert0 to ray origin
            u = tvec.dotproduct(pvec) * inv_det; // calculate U parameter and test bounds
            if (u < 0.0f || u > 1.0f)
                return false;
            qvec.crossproduct(tvec, edge1); // prepare to test V parameter
            v = ray.fwd_dir.dotproduct(qvec) * inv_det; // calculate V parameter and test bounds
            if (v < 0.0f || u + v > 1.0f)
                return false;
            range = edge2.dotproduct(qvec) * inv_det; // calculate t, ray intersects triangle
        }
        return true;
    }

    void _prim(u32 prim)
    {
        float u, v, r;
        if (!_tri(tris[prim].verts, u, v, r))
            return;
        if (r <= 0 || r > rRange)
            return;
        if constexpr (bFiltered)
        {
            if constexpr (bNearest)
            {
                if (dest->r_count() && r >= dest->r_begin()->range)
                    return;
            }
            if (!filter(prim, r, filter_ctx))
                return;
        }

        if constexpr (bVisit)
        {
            if (dest->on_hit(dest->context, prim, r))
                return;
            if (dest->limit == detail::RayLimit::Stop)
            {
                dest->stopped = true;
                return;
            }

            // Keep a small margin for rounding differences between the triangle and box tests.
            const float limit = r + std::max(EPS_L, r * EPS);
            if (limit < rRange)
            {
                rRange = limit;
                if constexpr (!bUseSSE)
                {
                    // The FPU box test compares squared world distances, not ray parameters.
                    const float length2 = std::max(1.f, ray.fwd_dir.square_magnitude());
                    rRange2 = std::min(rRange2, limit * limit * length2);
                }
            }
        }
        else if constexpr (bNearest)
        {
            if (dest->r_count())
            {
                RESULT& R = *dest->r_begin();
                if (r < R.range)
                {
                    R.id = prim;
                    R.range = r;
                    R.u = u;
                    R.v = v;
                    R.verts[0] = verts[tris[prim].verts[0]];
                    R.verts[1] = verts[tris[prim].verts[1]];
                    R.verts[2] = verts[tris[prim].verts[2]];
                    R.dummy = tris[prim].dummy;
                    rRange = r;
                    rRange2 = r * r;
                }
            }
            else
            {
                RESULT& R = dest->r_add();
                R.id = prim;
                R.range = r;
                R.u = u;
                R.v = v;
                R.verts[0] = verts[tris[prim].verts[0]];
                R.verts[1] = verts[tris[prim].verts[1]];
                R.verts[2] = verts[tris[prim].verts[2]];
                R.dummy = tris[prim].dummy;
                rRange = r;
                rRange2 = r * r;
            }
        }
        else
        {
            RESULT& R = dest->r_add();
            R.id = prim;
            R.range = r;
            R.u = u;
            R.v = v;
            R.verts[0] = verts[tris[prim].verts[0]];
            R.verts[1] = verts[tris[prim].verts[1]];
            R.verts[2] = verts[tris[prim].verts[2]];
            R.dummy = tris[prim].dummy;
        }
    }
    void _stab(const AABBNoLeafNode* node)
    {
        // Should help
        _mm_prefetch((char*)node->GetNeg(), _MM_HINT_NTA);

        // Actual ray/aabb test
        if constexpr (bUseSSE)
        {
            // use SSE
            float d;
            if (!_box_sse((Fvector&)node->mAABB.mCenter, (Fvector&)node->mAABB.mExtents, d))
                return;
            if (d > rRange)
                return;
        }
        else
        {
            // use FPU
            Fvector P;
            if (!_box_fpu((Fvector&)node->mAABB.mCenter, (Fvector&)node->mAABB.mExtents, P))
                return;
            if (P.distance_to_sqr(ray.pos) > rRange2)
                return;
        }

        // 1st chield
        if (node->HasLeaf())
            _prim(node->GetPrimitive());
        else
            _stab(node->GetPos());

        // Every ancestor checks after its first child. The second child is already the tail of this subtree.
        if constexpr (bVisit)
        {
            if (dest->stopped)
                return;
        }
        else if constexpr (bFirst)
        {
            if (dest->r_count())
                return;
        }

        // 2nd chield
        if (node->HasLeaf2())
            _prim(node->GetPrimitive2());
        else
            _stab(node->GetNeg());
    }
};

void detail::visit_ray_culled(const MODEL& model, const Fvector& start, const Fvector& dir, float range,
    ray_hit_callback* on_hit, void* context, RayLimit limit)
{
    ZoneScoped;
    model.syncronize();
    if (!model.tree)
        return;

    const auto* tree = static_cast<const AABBNoLeafTree*>(model.tree->GetTree());
    ray_visit_state state{ on_hit, context, limit };
    if (CPU::HasSSE)
    {
        ray_collider<true, true, false, false, true> rc;
        rc._init(&state, model.verts, model.tris, start, dir, range);
        rc._stab(tree->GetNodes());
    }
    else
    {
        ray_collider<false, true, false, false, true> rc;
        rc._init(&state, model.verts, model.tris, start, dir, range);
        rc._stab(tree->GetNodes());
    }
}

struct ActiveRayFilter
{
    ray_filter_fn fn{nullptr};
    void* ctx{nullptr};
};

static thread_local ActiveRayFilter s_active_ray_filter{};

template <bool bUseSSE, bool bCull, bool bFirst, bool bNearest>
static void run_filtered_ray(COLLIDER* dest, const AABBNoLeafNode* root, Fvector* verts, TRI* tris,
    const Fvector& r_start, const Fvector& r_dir, float r_range, ray_filter_fn filter, void* ctx)
{
    ray_collider<bUseSSE, bCull, bFirst, bNearest, false, true> RC;
    RC._init(dest, verts, tris, r_start, r_dir, r_range, filter, ctx);
    RC._stab(root);
}

template <bool bUseSSE>
static void dispatch_filtered_ray(COLLIDER* dest, u32 ray_mode, const AABBNoLeafNode* root, Fvector* verts, TRI* tris,
    const Fvector& r_start, const Fvector& r_dir, float r_range, ray_filter_fn filter, void* ctx)
{
    if (ray_mode & OPT_CULL)
    {
        if (ray_mode & OPT_ONLYFIRST)
        {
            if (ray_mode & OPT_ONLYNEAREST)
                run_filtered_ray<bUseSSE, true, true, true>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
            else
                run_filtered_ray<bUseSSE, true, true, false>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
        }
        else
        {
            if (ray_mode & OPT_ONLYNEAREST)
                run_filtered_ray<bUseSSE, true, false, true>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
            else
                run_filtered_ray<bUseSSE, true, false, false>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
        }
    }
    else
    {
        if (ray_mode & OPT_ONLYFIRST)
        {
            if (ray_mode & OPT_ONLYNEAREST)
                run_filtered_ray<bUseSSE, false, true, true>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
            else
                run_filtered_ray<bUseSSE, false, true, false>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
        }
        else
        {
            if (ray_mode & OPT_ONLYNEAREST)
                run_filtered_ray<bUseSSE, false, false, true>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
            else
                run_filtered_ray<bUseSSE, false, false, false>(dest, root, verts, tris, r_start, r_dir, r_range, filter, ctx);
        }
    }
}

void ray_query_filtered(COLLIDER& dest, u32 ray_mode, const MODEL* m_def, const Fvector& r_start,
    const Fvector& r_dir, float r_range, ray_filter_fn filter, void* ctx)
{
    if (!m_def)
    {
        dest.r_clear();
        return;
    }
    struct Guard
    {
        ActiveRayFilter prev;
        Guard(ray_filter_fn f, void* c) : prev(s_active_ray_filter)
        {
            s_active_ray_filter = {f, c};
        }
        ~Guard() { s_active_ray_filter = prev; }
    };
    Guard guard(filter, ctx);
    dest.ray_query(ray_mode, m_def, r_start, r_dir, r_range);
}

void COLLIDER::ray_query(u32 ray_mode, const MODEL* m_def, const Fvector& r_start, const Fvector& r_dir, float r_range)
{
    ZoneScoped;
    const ActiveRayFilter active = s_active_ray_filter;
    if (active.fn)
        s_active_ray_filter = {};

    m_def->syncronize();
    if (!m_def->tree)
    {
        r_clear();
        return;
    }

    // Get nodes
    const AABBNoLeafTree* T = (const AABBNoLeafTree*)m_def->tree->GetTree();
    const AABBNoLeafNode* N = T->GetNodes();
    r_clear();

    if (active.fn)
    {
        if (CPU::HasSSE)
            dispatch_filtered_ray<true>(this, ray_mode, N, m_def->verts, m_def->tris, r_start, r_dir, r_range,
                active.fn, active.ctx);
        else
            dispatch_filtered_ray<false>(this, ray_mode, N, m_def->verts, m_def->tris, r_start, r_dir, r_range,
                active.fn, active.ctx);
        return;
    }

    if (CPU::HasSSE)
    {
        // SSE
        // Binary dispatcher
        if (ray_mode & OPT_CULL)
        {
            if (ray_mode & OPT_ONLYFIRST)
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<true, true, true, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<true, true, true, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
            else
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<true, true, false, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<true, true, false, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
        }
        else
        {
            if (ray_mode & OPT_ONLYFIRST)
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<true, false, true, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<true, false, true, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
            else
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<true, false, false, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<true, false, false, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
        }
    }
    else
    {
        // FPU
        // Binary dispatcher
        if (ray_mode & OPT_CULL)
        {
            if (ray_mode & OPT_ONLYFIRST)
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<false, true, true, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<false, true, true, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
            else
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<false, true, false, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<false, true, false, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
        }
        else
        {
            if (ray_mode & OPT_ONLYFIRST)
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<false, false, true, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<false, false, true, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
            else
            {
                if (ray_mode & OPT_ONLYNEAREST)
                {
                    ray_collider<false, false, false, true> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
                else
                {
                    ray_collider<false, false, false, false> RC;
                    RC._init(this, m_def->verts, m_def->tris, r_start, r_dir, r_range);
                    RC._stab(N);
                }
            }
        }
    }
}
} // namespace CDB
