#include "StdAfx.h"
#include "WeaponCustomPistol.h"

CWeaponCustomPistol::CWeaponCustomPistol() : CWeaponMagazined(SOUND_TYPE_WEAPON_PISTOL) {}
CWeaponCustomPistol::~CWeaponCustomPistol() {}

void CWeaponCustomPistol::switch2_Fire()
{
    if (!ParentIsActor() && !IsWorking() && !OnClient() && !Level().IsDemoPlay())
    {
        m_bFireSingleShot = false;
        bWorking = false;
        m_iShotNum = 0;
        m_bStopedAfterQueueFired = false;
        SwitchState(eIdle);
        return;
    }
    m_bFireSingleShot = true;
    bWorking = false;
    m_iShotNum = 0;
    m_bStopedAfterQueueFired = false;
}

void CWeaponCustomPistol::FireEnd()
{
    if (fShotTimeCounter <= 0)
    {
        SetPending(false);
        inherited::FireEnd();
    }
    else if (!ParentIsActor())
    {
        m_bFireSingleShot = false;
        if (GetState() == eFire && GetNextState() == eFire && m_iShotNum == 0 && !m_bStopAtEndAnimIsRunning)
        {
            SetPending(false);
            SwitchState(eIdle);
        }
    }
}
