#pragma once
#include "CustomDetector.h"

class CLAItem;

// D_FLALIT: a hand-held light device in the detector slot (left hand), e.g. a glowstick or a hand torch.
// Ported from Anomaly (xray-monolith CFlashlight) on top of CCustomDetector: the same show / hide / zoom states and
// HUD handling as a detector, no artefact search and no UI. While the device is shown and its condition is above
// power_critical, a light (light_section of the item, "torch_definition" by default) burns at the fire point of the
// HUD model (fire_bone of the hud section). The condition itself is not drained here: scripts do it (set_condition).
class CFlashlight : public CCustomDetector
{
    typedef CCustomDetector inherited;

public:
    CFlashlight();
    virtual ~CFlashlight();

    virtual bool net_Spawn(CSE_Abstract* DC);
    virtual void net_Destroy();
    virtual void Load(LPCSTR section);
    virtual void UpdateCL();

    virtual void OnH_B_Independent(bool just_before_destroy);
    virtual void OnMoveToRuck(const SInvItemPlace& prev);
    virtual void OnStateSwitch(u32 S, u32 oldState);

    bool light_active() const { return m_lights_on; }

protected:
    // A detector has a UI to update while it works, a light device has none
    virtual void UpfateWork() {}

private:
    bool can_use_dynamic_lights();
    void SetLights(bool on);
    void UpdateLights();

    ref_light light_render;
    ref_light light_omni;
    ref_glow glow_render;

    shared_str m_light_section;
    float m_power_critical{0.f};
    bool m_lights_on{false};
    bool m_has_omni{false};
    bool m_has_light{false}; // the light section was read
    bool m_has_glow{false};

    CLAItem* lanim{nullptr};
    float fBrightness{1.f};
};
