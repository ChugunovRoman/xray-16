#pragma once

#include "ExtendedGeom.h"
#include "ode/ode/src/collision_transform.h"

// Internal to xrPhysics. Read the same fields as dGeomGetClass / dGeomGetData
// without crossing the ODE DLL boundary at every contact. As in retrieveGeom,
// unwrap exactly one transform. The body still belongs to the outer geom.
IC dxGeomUserData* ContactGeomData(dGeomID geom)
{
    VERIFY(geom);
    if (geom->type == dGeomTransformClass)
        geom = static_cast<dxGeomTransform*>(geom)->obj;
    VERIFY(geom);
    return static_cast<dxGeomUserData*>(geom->data);
}
