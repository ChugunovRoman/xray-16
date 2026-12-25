#pragma once
#include "Missile.h"
#include "Explosive.h"
#include "xrEngine/Feel_Touch.h"

class CGrenade : public CMissile, public CExplosive
{
    typedef CMissile inherited;

public:
    CGrenade();
    virtual ~CGrenade();

    virtual void Load(LPCSTR section);

    virtual bool net_Spawn(CSE_Abstract* DC);
    virtual void net_Destroy();
    virtual void net_Relcase(IGameObject* O);

    virtual void OnH_B_Independent(bool just_before_destroy);
    virtual void OnH_A_Independent();
    virtual void OnH_A_Chield();
    virtual void DiscardState();

    virtual void OnEvent(NET_Packet& P, u16 type);
    virtual bool DropGrenade(); // in this case if grenade state is eReady, it should Throw

    virtual void OnAnimationEnd(u32 state);
    virtual void UpdateCL();
    virtual bool shedule_Urgent() const override;

    // 28-plan.md S5 (-ucl_workers 1): the worker contract of IGameObject for a grenade held by an NPC whose root stalker
    // runs on a worker (see CGrenade::UclWorkerClassify): the own UpdateCL of the grenade in place on the worker, the
    // spatial move of the child's own position stack as a scope event. Everything the gate is not sure about stays the
    // owner's.
    virtual bool UclWorkerClassify() override;
    virtual bool UclWorkerUpdate() override;
    virtual void UclWorkerApplyEvent(const UclWorkerEvent& event) override;
    virtual bool UclWorkerCheckState() override;

    virtual void Throw();
    virtual void Destroy();

    virtual bool Action(u16 cmd, u32 flags);
    virtual bool Useful() const;
    virtual void State(u32 state, u32 old_state);

    virtual void OnH_B_Chield() { inherited::OnH_B_Chield(); }
    virtual void Hit(SHit* pHDS);

    virtual bool NeedToDestroyObject() const;
    virtual ALife::_TIME_ID TimePassedAfterIndependant() const;

    void PutNextToSlot();

    virtual void DeactivateItem();
    virtual bool GetBriefInfo(II_BriefInfo& info);

    virtual void UpdateHudAdditional(Fmatrix&);

    virtual void SendHiddenItem(); // same as OnHiddenItem but for client... (sends message to a server)...
protected:
    ALife::_TIME_ID m_dwGrenadeRemoveTime;
    ALife::_TIME_ID m_dwGrenadeIndependencyTime;

    float m_fLR_MovingFactor;  // Фактор бокового наклона худа при ходьбе [-1; +1]
    float m_fLR_CameraFactor;  // Фактор бокового наклона худа при движении камеры [-1; +1]
    float m_fLR_InertiaFactor; // Фактор горизонтальной инерции худа при движении камеры [-1; +1]
    float m_fUD_InertiaFactor; // Фактор вертикальной инерции худа при движении камеры [-1; +1]

    Fvector m_strafe_offset[4][2]; //pos,rot,data1,data2/ normal,aim-GL --#SM+#--

protected:
    ESoundTypes m_eSoundCheckout;

private:
    float m_grenade_detonation_threshold_hit;
    bool m_thrown;

protected:
    virtual void UpdateXForm() { CMissile::UpdateXForm(); };
public:
    virtual bool UsedAI_Locations();
    virtual CExplosive* cast_explosive() { return this; }
    virtual CMissile* cast_missile() { return this; }
    virtual CHudItem* cast_hud_item() { return this; }
    virtual CGameObject* cast_game_object() { return this; }
    virtual IDamageSource* cast_IDamageSource() { return CExplosive::cast_IDamageSource(); }
    typedef fastdelegate::FastDelegate<void(CGrenade*)> destroy_callback;
    void set_destroy_callback(destroy_callback callback) { m_destroy_callback = callback; }
private:
    destroy_callback m_destroy_callback;
};
