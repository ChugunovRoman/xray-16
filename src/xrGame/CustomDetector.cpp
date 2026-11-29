#include "StdAfx.h"
#include "CustomDetector.h"
#include "ui/ArtefactDetectorUI.h"
#include "HUDManager.h"
#include "Inventory.h"
#include "Level.h"
#include "map_manager.h"
#include "ActorEffector.h"
#include "Actor.h"
#include "xrUICore/Windows/UIWindow.h"
#include "player_hud.h"

#include "Weapon.h"

float _lerp(const float& _val_a, const float& _val_b, const float& _factor);

// A detector that stays in an aim state this long while the weapon in the right hand does not aim leaves the aim, ms
constexpr u32 DETECTOR_ZOOM_HEAL_MS = 500;

// The detector is in the hand and not on its way in or out (shown, aiming with the weapon, throwing a bolt): it may be
// hidden from any of these states
static bool IsDetectorShownState(u32 state)
{
    switch (state)
    {
    case CHUDState::eIdle:
    case CHUDState::eBore:
    case CHUDState::eBoltThrowStart:
    case CHUDState::eBoltThrowIdle:
    case CHUDState::eBoltThrowEnd:
    case CHUDState::eWpnZoomStart:
    case CHUDState::eWpnZoomIdle:
    case CHUDState::eWpnZoomEnd: return true;
    default: return false;
    }
}

ITEM_INFO::ITEM_INFO() : snd_time(0), cur_period(0)
{
    pParticle = nullptr;
    curr_ref = nullptr;
}

ITEM_INFO::~ITEM_INFO()
{
    if (pParticle)
        CParticlesObject::Destroy(pParticle);
}

bool CCustomDetector::CheckCompatibilityInt(CHudItem* itm, u16* slot_to_activate)
{
    if (itm == nullptr)
        return true;

    CInventoryItem& iitm = itm->item();
    u32 slot = iitm.BaseSlot();
    bool bres = (slot == INV_SLOT_2 || slot == KNIFE_SLOT || slot == BOLT_SLOT);
    if (!bres && slot_to_activate)
    {
        *slot_to_activate = NO_ACTIVE_SLOT;
        if (m_pInventory->ItemFromSlot(BOLT_SLOT))
            *slot_to_activate = BOLT_SLOT;

        if (m_pInventory->ItemFromSlot(KNIFE_SLOT))
            *slot_to_activate = KNIFE_SLOT;

        if (m_pInventory->ItemFromSlot(INV_SLOT_3) && m_pInventory->ItemFromSlot(INV_SLOT_3)->BaseSlot() != INV_SLOT_3)
            *slot_to_activate = INV_SLOT_3;

        if (m_pInventory->ItemFromSlot(INV_SLOT_2) && m_pInventory->ItemFromSlot(INV_SLOT_2)->BaseSlot() != INV_SLOT_3)
            *slot_to_activate = INV_SLOT_2;

        if (*slot_to_activate != NO_ACTIVE_SLOT)
            bres = true;
    }

    if (itm->GetState() != CHUDState::eShowing)
        bres = bres && !itm->IsPending();

    if (bres)
    {
        CWeapon* W = smart_cast<CWeapon*>(itm);
        if (W)
            bres = bres && (W->GetState() != CHUDState::eBore) && (W->GetState() != CWeapon::eReload) &&
                (W->GetState() != CWeapon::eSwitch);
    }
    return bres;
}

bool CCustomDetector::CheckCompatibility(CHudItem* itm)
{
    if (!inherited::CheckCompatibility(itm))
        return false;

    if (!CheckCompatibilityInt(itm, NULL))
    {
        HideDetector(EDetectorFastModes::eFast);
        return false;
    }
    return true;
}

void CCustomDetector::HideDetector(EDetectorFastModes bFastMode)
{
    if (IsDetectorShownState(GetState()))
        ToggleDetector(bFastMode);
}

void CCustomDetector::ShowDetector(EDetectorFastModes bFastMode)
{
    if (GetState() == eHidden)
        ToggleDetector(bFastMode);
}

void CCustomDetector::PlayShootAnm()
{
    pcstr anm = "anm_wpn_shoot";
    if (isHUDAnimationExist(anm))
        PlayHUDMotion(anm, anm, FALSE, this, GetState());
}

void CCustomDetector::ToggleDetector(EDetectorFastModes bFastMode)
{
    m_bNeedActivation = false;
    m_bFastAnimMode = bFastMode;

    if (bFastMode == EDetectorFastModes::eNone)
        g_player_hud[1]->set_bone_visible("r_clavicle", TRUE, FALSE);

    if (GetState() == eHidden)
    {
        PIItem iitem = m_pInventory->ActiveItem();
        CHudItem* itm = (iitem) ? iitem->cast_hud_item() : NULL;
        u16 slot_to_activate = NO_ACTIVE_SLOT;

        if (CheckCompatibilityInt(itm, &slot_to_activate))
        {
            if (slot_to_activate != NO_ACTIVE_SLOT)
            {
                m_pInventory->Activate(slot_to_activate);
                m_bNeedActivation = true;
            }
            else
            {
                SwitchState(eShowing);
                TurnDetectorInternal(true);
            }
        }
    }
    // Not only from eIdle: a detector left in an aim or bolt throw state (its states come from the weapon) must still
    // be hidden by its key and by a two-handed weapon, otherwise it blocks the hands
    else if (IsDetectorShownState(GetState()))
        SwitchState(eHiding);
}

shared_str CCustomDetector::GetToggleAnmName(pcstr const type) const
{
    shared_str anm = make_string("anm_%s", type).c_str();

    if (m_bFastAnimMode == EDetectorFastModes::eFast)
        anm = make_string("%s_fast", anm.c_str()).c_str();
    if (m_bFastAnimMode == EDetectorFastModes::eQuick)
        anm = make_string("%s_quick", anm.c_str()).c_str();
    if (m_bFastAnimMode == EDetectorFastModes::eInZoomFast)
        anm = "anm_zoom_hide_fast";

    return anm;
}

void CCustomDetector::OnStateSwitch(u32 S, u32 oldState)
{
    inherited::OnStateSwitch(S, oldState);

    CInventoryOwner* owner = smart_cast<CInventoryOwner*>(this->H_Parent());
    if (owner && owner->object_id() != 0)
        return;

    switch (S)
    {
    case eShowing:
    {
        g_player_hud[1]->attach_item(this);
        g_player_hud[0]->CheckCompatibility(this);
        m_sounds.PlaySound("sndShow", Fvector().set(0, 0, 0), this, true, false);
        const shared_str anm = GetToggleAnmName("show");
        PlayHUDMotion(anm, "anim_show", FALSE /*TRUE*/, this, GetState());
        SetPending(TRUE);
    }
    break;
    case eHiding:
    {
        if (oldState != eHiding)
        {
            m_sounds.PlaySound("sndHide", Fvector().set(0, 0, 0), this, true, false);
            const shared_str anm = GetToggleAnmName("hide");
            PlayHUDMotion(anm, "anim_hide", FALSE/*TRUE*/, this, GetState());
            SetPending(TRUE);
        }
    }
    break;
    case eBoltThrowStart:
    {
        if (oldState != eHiding)
            PlayHUDMotion(isHUDAnimationExist("anm_throw_start") ? "anm_throw_start" : "anm_idle", "anim_idle", FALSE, this, GetState());
    }
    break;
    case eBoltThrowIdle:
    {
        if (oldState != eHiding)
            PlayHUDMotion(isHUDAnimationExist("anm_throw") ? "anm_throw" : "anm_idle", "anim_idle", FALSE, this, GetState());
    }
    break;
    case eBoltThrowEnd:
    {
        if (oldState != eHiding)
            PlayHUDMotion(isHUDAnimationExist("anm_throw_end") ? "anm_throw_end" : "anm_idle", "anim_idle", FALSE, this, GetState());
    }
    break;
    case eWpnZoomStart:
    {
        if (oldState != eHiding)
            PlayHUDMotion(isHUDAnimationExist("anm_zoom_in") ? "anm_zoom_in" : "anm_idle", "anim_idle", FALSE, this, GetState());
    }
    break;
    case eWpnZoomIdle:
    {
        if (oldState != eHiding)
            PlayHUDMotion(isHUDAnimationExist("anm_idle_zoom") ? "anm_idle_zoom" : "anm_idle", "anim_idle", FALSE, this, GetState());
        SetPending(FALSE);
    }
    break;
    case eWpnZoomEnd:
    {
        attachable_hud_item* i0 = g_player_hud[0]->attached_item();
        if (i0)
        {
            CWeapon* wpn = smart_cast<CWeapon*>(i0->m_parent_hud_item);
            if (wpn)
            {
                u32 state = wpn->GetState();
                if (state == CWeapon::eReload || state == CWeapon::eMagEmpty)
                {
                    SwitchState(eHiding);
                    PlayHUDMotion(isHUDAnimationExist("anm_zoom_hide_fast") ? "anm_zoom_hide_fast" : "anm_idle", "anim_idle", FALSE, this, GetState());
                    return;
                }
            }
        }

        if (oldState != eHiding)
            PlayHUDMotion(isHUDAnimationExist("anm_zoom_out") ? "anm_zoom_out" : "anm_idle", "anim_idle", FALSE, this, GetState());
    }
    break;
    case eIdle:
    {
        PlayAnimIdle();
        // The end of eShowing may be cut by an aim state of the weapon: the detector in the hand is active anyway,
        // otherwise CInventory would keep the weapon keys waiting for it
        m_bDetectorActive = true;
        SetPending(FALSE);
    }
    break;
    }
}

void CCustomDetector::OnAnimationEnd(u32 state)
{
    inherited::OnAnimationEnd(state);
    switch (state)
    {
    case eShowing:
    {
        // An aim of the weapon started during the show was dropped (player_hud::set_detector_state ignores eShowing):
        // enter the aim pose now instead of the plain idle one, as if the aim had started from eIdle
        attachable_hud_item* hand = g_player_hud[0]->attached_item();
        const CWeapon* aim_wpn = hand ? smart_cast<CWeapon*>(hand->m_parent_hud_item) : nullptr;
        if (aim_wpn && (aim_wpn->IsZoomed() || aim_wpn->IsSecondZoomed()))
        {
            SetPending(FALSE);
            SwitchState(eWpnZoomStart);
        }
        else
            SwitchState(eIdle);
        m_bDetectorActive = true;
        if (IsUsingCondition() && m_fDecayRate > 0.f)
            this->SetCondition(-m_fDecayRate);
        if (g_player_hud[0]->attached_item())
            g_player_hud[1]->set_bone_visible("r_clavicle", FALSE, FALSE);
    }
    break;
    case eBoltThrowEnd:
    case eWpnZoomEnd:
    {
        SwitchState(eIdle);
        PlayAnimIdle();
        SetPending(FALSE);
    }
    break;
    case eWpnZoomStart:
    {
        SwitchState(eWpnZoomIdle);
        SetPending(FALSE);
    }
    break;
    case eHiding:
    {
        SwitchState(eHidden);
        TurnDetectorInternal(false);
        g_player_hud[1]->detach_item(this);
        g_player_hud[0]->after_detach_item_idx(this);
        g_player_hud[0]->set_bone_visible("l_clavicle", TRUE, FALSE);
        m_bDetectorActive = false;
    }
    break;
    }
}

void CCustomDetector::UpdateXForm() { CInventoryItem::UpdateXForm(); }
void CCustomDetector::OnActiveItem()
{
    m_bDetectorActive = false;
}
void CCustomDetector::OnHiddenItem()
{
    m_bDetectorActive = false;
}
CCustomDetector::CCustomDetector()
{
    m_ui = NULL;
    m_bFastAnimMode = EDetectorFastModes::eNone;
    m_bNeedActivation = false;
    m_fLR_MovingFactor = 0.f;
    m_bDetectorActive = false;
    m_fLR_CameraFactor = 0.f;
    m_fLR_InertiaFactor = 0.f;
    m_fUD_InertiaFactor = 0.f;
}

CCustomDetector::~CCustomDetector()
{
    m_artefacts.destroy();
    TurnDetectorInternal(false);
    xr_delete(m_ui);
}

bool CCustomDetector::net_Spawn(CSE_Abstract* DC)
{
    TurnDetectorInternal(false);
    return (inherited::net_Spawn(DC));
}

void CCustomDetector::Load(LPCSTR section)
{
    m_animation_slot = 7;
    inherited::Load(section);

    m_fAfDetectRadius = pSettings->read_if_exists<float>(section, "af_radius", 30.0f);
    m_fAfVisRadius = pSettings->read_if_exists<float>(section, "af_vis_radius", 2.0f);
    m_fDecayRate = READ_IF_EXISTS(pSettings, r_float, section, "decay_rate", 0.f); //Alundaio
    m_artefacts.load(section, "af");

    m_sounds.LoadSound(section, "snd_draw", "sndShow");
    m_sounds.LoadSound(section, "snd_holster", "sndHide");
}

void CCustomDetector::shedule_Update(u32 dt)
{
    inherited::shedule_Update(dt);

    if (!IsWorking())
        return;

    Position().set(H_Parent()->Position());

    Fvector P;
    P.set(H_Parent()->Position());

    if (IsUsingCondition() && GetCondition() <= 0.01f)
        return;

    m_artefacts.feel_touch_update(P, m_fAfDetectRadius);
}

bool CCustomDetector::IsWorking() { return m_bWorking && H_Parent() && H_Parent() == Level().CurrentViewEntity(); }
void CCustomDetector::UpfateWork()
{
    UpdateAf();
    m_ui->update();
}

void CCustomDetector::UpdateVisibility()
{
    // check visibility
    // Aim states come from the weapon (player_hud::set_detector_state) through asynchronous state events: the end of
    // an aim animation may send its stale next state after the weapon already left the aim, and the detector would stay
    // in the aim for good. It leaves the aim when the weapon in the right hand aims no more.
    const u32 det_state = GetState();
    if ((det_state == eWpnZoomStart || det_state == eWpnZoomIdle) && GetNextState() != eWpnZoomEnd &&
        HudItemData() && CurrStateTime() > DETECTOR_ZOOM_HEAL_MS)
    {
        attachable_hud_item* hand = g_player_hud[0]->attached_item();
        const CWeapon* aim_wpn = hand ? smart_cast<CWeapon*>(hand->m_parent_hud_item) : nullptr;
        if (!aim_wpn || (!aim_wpn->IsZoomed() && !aim_wpn->IsSecondZoomed()))
        {
            SwitchState(eWpnZoomEnd);
            return;
        }
    }

    attachable_hud_item* i0 = g_player_hud[0]->attached_item();
    if (i0 && HudItemData())
    {
        bool bClimb = ((Actor()->MovingState() & mcClimb) != 0);
        if (bClimb)
        {
            HideDetector(EDetectorFastModes::eQuick);
            m_bNeedActivation = true;
        }
        else
        {
            CWeapon* wpn = smart_cast<CWeapon*>(i0->m_parent_hud_item);
            if (wpn)
            {
                u32 state = wpn->GetState();
                if (state == CWeapon::eReload || state == CWeapon::eSwitch)
                {
                    if (GetState() == eWpnZoomEnd)
                        HideDetector(EDetectorFastModes::eInZoomFast);
                    else
                        HideDetector(EDetectorFastModes::eQuick);
                    m_bNeedActivation = true;
                }
            }
        }
    }
    else if (m_bNeedActivation)
    {
        attachable_hud_item* i0 = g_player_hud[0]->attached_item();
        bool bClimb = ((Actor()->MovingState() & mcClimb) != 0);
        if (!bClimb)
        {
            CHudItem* huditem = (i0) ? i0->m_parent_hud_item : NULL;
            bool bChecked = !huditem || CheckCompatibilityInt(huditem, 0);

            if (bChecked)
                ShowDetector(EDetectorFastModes::eQuick);
        }
    }
}

void CCustomDetector::UpdateCL()
{
    ZoneScopedN("ucl_CCustomDetector");
    inherited::UpdateCL();

    if (H_Parent() != Level().CurrentEntity())
        return;

    UpdateVisibility();
    if (!IsWorking())
        return;
    UpfateWork();
}

void CCustomDetector::OnH_A_Chield() { inherited::OnH_A_Chield(); }
void CCustomDetector::OnH_B_Independent(bool just_before_destroy)
{
    inherited::OnH_B_Independent(just_before_destroy);

    m_artefacts.clear();

	if (GetState() != eHidden)
	{
		// Detaching hud item and animation stop in OnH_A_Independent
		TurnDetectorInternal(false);
		SwitchState(eHidden);
	}
}

void CCustomDetector::OnMoveToRuck(const SInvItemPlace& prev)
{
    inherited::OnMoveToRuck(prev);
    if (prev.type == eItemPlaceSlot)
    {
        SwitchState(eHidden);
        g_player_hud[1]->detach_item(this);
        g_player_hud[0]->after_detach_item_idx(this);
        g_player_hud[0]->set_bone_visible("l_clavicle", TRUE, FALSE);
    }
    TurnDetectorInternal(false);
    StopCurrentAnimWithoutCallback();
}

void CCustomDetector::OnMoveToSlot(const SInvItemPlace& prev) { inherited::OnMoveToSlot(prev); }
void CCustomDetector::TurnDetectorInternal(bool b)
{
    m_bWorking = b;
    if (b && m_ui == NULL)
    {
        CreateUI();
    }
    else
    {
        //.		xr_delete			(m_ui);
    }

    UpdateNightVisionMode(b);
}

#include "game_base_space.h"
void CCustomDetector::UpdateNightVisionMode(bool b_on) {}
bool CAfList::feel_touch_contact(IGameObject* O)
{
    TypesMapIt it = m_TypesMap.find(O->cNameSect());

    bool res = (it != m_TypesMap.end());
    if (res)
    {
        CArtefact* pAf = smart_cast<CArtefact*>(O);

        if (pAf->GetAfRank() > m_af_rank)
            res = false;
    }
    return res;
}

void CCustomDetector::UpdateHudAdditional(Fmatrix& trans)
{
    CActor* pActor = smart_cast<CActor*>(H_Parent());
    if (!pActor)
        return;

    attachable_hud_item* hi = HudItemData();
    R_ASSERT(hi);

    //============= Подготавливаем общие переменные =============//

    u8 idx = GetCurrentHudOffsetIdx();
    clamp(idx, u8(0), u8(1));
    bool bForAim = (idx == 1);

    float fInertiaPower = GetInertionPowerFactor();

    float fYMag = pActor->fFPCamYawMagnitude;
    float fPMag = pActor->fFPCamPitchMagnitude;

    static float fAvgTimeDelta = Device.fTimeDelta;
    float friction_i = 1.f - 0.8f;
    fAvgTimeDelta = fAvgTimeDelta * 0.8f + Device.fTimeDelta * friction_i;

    //======== Проверяем доступность инерции и стрейфа ========//
    if (!g_player_hud[1]->inertion_allowed())
        return;

    //============= Боковой стрейф с оружием =============//
    float fStrafeMaxTime = m_strafe_offset[2][idx].y; // Макс. время в секундах, за которое мы наклонимся из центрального положения
    if (fStrafeMaxTime <= EPS)
        fStrafeMaxTime = 0.01f;

    float fStepPerUpd = fAvgTimeDelta / fStrafeMaxTime; // Величина изменение фактора поворота

    // Добавляем боковой наклон от движения камеры
    float fCamReturnSpeedMod = 1.5f; // Восколько ускоряем нормализацию наклона, полученного от движения камеры (только от бедра)
    // Высчитываем минимальную скорость поворота камеры для начала инерции
    float fStrafeMinAngle = _lerp(
        m_strafe_offset[3][0].y,
        m_strafe_offset[3][1].y,
        0.2);

    // Высчитываем мксимальный наклон от поворота камеры
    float fCamLimitBlend = _lerp(
        m_strafe_offset[3][0].x,
        m_strafe_offset[3][1].x,
        0.2);

    // Считаем стрейф от поворота камеры
    if (abs(fYMag) > (m_fLR_CameraFactor == 0.0f ? fStrafeMinAngle : 0.0f))
    { //--> Камера крутится по оси Y
        m_fLR_CameraFactor -= (fYMag * 0.025f);

        clamp(m_fLR_CameraFactor, -fCamLimitBlend, fCamLimitBlend);
    }
    else
    { //--> Камера не поворачивается - убираем наклон
        if (m_fLR_CameraFactor < 0.0f)
        {
            m_fLR_CameraFactor += fStepPerUpd * (bForAim ? 1.0f : fCamReturnSpeedMod);
            clamp(m_fLR_CameraFactor, -fCamLimitBlend, 0.0f);
        }
        else
        {
            m_fLR_CameraFactor -= fStepPerUpd * (bForAim ? 1.0f : fCamReturnSpeedMod);
            clamp(m_fLR_CameraFactor, 0.0f, fCamLimitBlend);
        }
    }
    // Добавляем боковой наклон от ходьбы вбок
    float fChangeDirSpeedMod = 3; // Восколько быстро меняем направление направление наклона, если оно в другую сторону от текущего

    u32 iMovingState = pActor->MovingState();
    if ((iMovingState & mcLStrafe) != 0)
    { // Движемся влево
        float fVal = (m_fLR_MovingFactor > 0.f ? fStepPerUpd * fChangeDirSpeedMod : fStepPerUpd);
        m_fLR_MovingFactor -= fVal;
    }
    else if ((iMovingState & mcRStrafe) != 0)
    { // Движемся вправо
        float fVal = (m_fLR_MovingFactor < 0.f ? fStepPerUpd * fChangeDirSpeedMod : fStepPerUpd);
        m_fLR_MovingFactor += fVal;
    }
    else
    { // Двигаемся в любом другом направлении - плавно убираем наклон
        if (m_fLR_MovingFactor < 0.0f)
        {
            m_fLR_MovingFactor += fStepPerUpd;
            clamp(m_fLR_MovingFactor, -1.0f, 0.0f);
        }
        else
        {
            m_fLR_MovingFactor -= fStepPerUpd;
            clamp(m_fLR_MovingFactor, 0.0f, 1.0f);
        }
    }

    clamp(m_fLR_MovingFactor, -1.0f, 1.0f); // Фактор боковой ходьбы не должен превышать эти лимиты

    // Вычисляем и нормализируем итоговый фактор наклона
    float fLR_Factor = m_fLR_MovingFactor + (m_fLR_CameraFactor * fInertiaPower);
    clamp(fLR_Factor, -1.0f, 1.0f); // Фактор боковой ходьбы не должен превышать эти лимиты

    //============= Инерция оружия =============//
   // Параметры инерции
    float fInertiaSpeedMod = _lerp(
        hi->m_measures.m_inertion_params.m_tendto_speed,
        hi->m_measures.m_inertion_params.m_tendto_speed_aim,
        0.2);

    float fInertiaReturnSpeedMod = _lerp(
        hi->m_measures.m_inertion_params.m_tendto_ret_speed,
        hi->m_measures.m_inertion_params.m_tendto_ret_speed_aim,
        0.2);

    float fInertiaMinAngle = _lerp(
        hi->m_measures.m_inertion_params.m_min_angle,
        hi->m_measures.m_inertion_params.m_min_angle_aim,
        0.2);

    Fvector4 vIOffsets; // x = L, y = R, z = U, w = D
    vIOffsets.x = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.x,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.x,
        0.2) * fInertiaPower;
    vIOffsets.y = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.y,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.y,
        0.2) * fInertiaPower;
    vIOffsets.z = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.z,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.z,
        0.2) * fInertiaPower;
    vIOffsets.w = _lerp(
        hi->m_measures.m_inertion_params.m_offset_LRUD.w,
        hi->m_measures.m_inertion_params.m_offset_LRUD_aim.w,
        0.2) * fInertiaPower;

    // Высчитываем инерцию из поворотов камеры
    bool bIsInertionPresent = m_fLR_InertiaFactor != 0.0f || m_fUD_InertiaFactor != 0.0f;
    if (abs(fYMag) > fInertiaMinAngle || bIsInertionPresent)
    {
        float fSpeed = fInertiaSpeedMod;
        if (fYMag > 0.0f && m_fLR_InertiaFactor > 0.0f ||
            fYMag < 0.0f && m_fLR_InertiaFactor < 0.0f)
        {
            fSpeed *= 2.f; //--> Ускоряем инерцию при движении в противоположную сторону
        }

        m_fLR_InertiaFactor -= (fYMag * fAvgTimeDelta * fSpeed); // Горизонталь (м.б. > |1.0|)
    }

    if (abs(fPMag) > fInertiaMinAngle || bIsInertionPresent)
    {
        float fSpeed = fInertiaSpeedMod;
        if (fPMag > 0.0f && m_fUD_InertiaFactor > 0.0f ||
            fPMag < 0.0f && m_fUD_InertiaFactor < 0.0f)
        {
            fSpeed *= 2.f; //--> Ускоряем инерцию при движении в противоположную сторону
        }

        m_fUD_InertiaFactor -= (fPMag * fAvgTimeDelta * fSpeed); // Вертикаль (м.б. > |1.0|)
    }

    clamp(m_fLR_InertiaFactor, -1.0f, 1.0f);
    clamp(m_fUD_InertiaFactor, -1.0f, 1.0f);

    // Плавное затухание инерции (основное, но без линейной никогда не опустит инерцию до полного 0.0f)
    m_fLR_InertiaFactor *= clampr(1.f - fAvgTimeDelta * fInertiaReturnSpeedMod, 0.0f, 1.0f);
    m_fUD_InertiaFactor *= clampr(1.f - fAvgTimeDelta * fInertiaReturnSpeedMod, 0.0f, 1.0f);

    // Минимальное линейное затухание инерции при покое (горизонталь)
    if (fYMag == 0.0f)
    {
        float fRetSpeedMod = (fYMag == 0.0f ? 1.0f : 0.75f) * (fInertiaReturnSpeedMod * 0.075f);
        if (m_fLR_InertiaFactor < 0.0f)
        {
            m_fLR_InertiaFactor += fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fLR_InertiaFactor, -1.0f, 0.0f);
        }
        else
        {
            m_fLR_InertiaFactor -= fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fLR_InertiaFactor, 0.0f, 1.0f);
        }
    }

    // Минимальное линейное затухание инерции при покое (вертикаль)
    if (fPMag == 0.0f)
    {
        float fRetSpeedMod = (fPMag == 0.0f ? 1.0f : 0.75f) * (fInertiaReturnSpeedMod * 0.075f);
        if (m_fUD_InertiaFactor < 0.0f)
        {
            m_fUD_InertiaFactor += fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fUD_InertiaFactor, -1.0f, 0.0f);
        }
        else
        {
            m_fUD_InertiaFactor -= fAvgTimeDelta * fRetSpeedMod;
            clamp(m_fUD_InertiaFactor, 0.0f, 1.0f);
        }
    }

    // Применяем инерцию к худу
    float fLR_lim = (m_fLR_InertiaFactor < 0.0f ? vIOffsets.x : vIOffsets.y);
    float fUD_lim = (m_fUD_InertiaFactor < 0.0f ? vIOffsets.z : vIOffsets.w);

    Fvector curr_offs;
    curr_offs = { fLR_lim * -1.f * m_fLR_InertiaFactor, fUD_lim * m_fUD_InertiaFactor, 0.0f };

    Fmatrix hud_rotation;
    hud_rotation.identity();
    hud_rotation.translate_over(curr_offs);
    trans.mulB_43(hud_rotation);
}
