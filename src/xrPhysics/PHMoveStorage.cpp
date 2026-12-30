#include "StdAfx.h"
#include "PHMoveStorage.h"

#include "ode/ode/src/collision_kernel.h"
#include "ode/ode/src/collision_transform.h"

void CPHPositionsPairs::Positions(const Fvector*& p0, const Fvector*& p1)
{
    CODEGeom* g = *geom;
    if (g->is_transformed_bt())
    {
        g->geometry_transform()->recomputeAABB();
        p0 = (const Fvector*)dGeomGetUserData(g->geom())->last_pos;
        p1 = (const Fvector*)((dxGeomTransform*)g->geometry_transform())->final_pos;
    }
    else
    {
        p1 = (const Fvector*)dGeomGetPosition(g->geometry_transform());
        p0 = (const Fvector*)dGeomGetUserData(g->geometry_transform())->last_pos;
    }
}
