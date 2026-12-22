/*************************************************************************
 *                                                                       *
 * Open Dynamics Engine, Copyright (C) 2001,2002 Russell L. Smith.       *
 * All rights reserved.  Email: russ@q12.org   Web: www.q12.org          *
 *                                                                       *
 * This library is free software; you can redistribute it and/or         *
 * modify it under the terms of EITHER:                                  *
 *   (1) The GNU Lesser General Public License as published by the Free  *
 *       Software Foundation; either version 2.1 of the License, or (at  *
 *       your option) any later version. The text of the GNU Lesser      *
 *       General Public License is included with this library in the     *
 *       file LICENSE.TXT.                                               *
 *   (2) The BSD-style license that is included with this library in     *
 *       the file LICENSE-BSD.TXT.                                       *
 *                                                                       *
 * This library is distributed in the hope that it will be useful,       *
 * but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the files    *
 * LICENSE.TXT and LICENSE-BSD.TXT for more details.                     *
 *                                                                       *
 *************************************************************************/

/*

geom transform

*/

#include <ode/collision.h>
#include <ode/matrix.h>
#include <ode/rotation.h>
#include <ode/odemath.h>
#include "collision_transform.h"
#include "collision_util.h"

#ifdef _MSC_VER
#pragma warning(disable:4291)  // for VC++, no complaints about "no matching operator delete found"
#endif

static unsigned int& ode_transform_collide_depth()
{
  static unsigned int depth = 0;
  return depth;
}

struct ODETransformCollideDepthScope {
  ODETransformCollideDepthScope() { ++ode_transform_collide_depth(); }
  ~ODETransformCollideDepthScope() { --ode_transform_collide_depth(); }
};

//****************************************************************************
// dxGeomTransform class

dxGeomTransform::dxGeomTransform (dSpaceID space) : dxGeom (space,1)
{
  type = dGeomTransformClass;
  obj = 0;
  cleanup = 0;
  infomode = 0;
  dSetZero (final_pos,4);
  dRSetIdentity (final_R);
}


dxGeomTransform::~dxGeomTransform()
{
  if (obj && cleanup) delete obj;
}


void dxGeomTransform::computeAABB()
{
  if (!obj) {
    dSetZero (aabb,6);
    return;
  }

  // backup the relative pos and R pointers of the encapsulated geom object
  dReal *posbak = obj->pos;
  dReal *Rbak = obj->R;

  // compute temporary pos and R for the encapsulated geom object
  computeFinalTx();
  obj->pos = final_pos;
  obj->R = final_R;

  // compute the AABB
  obj->computeAABB();
  memcpy (aabb,obj->aabb,6*sizeof(dReal));
  gflags &= ~GEOM_REV_LOCAL;

  // restore the pos and R
  obj->pos = posbak;
  obj->R = Rbak;
}


// utility function for dCollideTransform() : compute final pos and R
// for the encapsulated geom object

void dxGeomTransform::computeFinalTx()
{
  dMULTIPLY0_331 (final_pos,R,obj->pos);
  final_pos[0] += pos[0];
  final_pos[1] += pos[1];
  final_pos[2] += pos[2];
  dMULTIPLY0_333 (final_R,R,obj->R);
}

//****************************************************************************
// collider function:
// this collides a transformed geom with another geom. the other geom can
// also be a transformed geom.

int dCollideTransform (dxGeom *o1, dxGeom *o2, int flags,
		       dContactGeom *contact, int skip)
{
  ODETransformCollideDepthScope depth_scope;
  dIASSERT (skip >= (int)sizeof(dContactGeom));
  dIASSERT (o1->type == dGeomTransformClass);

  dxGeomTransform *tr = (dxGeomTransform*) o1;
  if (!tr->obj) return 0;
  if (ode_transform_collide_depth() > 96 || tr->obj == o1 || tr->obj == o2) {
    dMessage (0,
	      "ODE recursion guard: aborting dCollideTransform depth=%u tr=%p obj=%p obj_class=%d other=%p other_class=%d",
	      ode_transform_collide_depth(), tr, tr->obj, dGeomGetClass(tr->obj),
	      o2, dGeomGetClass(o2));
    return 0;
  }
  if (tr->obj->parent_space || tr->obj->body) {
    dMessage (0,
	      "ODE transform guard: invalid encapsulated geom tr=%p obj=%p parent_space=%p body=%p other=%p",
	      tr, tr->obj, tr->obj->parent_space, tr->obj->body, o2);
    return 0;
  }
  dUASSERT (tr->obj->parent_space==0,
	    "GeomTransform encapsulated object must not be in a space");
  dUASSERT (tr->obj->body==0,
	    "GeomTransform encapsulated object must not be attached "
	    "to a body");

  // A clean transform already has its world position. Sphere tests need
  // only the two centers and radii, so leave both child geoms untouched.
  if (tr->obj->type == dSphereClass && !(tr->gflags & GEOM_AABB_BAD)) {
    if (o2->type == dSphereClass) {
      contact->g1 = tr->obj;
      contact->g2 = o2;
      int n = dCollideSpheres (tr->final_pos,dGeomSphereGetRadius(tr->obj),
                               o2->pos,dGeomSphereGetRadius(o2),contact);
      if (n && tr->infomode) contact->g1 = tr;
      return n;
    }
    if (o2->type == dGeomTransformClass && ode_transform_collide_depth() < 96) {
      dxGeomTransform *other = static_cast<dxGeomTransform*>(o2);
      dxGeom *second = other->obj;
      if (second && second->type == dSphereClass && second != tr->obj &&
          !second->parent_space && !second->body && !(other->gflags & GEOM_AABB_BAD)) {
        // dCollide(sphere,transform) reverses the arguments. Keep that order
        // for the contact point and the default normal at coincident centers.
        contact->g1 = second;
        contact->g2 = tr->obj;
        int n = dCollideSpheres (other->final_pos,dGeomSphereGetRadius(second),
                                 tr->final_pos,dGeomSphereGetRadius(tr->obj),contact);
        if (n) {
          contact->normal[0] = -contact->normal[0];
          contact->normal[1] = -contact->normal[1];
          contact->normal[2] = -contact->normal[2];
          contact->g1 = tr->infomode ? tr : tr->obj;
          contact->g2 = other->infomode ? other : second;
        }
        return n;
      }
    }
  }

  // backup the relative pos and R pointers of the encapsulated geom object,
  // and the body pointer
  dReal *posbak = tr->obj->pos;
  dReal *Rbak = tr->obj->R;
  dxBody *bodybak = tr->obj->body;

  // compute temporary pos and R for the encapsulated geom object.
  // note that final_pos and final_R are valid if no GEOM_AABB_BAD flag,
  // because computeFinalTx() will have already been called in
  // dxGeomTransform::computeAABB()

  if (tr->gflags & GEOM_AABB_BAD) tr->computeFinalTx();
  tr->obj->pos = tr->final_pos;
  tr->obj->R = tr->final_R;
  tr->obj->body = o1->body;

  // do the collision
  int n = dCollide (tr->obj,o2,flags,contact,skip);

  // if required, adjust the 'g1' values in the generated contacts so that
  // thay indicated the GeomTransform object instead of the encapsulated
  // object.
  if (tr->infomode) {
    for (int i=0; i<n; i++) {
      dContactGeom *c = CONTACT(contact,skip*i);
      c->g1 = o1;
    }
  }

  // restore the pos, R and body
  tr->obj->pos = posbak;
  tr->obj->R = Rbak;
  tr->obj->body = bodybak;
  return n;
}

//****************************************************************************
// public API

dGeomID dCreateGeomTransform (dSpaceID space)
{
  return new dxGeomTransform (space);
}


void dGeomTransformSetGeom (dGeomID g, dGeomID obj)
{
  dUASSERT (g && g->type == dGeomTransformClass,
	    "argument not a geom transform");
  dxGeomTransform *tr = (dxGeomTransform*) g;
  if (tr->obj && tr->cleanup) delete tr->obj;
  markSpaceRevision (g->parent_space);
  tr->obj = obj;
}


dGeomID dGeomTransformGetGeom (dGeomID g)
{
  dUASSERT (g && g->type == dGeomTransformClass,
	    "argument not a geom transform");
  dxGeomTransform *tr = (dxGeomTransform*) g;
  return tr->obj;
}


void dGeomTransformSetCleanup (dGeomID g, int mode)
{
  dUASSERT (g && g->type == dGeomTransformClass,
	    "argument not a geom transform");
  dxGeomTransform *tr = (dxGeomTransform*) g;
  tr->cleanup = mode;
}


int dGeomTransformGetCleanup (dGeomID g)
{
  dUASSERT (g && g->type == dGeomTransformClass,
	    "argument not a geom transform");
  dxGeomTransform *tr = (dxGeomTransform*) g;
  return tr->cleanup;
}


void dGeomTransformSetInfo (dGeomID g, int mode)
{
  dUASSERT (g && g->type == dGeomTransformClass,
	    "argument not a geom transform");
  dxGeomTransform *tr = (dxGeomTransform*) g;
  markSpaceRevision (g->parent_space);
  tr->infomode = mode;
}


int dGeomTransformGetInfo (dGeomID g)
{
  dUASSERT (g && g->type == dGeomTransformClass,
	    "argument not a geom transform");
  dxGeomTransform *tr = (dxGeomTransform*) g;
  return tr->infomode;
}
