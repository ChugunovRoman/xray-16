#pragma once

#include "dcylinder/dCylinder.h"
#include "PhysicsShell.h"
#include "PHObject.h"
#include "PHInterpolation.h"
#include "xrCore/_cylinder.h"
#include "BlockAllocator.h"
#include "PhysicsCommon.h"
#include "PHWorld.h"
#include "PHContactBodyEffector.h"
#include "phvalide.h"
//#define ODE_SLOW_SOLVER
///////////////////////////////////////////////////////////////////////////////

void BodyCutForce(dBodyID body, float l_limit, float w_limit);
void dBodyAngAccelFromTorqu(const dBodyID body, dReal* ang_accel, const dReal* torque);
//	float	E_NlS						(dBodyID body,const dReal* norm,float norm_sign)					;
float E_NLD(dBodyID b1, dBodyID b2, const dReal* norm);

//	float E_NL( dBodyID b1, dBodyID b2, const dReal* norm );

void ApplyGravityAccel(dBodyID body, const dReal* accel);
const dReal fix_ext_param = 10000.f;
const dReal fix_mass_param = 100000000.f;
void FixBody(dBodyID body);
void dMassSub(dMass* a, const dMass* b);
void SaveContacts(dGeomID o1, dGeomID o2, dJointGroupID jointGroup);
const dReal* dJointGetPositionContact(dJointID joint);

// const dReal world_spring=24000000.f;//2400000.f;//550000.f;///1000000.f;;
// const dReal world_damping=400000.f;//erp/cfm1.1363636e-006f,0.54545456f

extern class CBlockAllocator<dJointFeedback, 128> ContactFeedBacks;
extern CBlockAllocator<CPHContactBodyEffector, 128> ContactEffectors;
// void NearCallback(void* /*data*/, dGeomID o1, dGeomID o2);
void NearCallback(CPHObject* obj1, CPHObject* obj2, dGeomID o1, dGeomID o2);
void CollideStatic(dGeomID o2, CPHObject* obj2);
// physics/contact/max_depth_mm (Physics.cpp): hands the deepest contact of this frame substep to the gauge.
void FlushFrameContactMetrics();
// Collision probes of one object that never step a merged island (CPHObject::DoCollideObj, CPHObject::step_single -
// CPHAICharacter::TryPosition): any merge only tells "touches another object". Only tags the wakes NearCallback counts
// there (physics/wake/ai_by_ai_probe, 21-physics-step.md, 2026-10-16); the collision itself is the same. Per thread,
// nests.
struct PhProbeCollideScope
{
    PhProbeCollideScope();
    ~PhProbeCollideScope();
    PhProbeCollideScope(const PhProbeCollideScope&) = delete;
    PhProbeCollideScope& operator=(const PhProbeCollideScope&) = delete;

private:
    bool m_prev;
};

#if XR_PERF_METRICS && defined(XR_ARCHITECTURE_X64)
namespace ph_initial
{
void finishShadow(dGeomID geom, const Fvector& start, const Fvector& target, const Fvector& end, bool blocked, bool ok);
struct Scope
{
    explicit Scope(dGeomID owner);
    void beginSteps();
    bool previousStep{};
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
private:
    dGeomID previous;
};
// A negative result falls back to the original ODE call at the same site.
int contacts(dGeomID first, dGeomID second, dContact* out, int limit);
void registerSpace(dSpaceID space);
void forgetSpace(dSpaceID space);
void retire(bool closing);
}
#endif

class CPHElement;
class CPHShell;
extern dJointGroupID ContactGroup;
extern Fbox phBoundaries;

IC bool PhOutOfBoundaries(const Fvector& v) { return v.y < phBoundaries.y1; }
