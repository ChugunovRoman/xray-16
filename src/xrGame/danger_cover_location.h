////////////////////////////////////////////////////////////////////////////
//	Module 		: danger_cover_location.h
//	Created 	: 24.05.2004
//  Modified 	: 14.01.2005
//	Author		: Dmitriy Iassenev
//	Description : Danger cover location
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "danger_location.h"

#include "cover_point.h"

class CDangerCoverLocation : public CDangerLocation
{
private:
    Fvector m_position;

public:
    IC CDangerCoverLocation(const CCoverPoint* cover, u32 level_time, u32 interval, float radius,
        const squad_mask_type& mask = squad_mask_type(-1));
    virtual const Fvector& position() const;
};

#include "danger_cover_location_inline.h"
