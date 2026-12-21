#include "stdafx.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "IGame_Level.h"
#include "xr_collide_form.h"
#include <atomic>
#include "xr_object.h"
#include "xrCDB/xr_area.h"
#include "Common/LevelStructure.hpp"
#include "xrCore/FMesh.hpp"
#include "xrCDB/Frustum.h"

#include "Include/xrRender/Kinematics.h"
#include "xrCore/Animation/Bone.hpp"

// The rejection test uses the same division and separate multiply/add as scalar Pick2.
#if defined(XR_ARCHITECTURE_X64) && !defined(__FMA__) && !defined(__AVX2__) && !defined(__FAST_MATH__)
#include <emmintrin.h>
#define XR_SKELETON_SSE2_PICK
#endif

#ifdef DEBUG
IC float DET(const Fmatrix& a)
{
    return ((a._11 * (a._22 * a._33 - a._23 * a._32) - a._12 * (a._21 * a._33 - a._23 * a._31) +
        a._13 * (a._21 * a._32 - a._22 * a._31)));
}
#include "ObjectDump.h"
#endif

using namespace collide;

void CCF_Skeleton::SElement::center(Fvector& center) const
{
    switch (type)
    {
    case SBoneShape::stBox:
        center.set(-b_IM.c.dotproduct(b_IM.i), -b_IM.c.dotproduct(b_IM.j), -b_IM.c.dotproduct(b_IM.k));
        break;
    case SBoneShape::stSphere: center.set(s_sphere.P); break;
    case SBoneShape::stCylinder: center.set(c_cylinder.m_center); break;
    default: NODEFAULT;
    }
}

bool CCF_Skeleton::SElement::surface_normal(const Fvector& point, Fvector& normal) const
{
    switch (type)
    {
    case SBoneShape::stBox:
    {
        // The point in the box space; the face is the axis where the point is the nearest to the box side (the
        // biggest |coordinate| / half size). b_IM is world -> box, its inverse turns the axis back into the world
        Fvector local;
        b_IM.transform_tiny(local, point);
        int axis = -1;
        float best = -1.f;
        for (int a = 0; a < 3; ++a)
        {
            if (b_hsize[a] <= EPS_S)
                continue;
            const float ratio = _abs(local[a]) / b_hsize[a];
            if (ratio > best)
            {
                best = ratio;
                axis = a;
            }
        }
        if (axis < 0)
            return false;
        Fvector local_normal{0.f, 0.f, 0.f};
        local_normal[axis] = local[axis] < 0.f ? -1.f : 1.f;
        Fmatrix box_to_world;
        if (!box_to_world.invert_b(b_IM))
            return false;
        box_to_world.transform_dir(normal, local_normal);
        break;
    }
    case SBoneShape::stSphere: normal.sub(point, s_sphere.P); break;
    case SBoneShape::stCylinder:
    {
        // The cap when the point is past the half height relatively more than past the radius, else the side
        const Fvector& dir = c_cylinder.m_direction;
        Fvector v;
        v.sub(point, c_cylinder.m_center);
        const float along = v.dotproduct(dir);
        Fvector radial;
        radial.mad(v, dir, -along);
        const float half = c_cylinder.m_height * 0.5f;
        const float cap = half > EPS_S ? _abs(along) / half : 0.f;
        const float side = c_cylinder.m_radius > EPS_S ? radial.magnitude() / c_cylinder.m_radius : 0.f;
        if (cap >= side)
            normal.set(dir).mul(along < 0.f ? -1.f : 1.f);
        else
            normal.set(radial);
        break;
    }
    default: return false;
    }
    if (!_valid(normal) || normal.square_magnitude() < EPS_S)
        return false;
    normal.normalize();
    return true;
}

bool CCF_Skeleton::_ElementNormal(u16 elem_id, const Fvector& point, Fvector& normal)
{
    std::lock_guard<std::mutex> guard(m_skeletonQueryCS);
    const auto it = std::lower_bound(elements.begin(), elements.end(), elem_id, [](const SElement& E, u16 elem)
    {
        return E.elem_id < elem;
    });
    if (it == elements.end() || it->elem_id != elem_id || !it->valid())
        return false;
    return it->surface_normal(point, normal);
}

bool CCF_Skeleton::_ElementCenter(u16 elem_id, Fvector& e_center)
{
    std::lock_guard<std::mutex> guard(m_skeletonQueryCS);
    const auto it = std::lower_bound(elements.begin(), elements.end(), elem_id, [](const SElement& E, u16 elem)
    {
        return E.elem_id < elem;
    });
    // end(): no element with this id (ray_pick_surface asks it after _ElementNormal failed - the id may be missing)
    if (it != elements.end() && it->elem_id == elem_id)
    {
        it->center(e_center);
        return true;
    }
    return false;
}

IC bool RAYvsOBB(const Fmatrix& IM, const Fvector& b_hsize, const Fvector& S, const Fvector& D, float& R, bool bCull)
{
    Fbox E = {-b_hsize.x, -b_hsize.y, -b_hsize.z, b_hsize.x, b_hsize.y, b_hsize.z};
    // XForm world-2-local
    Fvector SL, DL, PL;
    IM.transform_tiny(SL, S);
    IM.transform_dir(DL, D);

#ifdef XR_SKELETON_SSE2_PICK
    // Evaluate Pick2's three candidate planes together on SSE2. Only reject misses.
    // Keep the original Pick2 for entry coordinates, ties, inside hits and signed zeros.
    const __m128 s = _mm_set_ps(0.f, SL.z, SL.y, SL.x);
    const __m128 d = _mm_set_ps(1.f, DL.z, DL.y, DL.x);
    const __m128 hi = _mm_set_ps(0.f, b_hsize.z, b_hsize.y, b_hsize.x);
    const __m128 lo = _mm_sub_ps(_mm_setzero_ps(), hi);
    const __m128 below = _mm_cmplt_ps(s, lo);
    const __m128 outside = _mm_or_ps(below, _mm_cmpgt_ps(s, hi));
    if (_mm_movemask_ps(outside) && !_mm_movemask_ps(_mm_cmpeq_ps(d, _mm_setzero_ps())))
    {
        const __m128 plane = _mm_or_ps(_mm_and_ps(below, lo), _mm_andnot_ps(below, hi));
        const __m128 t = _mm_div_ps(_mm_sub_ps(plane, s), d);
        const __m128 times = _mm_or_ps(_mm_and_ps(outside, t), _mm_andnot_ps(outside, _mm_set1_ps(-1.f)));
        const __m128 xy = _mm_max_ss(times, _mm_shuffle_ps(times, times, _MM_SHUFFLE(1, 1, 1, 1)));
        const __m128 xyz = _mm_max_ss(xy, _mm_shuffle_ps(times, times, _MM_SHUFFLE(2, 2, 2, 2)));
        const __m128 last = _mm_shuffle_ps(xyz, xyz, _MM_SHUFFLE(0, 0, 0, 0));
        if (_mm_cvtss_f32(last) < 0.f)
            return false;
        const __m128 point = _mm_add_ps(s, _mm_mul_ps(last, d));
        const __m128 miss = _mm_or_ps(_mm_cmplt_ps(point, lo), _mm_cmpgt_ps(point, hi));
        // Pick2 only checks the other two coordinates. Never veto a tied candidate.
        if (_mm_movemask_ps(_mm_and_ps(miss, _mm_cmplt_ps(times, last))) & 7)
            return false;
    }
#endif
    // Actual test
    Fbox::ERP_Result rp_res = E.Pick2(SL, DL, PL);
    if ((rp_res == Fbox::rpOriginOutside) || (!bCull && (rp_res == Fbox::rpOriginInside)))
    {
        float d = PL.distance_to_sqr(SL);
        if (d < R * R)
        {
            R = _sqrt(d);
            VERIFY(R >= 0.f);
            return true;
        }
    }
    return false;
}
IC bool RAYvsSPHERE(const Fsphere& s_sphere, const Fvector& S, const Fvector& D, float& R, bool bCull)
{
    Fsphere::ERP_Result rp_res = s_sphere.intersect(S, D, R);
    VERIFY(R >= 0.f);
    return ((rp_res == Fsphere::rpOriginOutside) || (!bCull && (rp_res == Fsphere::rpOriginInside)));
}
IC bool RAYvsCYLINDER(const Fcylinder& c_cylinder, const Fvector& S, const Fvector& D, float& R, bool bCull)
{
    // Actual test
    Fcylinder::ERP_Result rp_res = c_cylinder.intersect(S, D, R);
    VERIFY(R >= 0.f);
    return ((rp_res == Fcylinder::rpOriginOutside) || (!bCull && (rp_res == Fcylinder::rpOriginInside)));
}

CCF_Skeleton::CCF_Skeleton(IGameObject* O) : ICollisionForm(O, cftObject)
{
    // getVisData
    IRenderVisual* pVisual = O->Visual();
    VERIFY3(PKinematics(pVisual), "Can't create skeleton without Kinematics.", O->cNameVisual().c_str());
    // bv_box.set (K->vis.box);
    bv_box.set(pVisual->getVisData().box);
    bv_box.getsphere(bv_sphere.P, bv_sphere.R);
    vis_mask = 0;
}

namespace
{
// Keep the cost of timing individual primitives out of the stage-only run.
// All accumulators are local to the thread executing ObjectHandler.
struct SkeletonRayProfile
{
    static bool shapes()
    {
        static const bool enabled = strstr(Core.Params, "-oh_ray_shapes") != nullptr;
        return enabled;
    }

    static bool active()
    {
#if XR_PERF_METRICS
        static const bool enabled = shapes() || strstr(Core.Params, "-oh_ray_profile") != nullptr;
        return enabled && xray::perf::TlFfCaller() == xray::perf::ff_caller::ObjectHandler;
#else
        return false;
#endif
    }

    struct Primitive
    {
        u32 tests{}, hits{};
        u64 ticks{};
    };
    Primitive box, sphere, cylinder;
    u32 calls{}, samples{}, slowLocks{}, busy{}, topBuilds{}, misses{}, cold{}, maskChanges{}, hitQueries{};
    u32 builds{}, rebuilds{}, bones{}, slots{};
    u64 total{}, acquire{}, lockMax{}, top{}, bounds{}, state{}, build{}, pick{}, warmPick{}, release{};
    u64 allBuild{}, buildMax{}, calculate{}, prepare{}, transforms{}, clockCost{};

    static SkeletonRayProfile& get()
    {
        thread_local SkeletonRayProfile profile;
        return profile;
    }

    static bool sample()
    {
        // Avoid aliasing fixed-size groups of NPCs, without touching the game RNG.
        thread_local u32 seed = 0x9e3779b9u;
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 27) == 0;
    }

    static double us(u64 ticks) { return xray::perf::TicksToMilliseconds(ticks) * 1000.; }

    void flush()
    {
        Msg("* [oh_ray] shapes=%d calls=%u samples=%u slow_locks=%u busy=%u top_builds=%u misses=%u "
            "cold=%u mask_changes=%u hits=%u slots=%u total_us=%.3f lock_us=%.3f max_lock_us=%.3f "
            "top_us=%.3f bounds_us=%.3f state_us=%.3f build_us=%.3f pick_us=%.3f warm_pick_us=%.3f "
            "release_us=%.3f clock_us=%.3f",
            int(shapes()), calls, samples, slowLocks, busy, topBuilds, misses, cold, maskChanges, hitQueries, slots,
            us(total), us(acquire), us(lockMax), us(top), us(bounds), us(state), us(build), us(pick), us(warmPick),
            us(release), us(clockCost));
        Msg("* [oh_ray_build] builds=%u rebuilds=%u bones=%u total_us=%.3f max_us=%.3f "
            "calculate_us=%.3f prepare_us=%.3f transforms_us=%.3f",
            builds, rebuilds, bones, us(allBuild), us(buildMax), us(calculate), us(prepare), us(transforms));
        if (shapes())
            Msg("* [oh_ray_shapes] boxes=%u box_hits=%u box_us=%.3f spheres=%u sphere_hits=%u sphere_us=%.3f "
                "cylinders=%u cylinder_hits=%u cylinder_us=%.3f",
                box.tests, box.hits, us(box.ticks), sphere.tests, sphere.hits, us(sphere.ticks),
                cylinder.tests, cylinder.hits, us(cylinder.ticks));
        *this = {};
    }
};
} // namespace

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
namespace xray::ray_poses
{
u32 trial(u32 frame)
{
    static const char* const flag = strstr(Core.Params, "-oh_pose_cycle");
    static const bool enabled = flag && strstr(Core.Params, "-game_join_stats") &&
        strstr(Core.Params, "-oh_build_poses") && strstr(Core.Params, "-oh_pose_fast");
    if (!enabled)
        return 0;

    // Balance three adjacent frames without using the game's random generator.
    // Vary the permutation to avoid locking an arm to a periodic AI update.
    static const u32 seed = u32(atoi(flag + sizeof("-oh_pose_cycle") - 1));
    u32 group = frame / 3 + seed;
    group = (group ^ (group >> 16)) * 0x7feb352du;
    group = (group ^ (group >> 15)) * 0x846ca68bu;
    group ^= group >> 16;
    return 1 + (group % 3 + (frame % 3) * (1 + (group >> 31))) % 3;
}

namespace
{
struct Cell
{
    std::mutex guard;
    std::atomic<u64> token{};
    uintptr_t key{};
    CCF_Skeleton* form{};
    CCF_Skeleton::RaySnapshot shape;
};

Cell& cell(uintptr_t key)
{
    static Cell table[4096];
    return table[((key >> 4) ^ (key >> 16)) & 4095];
}

bool fastEnabled()
{
    static const bool enabled = strstr(Core.Params, "-oh_pose_fast") && strstr(Core.Params, "-oh_build_poses");
    if (!enabled)
        return false;
    const u32 arm = trial(Device.dwFrame);
    return arm == 0 || arm == 3;
}

// BuildState is the sole writer of the primitive array. Both stamping and
// validation hold m_skeletonQueryCS. Aliases only force a full comparison.
std::atomic<u64>& revision(const CCF_Skeleton* form)
{
    static std::atomic<u64> versions[16384]{};
    const auto key = reinterpret_cast<uintptr_t>(form);
    return versions[((key >> 4) ^ (key >> 18)) & 16383];
}

thread_local u32 fastCount{}, fallbackCount{}, errors{};
std::atomic<u64> window{}, cost{};
std::atomic<u32> published{}, collisions{}, busy{};
}

void begin(u32 frame)
{
    // One producer of windows, possibly many concurrent skeleton builders.
    static u32 generation{};
    window.store(0, std::memory_order_release);
    cost = 0;
    published = 0;
    collisions = 0;
    busy = 0;
    if (!++generation)
        ++generation;
    window.store((u64(generation) << 32) | frame, std::memory_order_release);
}

Report finish()
{
    const auto token = window.exchange(0, std::memory_order_acq_rel);
    Report report{token, cost.load(), published.load(), collisions.load(), busy.load(), fastCount, fallbackCount, errors};
    fastCount = fallbackCount = errors = 0;
    return report;
}

// Called under m_skeletonQueryCS, after the last primitive has been updated.
// The reader never locks a skeleton. Contention only loses speculation.
static void publish(u64 token, uintptr_t key, CCF_Skeleton* form, const CCF_Skeleton::ElementVec& elements,
    const Fsphere& local, const Fmatrix& transform)
{
    const auto start = xray::perf::Ticks();
    auto& slot = cell(key);
    std::unique_lock lock(slot.guard, std::try_to_lock);
    if (!lock || window.load(std::memory_order_acquire) != token)
    {
        ++busy;
        return;
    }
    if (slot.token.load(std::memory_order_relaxed) == token && slot.key != key)
        ++collisions;
    slot.key = key;
    slot.form = form;
    slot.shape.frame = u32(token);
    slot.shape.source = form;
    slot.shape.revision = fastEnabled() ? revision(form).load(std::memory_order_relaxed) : 0;
    transform.transform_tiny(slot.shape.bounds.P, local.P);
    slot.shape.bounds.R = local.R;
    slot.shape.elements = elements;
    slot.token.store(token, std::memory_order_release);
    ++published;
    cost.fetch_add(xray::perf::Ticks() - start, std::memory_order_relaxed);
}

CCF_Skeleton* take(u64 token, uintptr_t key, CCF_Skeleton::RaySnapshot& out)
{
    auto& slot = cell(key);
    if (!token || slot.token.load(std::memory_order_acquire) != token)
        return nullptr;
    std::unique_lock lock(slot.guard, std::try_to_lock);
    if (!lock || slot.token.load(std::memory_order_relaxed) != token || slot.key != key)
        return nullptr;
    // Retain capacity on the builder. The worker pays for private storage
    // and can outlive the next frame without pinning a cache entry.
    out = slot.shape;
    slot.token.store(0, std::memory_order_release);
    return slot.form;
}
}
#endif

void CCF_Skeleton::BuildState()
{
    // Time every build, including the ones outside the sampled queries.
    auto* profile = SkeletonRayProfile::active() ? &SkeletonRayProfile::get() : nullptr;
    const u64 entered = profile ? xray::perf::Ticks() : 0;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    // Invalidate even outside the publishing window and on same-frame mask changes.
    if (xray::ray_poses::fastEnabled())
        xray::ray_poses::revision(this).fetch_add(1, std::memory_order_relaxed);
#endif
    dwFrame = Device.dwFrame;
    IRenderVisual* pVisual = owner->Visual();
    IKinematics* K = PKinematics(pVisual);
    {
        PERF_BONE_CALLER(xray::perf::bone::Ccf);
        K->CalculateBones();
    }
    const u64 calculated = profile ? xray::perf::Ticks() : 0;
    const Fmatrix& L2W = owner->XFORM();

    if (vis_mask != K->LL_GetBonesVisible())
    {
        if (profile)
            ++profile->rebuilds;
        vis_mask = K->LL_GetBonesVisible();
        elements.clear();
        bv_box.set(pVisual->getVisData().box);
        bv_box.getsphere(bv_sphere.P, bv_sphere.R);
        for (u16 i = 0; i < K->LL_BoneCount(); i++)
        {
            if (!K->LL_GetBoneVisible(i))
                continue;
            SBoneShape& shape = K->LL_GetData(i).shape;
            if (SBoneShape::stNone == shape.type)
                continue;
            if (shape.flags.is(SBoneShape::sfNoPickable))
                continue;
            elements.push_back(SElement(i, shape.type));
        }
    }

    const u64 prepared = profile ? xray::perf::Ticks() : 0;
    const auto update = [&](SElement* I, const SBoneShape& shape, const Fmatrix& Mbone)
    {
        Fmatrix ME, T, TW;

        VERIFY2(DET(Mbone) > EPS,
            (make_string("0 scale bone matrix, %d \n", I->elem_id) + dbg_object_full_dump_string(owner)).c_str());

        switch (I->type)
        {
        case SBoneShape::stBox:
        {
            const Fobb& B = shape.box;
            B.xform_get(ME);

            // VERIFY2( DET(ME)>EPS, ( make_string("0 scale bone matrix, %d \n", I->elem_id ) +
            // dbg_object_full_dump_string( owner ) ).c_str() );

            I->b_hsize.set(B.m_halfsize);
            // prepare matrix World to Element
            T.mul_43(Mbone, ME); // model space
            TW.mul_43(L2W, T); // world space
            bool b = I->b_IM.invert_b(TW);
            // check matrix validity
            if (!b)
            {
                Msg("! ERROR: invalid bone xform . Bone disabled.");
                Msg("! ERROR: bone_id=[%d], world_pos[%f,%f,%f]", I->elem_id, VPUSH(TW.c));
                Msg("visual name %s", owner->cNameVisual().c_str());
                Msg("object name %s", owner->cName().c_str());
#ifdef DEBUG
                Msg(dbg_object_full_dump_string(owner).c_str());
#endif //#ifdef DEBUG
                I->elem_id = u16(-1); //. hack - disable invalid bone
            }
        }
        break;
        case SBoneShape::stSphere:
        {
            const Fsphere& S = shape.sphere;
            Mbone.transform_tiny(I->s_sphere.P, S.P);
            L2W.transform_tiny(I->s_sphere.P);
            I->s_sphere.R = S.R;
        }
        break;
        case SBoneShape::stCylinder:
        {
            const Fcylinder& C = shape.cylinder;
            auto& c_cylinder = I->c_cylinder;
            Mbone.transform_tiny(c_cylinder.m_center, C.m_center);
            L2W.transform_tiny(c_cylinder.m_center);
            Mbone.transform_dir(c_cylinder.m_direction, C.m_direction);
            L2W.transform_dir(c_cylinder.m_direction);
            c_cylinder.m_height = C.m_height;
            c_cylinder.m_radius = C.m_radius;
        }
        break;
        }
    };

    // Resolve a small group of inputs before doing the transforms so independent
    // bone loads can overlap. References never outlive this locked pose update.
    constexpr size_t batchSize = 8;
    struct BoneInput
    {
        const SBoneShape* shape;
        const Fmatrix* transform;
    };
    BoneInput inputs[batchSize];
    for (size_t base = 0; base < elements.size(); base += batchSize)
    {
        const size_t count = std::min(batchSize, elements.size() - base);
        for (size_t i = 0; i < count; ++i)
        {
            const auto& element = elements[base + i];
            if (!element.valid())
            {
                inputs[i].shape = nullptr;
                continue;
            }
            const auto id = element.elem_id;
            inputs[i] = { &K->LL_GetData(id).shape, &K->LL_GetTransform(id) };
#ifdef XR_SKELETON_SSE2_PICK
            _mm_prefetch(reinterpret_cast<const char*>(inputs[i].shape), _MM_HINT_T0);
            _mm_prefetch(reinterpret_cast<const char*>(inputs[i].transform), _MM_HINT_T0);
#endif
        }
        for (size_t i = 0; i < count; ++i)
        {
            if (inputs[i].shape)
                update(&elements[base + i], *inputs[i].shape, *inputs[i].transform);
        }
    }
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    const auto token = xray::ray_poses::window.load(std::memory_order_acquire);
    if (token && u32(token) == dwFrame && dwFrameTL == dwFrame && !elements.empty() && elements.size() <= 64)
        xray::ray_poses::publish(token, reinterpret_cast<uintptr_t>(static_cast<ISpatial*>(owner)), this,
            elements, bv_sphere, L2W);
#endif
    if (profile)
    {
        const u64 end = xray::perf::Ticks();
        ++profile->builds;
        profile->bones += u32(elements.size());
        profile->allBuild += end - entered;
        profile->buildMax = std::max(profile->buildMax, end - entered);
        profile->calculate += calculated - entered;
        profile->prepare += prepared - calculated;
        profile->transforms += end - prepared;
    }
}

void CCF_Skeleton::BuildTopLevel()
{
    dwFrameTL = Device.dwFrame;
    IRenderVisual* K = owner->Visual();
    vis_data& vis = K->getVisData();
    Fbox& B = vis.box;
    bv_box.vMin.average(B.vMin);
    bv_box.vMax.average(B.vMax);
    bv_box.grow(0.05f);
    bv_sphere.P.average(vis.sphere.P);
    bv_sphere.R += vis.sphere.R;
    bv_sphere.R *= 0.5f;
    VERIFY(_valid(bv_sphere));
}

namespace
{
NO_INLINE bool ray_hits_skeleton_bounds(const Fsphere& sphere, const ray_defs& ray)
{
    float distance = ray.range;
    float intersections[2];
    int count;
    const auto hit = sphere.intersect(ray.start, ray.dir, distance, count, intersections);
    return hit != Fsphere::rpNone && (hit != Fsphere::rpOriginOutside || !(intersections[0] > distance));
}

using EmitSkeletonHit = void (*)(void*, float, u16);

// Both paths use the same compiled intersection code. Only publication of a hit differs.
template <bool detail = false>
NO_INLINE bool ray_pick_skeleton_elements(const CCF_Skeleton::ElementVec& elements, const ray_defs& Q,
    void* output, EmitSkeletonHit emit)
{
    bool bHIT = false;
    for (auto I = elements.begin(); I != elements.end(); ++I)
    {
        if (!I->valid())
            continue;
        bool res = false;
        float range = Q.range;
        const u64 start = detail ? xray::perf::Ticks() : 0;
        switch (I->type)
        {
        case SBoneShape::stBox:
            res = RAYvsOBB(I->b_IM, I->b_hsize, Q.start, Q.dir, range, Q.flags & CDB::OPT_CULL);
            break;
        case SBoneShape::stSphere:
            res = RAYvsSPHERE(I->s_sphere, Q.start, Q.dir, range, Q.flags & CDB::OPT_CULL);

            break;
        case SBoneShape::stCylinder:
            res = RAYvsCYLINDER(I->c_cylinder, Q.start, Q.dir, range, Q.flags & CDB::OPT_CULL);
            break;
        }
        if constexpr (detail)
        {
            const u64 elapsed = xray::perf::Ticks() - start;
            auto& profile = SkeletonRayProfile::get();
            auto& shape = I->type == SBoneShape::stBox ? profile.box :
                I->type == SBoneShape::stSphere ? profile.sphere : profile.cylinder;
            ++shape.tests;
            shape.hits += res;
            shape.ticks += elapsed;
        }
        if (res)
        {
            bHIT = true;
            emit(output, range, I->elem_id);
            if (Q.flags & CDB::OPT_ONLYFIRST)
                break;
        }
    }
    return bHIT;
}

struct SkeletonHitOutput
{
    rq_results& results;
    IGameObject* owner;
    bool nearest;
};

void append_skeleton_hit(void* output, float range, u16 bone)
{
    auto& out = *static_cast<SkeletonHitOutput*>(output);
    out.results.append_result(out.owner, range, bone, out.nearest);
}

template <class T>
bool same_skeleton_value(const T& a, const T& b)
{
    return memcmp(&a, &b, sizeof(T)) == 0;
}

bool same_skeleton_element(const CCF_Skeleton::SElement& a, const CCF_Skeleton::SElement& b)
{
    if (a.type != b.type || a.elem_id != b.elem_id)
        return false;
    if (!a.valid())
        return true;
    switch (a.type)
    {
    case SBoneShape::stBox:
        return same_skeleton_value(a.b_IM.i, b.b_IM.i) && same_skeleton_value(a.b_IM.j, b.b_IM.j) &&
            same_skeleton_value(a.b_IM.k, b.b_IM.k) && same_skeleton_value(a.b_IM.c, b.b_IM.c) &&
            same_skeleton_value(a.b_hsize, b.b_hsize);
    case SBoneShape::stSphere:
        return same_skeleton_value(a.s_sphere.P, b.s_sphere.P) && same_skeleton_value(a.s_sphere.R, b.s_sphere.R);
    case SBoneShape::stCylinder:
        return same_skeleton_value(a.c_cylinder.m_center, b.c_cylinder.m_center) &&
            same_skeleton_value(a.c_cylinder.m_direction, b.c_cylinder.m_direction) &&
            same_skeleton_value(a.c_cylinder.m_height, b.c_cylinder.m_height) &&
            same_skeleton_value(a.c_cylinder.m_radius, b.c_cylinder.m_radius);
    default:
        return false;
    }
}
} // namespace

bool CCF_Skeleton::_RayQuery(const collide::ray_defs& Q, collide::rq_results& R)
{
    ZoneScoped;

    using Profile = SkeletonRayProfile;
    using xray::perf::Ticks;
    auto query = [&](auto measure) -> bool
    {
        constexpr bool timed = decltype(measure)::value;
        auto* p = timed ? &Profile::get() : nullptr;
        const bool detail = timed && Profile::shapes();
        const u64 start = timed ? Ticks() : 0;
        std::unique_lock lock(m_skeletonQueryCS, std::defer_lock);
        if (detail && !lock.try_lock())
        {
            ++p->busy;
            lock.lock();
        }
        else if (!detail)
            lock.lock();
        const u64 locked = timed ? Ticks() : 0;
        const bool refresh = dwFrameTL != Device.dwFrame;
        if (refresh)
            BuildTopLevel();
        const u64 updated = timed ? Ticks() : 0;

        Fsphere sphere;
        owner->XFORM().transform_tiny(sphere.P, bv_sphere.P);
        sphere.R = bv_sphere.R;
        const bool passed = ray_hits_skeleton_bounds(sphere, Q);
        const u64 tested = timed ? Ticks() : 0;
        u64 checked = tested, built = tested, picked = tested;
        bool cold = false, changed = false, hit = false;
        u32 slots = 0;
        if (passed)
        {
            cold = dwFrame != Device.dwFrame;
            if (!cold)
            {
                IKinematics* K = PKinematics(owner->Visual());
                changed = K && K->LL_GetBonesVisible() != vis_mask;
                if (changed)
                    dwFrame = Device.dwFrame - 1;
            }
            if constexpr (timed)
                checked = built = Ticks();
            if (cold || changed)
            {
                BuildState();
                if constexpr (timed)
                    built = Ticks();
            }
            SkeletonHitOutput output{R, owner, !!(Q.flags & CDB::OPT_ONLYNEAREST)};
            hit = detail ? ray_pick_skeleton_elements<true>(elements, Q, &output, append_skeleton_hit) :
                ray_pick_skeleton_elements(elements, Q, &output, append_skeleton_hit);
            if constexpr (timed)
            {
                picked = Ticks();
                slots = u32(elements.size());
            }
        }
        if constexpr (timed)
        {
            lock.unlock();
            const u64 end = Ticks();
            const u64 clockEnd = Ticks();
            ++p->samples;
            p->clockCost += clockEnd - end;
            p->total += end - start;
            p->acquire += locked - start;
            p->lockMax = std::max(p->lockMax, locked - start);
            p->slowLocks += Profile::us(locked - start) >= 1.;
            p->topBuilds += refresh;
            p->misses += !passed;
            p->cold += cold;
            p->maskChanges += changed;
            p->hitQueries += hit;
            p->slots += slots;
            p->top += updated - locked;
            p->bounds += tested - updated;
            p->state += checked - tested;
            p->build += built - checked;
            p->pick += picked - built;
            if (!cold && !changed)
                p->warmPick += picked - built;
            p->release += end - picked;
        }
        return hit;
    };

    if (!Profile::active())
        return query(std::false_type{});
    auto& p = Profile::get();
    const bool hit = Profile::sample() ? query(std::true_type{}) : query(std::false_type{});
    // Logging and clock conversion must not extend the skeleton lock.
    if (++p.calls == 131072)
        p.flush();
    return hit;
}

bool CCF_Skeleton::GetCurrentRayBounds(Fsphere& bounds) const
{
    // Called with m_skeletonQueryCS held. Never warm up a cold form for speculation.
    if (dwFrameTL != Device.dwFrame || dwFrame != Device.dwFrame)
        return false;
    auto* visual = owner->Visual();
    auto* kinematics = visual ? PKinematics(visual) : nullptr;
    if (!kinematics || kinematics->LL_GetBonesVisible() != vis_mask)
        return false;
    owner->XFORM().transform_tiny(bounds.P, bv_sphere.P);
    bounds.R = bv_sphere.R;
    return true;
}

bool CCF_Skeleton::TryCaptureRay(const ray_defs& ray, RaySnapshot& out) const
{
    std::unique_lock lock(m_skeletonQueryCS, std::try_to_lock);
    if (!lock || ray.flags != CDB::OPT_CULL || elements.empty() || elements.size() > 64 ||
        !GetCurrentRayBounds(out.bounds) || !ray_hits_skeleton_bounds(out.bounds, ray))
        return false;
    out.elements = elements;
    out.frame = Device.dwFrame;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    out.source = this;
    out.revision = xray::ray_poses::fastEnabled() ? xray::ray_poses::revision(this).load(std::memory_order_relaxed) : 0;
#endif
    return true;
}

bool CCF_Skeleton::RaySnapshotMayHit(const RaySnapshot& snapshot, const ray_defs& ray)
{
    return ray_hits_skeleton_bounds(snapshot.bounds, ray);
}

void CCF_Skeleton::IntersectRaySnapshot(const RaySnapshot& snapshot, const ray_defs& ray, xr_vector<RayHit>& hits)
{
    hits.clear();
    ray_pick_skeleton_elements(snapshot.elements, ray, &hits, [](void* output, float range, u16 bone)
    {
        static_cast<xr_vector<RayHit>*>(output)->push_back({range, bone});
    });
}

CCF_Skeleton::PreparedRayResult CCF_Skeleton::ConsumeRaySnapshot(const RaySnapshot& snapshot, const ray_defs& ray,
    const xr_vector<RayHit>& hits, rq_results& result, bool shadow) const
{
    std::unique_lock lock(m_skeletonQueryCS, std::try_to_lock);
    Fsphere bounds;
    if (!lock || ray.flags != CDB::OPT_CULL || snapshot.frame != Device.dwFrame ||
        !GetCurrentRayBounds(bounds))
        return PreparedRayResult::Stale;
    // A worker can publish an empty list after just the sphere test. In that case
    // the primitives were never tested, so a moved sphere must not admit a false miss.
    if (hits.empty() && !RaySnapshotMayHit(snapshot, ray))
    {
        if (ray_hits_skeleton_bounds(bounds, ray))
            return PreparedRayResult::Stale;
        result.r_clear();
        return shadow ? PreparedRayResult::Match : PreparedRayResult::Used;
    }
    if (!same_skeleton_value(bounds.P, snapshot.bounds.P) || !same_skeleton_value(bounds.R, snapshot.bounds.R))
    {
        // The owner can move after BuildState. The sphere only gates the
        // narrow phase. Repeat that gate with the live transform, then require
        // the actual world-space primitives to be identical as before.
        static const bool recheck = strstr(Core.Params, "-oh_build_poses") != nullptr;
        if (!recheck ||
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
            xray::ray_poses::trial(Device.dwFrame) == 1 ||
#endif
            !ray_hits_skeleton_bounds(bounds, ray))
            return PreparedRayResult::Stale;
    }
    bool stamped = false;
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
    if (snapshot.revision)
    {
        stamped = snapshot.source == this && elements.size() == snapshot.elements.size() &&
            snapshot.revision == xray::ray_poses::revision(this).load(std::memory_order_relaxed);
        if (stamped)
            ++xray::ray_poses::fastCount;
        else
            ++xray::ray_poses::fallbackCount;
    }
#endif
    if ((!stamped || shadow) && !std::equal(elements.begin(), elements.end(),
            snapshot.elements.begin(), snapshot.elements.end(), same_skeleton_element))
    {
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        if (stamped)
        {
            ++xray::ray_poses::errors;
            Msg("! [pose_revision] mismatch frame=%u", Device.dwFrame);
        }
#endif
        return PreparedRayResult::Stale;
    }

    result.r_clear();
    if (!shadow)
    {
        for (const RayHit& hit : hits)
            result.append_result(owner, hit.range, hit.bone, false);
        return PreparedRayResult::Used;
    }

    SkeletonHitOutput output{result, owner, false};
    ray_pick_skeleton_elements(elements, ray, &output, append_skeleton_hit);
    const auto sameHit = [](const rq_result& original, const RayHit& prepared)
    {
        return original.element == prepared.bone && same_skeleton_value(original.range, prepared.range);
    };
    const auto& original = result.r_results();
    return std::equal(original.begin(), original.end(), hits.begin(), hits.end(), sameHit) ?
        PreparedRayResult::Match : PreparedRayResult::Mismatch;
}


//----------------------------------------------------------------------------------
CCF_EventBox::CCF_EventBox(IGameObject* O) : ICollisionForm(O, cftShape)
{
    Fvector A[8], B[8];
    A[0].set(-1, -1, -1);
    A[1].set(-1, -1, +1);
    A[2].set(-1, +1, +1);
    A[3].set(-1, +1, -1);
    A[4].set(+1, +1, +1);
    A[5].set(+1, +1, -1);
    A[6].set(+1, -1, +1);
    A[7].set(+1, -1, -1);

    const Fmatrix& T = O->XFORM();
    for (int i = 0; i < 8; i++)
    {
        A[i].mul(.5f);
        T.transform_tiny(B[i], A[i]);
    }
    bv_box.set(-.5f, -.5f, -.5f, +.5f, +.5f, +.5f);
    Fvector R;
    R.set(bv_box.vMin);
    T.transform_dir(R);
    bv_sphere.R = R.magnitude();

    Planes[0].build(B[0], B[3], B[5]);
    Planes[1].build(B[1], B[2], B[3]);
    Planes[2].build(B[6], B[5], B[4]);
    Planes[3].build(B[4], B[2], B[1]);
    Planes[4].build(B[3], B[2], B[4]);
    Planes[5].build(B[1], B[0], B[6]);
}

bool CCF_EventBox::Contact(IGameObject* O)
{
    IRenderVisual* V = O->Visual();
    vis_data& vis = V->getVisData();
    Fvector& P = vis.sphere.P;
    float R = vis.sphere.R;

    Fvector PT;
    O->XFORM().transform_tiny(PT, P);

    for (int i = 0; i < 6; i++)
    {
        if (Planes[i].classify(PT) > R)
            return false;
    }
    return true;
}
bool CCF_EventBox::_RayQuery(const collide::ray_defs& Q, collide::rq_results& R) { return false; }
/*
void CCF_EventBox::_BoxQuery(const Fbox& B, const Fmatrix& M, u32 flags)
{ return; }
*/

//----------------------------------------------------------------------------------
//----------------------------------------------------------------------------------
//----------------------------------------------------------------------------------
CCF_Shape::CCF_Shape(IGameObject* _owner) : ICollisionForm(_owner, cftShape) {}
bool CCF_Shape::_RayQuery(const collide::ray_defs& Q, collide::rq_results& R)
{
    ZoneScoped;

    // Convert ray into local model space
    Fvector dS, dD;
    Fmatrix temp;
    temp.invert(owner->XFORM());
    temp.transform_tiny(dS, Q.start);
    temp.transform_dir(dD, Q.dir);

    //
    if (!bv_sphere.intersect(dS, dD))
        return false;

    bool bHIT = false;
    for (u32 el = 0; el < shapes.size(); el++)
    {
        shape_def& shape = shapes[el];
        float range = Q.range;
        switch (shape.type)
        {
        case 0:
        {
            // sphere
            Fsphere::ERP_Result rp_res = shape.data.sphere.intersect(dS, dD, range);
            if ((rp_res == Fsphere::rpOriginOutside) ||
                (!(Q.flags & CDB::OPT_CULL) && (rp_res == Fsphere::rpOriginInside)))
            {
                bHIT = true;
                R.append_result(owner, range, el, Q.flags & CDB::OPT_ONLYNEAREST);
                if (Q.flags & CDB::OPT_ONLYFIRST)
                    return true;
            }
        }
        break;
        case 1: // box
        {
            Fbox box;
            box.identity();
            Fmatrix& B = shape.data.ibox;
            Fvector S1, D1, P;
            B.transform_tiny(S1, dS);
            B.transform_dir(D1, dD);
            Fbox::ERP_Result rp_res = box.Pick2(S1, D1, P);
            if ((rp_res == Fbox::rpOriginOutside) || (!(Q.flags & CDB::OPT_CULL) && (rp_res == Fbox::rpOriginInside)))
            {
                float d = P.distance_to_sqr(dS);
                if (d < range * range)
                {
                    range = _sqrt(d);
                    bHIT = true;
                    R.append_result(owner, range, el, Q.flags & CDB::OPT_ONLYNEAREST);
                    if (Q.flags & CDB::OPT_ONLYFIRST)
                        return true;
                }
            }
        }
        break;
        }
    }
    return bHIT;
}
/*
void CCF_Shape::_BoxQuery(const Fbox& B, const Fmatrix& M, u32 flags)
{ return; }
*/
void CCF_Shape::add_sphere(Fsphere& S)
{
    shapes.push_back(shape_def());
    shapes.back().type = 0;
    shapes.back().data.sphere.set(S);
}

void CCF_Shape::add_box(Fmatrix& B)
{
    shapes.push_back(shape_def());
    shapes.back().type = 1;
    shapes.back().data.box.set(B);
    shapes.back().data.ibox.invert(B);
}

void CCF_Shape::ComputeBounds()
{
    bv_box.invalidate();

    bool bCalcSphere = (shapes.size() > 1);
    for (u32 el = 0; el < shapes.size(); el++)
    {
        switch (shapes[el].type)
        {
        case 0: // sphere
        {
            Fsphere T = shapes[el].data.sphere;
            Fvector P;
            P.set(T.P);
            P.sub(T.R);
            bv_box.modify(P);
            P.set(T.P);
            P.add(T.R);
            bv_box.modify(P);
            bv_sphere = T;
        }
        break;
        case 1: // box
        {
            Fvector A, B;
            Fmatrix& T = shapes[el].data.box;

            // Build points
            A.set(-.5f, -.5f, -.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);
            A.set(-.5f, -.5f, +.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);
            A.set(-.5f, +.5f, +.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);
            A.set(-.5f, +.5f, -.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);
            A.set(+.5f, +.5f, +.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);
            A.set(+.5f, +.5f, -.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);
            A.set(+.5f, -.5f, +.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);
            A.set(+.5f, -.5f, -.5f);
            T.transform_tiny(B, A);
            bv_box.modify(B);

            bCalcSphere = true;
        }
        break;
        }
    }
    if (bCalcSphere)
        bv_box.getsphere(bv_sphere.P, bv_sphere.R);
}

bool CCF_Shape::Contact(IGameObject* O)
{
    ZoneScoped;

    // Build object-sphere in World-Space
    Fsphere S;
    if (O->Visual())
    {
        O->Center(S.P);
        S.R = O->Radius();
    }
    else if (O->GetCForm())
    {
        S = O->GetCForm()->getSphere();
        O->XFORM().transform_tiny(S.P);
    }
    else
        return false;

    // Get our matrix
    const Fmatrix& XF = Owner()->XFORM();

    // Iterate
    for (u32 el = 0; el < shapes.size(); el++)
    {
        switch (shapes[el].type)
        {
        case 0: // sphere
        {
            Fsphere Q;
            Fsphere& T = shapes[el].data.sphere;
            XF.transform_tiny(Q.P, T.P);
            Q.R = T.R;
            if (S.intersect(Q))
                return true;
        }
        break;
        case 1: // box
        {
            Fmatrix Q;
            Fmatrix& T = shapes[el].data.box;
            Q.mul_43(XF, T);

            // Build points
            Fvector A, B[8];
            Fplane P;
            A.set(-.5f, -.5f, -.5f);
            Q.transform_tiny(B[0], A);
            A.set(-.5f, -.5f, +.5f);
            Q.transform_tiny(B[1], A);
            A.set(-.5f, +.5f, +.5f);
            Q.transform_tiny(B[2], A);
            A.set(-.5f, +.5f, -.5f);
            Q.transform_tiny(B[3], A);
            A.set(+.5f, +.5f, +.5f);
            Q.transform_tiny(B[4], A);
            A.set(+.5f, +.5f, -.5f);
            Q.transform_tiny(B[5], A);
            A.set(+.5f, -.5f, +.5f);
            Q.transform_tiny(B[6], A);
            A.set(+.5f, -.5f, -.5f);
            Q.transform_tiny(B[7], A);

            P.build(B[0], B[3], B[5]);
            if (P.classify(S.P) > S.R)
                break;
            P.build(B[1], B[2], B[3]);
            if (P.classify(S.P) > S.R)
                break;
            P.build(B[6], B[5], B[4]);
            if (P.classify(S.P) > S.R)
                break;
            P.build(B[4], B[2], B[1]);
            if (P.classify(S.P) > S.R)
                break;
            P.build(B[3], B[2], B[4]);
            if (P.classify(S.P) > S.R)
                break;
            P.build(B[1], B[0], B[6]);
            if (P.classify(S.P) > S.R)
                break;
            return true;
        }
        break;
        }
    }
    return false;
}
