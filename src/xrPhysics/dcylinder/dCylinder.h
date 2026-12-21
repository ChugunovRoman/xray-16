#pragma once
#include <ode/common.h>
#include <ode/contact.h>

struct dxCylinder;
extern int dCylinderClassUser;

dxGeom* dCreateCylinder(dSpaceID space, dReal r, dReal lz);
void dGeomCylinderSetParams(dGeomID g, dReal radius, dReal length);

void dGeomCylinderGetParams(dGeomID g, dReal* radius, dReal* length);

// Geometry only. These routines do not read ODE handles or assign contact owners.
int PhCylinderSphere(const dReal* p1, const dReal* R, dReal cylRadius, dReal length,
    const dReal* p2, dReal sphereRadius, dContactGeom* contact);
int PhCylinderPair(const dReal* p1, const dReal* r1, dReal radius1, dReal length1,
    const dReal* p2, const dReal* r2, dReal radius2, dReal length2, int limit, dContactGeom* contacts, int stride);
