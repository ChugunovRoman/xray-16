#pragma once
#ifndef __XR_COLLIDE_FORM_H__
#define __XR_COLLIDE_FORM_H__

#include <mutex>

#include "xrCDB/xr_collide_defs.h"
#include "xrCore/_obb.h"
#include "xrCore/_cylinder.h"
#include "xrCore/_sphere.h"
#include "xrCore/_plane.h"

// t-defs
const u32 clGET_TRIS = (1 << 0);
const u32 clGET_BOXES = (1 << 1);
const u32 clGET_SPHERES = (1 << 2);
const u32 clQUERY_ONLYFIRST = (1 << 3); // stop if was any collision
const u32 clQUERY_TOPLEVEL = (1 << 4); // get only top level of model box/sphere
const u32 clQUERY_STATIC = (1 << 5); // static
const u32 clQUERY_DYNAMIC = (1 << 6); // dynamic
const u32 clCOARSE = (1 << 7); // coarse test (triangles vs obb)

struct clQueryTri
{
    Fvector p[3];
    const CDB::TRI* T;
};

struct clQueryCollision
{
    xr_vector<IGameObject*> objects; // affected objects
    xr_vector<clQueryTri> tris; // triangles (if queried)
    xr_vector<Fobb> boxes; // boxes/ellipsoids (if queried)
    xr_vector<Fvector4> spheres; // spheres (if queried)

    IC void Clear()
    {
        objects.clear();
        tris.clear();
        boxes.clear();
        spheres.clear();
    }
    IC void AddTri(const Fmatrix& m, const CDB::TRI* one, const Fvector* verts)
    {
        clQueryTri T;
        m.transform_tiny(T.p[0], verts[one->verts[0]]);
        m.transform_tiny(T.p[1], verts[one->verts[1]]);
        m.transform_tiny(T.p[2], verts[one->verts[2]]);
        T.T = one;
        tris.push_back(T);
    }
    IC void AddTri(const CDB::TRI* one, const Fvector* verts)
    {
        clQueryTri T;
        T.p[0] = verts[one->verts[0]];
        T.p[1] = verts[one->verts[1]];
        T.p[2] = verts[one->verts[2]];
        T.T = one;
        tris.push_back(T);
    }
    IC void AddBox(const Fmatrix& M, const Fbox& B)
    {
        Fobb box;
        Fvector c;
        B.getcenter(c);
        B.getradius(box.m_halfsize);

        Fmatrix T, R;
        T.translate(c);
        R.mul_43(M, T);

        box.xform_set(R);
        boxes.push_back(box);
    }
    IC void AddBox(const Fobb& B) { boxes.push_back(B); }
};

enum ECollisionFormType
{
    cftObject,
    cftShape
};

//----------------------------------------------------------------------
// Class : CXR_CFObject
// Purpose : stores collision form
//----------------------------------------------------------------------
class ICollisionForm
{
    friend class CObjectSpace;

protected:
    IGameObject* owner; // владелец
    u32 dwQueryID;

    Fbox bv_box; // (Local) BBox объекта
    Fsphere bv_sphere; // (Local) Sphere
private:
    ECollisionFormType m_type;

public:
    ICollisionForm(IGameObject* _owner, ECollisionFormType tp)
      : owner(_owner), m_type(tp)
    {
        bv_sphere.identity();
    }

    virtual ~ICollisionForm() = default;

    virtual bool _RayQuery(const collide::ray_defs& Q, collide::rq_results& R) = 0;
    // virtual void _BoxQuery ( const Fbox& B, const Fmatrix& M, u32 flags) = 0;

    IC IGameObject* Owner() const { return owner; }
    const Fbox& getBBox() const { return bv_box; }
    float getRadius() const { return bv_sphere.R; }
    const Fsphere& getSphere() const { return bv_sphere; }
    ECollisionFormType Type() const { return m_type; }
};

class ENGINE_API CCF_Skeleton : public ICollisionForm
{
public:
    struct ENGINE_API SElement
    {
        union
        {
            struct
            {
                Fmatrix b_IM; // world 2 bone xform
                Fvector b_hsize;
            };
            struct
            {
                Fsphere s_sphere;
            };
            struct
            {
                Fcylinder c_cylinder;
            };
        };
        u16 type{};
        u16 elem_id{ u16(-1) };

        SElement() = default;
        SElement(u16 id, u16 t) : type(t), elem_id(id) {}
        bool valid() const { return (elem_id != (u16(-1))) && (type != 0); }
        void center(Fvector& center) const;
        // The outward normal of the shape at the world point `point` (a hit on its surface): a box - its face,
        // a sphere - from the centre, a cylinder - its cap or its side. false: no shape or a degenerate one
        bool surface_normal(const Fvector& point, Fvector& normal) const;
    };
    using ElementVec = xr_vector<SElement>;

private:
    u64 vis_mask;
    ElementVec elements;
    // RayQuery (e.g. AI on seqParallel worker) vs another thread in _RayQuery/BuildState on same object — data race on elements.
    mutable std::mutex m_skeletonQueryCS;

    u32 dwFrame; // The model itself
    u32 dwFrameTL; // Top level

    void BuildState();
    void BuildTopLevel();
    bool GetCurrentRayBounds(Fsphere& bounds) const;

public:
    CCF_Skeleton(IGameObject* _owner);

    virtual bool _RayQuery(const collide::ray_defs& Q, collide::rq_results& R);
    struct RaySnapshot
    {
        ElementVec elements;
        Fsphere bounds;
        u32 frame{};
#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
        // The build stamp is valid only for this form and these immutable elements.
        const CCF_Skeleton* source{};
        u64 revision{};
#endif
    };

    struct RayHit
    {
        float range;
        u16 bone;
    };

    enum class PreparedRayResult { Stale, Used, Match, Mismatch };

    bool TryCaptureRay(const collide::ray_defs& ray, RaySnapshot& out) const;
    // Geometry-only operations on an immutable snapshot. The caller verifies live state before use.
    static bool RaySnapshotMayHit(const RaySnapshot& snapshot, const collide::ray_defs& ray);
    static void IntersectRaySnapshot(const RaySnapshot& snapshot, const collide::ray_defs& ray, xr_vector<RayHit>& hits);
    PreparedRayResult ConsumeRaySnapshot(const RaySnapshot& snapshot, const collide::ray_defs& ray,
        const xr_vector<RayHit>& hits, collide::rq_results& result, bool shadow) const;

    bool _ElementCenter(u16 elem_id, Fvector& e_center);
    // The normal of the element (bone) surface at the hit point, see SElement::surface_normal (plans/addon_base_building
    // D2: rq_result.normal of a ray hit on an object). false: no such element or no normal
    bool _ElementNormal(u16 elem_id, const Fvector& point, Fvector& normal);
    const ElementVec& _GetElements() { return elements; }
#ifdef DEBUG
    void _dbg_refresh()
    {
        std::lock_guard<std::mutex> guard(m_skeletonQueryCS);
        BuildTopLevel();
        BuildState();
    }
#endif
};

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
// Private engine/game handoff for speculative weapon rays. Keys identify
// objects in a spatial snapshot, never a license to dereference a handle.
namespace xray::ray_poses
{
struct Report
{
    u64 token{}, ticks{};
    u32 published{}, collisions{}, busy{};
    u32 fast{}, fallback{}, errors{};
};

// Diagnostic only. 0 = ordinary run, 1 = control, 2 = build snapshots,
// 3 = build snapshots and use revision checks.
ENGINE_API u32 trial(u32 frame);
ENGINE_API void begin(u32 frame);
ENGINE_API Report finish();
ENGINE_API CCF_Skeleton* take(u64 token, uintptr_t key, CCF_Skeleton::RaySnapshot& out);
}
#endif

class ENGINE_API CCF_EventBox : public ICollisionForm
{
    Fplane Planes[6];

public:
    CCF_EventBox(IGameObject* _owner);

    virtual bool _RayQuery(const collide::ray_defs& Q, collide::rq_results& R);
    // virtual void _BoxQuery ( const Fbox& B, const Fmatrix& M, u32 flags);

    bool Contact(IGameObject* O);
};

class ENGINE_API CCF_Shape : public ICollisionForm
{
public:
    union shape_data
    {
        Fsphere sphere;
        struct
        {
            Fmatrix box;
            Fmatrix ibox;
        };
    };
    struct shape_def
    {
        int type;
        shape_data data;
    };
    xr_vector<shape_def> shapes;

    CCF_Shape(IGameObject* _owner);

    virtual bool _RayQuery(const collide::ray_defs& Q, collide::rq_results& R);
    // virtual void _BoxQuery ( const Fbox& B, const Fmatrix& M, u32 flags);

    void add_sphere(Fsphere& S);
    void add_box(Fmatrix& B);
    void ComputeBounds();
    bool Contact(IGameObject* O);
    xr_vector<shape_def>& Shapes() { return shapes; }
};

#endif //__XR_COLLIDE_FORM_H__
