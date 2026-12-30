#include "StdAfx.h"
#include "WeaponSVD.h"
#include "xrEngine/xr_level_controller.h"

CWeaponSVD::CWeaponSVD(void) {}
CWeaponSVD::~CWeaponSVD(void) {}
bool CWeaponSVD::Action(u16 cmd, u32 flags)
{
    // Pending normally protects the shot animation. The NPC's queued shot
    // can still be cancelled until state_Fire actually commits it.
    if (cmd == kWPN_FIRE && (flags & CMD_STOP) && IsPending() && m_bFireSingleShot &&
        !m_iShotNum && GetState() == eFire && !ParentIsActor() && !OnClient() && !Level().IsDemoPlay())
    {
        m_bFireSingleShot = false;
        SetPending(FALSE);
        if (GetNextState() == eFire)
            SwitchState(eIdle);
        return true;
    }
    return inherited::Action(cmd, flags);
}

void CWeaponSVD::switch2_Fire()
{
    if (!ParentIsActor() && !IsWorking() && !OnClient() && !Level().IsDemoPlay())
    {
        m_bFireSingleShot = false;
        bWorking = false;
        SetPending(FALSE);
        m_iShotNum = 0;
        m_bStopedAfterQueueFired = false;
        SwitchState(eIdle);
        return;
    }
    m_bFireSingleShot = true;
    bWorking = false;
    SetPending(TRUE);
    m_iShotNum = 0;
    m_bStopedAfterQueueFired = false;
}

void CWeaponSVD::OnAnimationEnd(u32 state)
{
    switch (state)
    {
    case eFire: { SetPending(FALSE);
    }
    break; // End of reload animation
    }
    inherited::OnAnimationEnd(state);
}
