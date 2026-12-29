#pragma once

#include "WeaponCustomPistol.h"

class CWeaponSVD : public CWeaponCustomPistol
{
    typedef CWeaponCustomPistol inherited;

protected:
    bool Action(u16 cmd, u32 flags) override;
    virtual void switch2_Fire();
    virtual void OnAnimationEnd(u32 state);

public:
    CWeaponSVD(void);
    virtual ~CWeaponSVD(void);

private:
    DECLARE_SCRIPT_REGISTER_FUNCTION(CWeaponMagazined);
};
