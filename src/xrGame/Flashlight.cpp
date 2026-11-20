#include "StdAfx.h"
#include "Flashlight.h"
#include "Inventory.h"
#include "InventoryOwner.h"
#include "player_hud.h"
#include "firedeps.h"
#include "Level.h"
#include "Actor.h"
#include "Include/xrRender/Kinematics.h"
#include "xrEngine/LightAnimLibrary.h"

constexpr pcstr FLASHLIGHT_DEFAULT_LIGHT_SECTION = "torch_definition";

CFlashlight::CFlashlight()
    : light_render(GEnv.Render->light_create()),
      light_omni(GEnv.Render->light_create()),
      glow_render(GEnv.Render->glow_create())
{
    light_render->set_type(IRender_Light::POINT);
    light_render->set_shadow(false);
    light_omni->set_type(IRender_Light::POINT);
    light_omni->set_shadow(false);
}

CFlashlight::~CFlashlight()
{
    light_render.destroy();
    light_omni.destroy();
    glow_render.destroy();
}

void CFlashlight::Load(LPCSTR section)
{
    inherited::Load(section);

    m_light_section = READ_IF_EXISTS(pSettings, r_string, section, "light_section", FLASHLIGHT_DEFAULT_LIGHT_SECTION);
    m_power_critical = READ_IF_EXISTS(pSettings, r_float, section, "power_critical", 0.f);
}

bool CFlashlight::net_Spawn(CSE_Abstract* DC)
{
    if (!inherited::net_Spawn(DC))
        return false;

    const shared_str& S = m_light_section;
    if (!pSettings->section_exist(S))
    {
        Msg("! [CFlashlight] [%s]: no light section [%s], the device gives no light", cNameSect_str(), S.c_str());
        return true;
    }

    const bool b_r2 = GEnv.Render->GenerationIsR2OrHigher();

    lanim = LALib.FindItem(READ_IF_EXISTS(pSettings, r_string, S, "color_animator", ""));

    const Fcolor clr = pSettings->r_fcolor(S, b_r2 ? "color_r2" : "color");
    fBrightness = clr.intensity();
    light_render->set_type((IRender_Light::LT)READ_IF_EXISTS(pSettings, r_u8, S, "type", u8(IRender_Light::POINT)));
    light_render->set_shadow(READ_IF_EXISTS(pSettings, r_bool, S, "shadow", false));
    light_render->set_color(clr);
    light_render->set_range(pSettings->r_float(S, b_r2 ? "range_r2" : "range"));
    light_render->set_hud_mode(READ_IF_EXISTS(pSettings, r_bool, S, "hud_mode", false));
    light_render->set_cone(deg2rad(READ_IF_EXISTS(pSettings, r_float, S, "spot_angle", 60.f)));
    if (pSettings->line_exist(S, "spot_texture"))
        light_render->set_texture(pSettings->r_string(S, "spot_texture"));

    if (b_r2 && READ_IF_EXISTS(pSettings, r_bool, S, "volumetric", false))
    {
        light_render->set_volumetric(true);
        light_render->set_volumetric_quality(clampr(READ_IF_EXISTS(pSettings, r_float, S, "volumetric_quality", 1.f), 0.f, 1.f));
        light_render->set_volumetric_intensity(clampr(READ_IF_EXISTS(pSettings, r_float, S, "volumetric_intensity", 1.f), 0.f, 10.f));
        light_render->set_volumetric_distance(clampr(READ_IF_EXISTS(pSettings, r_float, S, "volumetric_distance", 1.f), 0.f, 1.f));
    }

    // The second, weak light that lights the hands and the device itself (optional)
    if (pSettings->line_exist(S, b_r2 ? "omni_color_r2" : "omni_color"))
    {
        light_omni->set_type((IRender_Light::LT)READ_IF_EXISTS(pSettings, r_u8, S, "omni_type", u8(IRender_Light::POINT)));
        light_omni->set_color(pSettings->r_fcolor(S, b_r2 ? "omni_color_r2" : "omni_color"));
        light_omni->set_range(READ_IF_EXISTS(pSettings, r_float, S, b_r2 ? "omni_range_r2" : "omni_range", 0.5f));
        light_omni->set_hud_mode(READ_IF_EXISTS(pSettings, r_bool, S, "hud_mode", false));
        m_has_omni = true;
    }

    m_has_light = true;
    if (pSettings->line_exist(S, "glow_texture"))
    {
        m_has_glow = true;
        glow_render->set_texture(pSettings->r_string(S, "glow_texture"));
        glow_render->set_color(clr);
        glow_render->set_radius(READ_IF_EXISTS(pSettings, r_float, S, "glow_radius", 0.f));
    }

    SetLights(false);
    return true;
}

void CFlashlight::net_Destroy()
{
    SetLights(false);
    inherited::net_Destroy();
}

bool CFlashlight::can_use_dynamic_lights()
{
    CInventoryOwner* owner = smart_cast<CInventoryOwner*>(H_Parent());
    return owner ? owner->can_use_dynamic_lights() : true;
}

void CFlashlight::SetLights(bool on)
{
    m_lights_on = on;
    const bool dyn = on && m_has_light && can_use_dynamic_lights();
    light_render->set_active(dyn);
    light_omni->set_active(dyn && m_has_omni);
    glow_render->set_active(on && m_has_glow);
}

void CFlashlight::UpdateCL()
{
    inherited::UpdateCL();
    UpdateLights();
}

// The light burns while the device is shown (attached to the HUD, working, not hiding) and its condition is above
// power_critical
void CFlashlight::UpdateLights()
{
    attachable_hud_item* hi = HudItemData();
    const bool want = IsWorking() && hi && GetState() != eHidden && GetState() != eHiding &&
        GetCondition() > m_power_critical;
    if (want != m_lights_on)
        SetLights(want);
    if (!want)
        return;

    // First person: the fire point of the HUD model; another camera: the left hand of the actor model (the HUD point
    // would hang at the camera)
    Fvector pos, dir, right;
    CActor* actor = smart_cast<CActor*>(H_Parent());
    IKinematics* K = actor && actor->active_cam() != eacFirstEye ? smart_cast<IKinematics*>(actor->Visual()) : nullptr;
    const u16 hand = K ? K->LL_BoneID("bip01_l_hand") : BI_NONE;
    if (hand != BI_NONE)
    {
        Fmatrix M;
        M.mul_43(actor->XFORM(), K->LL_GetTransform(hand));
        pos = M.c;
        dir = actor->XFORM().k;
        right = actor->XFORM().i;
    }
    else
    {
        firedeps dep;
        hi->setup_firedeps(dep);
        pos = dep.vLastFP;
        dir = dep.m_FireParticlesXForm.k;
        right = dep.m_FireParticlesXForm.i;
    }
    light_render->set_position(pos);
    light_render->set_rotation(dir, right);
    light_omni->set_position(pos);
    light_omni->set_rotation(dir, right);
    glow_render->set_position(pos);
    glow_render->set_direction(dir);

    if (!lanim)
        return;

    int frame;
    // BGR
    const u32 clr = lanim->CalculateBGR(Device.fTimeGlobal, frame);
    Fcolor fclr;
    fclr.set((float)color_get_B(clr), (float)color_get_G(clr), (float)color_get_R(clr), 1.f);
    fclr.mul_rgb(fBrightness / 255.f);
    if (can_use_dynamic_lights())
    {
        light_render->set_color(fclr);
        light_omni->set_color(fclr);
    }
    glow_render->set_color(fclr);
}

void CFlashlight::OnH_B_Independent(bool just_before_destroy)
{
    SetLights(false);
    inherited::OnH_B_Independent(just_before_destroy);
}

void CFlashlight::OnMoveToRuck(const SInvItemPlace& prev)
{
    SetLights(false);
    inherited::OnMoveToRuck(prev);
}

void CFlashlight::OnStateSwitch(u32 S, u32 oldState)
{
    inherited::OnStateSwitch(S, oldState);
    if (S == eHidden || S == eHiding)
        SetLights(false);
}
