#include "pch_script.h"
#include "WorldCommandBuffer.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "addon_object_events.h"
#include <tracy/Tracy.hpp>

#include "WeaponMagazined.h"
#include "Actor.h"
#include "ParticlesObject.h"
#include "Scope.h"
#include "Silencer.h"
#include "GrenadeLauncher.h"
#include "Inventory.h"
#include "InventoryOwner.h"
#include "xrServer_Objects_ALife_Items.h"
#include "ActorEffector.h"
#include "EffectorZoomInertion.h"
#include "xrEngine/xr_level_controller.h"
#include "UIGameCustom.h"
#include "Common/object_broker.h"
#include "MPPlayersBag.h"
#include "ui/UIXmlInit.h"
#include "xrUICore/Static/UIStatic.h"
#include "game_object_space.h"
#include "xrScriptEngine/script_callback_ex.h"
#include "script_game_object.h"
#include "HudSound.h"
#include "player_hud.h"

CWeaponMagazined::CWeaponMagazined(ESoundTypes eSoundType) : CWeapon(), m_bStopedAfterQueueFired(false)
{
    m_eSoundShow = ESoundTypes(SOUND_TYPE_ITEM_TAKING | eSoundType);
    m_eSoundHide = ESoundTypes(SOUND_TYPE_ITEM_HIDING | eSoundType);

    m_eSoundShot = ESoundTypes(SOUND_TYPE_WEAPON_SHOOTING | eSoundType);
    m_eSoundEmptyClick = ESoundTypes(SOUND_TYPE_WEAPON_EMPTY_CLICKING | eSoundType);

    m_eSoundReload = ESoundTypes(SOUND_TYPE_WEAPON_RECHARGING | eSoundType);
    m_eSoundReloadEmpty = ESoundTypes(SOUND_TYPE_WEAPON_RECHARGING | eSoundType);

    m_sounds_enabled = true;

    m_sSndShotCurrent = nullptr;
    m_sSilencerFlameParticles = m_sSilencerSmokeParticles = nullptr;

    m_bFireSingleShot = false;
    m_iShotNum = 0;
    m_fOldBulletSpeed = 0;
    m_iQueueSize = WEAPON_ININITE_QUEUE;
    m_bLockType = false;
    iMagSizeCurrent = 0;
}

CWeaponMagazined::~CWeaponMagazined()
{
    // sounds
}

void CWeaponMagazined::net_Destroy() { inherited::net_Destroy(); }

//AVO: for custom added sounds check if sound exists
bool CWeaponMagazined::WeaponSoundExist(pcstr section, pcstr sound_name) const
{
    pcstr str;
    if (process_if_exists_set(section, sound_name, &CInifile::r_string, str, true))
        return true;
#ifdef DEBUG
    Msg("~ [WARNING] ------ Sound [%s] does not exist in [%s]", sound_name, section);
#endif
    return false;
}

//-AVO

void CWeaponMagazined::Load(LPCSTR section)
{
    inherited::Load(section);

    // Sounds
    m_sounds.LoadSound(section, "snd_draw", "sndShow", true, m_eSoundShow);
    m_sounds.LoadSound(section, "snd_holster", "sndHide", true, m_eSoundHide);

    //Alundaio: LAYERED_SND_SHOOT
    m_layered_sounds.LoadSound(section, "snd_shoot", "sndShot", false, m_eSoundShot);
    //-Alundaio

    m_sounds.LoadSound(section, "snd_empty", "sndEmptyClick", true, m_eSoundEmptyClick);
    m_sounds.LoadSound(section, "snd_reload", "sndReload", true, m_eSoundReload);

    if (WeaponSoundExist(section, "snd_reload_empty"))
        m_sounds.LoadSound(section, "snd_reload_empty", "sndReloadEmpty", true, m_eSoundReloadEmpty);
    if (WeaponSoundExist(section, "snd_reload_misfire"))
        m_sounds.LoadSound(section, "snd_reload_misfire", "sndReloadMisfire", true, m_eSoundReloadMisfire);

    //звуки и партиклы глушителя, если такой есть
    if (m_eSilencerStatus == ALife::eAddonAttachable || m_eSilencerStatus == ALife::eAddonPermanent)
    {
        if (pSettings->line_exist(section, "silencer_flame_particles"))
            m_sSilencerFlameParticles = pSettings->r_string(section, "silencer_flame_particles");
        if (pSettings->line_exist(section, "silencer_smoke_particles"))
            m_sSilencerSmokeParticles = pSettings->r_string(section, "silencer_smoke_particles");

        //Alundaio: LAYERED_SND_SHOOT Silencer
        m_layered_sounds.LoadSound(section, "snd_silncer_shot", "sndSilencerShot", false, m_eSoundShot);
        //-Alundaio
    }

    if (IsSilencerAttached() && m_layered_sounds.FindSoundItem("sndSilencerShot", false))
        m_sSndShotCurrent = "sndSilencerShot";
    else
        m_sSndShotCurrent = "sndShot";

    m_iBaseDispersionedBulletsCount = READ_IF_EXISTS(pSettings, r_u8, section, "base_dispersioned_bullets_count", 0);
    m_fBaseDispersionedBulletsSpeed =
        READ_IF_EXISTS(pSettings, r_float, section, "base_dispersioned_bullets_speed", m_fStartBulletSpeed);

    if (pSettings->line_exist(section, "fire_modes"))
    {
        m_bHasDifferentFireModes = true;
        shared_str FireModesList = pSettings->r_string(section, "fire_modes");
        int ModesCount = _GetItemCount(FireModesList.c_str());
        m_aFireModes.clear();

        for (int i = 0; i < ModesCount; i++)
        {
            string16 sItem;
            _GetItem(FireModesList.c_str(), i, sItem);
            m_aFireModes.push_back((s8)atoi(sItem));
        }

        m_iCurFireMode = ModesCount - 1;
        m_iPrefferedFireMode = READ_IF_EXISTS(pSettings, r_s16, section, "preffered_fire_mode", -1);
    }
    else
    {
        m_bHasDifferentFireModes = false;
    }

    if (pSettings->line_exist(section, "bullet_bones"))
    {
        bHasBulletsToHide = true;
        LPCSTR str = pSettings->r_string(section, "bullet_bones");
        for (int i = 0, count = _GetItemCount(str); i < count; ++i)
        {
            string128 bullet_bone_name;
            _GetItem(str, i, bullet_bone_name);
            bullets_bones.push_back(bullet_bone_name);
            bullet_cnt++;
        }
    }

    m_bullet_show_frame = pSettings->read_if_exists<u16>(section, "bullet_show_frame", 0);

    LoadSilencerKoeffs(false);
}

bool CWeaponMagazined::UseScopeTexture()
{
    return bScopeIsHasTexture;
}

int CWeaponMagazined::CheckAmmoBeforeReload(u8& v_ammoType)
{
    if (m_set_next_ammoType_on_reload != undefined_ammo_type)
        v_ammoType = m_set_next_ammoType_on_reload;

    if (m_ammoTypes.size() <= v_ammoType)
        return 0;

    LPCSTR tmp_sect_name = m_ammoTypes[v_ammoType].c_str();

    if (!tmp_sect_name)
        return 0;

    CWeaponAmmo* ammo = smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(tmp_sect_name));

    if (!ammo && !m_bLockType)
        for (u8 i = 0; i < u8(m_ammoTypes.size()); ++i)
            if (smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(m_ammoTypes[i].c_str())))
            {
                v_ammoType = i;
                break;
            }

    return GetAmmoCount(v_ammoType);

}

void CWeaponMagazined::FireStart()
{
    if (!IsMisfire())
    {
        if (IsValid())
        {
            if (!IsWorking() || AllowFireWhileWorking() ||
                (!ParentIsActor() && GetState() == eIdle && GetNextState() == eIdle))
            {
                if (GetState() == eReload)
                    return;
                if (GetState() == eShowing)
                    return;
                if (GetState() == eHiding)
                    return;
                if (GetState() == eMisfire)
                    return;
                if (GetState() == eUnMisfire) 
                    return;

                inherited::FireStart();

                if (iAmmoElapsed == 0)
                    OnMagazineEmpty();
                else
                {
                    R_ASSERT(H_Parent());
                    SwitchState(eFire);
                }
            }
        }
        else
        {
            if (eReload != GetState())
                OnMagazineEmpty();
        }
    }
    else // misfire
    {
        // Alundaio
        if (const auto object = smart_cast<CGameObject*>(H_Parent()))
        {
            object->callback(GameObject::eOnWeaponJammed)(object->lua_game_object(), this->lua_game_object());
            gw::addons::objevents::ActorWeapon(gw::addons::objevents::EWeapon::Jammed, object, this); // the weapon, not the owner (B4.2)
        }

        if (smart_cast<CActor*>(this->H_Parent()) && (Level().CurrentViewEntity() == H_Parent()))
            CurrentGameUI()->AddCustomStatic("gun_jammed", true);

        OnEmptyClick();
    }
}

void CWeaponMagazined::FireEnd()
{
    inherited::FireEnd();

    // XXX: disable autoreload via console
    CActor* actor = smart_cast<CActor*>(H_Parent());
    if (m_pInventory && !iAmmoElapsed && actor && GetState() != eReload)
        Reload();
    else if (!actor)
    {
        // For NPCs, ending fire cancels any pending single shot and stuck eFire transition.
        m_bFireSingleShot = false;
        if (GetState() == eFire && GetNextState() == eFire && m_iShotNum == 0 && !m_bStopAtEndAnimIsRunning)
            SwitchState(eIdle);
    }
}

void CWeaponMagazined::Reload()
{
    inherited::Reload();
    TryReload();
}

void CWeaponMagazined::reload(LPCSTR section)
{
    inherited::reload(section);

    //звуки и партиклы глушителя, если такой есть
    if (m_eSilencerStatus == ALife::eAddonAttachable || m_eSilencerStatus == ALife::eAddonPermanent)
    {
        if (pSettings->line_exist(section, "silencer_flame_particles"))
            m_sSilencerFlameParticles = pSettings->r_string(section, "silencer_flame_particles");
        if (pSettings->line_exist(section, "silencer_smoke_particles"))
            m_sSilencerSmokeParticles = pSettings->r_string(section, "silencer_smoke_particles");

        //Alundaio: LAYERED_SND_SHOOT Silencer
        m_layered_sounds.LoadSound(section, "snd_silncer_shot", "sndSilencerShot", false, m_eSoundShot);
        //-Alundaio
    }

    if (IsSilencerAttached() && m_layered_sounds.FindSoundItem("sndSilencerShot", false))
        m_sSndShotCurrent = "sndSilencerShot";
    else
        m_sSndShotCurrent = "sndShot";
}

bool CWeaponMagazined::TryReload()
{
    if (m_pInventory && !m_ammoTypes.empty())
    {
        if (IsGameTypeSingle() && ParentIsActor())
        {
            int AC = GetSuitableAmmoTotal();
            Actor()->callback(GameObject::eWeaponNoAmmoAvailable)(lua_game_object(), AC);
            gw::addons::objevents::ActorWeapon(gw::addons::objevents::EWeapon::Reload, H_Parent(), this, AC);
        }

        if (m_ammoType >= m_ammoTypes.size())
            m_ammoType = 0;
        m_pCurrentAmmo = smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(m_ammoTypes[m_ammoType].c_str()));

        if (IsMisfire() && iAmmoElapsed)
        {
            SetPending(true);
            SwitchState(eUnMisfire);
            return true;
        }

        if (m_pCurrentAmmo || unlimited_ammo())
        {
            SetPending(true);
            SwitchState(eReload);
            return true;
        }
        else
            for (u8 i = 0; i < u8(m_ammoTypes.size()); ++i)
            {
                m_pCurrentAmmo = smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(m_ammoTypes[i].c_str()));
                if (m_pCurrentAmmo)
                {
                    m_set_next_ammoType_on_reload = i;
                    SetPending(true);
                    SwitchState(eReload);
                    return true;
                }
            }
    }

    if (GetState() != eIdle)
        SwitchState(eIdle);

    return false;
}

bool CWeaponMagazined::IsAmmoAvailable()
{
    if (!m_pInventory)
        return false;
    for (const auto& ammo : m_ammoTypes)
        if (smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(ammo.c_str())))
            return true;
    return false;
}

void CWeaponMagazined::OnMagazineEmpty()
{
    if (IsGameTypeSingle() && ParentIsActor())
    {
        int AC = GetSuitableAmmoTotal();
        Actor()->callback(GameObject::eOnWeaponMagazineEmpty)(lua_game_object(), AC);
        gw::addons::objevents::ActorWeapon(gw::addons::objevents::EWeapon::NoAmmo, H_Parent(), this, AC);
    }

    if (GetState() == eIdle)
    {
        OnEmptyClick();
        return;
    }

    if (GetNextState() != eMagEmpty && GetNextState() != eReload)
    {
        SwitchState(eMagEmpty);
    }

    inherited::OnMagazineEmpty();
}

void CWeaponMagazined::UnloadMagazine(bool spawn_ammo)
{
	last_hide_bullet = -1;
	HUD_VisualBulletUpdate(true);

    xr_map<shared_str, u16> l_ammo;

    while (!m_magazine.empty())
    {
        CCartridge& l_cartridge = m_magazine.back();
        shared_str sect = l_cartridge.m_ammoSect;
        if (!sect.size() && m_ammoType < m_ammoTypes.size())
            sect = m_ammoTypes[m_ammoType];
        if (sect.size())
            ++l_ammo[sect];
        m_magazine.pop_back();
        if (iAmmoElapsed > 0)
            --iAmmoElapsed;
    }
    iAmmoElapsed = 0;

    VERIFY((u32)iAmmoElapsed == m_magazine.size());

    if (IsGameTypeSingle() && ParentIsActor())
    {
        int AC = GetSuitableAmmoTotal();
        Actor()->callback(GameObject::eOnWeaponMagazineEmpty)(lua_game_object(), AC);
        gw::addons::objevents::ActorWeapon(gw::addons::objevents::EWeapon::NoAmmo, H_Parent(), this, AC);
    }

    if (!spawn_ammo)
        return;

    xr_map<shared_str, u16>::iterator l_it;
    for (l_it = l_ammo.begin(); l_ammo.end() != l_it; ++l_it)
    {
        LPCSTR sect = l_it->first.c_str();
        if (!sect || !sect[0])
            continue;
        if (m_pInventory)
        {
            CWeaponAmmo* l_pA = smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(sect));
            if (l_pA)
            {
                u16 l_free = l_pA->m_boxSize - l_pA->m_boxCurr;
                l_pA->m_boxCurr = l_pA->m_boxCurr + (l_free < l_it->second ? l_free : l_it->second);
                l_it->second = l_it->second - (l_free < l_it->second ? l_free : l_it->second);
            }
        }
        if (l_it->second && !unlimited_ammo())
            SpawnAmmo(l_it->second, sect);
    }
}

void CWeaponMagazined::ReloadMagazine()
{
    m_needReload = false;
    m_BriefInfo_CalcFrame = 0;

    //устранить осечку при перезарядке
    if (IsMisfire())
    {
        bMisfire = false;
        if (bClearJamOnly)
        {
            bClearJamOnly = false;
            return;
        }
    }

    if (!m_bLockType)
    {
        m_pCurrentAmmo = nullptr;
    }

    if (!m_pInventory)
        return;

    if (m_set_next_ammoType_on_reload != undefined_ammo_type)
    {
        m_ammoType = m_set_next_ammoType_on_reload;
        m_set_next_ammoType_on_reload = undefined_ammo_type;
    }

    if (!unlimited_ammo())
    {
        if (m_ammoTypes.size() <= m_ammoType)
            return;

        LPCSTR tmp_sect_name = m_ammoTypes[m_ammoType].c_str();

        if (!tmp_sect_name)
            return;

        //попытаться найти в инвентаре патроны текущего типа
        m_pCurrentAmmo = smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(tmp_sect_name));

        if (!m_pCurrentAmmo && !m_bLockType)
        {
            for (u8 i = 0; i < u8(m_ammoTypes.size()); ++i)
            {
                //проверить патроны всех подходящих типов
                m_pCurrentAmmo = smart_cast<CWeaponAmmo*>(m_pInventory->GetAny(m_ammoTypes[i].c_str()));
                if (m_pCurrentAmmo)
                {
                    m_ammoType = i;
                    break;
                }
            }
        }
    }

    //нет патронов для перезарядки
    if (!m_pCurrentAmmo && !unlimited_ammo())
        return;

    //разрядить магазин, если загружаем патронами другого типа
    if (!m_bLockType && !m_magazine.empty())
    {
        LPCSTR back_sect = m_magazine.back().m_ammoSect.c_str();
        LPCSTR cur_sect = m_pCurrentAmmo ? m_pCurrentAmmo->cNameSect().c_str() : nullptr;
        if (!cur_sect || !back_sect || xr_strcmp(cur_sect, back_sect))
        {
            iMagSizeCurrent = iMagazineSize;
            UnloadMagazine();
        }
    }

    VERIFY((u32)iAmmoElapsed == m_magazine.size());

    if (m_ammoTypes.empty())
        return;
    if (m_ammoType >= m_ammoTypes.size())
        m_ammoType = 0;
    if (m_DefaultCartridge.m_LocalAmmoType != m_ammoType || !m_DefaultCartridge.m_ammoSect.size())
        m_DefaultCartridge.Load(m_ammoTypes[m_ammoType].c_str(), m_ammoType);
    CCartridge l_cartridge = m_DefaultCartridge;
    while (iAmmoElapsed < iMagSizeCurrent)
    {
        if (!unlimited_ammo())
        {
            if (!m_pCurrentAmmo->Get(l_cartridge))
                break;
        }
        ++iAmmoElapsed;
        l_cartridge.m_LocalAmmoType = m_ammoType;
        m_magazine.push_back(l_cartridge);
    }

    VERIFY((u32)iAmmoElapsed == m_magazine.size());

    //выкинуть коробку патронов, если она пустая
    if (m_pCurrentAmmo && !m_pCurrentAmmo->m_boxCurr && OnServer())
        m_pCurrentAmmo->SetDropManual(true);

    if (iMagSizeCurrent > iAmmoElapsed)
    {
        m_bLockType = true;
        ReloadMagazine();
        m_bLockType = false;
    }

    VERIFY((u32)iAmmoElapsed == m_magazine.size());
}

void CWeaponMagazined::OnStateSwitch(u32 S, u32 oldState)
{
    HUD_VisualBulletUpdate();
    inherited::OnStateSwitch(S, oldState);
    m_unmis_pending = S == eUnMisfire;
    CInventoryOwner* owner = smart_cast<CInventoryOwner*>(this->H_Parent());

    switch (S)
    {
    case eIdle:
        switch2_Idle();
        break;
    case eFire: switch2_Fire(); break;
    case eUnMisfire:
        if (owner)
            m_sounds_enabled = owner->CanPlayShHdRldSounds();
        switch2_Unmis();
        // One completion path for both magazine variants, including a missing animation.
        if (m_unmis_pending && !m_bStopAtEndAnimIsRunning)
            OnAnimationEnd(eUnMisfire);
        break;
    case eMisfire:
        if (smart_cast<CActor*>(this->H_Parent()) && (Level().CurrentViewEntity() == H_Parent()))
            CurrentGameUI()->AddCustomStatic("gun_jammed", true);
        break;
    case eMagEmpty: switch2_Empty(); break;
    case eReload:
        if (owner)
        {
            m_sounds_enabled = owner->CanPlayShHdRldSounds();
            if (owner->object_id() == 0 && g_player_hud[1]->attached_item())
                g_player_hud[1]->hide_detector();
        }
        switch2_Reload();
        PlayAnimReload();
        break;
    case eShowing:
        if (owner)
            m_sounds_enabled = owner->CanPlayShHdRldSounds();
        switch2_Showing();
        if (owner && owner->object_id() == 0 && g_player_hud[0]->attached_item())
            g_player_hud[0]->attached_item()->set_rest_poses();
        break;
    case eHiding:
        if (owner)
            m_sounds_enabled = owner->CanPlayShHdRldSounds();
        if (oldState != eHiding)
            switch2_Hiding();
        break;
    case eHidden: switch2_Hidden(); break;
    case eAimStart: switch2_StartAim(); break;
    case eAimEnd: switch2_EndAim(); break;
    }
}

void CWeaponMagazined::UpdateCL()
{
    ZoneNamedN(___wpn_ucl, "ucl_CWeaponMagazined", true);
    // A hidden NPC weapon skips the whole chain, CWeapon::UpdateCL included (CWeapon::TrySkipNpcUpdateCL: its reasons
    // skip_hidden / skip_owner_lod / skip_dead_owner); an idle NPC weapon whose owner skipped its UpdateCL by the
    // distance LOD - the same
    bool skip_ucl;
    {
        PERF_SCOPE(wpn_ucl_skip_check); // 26-framemove-game-next.md, metrics 1-A
        skip_ucl = TrySkipNpcUpdateCL();
    }
    if (skip_ucl)
    {
        PERF_INC(wpn_ucl_skipped);
        return;
    }
    {
        ZoneNamedN(___wpn_ucl_inh, "ucl_CWeaponMagazined/inherited", true);
        // W3 of 28-updatecl-main.md: CWeapon::UpdateCL without its skip check - just made above
        inherited::UpdateCLChecked();
    }
    float dt = Device.fTimeDelta;

    //когда происходит апдейт состояния оружия
    //ничего другого не делать
    static const bool buffered = strstr(Core.Params, "-job_transitions") != nullptr;
    world_commands::MagazineTransition command;
    if (buffered && world_commands::StalkerUpdateJob::takeMagazine(*this, command))
    {
        ZoneScopedN("StalkerUpdateJob/ApplyMagazine");
        PERF_SCOPE(wpn_ucl_state);
        WEAPON_XFORM_SOURCE(xfsFire);
        switch (command.op)
        {
        case world_commands::MagazineOp::Decay: fShotTimeCounter = command.after; break;
        case world_commands::MagazineOp::Fire: state_Fire(dt); break;
        case world_commands::MagazineOp::Misfire: state_Misfire(dt); break;
        case world_commands::MagazineOp::Empty: state_MagEmpty(dt); break;
        case world_commands::MagazineOp::None: break;
        }
    }
    else if (GetNextState() == GetState())
    {
        ZoneNamedN(___wpn_ucl_state, "ucl_CWeaponMagazined/state", true);
        PERF_SCOPE(wpn_ucl_state); // 24-critical-path.md, M4
        WEAPON_XFORM_SOURCE(xfsFire);
        switch (GetState())
        {
        case eShowing:
        case eHiding:
        case eReload:
        case eIdle:
        {
            ZoneNamedN(___wpn_ucl_st_decay, "ucl_CWeaponMagazined/state/shot_timer_decay", true);
            ZoneTextVF(___wpn_ucl_st_decay, "substate=%d", int(GetState()));
            fShotTimeCounter -= dt;
            clamp(fShotTimeCounter, 0.0f, flt_max);
        }
        break;
        case eFire:
        {
            ZoneNamedN(___wpn_ucl_st_fire, "ucl_CWeaponMagazined/state/eFire", true);
            state_Fire(dt);
        }
        break;
        case eMisfire:
        {
            ZoneNamedN(___wpn_ucl_st_misfire, "ucl_CWeaponMagazined/state/eMisfire", true);
            state_Misfire(dt);
        }
        break;
        case eMagEmpty:
        {
            ZoneNamedN(___wpn_ucl_st_magempty, "ucl_CWeaponMagazined/state/eMagEmpty", true);
            state_MagEmpty(dt);
        }
        break;
        case eHidden:
        {
            ZoneNamedN(___wpn_ucl_st_hidden, "ucl_CWeaponMagazined/state/eHidden", true);
        }
        break;
        }
    }

    if (m_bullet_show_frame > 0 && GetState() == eReload && Device.dwTimeGlobal >= (m_dwMotionStartTm + m_bullet_show_frame))
    {
        ZoneNamedN(___wpn_ucl_bullet, "ucl_CWeaponMagazined/bullet_hud", true);
        HUD_VisualBulletUpdate(true);
    }

    {
        ZoneNamedN(___wpn_ucl_snd, "ucl_CWeaponMagazined/UpdateSounds", true);
        PERF_SCOPE(wpn_ucl_sounds); // 24-critical-path.md, M4
        WEAPON_XFORM_SOURCE(xfsSounds);
        UpdateSounds();
    }
}

void CWeaponMagazined::UpdateSounds()
{
    if (Device.dwFrame == dwUpdateSounds_Frame)
        return;

    dwUpdateSounds_Frame = Device.dwFrame;

    // F3 of 24-critical-path.md: without the owner's bones on main where the owner allows it (sounds_fire_point)
    Fvector P = sounds_fire_point();
    // K5 of 26-framemove-game-next.md: nothing of m_sounds plays - each SetPosition below is a
    // no-op, only its xr_stricmp lookup costs. The XFORM refresh of sounds_fire_point above stays (F4(a) of 20)
    if (NpcSoundsQuiet())
    {
        PERF_INC(wpn_lite_sounds_quiet);
        return;
    }
    m_sounds.SetPosition("sndShow", P);
    m_sounds.SetPosition("sndHide", P);
    //. nah	m_sounds.SetPosition("sndShot", P);
    m_sounds.SetPosition("sndReload", P);

    if (m_sounds.FindSoundItem("sndReloadEmpty", false))
        m_sounds.SetPosition("sndReloadEmpty", P);

    //. nah	m_sounds.SetPosition("sndEmptyClick", P);
}

void CWeaponMagazined::state_Fire(float dt)
{
    if (iAmmoElapsed > 0)
    {
        VERIFY(fOneShotTime > 0.f);

        // K5 of 26-framemove-game-next.md: the fire point and the fire params of the owner are
        // read below only by the shots of this frame (fShotTimeCounter < 0) and by the start of a queue
        // (m_iShotNum == 0). On the frames between the shots of an NPC weapon they are left out: no exact owner bones
        // on main (get_LastFP -> UpdateXForm), the sounds of the frame take the lazy XFORM (sounds_fire_point)
        const bool fire_point_needed = fShotTimeCounter < 0.f || m_iShotNum == 0 || !NpcUclLite();
        Fvector p1, d;
        if (fire_point_needed)
        {
            p1.set(get_LastFP());
            d.set(get_LastFD());
        }
        else
        {
            p1.set(0.f, 0.f, 0.f);
            d.set(0.f, 0.f, 1.f);
        }

        if (!H_Parent())
            return;
        if (smart_cast<CMPPlayersBag*>(H_Parent()) != nullptr)
        {
            Msg("! WARNING: state_Fire of object [%d][%s] while parent is CMPPlayerBag...", ID(), cNameSect().c_str());
            return;
        }

        CInventoryOwner* io = smart_cast<CInventoryOwner*>(H_Parent());
        if (!io || nullptr == io->inventory().ActiveItem())
        {
            if (!m_bLoggedNoActiveItem)
            {
                m_bLoggedNoActiveItem = true;
                Msg("! [CWeaponMagazined::state_Fire] ActiveItem() == nullptr: id=%u sect=%s parent=%s state=%u next_state=%u",
                    static_cast<unsigned>(ID()), cNameSect().size() ? cNameSect().c_str() : "<none>",
                    H_Parent()->cNameSect().size() ? H_Parent()->cNameSect().c_str() : "<none>",
                    static_cast<unsigned>(GetState()), static_cast<unsigned>(GetNextState()));
            }
            StopShooting();
            return; //Alundaio: This is not supposed to happen but it does. GSC was aware but why no return here? Known to cause crash on game load if NPC immediately enters combat.
        }

        CEntity* E = smart_cast<CEntity*>(H_Parent());
        if (!E || !E->g_Alive())
        {
            FireEnd();
            StopShooting();
            if (GetState() != eIdle)
                SwitchState(eIdle);
            return;
        }
        if (fire_point_needed)
            E->g_fireParams(this, p1, d);
#if XR_PERF_METRICS
        if (!fire_point_needed)
            PERF_INC(wpn_lite_fire_lazy);
        else if (NpcUclLite())
            PERF_INC(wpn_lite_fire_exact);
#endif

        if (!E->g_stateFire())
            StopShooting();

        if (m_iShotNum == 0)
        {
            m_vStartPos = p1;
            m_vStartDir = d;
        };

        VERIFY(!m_magazine.empty());

        while (!m_magazine.empty() && fShotTimeCounter < 0 && (IsWorking() || m_bFireSingleShot) &&
            (m_iQueueSize < 0 || m_iShotNum < m_iQueueSize))
        {
            if (CheckForMisfire())
            {
                StopShooting();
                return;
            }

            m_bFireSingleShot = false;

            //Alundaio: Use fModeShotTime instead of fOneShotTime if current fire mode is 2-shot burst
            //Alundaio: Cycle down RPM after two shots; used for Abakan/AN-94
            if (GetCurrentFireMode() == 2 || (bCycleDown == true && m_iShotNum <= 1))
                fShotTimeCounter = fModeShotTime;
            else
                fShotTimeCounter = fOneShotTime;
            //Alundaio: END

            ++m_iShotNum;

            OnShot();

            PERF_SCOPE(wpn_shot_trace); // 28-updatecl-main.md: weapon/shot/trace (the bullets of the shot)
            if (m_iShotNum > m_iBaseDispersionedBulletsCount)
                FireTrace(p1, d);
            else
                FireTrace(m_vStartPos, m_vStartDir);
        }

        if (m_iShotNum == m_iQueueSize)
            m_bStopedAfterQueueFired = true;

        UpdateSounds();
    }

    // A shot or an owner callback can invalidate the proposed transition.
    static const bool bufferedFire = strstr(Core.Params, "-job_transitions") != nullptr;
    world_commands::FireTransition command;
    const bool prepared = bufferedFire && world_commands::StalkerUpdateJob::takeFire(*this, dt, command);
    if (prepared ? command.expired : fShotTimeCounter < 0)
    {
        /*
                if(bDebug && H_Parent() && (H_Parent()->ID() != Actor()->ID()))
                {
                    Msg("stop shooting w=[%s] magsize=[%d] sshot=[%s] qsize=[%d] shotnum=[%d]",
                            IsWorking()?"true":"false",
                            m_magazine.size(),
                            m_bFireSingleShot?"true":"false",
                            m_iQueueSize,
                            m_iShotNum);
                }
        */
        if (prepared ? command.notifyEmpty : iAmmoElapsed == 0)
            OnMagazineEmpty();

        if (m_dwMotionCurrTm >= m_dwMotionEndTm)
            StopShooting();
    }
    else
    {
        fShotTimeCounter = prepared ? command.after : fShotTimeCounter - dt;
    }
}

void CWeaponMagazined::state_Misfire(float dt)
{
    OnEmptyClick();
    if (GetNextState() == eMisfire)
        SwitchState(eIdle);

    bMisfire = true;

    UpdateSounds();
}

void CWeaponMagazined::state_MagEmpty(float dt) {}
void CWeaponMagazined::SetDefaults() { CWeapon::SetDefaults(); }
void CWeaponMagazined::OnShot()
{
    // Sound
    //Alundaio: LAYERED_SND_SHOOT
    {
        PERF_SCOPE(wpn_shot_sound); // 28-updatecl-main.md: weapon/shot/*
        m_layered_sounds.PlaySound(m_sSndShotCurrent.c_str(), get_LastFP(), H_Root(), !!GetHUDmode(), false, (u8)-1);
    }
    //-Alundaio

    // Camera
    AddShotEffector();

    // Animation
    PlayAnimShoot();

    HUD_VisualBulletUpdate();

    PERF_SCOPE(wpn_shot_fx); // the shell, the flame and the smoke below
    // Shell Drop
    Fvector vel;
    PHGetLinearVell(vel);
    OnShellDrop(get_LastSP(), vel);

    // Огонь из ствола
    StartFlameParticles();

    //дым из ствола
    ForceUpdateFireParticles();
    StartSmokeParticles(get_LastFP(), vel);
}

void CWeaponMagazined::OnEmptyClick() { PlaySound("sndEmptyClick", get_LastFP()); }
void CWeaponMagazined::OnAnimationEnd(u32 state)
{
    CInventoryOwner* owner = smart_cast<CInventoryOwner*>(this->H_Parent());

    switch (state)
    {
    case eFire:
        SwitchState(eIdle);
        break;
    case eReload:
        if (m_needReload)
            ReloadMagazine();
        SwitchState(eIdle);
        break; // End of reload animation
    case eHiding:
        SwitchState(eHidden);
        break; // End of Hide
    case eShowing:
        SwitchState(eIdle);
        if (owner && owner->object_id() == 0 && g_player_hud[0]->attached_item())
        {
            g_player_hud[0]->attached_item()->set_rest_poses();
            calc_aim_addon_offset();
        }

        break; // End of Show
    case eIdle:
        switch2_Idle();
        break; // Keep showing idle
    case eUnMisfire:
        {
            if (!m_unmis_pending)
                return;
            m_unmis_pending = false;
            bMisfire = false;
            bClearJamOnly = false;
            if (!m_magazine.empty())
                m_magazine.pop_back();
            iAmmoElapsed = int(m_magazine.size());
            m_BriefInfo_CalcFrame = 0;
            SwitchState(eIdle);
        }break; // End of UnMisfire animation
    case eAimStart: SwitchState(eIdle); break;
    case eAimEnd: SwitchState(eIdle); break;
    }
    inherited::OnAnimationEnd(state);
}

void CWeaponMagazined::switch2_Idle()
{
    m_iShotNum = 0;
    if (m_fOldBulletSpeed != 0.f)
        SetBulletSpeed(m_fOldBulletSpeed);
    if (!ParentIsActor())
    {
        bWorking = false;
        m_bFireSingleShot = false;
    }

    SetPending(false);
    PlayAnimIdle();
}

#ifdef DEBUG
#include "ai/stalker/ai_stalker.h"
#include "object_handler_planner.h"
#endif
void CWeaponMagazined::switch2_Fire()
{
    CInventoryOwner* io = smart_cast<CInventoryOwner*>(H_Parent());
    if (!io)
        return;

    CInventoryItem* ii = smart_cast<CInventoryItem*>(this);
    if (ii != io->inventory().ActiveItem())
    {
        Msg("~ WARNING: Not an active item, item %s, owner %s, active item %s",
            cName().c_str(), H_Parent()->cName().c_str(),
            io->inventory().ActiveItem() ? io->inventory().ActiveItem()->object().cName().c_str() : "no_active_item");
        return;
    }

#ifdef DEBUG
    if (ii != io->inventory().ActiveItem())
        Msg("! not an active item, item %s, owner %s, active item %s", cName().c_str(), H_Parent()->cName().c_str(),
            io->inventory().ActiveItem() ? io->inventory().ActiveItem()->object().cName().c_str() : "no_active_item");

    if (!(io && (ii == io->inventory().ActiveItem())))
    {
        if (const auto stalker = smart_cast<CAI_Stalker*>(H_Parent()))
        {
            stalker->planner().show();
            stalker->planner().show_current_world_state();
            stalker->planner().show_target_world_state();
        }
    }
#endif // DEBUG

    m_bStopedAfterQueueFired = false;
    m_iShotNum = 0;

    if (!ParentIsActor() && !IsWorking() && !OnClient() && !Level().IsDemoPlay())
    {
        m_bFireSingleShot = false;
        SwitchState(eIdle);
        return;
    }

    m_bFireSingleShot = true;

    if ((OnClient() || Level().IsDemoPlay()) && !IsWorking())
        FireStart();
}

void CWeaponMagazined::switch2_Empty()
{
    OnZoomOut();

    if (!TryReload())
    {
        OnEmptyClick();
    }
    else
    {
        inherited::FireEnd();
    }
}
void CWeaponMagazined::PlayReloadSound()
{
    if (m_sounds_enabled)
    {
        if (bMisfire)
        {
            //TODO: make sure correct sound is loaded in CWeaponMagazined::Load(LPCSTR section)
            if (m_sounds.FindSoundItem("sndReloadMisfire", false))
                PlaySound("sndReloadMisfire", get_LastFP());
            else
                PlaySound("sndReload", get_LastFP());
        }
        else
        {
            if (iAmmoElapsed == 0)
            {
                if (m_sounds.FindSoundItem("sndReloadEmpty", false))
                    PlaySound("sndReloadEmpty", get_LastFP());
                else
                    PlaySound("sndReload", get_LastFP());
            }
            else
                PlaySound("sndReload", get_LastFP());
        }
    }
}

void CWeaponMagazined::switch2_Reload()
{
    CWeapon::FireEnd();

    bool bEmptyEnable = iAmmoElapsed > 0 && isHUDAnimationExist("anm_reload_empty");
    iMagSizeCurrent = iMagazineSize;

    m_needReload = true;
    if (g_player_hud[0]->attached_item())
    {
        CWeaponMagazined* item = smart_cast<CWeaponMagazined*>(g_player_hud[0]->attached_item()->m_parent_hud_item);
        if (item && xr_strcmp(item->m_section_id.c_str(), m_section_id.c_str()) == 0)
            PlayReloadSound();
    }
    SetPending(true);
}
void CWeaponMagazined::switch2_Hiding()
{
    OnZoomOut();
    CWeapon::FireEnd();

    if (m_sounds_enabled)
        PlaySound("sndHide", get_LastFP());

    PlayAnimHide();
    SetPending(true);
}

shared_str CWeaponMagazined::GetReloadAnimationName()
{
    shared_str magType = GetInstalledMagType();
    shared_str gripType = GetInstalledTacGripType();

    shared_str anm = make_string("anm_reload%s_%d", magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anim_reload%s_%d", magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    
    anm = make_string("anim_reload%s%s_%d", gripType.c_str(), magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anm_reload%s%s_%d", gripType.c_str(), magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();

    anm = make_string("anim_reload%s_%d", gripType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anm_reload%s_%d", gripType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();

    anm = make_string("anim_reload_%d", iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anm_reload_%d", iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();

    if (iAmmoElapsed == 0)
    {
        anm = make_string("anm_reload%s%s_empty", gripType.c_str(), magType.c_str(), iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();
        anm = make_string("anim_reload%s%s_empty", gripType.c_str(), magType.c_str(), iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();

        anm = make_string("anm_reload%s_empty", magType.c_str(), iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();
        anm = make_string("anim_reload%s_empty", magType.c_str(), iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();

        anm = make_string("anm_reload%s_empty", gripType.c_str(), iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();
        anm = make_string("anim_reload%s_empty", gripType.c_str(), iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();

        anm = make_string("anm_reload_empty", iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();
        anm = make_string("anim_reload_empty", iAmmoElapsed).c_str();
        if (isHUDAnimationExist(anm.c_str()))
            return anm.c_str();
    }
        
    anm = make_string("anm_reload%s%s", gripType.c_str(), magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anim_reload%s%s", gripType.c_str(), magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();

    anm = make_string("anm_reload%s", magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anim_reload%s", magType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();

    anm = make_string("anm_reload%s", gripType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anim_reload%s", gripType.c_str(), iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();

    anm = make_string("anm_reload", iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();
    anm = make_string("anim_reload", iAmmoElapsed).c_str();
    if (isHUDAnimationExist(anm.c_str()))
        return anm.c_str();

    return "anm_reload";
}

void CWeaponMagazined::switch2_Unmis()
{
    auto state = GetState();
    VERIFY(state == eUnMisfire);
    if (m_sounds_enabled)
    {
        if (m_sounds.FindSoundItem("sndReloadMisfire", false))
            PlaySound("sndReloadMisfire", get_LastFP());
        else if (m_sounds.FindSoundItem("sndReloadEmpty", false))
            PlaySound("sndReloadEmpty", get_LastFP());
        else
            PlaySound("sndReload", get_LastFP());
    }
    if(isHUDAnimationExist("anm_reload_misfire"))
    {
        PlayHUDMotion("anm_reload_misfire", true, this, state);
        PlayCamAnim("cam_anm_reload_misfire");
    }
    else if (isHUDAnimationExist("anm_reload_empty"))
        PlayHUDMotion("anm_reload_empty", true, this, state);
    else
        PlayHUDMotion("anm_reload", "anim_reload", true, this, state);
}

void CWeaponMagazined::switch2_Hidden()
{
    CWeapon::FireEnd();

    StopCurrentAnimWithoutCallback();

    signal_HideComplete();
    RemoveShotEffector();
}
void CWeaponMagazined::switch2_Showing()
{
    if (m_sounds_enabled)
        PlaySound("sndShow", get_LastFP());

    SetPending(true);
    PlayAnimShow();
}

void CWeaponMagazined::switch2_StartAim()
{
	VERIFY(GetState() == eAimStart);

    g_player_hud[1]->set_detector_state(EHudStates::eWpnZoomStart);

	if(iAmmoElapsed == 0 && isHUDAnimationExist("anm_idle_aim_start_empty"))
		PlayHUDMotion("anm_idle_aim_start_empty", TRUE, this, GetState());
	else
		PlayHUDMotion("anm_idle_aim_start", TRUE, this, GetState());
}

void CWeaponMagazined::switch2_EndAim()
{
	VERIFY(GetState() == eAimEnd);

    g_player_hud[1]->set_detector_state(EHudStates::eWpnZoomEnd);

	if (iAmmoElapsed == 0 && isHUDAnimationExist("anm_idle_aim_end_empty"))
		PlayHUDMotion("anm_idle_aim_end_empty", TRUE, this, GetState());
	else
		PlayHUDMotion("anm_idle_aim_end", TRUE, this, GetState());
}

#include "CustomDetector.h"

bool CWeaponMagazined::Action(u16 cmd, u32 flags)
{
    if (inherited::Action(cmd, flags))
        return true;

    //если оружие чем-то занято, то ничего не делать
    if (IsPending())
        return false;

    switch (cmd)
    {
    case kWPN_RELOAD:
    {
        if (flags & CMD_START)
            if (iAmmoElapsed < iMagazineSize || IsMisfire())
            {
                if (GetState() == eUnMisfire) // Rietmon: Запрещаем перезарядку, если играет анима передергивания затвора
                    return false;

                if (ParentIsActor())
                {
                    PIItem Det = Actor() ? Actor()->inventory().ItemFromSlot(DETECTOR_SLOT) : nullptr;
                    if (!Det)
                        Reload(); // Rietmon: Если в слоте нету детектора, то он не может быть активен
                    else
                    {
                        CCustomDetector* pDet = smart_cast<CCustomDetector*>(Det);
                        if (!pDet || !pDet->IsWorking())
                            Reload();
                    }
                }
                else
                {
                    Reload();
                }
            }

        return true;
    }
    case kWPN_FIREMODE_PREV:
    {
        if (flags & CMD_START)
        {
            OnPrevFireMode();
            return true;
        };
    }
    break;
    case kWPN_FIREMODE_NEXT:
    {
        if (flags & CMD_START)
        {
            OnNextFireMode();
            return true;
        };
    }
    break;
    }
    return false;
}

bool CWeaponMagazined::CanAttach(PIItem pIItem)
{
    CScope* pScope = smart_cast<CScope*>(pIItem);
    CSilencer* pSilencer = smart_cast<CSilencer*>(pIItem);
    CGrenadeLauncher* pGrenadeLauncher = smart_cast<CGrenadeLauncher*>(pIItem);

    if (bUseAttachmentSystem && pScope)
    {
        auto slots = getAvaliableSlots();
        for (auto slot : slots)
        {
            if (slot.slot_type != pScope->m_slot_type)
                continue;
            if (slot.parent != 0 || IsAddonAllowedInSlot(slot.slot_name, pIItem->m_section_id))
                return true;
        }
        return false;
    }

    if (pScope && ((m_eScopeStatus == ALife::eAddonAttachable && (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonScope) == 0) ||
        (GetScopeStatusParent() == ALife::EWeaponAddonStatus::eAddonAttachable && (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonScope) == 1)))
    {
        auto it = m_scopes.begin();
        for (; it != m_scopes.end(); ++it)
        {
            if (bUseAltScope)
            {
                if (*it == pIItem->object().cNameSect())
                    return true;
            }
            else
            {
                if (pSettings->r_string((*it), "scope_name") == pIItem->object().cNameSect())
                    return true;
            }
        }
        return false;
    }
    else if (pSilencer && m_eSilencerStatus == ALife::eAddonAttachable &&
        (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonSilencer) == 0 &&
        (m_sSilencerName == pIItem->object().cNameSect()))
        return true;
    else if (pGrenadeLauncher && m_eGrenadeLauncherStatus == ALife::eAddonAttachable &&
        (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher) == 0 &&
        (m_sGrenadeLauncherName == pIItem->object().cNameSect()))
        return true;
    else
        return inherited::CanAttach(pIItem);
}

bool CWeaponMagazined::CanDetach(const char* item_section_name)
{
    if (bUseAttachmentSystem && m_addon_items.size() > 0)
    {
        bool found_in_tree = false;
        for (auto [addon_id, addon]: m_addon_items)
        {
            if (xr_strcmp(addon->addon_item_name.c_str(), item_section_name) != 0)
                continue;
            if (IsAddonCanBeDetached(addon))
                return true;
            found_in_tree = true;
        }
        // A tree addon that cannot be detached must not fall through to the old flag-based branches
        if (found_in_tree)
            return false;
    }

    if (m_eScopeStatus == ALife::eAddonAttachable &&
        0 != (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonScope)) /* &&
           (m_scopes[cur_scope]->m_sScopeName	== item_section_name))*/
    {
        auto it = m_scopes.begin();
        for (; it != m_scopes.end(); ++it)
        {
            if (bUseAltScope)
            {
                if (*it == item_section_name)
                    return true;
            }
            else
            {
                if (pSettings->r_string((*it), "scope_name") == item_section_name)
                    return true;
            }
        }
        return false;
    }
    //	   return true;
    else if (m_eSilencerStatus == ALife::eAddonAttachable &&
        0 != (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonSilencer) && (m_sSilencerName == item_section_name))
        return true;
    else if (m_eGrenadeLauncherStatus == ALife::eAddonAttachable &&
        0 != (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher) &&
        (m_sGrenadeLauncherName == item_section_name))
        return true;
    else
        return inherited::CanDetach(item_section_name);
}

bool CWeaponMagazined::AttachAttachment(PIItem pIItem)
{
    bool result = false;

    CScope* pScope = smart_cast<CScope*>(pIItem);
    CSilencer* pSilencer = smart_cast<CSilencer*>(pIItem);
    CGrenadeLauncher* pGrenadeLauncher = smart_cast<CGrenadeLauncher*>(pIItem);

    if (pScope)
    {
        if (pIItem->parent_addon == 0 && !IsAddonAllowedInSlot(pIItem->attach_to_slot_name, pIItem->m_section_id))
            return false;

        if (!ResolveAddonConflictsBeforeAttach(pIItem->m_section_id, pIItem->attach_to_slot_name, pIItem->parent_addon))
            return false;

        addAddon(pIItem);

        if (pScope->IsSilencer())
        {
            m_flagsAddOnState |= CSE_ALifeItemWeapon::eWeaponAddonSilencer;
            m_sSilencerName = pIItem->m_section_id;
            LoadSilencerKoeffs(true);
        }
        else
            reload(m_section_id.c_str());

        result = true;
    }
    else if (pSilencer && m_eSilencerStatus == ALife::eAddonAttachable &&
        (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonSilencer) == 0 &&
        (m_sSilencerName == pIItem->object().cNameSect()))
    {
        m_flagsAddOnState |= CSE_ALifeItemWeapon::eWeaponAddonSilencer;
        result = true;
    }
    else if (pGrenadeLauncher && m_eGrenadeLauncherStatus == ALife::eAddonAttachable &&
        (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher) == 0 &&
        (m_sGrenadeLauncherName == pIItem->object().cNameSect()))
    {
        m_flagsAddOnState |= CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher;
        result = true;
    }

    return result;
}
bool CWeaponMagazined::AttachByOldSystem(PIItem pIItem)
{
    bool result = false;

    CScope* pScope = smart_cast<CScope*>(pIItem);
    CSilencer* pSilencer = smart_cast<CSilencer*>(pIItem);
    CGrenadeLauncher* pGrenadeLauncher = smart_cast<CGrenadeLauncher*>(pIItem);

    if (pScope && m_eScopeStatus == ALife::eAddonAttachable && (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonScope) == 0)
    {
        auto it = m_scopes.begin();
        for (; it != m_scopes.end(); ++it)
        {
            if (bUseAltScope)
            {
                if (*it == pIItem->object().cNameSect())
                    m_cur_scope = u8(it - m_scopes.begin());
            }
            else
            {
                if (pSettings->r_string((*it), "scope_name") == pIItem->object().cNameSect())
                    m_cur_scope = u8(it - m_scopes.begin());
            }
        }
        m_flagsAddOnState |= CSE_ALifeItemWeapon::eWeaponAddonScope;
        m_section_id = GetNameWithAttachment();
        reload(m_section_id.c_str());
        result = true;
    }
    else if (pSilencer && m_eSilencerStatus == ALife::eAddonAttachable &&
        (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonSilencer) == 0 &&
        (m_sSilencerName == pIItem->object().cNameSect()))
    {
        m_flagsAddOnState |= CSE_ALifeItemWeapon::eWeaponAddonSilencer;
        result = true;
    }
    else if (pGrenadeLauncher && m_eGrenadeLauncherStatus == ALife::eAddonAttachable &&
        (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher) == 0 &&
        (m_sGrenadeLauncherName == pIItem->object().cNameSect()))
    {
        m_flagsAddOnState |= CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher;
        result = true;
    }

    return result;
}
bool CWeaponMagazined::Attach(PIItem pIItem, bool b_send_event)
{
    bool result = false;

    CScope* pScope = smart_cast<CScope*>(pIItem);
    CSilencer* pSilencer = smart_cast<CSilencer*>(pIItem);
    CGrenadeLauncher* pGrenadeLauncher = smart_cast<CGrenadeLauncher*>(pIItem);

    if (pScope && bUseAttachmentSystem)
    {
        auto addon = GetAddonFromSlot(pIItem->parent_addon, pIItem->attach_to_slot_name);
        if (addon.second)
        {
            // Validate before freeing the slot: a replacement rejected afterwards would leave it empty,
            // even a slot from dont_detachable_slots
            if (!CanReplaceAddonInSlot(pIItem, addon.first))
                return false;

            Detach(addon.first);
        }
    }

    if (bUseAttachmentSystem)
        result = AttachAttachment(pIItem);
    else
        result = AttachByOldSystem(pIItem);

    if (result)
    {
        if (pScope && bUseAltScope)
        {
            bNVsecondVPstatus = !!pSettings->line_exist(pIItem->object().cNameSect(), "scope_nightvision");
        }

        if (b_send_event && OnServer())
        {
            //уничтожить подсоединенную вещь из инвентаря
            //.			pIItem->Drop					();
            pIItem->object().DestroyObject();
        };

        UpdateAltScope();
        UpdateAddonsVisibility();
        InitAddons();
        if (pScope)
            LoadAltHudAim();

        UpdateAddonsOffset();
        m_defer_inv_icon_invalidate_after_reload = true;
        reload(m_section_id.c_str());
        return true;
    }
    else
    {
        UpdateAddonsOffset();
        m_defer_inv_icon_invalidate_after_reload = true;
        return inherited::Attach(pIItem, b_send_event);
    }

}

bool CWeaponMagazined::DetachScope(const char* item_section_name, bool b_spawn_item)
{
    bool detached = false;
    auto it = m_scopes.begin();
    shared_str iter_scope_name = "none";
    for (; it != m_scopes.end(); ++it)
    {
        if (bUseAltScope)
            iter_scope_name = (*it);
        else
            iter_scope_name = pSettings->r_string((*it), "scope_name");

        if (!xr_strcmp(iter_scope_name, item_section_name))
        {
            m_cur_scope = 0;
            detached = true;
        }
    }
    return detached;
}

bool CWeaponMagazined::Detach(u32 addon_id)
{
    auto addon = m_addon_items.find(addon_id);
    if (addon != m_addon_items.end())
    {
        for (auto slot: addon->second->addon_slots)
        {
            auto depended_addon = std::find_if(m_addon_items.begin(), m_addon_items.end(), [addon_id, slot](std::pair<u32, addon_item*> addon) {
                return addon.second->parent_id == addon_id && addon.second->slot == slot.first;
            });
            if (depended_addon != m_addon_items.end())
                Detach(depended_addon->first);
        }

        pcstr sect = addon->second->addon_item_name.c_str();
        if (xr_strcmp(addon->second->addon_type.c_str(), "silencer") == 0 && (m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonSilencer) != 0)
            m_flagsAddOnState &= ~CSE_ALifeItemWeapon::eWeaponAddonSilencer;

        xr_delete(addon->second);
        m_addon_items.erase(addon);

        attachable_hud_item* hi = HudItemData();
        if (hi)
            hi->reload_measures();
        UpdateAvailableSecondZoom();
        // calc_aim_addon_offset();
        m_defer_inv_icon_invalidate_after_reload = true;
        reload(m_section_id.c_str());
        // The silencer flag may have been cleared above and reload() may have changed the visual (UpdateAltScope):
        // bring the addon bones of the world model in line before the inventory icon is rendered from it
        UpdateAddonsVisibility();
        setSecondZoomOnFirstScopeIfHaveIt();

        return CInventoryItemObject::Detach(sect, true);
    }

    return false;
}
bool CWeaponMagazined::Detach(const char* item_section_name, bool b_spawn_item)
{
    // Attachment system addons live in the addon tree: detach the tree node, otherwise the item is
    // spawned while the addon stays installed (a duplicate). Detach(u32) always spawns the items.
    if (bUseAttachmentSystem)
    {
        bool found_in_tree = false;
        for (auto [addon_id, addon] : m_addon_items)
        {
            if (xr_strcmp(addon->addon_item_name.c_str(), item_section_name) != 0)
                continue;
            if (IsAddonCanBeDetached(addon))
                return Detach(addon_id);
            found_in_tree = true;
        }
        // The old branches would clear the silencer flag and spawn the item while the tree node stays
        if (found_in_tree)
            return false;
    }

    if (m_eScopeStatus == ALife::eAddonAttachable && DetachScope(item_section_name, b_spawn_item))
    {
        if ((m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonScope) == 0 && !IsScopeAttached())
        {
            Msg("ERROR: scope addon already detached.");
            return true;
        }
        m_flagsAddOnState &= ~CSE_ALifeItemWeapon::eWeaponAddonScope;

        pcstr parentSect = pSettings->read_if_exists<pcstr>(m_section_id.c_str(), "parent_section", m_section_id.c_str());

        m_section_id = parentSect;

        m_cur_scope = 0;
        m_defer_inv_icon_invalidate_after_reload = true;
        reload(parentSect);

        UpdateAltScope();
        UpdateAddonsVisibility();
        InitAddons();
        UpdateAddonsOffset();
        LoadAltHudAim();

        return CInventoryItemObject::Detach(item_section_name, b_spawn_item);
    }
    else if (m_eSilencerStatus == ALife::eAddonAttachable && (m_sSilencerName == item_section_name))
    {
        if ((m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonSilencer) == 0)
        {
            Msg("ERROR: silencer addon already detached.");
            return true;
        }
        m_flagsAddOnState &= ~CSE_ALifeItemWeapon::eWeaponAddonSilencer;

        UpdateAddonsVisibility();
        InitAddons();
        UpdateAddonsOffset();
        m_defer_inv_icon_invalidate_after_reload = true;
        reload(m_section_id.c_str());
        return CInventoryItemObject::Detach(item_section_name, b_spawn_item);
    }
    else if (m_eGrenadeLauncherStatus == ALife::eAddonAttachable && (m_sGrenadeLauncherName == item_section_name))
    {
        if ((m_flagsAddOnState & CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher) == 0)
        {
            Msg("ERROR: grenade launcher addon already detached.");
            return true;
        }
        m_flagsAddOnState &= ~CSE_ALifeItemWeapon::eWeaponAddonGrenadeLauncher;

        UpdateAddonsVisibility();
        InitAddons();
        UpdateAddonsOffset();
        m_defer_inv_icon_invalidate_after_reload = true;
        reload(m_section_id.c_str());
        return CInventoryItemObject::Detach(item_section_name, b_spawn_item);
    }
    else
        return inherited::Detach(item_section_name, b_spawn_item);
}
/*
void CWeaponMagazined::LoadAddons()
{
    m_zoom_params.m_fIronSightZoomFactor = READ_IF_EXISTS( pSettings, r_float, cNameSect(), "ironsight_zoom_factor",
50.0f );

}
*/
void CWeaponMagazined::InitAddons()
{
    m_zoom_params.m_fIronSightZoomFactor =
        READ_IF_EXISTS(pSettings, r_float, cNameSect(), "ironsight_zoom_factor", 73.0f);
    if (IsScopeAttached())
    {
        if (m_eScopeStatus == ALife::eAddonAttachable)
        {
            LoadCurrentScopeParams(GetScopeName().c_str());
        }
    }
    else if (IsScopePermament())
    {
        LoadCurrentScopeParams(m_section_id.c_str());
    }
    else
    {
        shared_str scope_tex_name = READ_IF_EXISTS(pSettings, r_string, cNameSect(), "scope_texture", "none");
        if (m_UIScope && xr_strcmp(scope_tex_name, "none") == 0)
            xr_delete(m_UIScope);

        if (bIsSecondVPZoomPresent())
            m_zoom_params.m_fSecondVPFovFactor = 0.0f;

        // Прицел снят — не оставляем от него флаг фокальной плоскости сетки.
        m_bScopeReticleSFP = false;

        if (IsZoomEnabled())
            m_zoom_params.m_fIronSightZoomFactor = pSettings->r_float(cNameSect(), "scope_zoom_factor");
    }

    const bool silencer = IsSilencerAttached();

    if (silencer && m_layered_sounds.FindSoundItem("sndSilencerShot", false))
    {
        m_sFlameParticlesCurrent = m_sSilencerFlameParticles;
        m_sSmokeParticlesCurrent = m_sSilencerSmokeParticles;
        m_sSndShotCurrent = "sndSilencerShot";

        //подсветка от выстрела
        LoadLights(cNameSect().c_str(), "silencer_");
    }
    else
    {
        m_sFlameParticlesCurrent = m_sFlameParticles;
        m_sSmokeParticlesCurrent = m_sSmokeParticles;
        m_sSndShotCurrent = "sndShot";

        //подсветка от выстрела
        LoadLights(cNameSect().c_str(), "");
    }

    if (silencer)
        ApplySilencerKoeffs();
    else
        ResetSilencerKoeffs();

    inherited::InitAddons();
}

void CWeaponMagazined::LoadSilencerKoeffs(bool loadNow)
{
    if (loadNow || m_eSilencerStatus == ALife::eAddonAttachable)
    {
        LPCSTR sect = m_sSilencerName.c_str();
        m_silencer_koef.hit_power = READ_IF_EXISTS(pSettings, r_float, sect, "bullet_hit_power_k", 1.0f);
        m_silencer_koef.hit_impulse = READ_IF_EXISTS(pSettings, r_float, sect, "bullet_hit_impulse_k", 1.0f);
        m_silencer_koef.bullet_speed = READ_IF_EXISTS(pSettings, r_float, sect, "bullet_speed_k", 1.0f);
        m_silencer_koef.fire_dispersion = READ_IF_EXISTS(pSettings, r_float, sect, "fire_dispersion_base_k", 1.0f);
        m_silencer_koef.cam_dispersion = READ_IF_EXISTS(pSettings, r_float, sect, "cam_dispersion_k", 1.0f);
        m_silencer_koef.cam_disper_inc = READ_IF_EXISTS(pSettings, r_float, sect, "cam_dispersion_inc_k", 1.0f);
    }

    clamp(m_silencer_koef.hit_power, 0.0f, 1.0f);
    clamp(m_silencer_koef.hit_impulse, 0.0f, 1.0f);
    clamp(m_silencer_koef.bullet_speed, 0.0f, 1.0f);
    clamp(m_silencer_koef.fire_dispersion, 0.0f, 3.0f);
    clamp(m_silencer_koef.cam_dispersion, 0.0f, 1.0f);
    clamp(m_silencer_koef.cam_disper_inc, 0.0f, 1.0f);
}

void CWeaponMagazined::ApplySilencerKoeffs() { cur_silencer_koef = m_silencer_koef; }
void CWeaponMagazined::ResetSilencerKoeffs() { cur_silencer_koef.Reset(); }
void CWeaponMagazined::PlayAnimShow()
{
    HUD_VisualBulletUpdate();
    VERIFY(GetState() == eShowing);
    PlayHUDMotion("anm_show", "anim_draw", false, this, GetState());
}

void CWeaponMagazined::PlayAnimHide()
{
    VERIFY(GetState() == eHiding);
    PlayHUDMotion("anm_hide", "anim_holster", true, this, GetState());
}

void CWeaponMagazined::PlayAnimReload()
{
    const auto state = GetState();
    VERIFY(state == eReload);
    if (bMisfire)
    {
        if (cpcstr anim_name = WhichHUDAnimationExist("anm_reload_misfire", "anim_reload_misfire"))
        {
            PlayHUDMotion(anim_name, true, this, state);
            bClearJamOnly = true;
            PlayCamAnim("cam_anm_reload_misfire");
        }
        else
            PlayHUDMotion("anm_reload", "anim_reload", true, this, state);
    }
    else
    {
        shared_str reload_anim = GetReloadAnimationName();
        PlayHUDMotion(reload_anim, TRUE, this, GetState());
    }

    PlayCamAnim("cam_anm_reload");
}

void CWeaponMagazined::PlayAnimAim() { PlayHUDMotion("anm_idle_aim", "anim_idle_aim", true, nullptr, GetState()); }
void CWeaponMagazined::PlayAnimIdle()
{
    if (GetState() != eIdle)
        return;
    if (IsZoomed() || IsSecondZoomed())
        PlayAnimAim();
    else
        inherited::PlayAnimIdle();
}

void CWeaponMagazined::PlayAnimShoot()
{
    VERIFY(GetState() == eFire);

    PlayCamAnim("cam_anm_shoot");

    const bool zoomed = IsZoomed() || IsSecondZoomed();
    // Выстрел "через прицел" (ключи OGSR): у такой анимации корневая кость почти не уезжает
    // к камере, иначе окуляр 3D-прицела в прицеливании раздувается на каждом выстреле.
    const bool scoped = zoomed && IsScopeAttached();

    if (iAmmoElapsed < 2)
    {
        if (scoped && isHUDAnimationExist("anm_shots_last_aim_scope"))
            PlayHUDMotion("anm_shots_last_aim_scope", TRUE, this, GetState());
        else if (zoomed && isHUDAnimationExist("anm_shots_aim_l"))
            PlayHUDMotion("anm_shots_aim_l", TRUE, this, GetState());
        else if (zoomed && isHUDAnimationExist("anm_shots_when_aim_last"))
            PlayHUDMotion("anm_shots_when_aim_last", FALSE, this, GetState());
        else if (scoped && isHUDAnimationExist("anm_shots_aim_scope"))
            PlayHUDMotion("anm_shots_aim_scope", TRUE, this, GetState());
        else if (zoomed && isHUDAnimationExist("anm_shots_aim"))
            PlayHUDMotion("anm_shots_aim", TRUE, this, GetState());
        else if (isHUDAnimationExist("anm_shot_l"))
            PlayHUDMotion("anm_shot_l", TRUE, this, GetState());
        else if (isHUDAnimationExist("anm_shots_last"))
            PlayHUDMotion("anm_shots_last", FALSE, this, GetState());
        else if (isHUDAnimationExist("anm_shots"))
            PlayHUDMotion("anm_shots", "anim_shoot", false, this, GetState());

        return;
    }

    if (zoomed)
    {
        if (scoped && isHUDAnimationExist("anm_shots_aim_scope"))
            PlayHUDMotion("anm_shots_aim_scope", TRUE, this, GetState());
        else if (isHUDAnimationExist("anm_shots_when_aim"))
            PlayHUDMotion("anm_shots_when_aim", false, this, GetState());
        else if (isHUDAnimationExist("anm_shots_aim"))
            PlayHUDMotion("anm_shots_aim", TRUE, this, GetState());
        else
            PlayHUDMotion("anm_shots", "anim_shoot", false, this, GetState());
    }
    else
        PlayHUDMotion("anm_shots", "anim_shoot", false, this, GetState());

    if (g_player_hud[1]->attached_item())
    {
        CCustomDetector* detector = smart_cast<CCustomDetector*>(g_player_hud[1]->attached_item()->m_parent_hud_item);
        if (detector)
            detector->PlayShootAnm();
    }
}

void CWeaponMagazined::OnMotionMark(u32 state, const motion_marks& M)
{
    inherited::OnMotionMark(state, M);
    if (state == eReload)
    {
        if (bClearJamOnly)
        {
            bMisfire = false;
            bClearJamOnly = false;
            return;
        }

        if (bHasBulletsToHide && xr_strcmp(M.name.c_str(),"lmg_reload")==0)
        {
            u8 ammo_type = m_ammoType;
            int ae = CheckAmmoBeforeReload(ammo_type);

            if (ammo_type == m_ammoType)
                ae += iAmmoElapsed;

            last_hide_bullet = ae >= bullet_cnt ? bullet_cnt : bullet_cnt - ae - 1;

            HUD_VisualBulletUpdate();
        }
        else
            if (m_needReload)
                ReloadMagazine();
    }
}

void CWeaponMagazined::OnZoomSecondIn()
{
    inherited::OnZoomSecondIn();

    if (GetState() == eIdle)
        PlayAnimIdle();

    // Alundaio
    if (const auto object = smart_cast<CGameObject*>(H_Parent()))
    {
        object->callback(GameObject::eOnWeaponZoomIn)(object->lua_game_object(), this->lua_game_object());
        gw::addons::objevents::ActorWeapon(gw::addons::objevents::EWeapon::ZoomIn, object, this);
    }

    if (CActor* pActor = smart_cast<CActor*>(H_Parent()))
    {
        CEffectorZoomInertion* S = smart_cast<CEffectorZoomInertion*>(pActor->Cameras().GetCamEffector(eCEZoom));
        if (!S)
        {
            S = (CEffectorZoomInertion*)pActor->Cameras().AddCamEffector(xr_new<CEffectorZoomInertion>());
            S->Init(this);
        };
        S->SetRndSeed(pActor->GetZoomRndSeed());
        R_ASSERT(S);
    }
}
void CWeaponMagazined::OnZoomIn()
{
    inherited::OnZoomIn();

    if (GetState() == eIdle)
        PlayAnimIdle();

    // Alundaio
    if (const auto object = smart_cast<CGameObject*>(H_Parent()))
    {
        object->callback(GameObject::eOnWeaponZoomIn)(object->lua_game_object(), this->lua_game_object());
        gw::addons::objevents::ActorWeapon(gw::addons::objevents::EWeapon::ZoomIn, object, this);
    }

    if (CActor* pActor = smart_cast<CActor*>(H_Parent()))
    {
        CEffectorZoomInertion* S = smart_cast<CEffectorZoomInertion*>(pActor->Cameras().GetCamEffector(eCEZoom));
        if (!S)
        {
            S = (CEffectorZoomInertion*)pActor->Cameras().AddCamEffector(xr_new<CEffectorZoomInertion>());
            S->Init(this);
        };
        S->SetRndSeed(pActor->GetZoomRndSeed());
        R_ASSERT(S);
    }
}
void CWeaponMagazined::OnZoomOut()
{
    if (!IsZoomed() && !IsSecondZoomed())
        return;

    inherited::OnZoomOut();

    if (GetState() == eIdle)
        PlayAnimIdle();

    //Alundaio
    if (const auto object = smart_cast<CGameObject*>(H_Parent()))
    {
        object->callback(GameObject::eOnWeaponZoomOut)(object->lua_game_object(), this->lua_game_object());
        gw::addons::objevents::ActorWeapon(gw::addons::objevents::EWeapon::ZoomOut, object, this);
    }

    if (CActor* pActor = smart_cast<CActor*>(H_Parent()))
        pActor->Cameras().RemoveCamEffector(eCEZoom);
}

//переключение режимов стрельбы одиночными и очередями
bool CWeaponMagazined::SwitchMode()
{
    if (eIdle != GetState() || IsPending())
        return false;

    if (SingleShotMode())
        m_iQueueSize = WEAPON_ININITE_QUEUE;
    else
        m_iQueueSize = 1;

    PlaySound("sndEmptyClick", get_LastFP());

    return true;
}

void CWeaponMagazined::OnNextFireMode()
{
    auto state = GetState();

    if (!m_bHasDifferentFireModes)
        return;
    if (state != eIdle)
        return;
    m_iCurFireMode = (m_iCurFireMode + 1 + m_aFireModes.size()) % m_aFireModes.size();
    SetQueueSize(GetCurrentFireMode());

    PlayCamAnim("cam_anm_swicth_mode");

    if(isHUDAnimationExist("anm_switch_mode"))
        PlayHUDMotion("anm_switch_mode", true, this, state);
    else if (isHUDAnimationExist("anm_changefiremode"))
        PlayHUDMotion("anm_changefiremode", true, this, state);
};

void CWeaponMagazined::OnPrevFireMode()
{
    auto state = GetState();

    if (!m_bHasDifferentFireModes)
        return;
    if (state != eIdle)
        return;
    m_iCurFireMode = (m_iCurFireMode - 1 + m_aFireModes.size()) % m_aFireModes.size();
    SetQueueSize(GetCurrentFireMode());

    PlayCamAnim("cam_anm_swicth_mode");

    if(isHUDAnimationExist("anm_switch_mode"))
        PlayHUDMotion("anm_switch_mode", true, this, state);
    else if (isHUDAnimationExist("anm_changefiremode"))
        PlayHUDMotion("anm_changefiremode", true, this, state);
};

void CWeaponMagazined::OnH_A_Chield()
{
    if (m_bHasDifferentFireModes)
    {
        CActor* actor = smart_cast<CActor*>(H_Parent());
        if (!actor)
            SetQueueSize(-1);
        else
            SetQueueSize(GetCurrentFireMode());
    };
    inherited::OnH_A_Chield();
};

void CWeaponMagazined::SetQueueSize(int size) { m_iQueueSize = size; };
float CWeaponMagazined::GetWeaponDeterioration()
{
    // modified by Peacemaker [17.10.08]
    //	if (!m_bHasDifferentFireModes || m_iPrefferedFireMode == -1 || u32(GetCurrentFireMode()) <=
    // u32(m_iPrefferedFireMode))
    //		return inherited::GetWeaponDeterioration();
    //	return m_iShotNum*conditionDecreasePerShot;
    return (m_iShotNum == 1) ? conditionDecreasePerShot : conditionDecreasePerQueueShot;
};

void CWeaponMagazined::save(NET_Packet& output_packet)
{
    inherited::save(output_packet);
    save_data(m_iQueueSize, output_packet);
    save_data(m_iShotNum, output_packet);
    save_data(m_iCurFireMode, output_packet);
}

void CWeaponMagazined::load(IReader& input_packet)
{
    inherited::load(input_packet);
    load_data(m_iQueueSize, input_packet);
    SetQueueSize(m_iQueueSize);
    load_data(m_iShotNum, input_packet);
    load_data(m_iCurFireMode, input_packet);
    // fire_modes of an addon that is gone (GetCurrentFireMode: m_aFireModes[m_iCurFireMode])
    if (m_bHasDifferentFireModes && !m_aFireModes.empty() && (m_iCurFireMode < 0 || m_iCurFireMode >= int(m_aFireModes.size())))
    {
        Msg("~ [save] %s [%s] (id %u): its fire mode %d is not in fire_modes of now (%u) - dropped, the last one is "
            "set", cName().c_str(), m_section_id.c_str(), ID(), m_iCurFireMode, u32(m_aFireModes.size()));
        m_iCurFireMode = int(m_aFireModes.size()) - 1;
        SetQueueSize(GetCurrentFireMode());
    }
}

void CWeaponMagazined::net_Export(NET_Packet& P)
{
    inherited::net_Export(P);

    P.w_u8(u8(m_iCurFireMode & 0x00ff));
}

void CWeaponMagazined::net_Import(NET_Packet& P)
{
    inherited::net_Import(P);

    m_iCurFireMode = P.r_u8();
    SetQueueSize(GetCurrentFireMode());
}

bool CWeaponMagazined::GetBriefInfo(II_BriefInfo& info)
{
    VERIFY(m_pInventory);
    string32 int_str;

    const int ae = GetAmmoElapsed();
    xr_sprintf(int_str, "%d", ae);
    info.cur_ammo = int_str;

    if (bHasBulletsToHide)
    {
        last_hide_bullet = ae >= bullet_cnt ? bullet_cnt : bullet_cnt - ae - 1;
        if (ae == 0) last_hide_bullet = -1;
    }

    if (HasFireModes())
    {
        if (m_iQueueSize == WEAPON_ININITE_QUEUE)
        {
            info.fire_mode = "A";
        }
        else
        {
            xr_sprintf(int_str, "%d", m_iQueueSize);
            info.fire_mode = int_str;
        }
    }
    else
        info.fire_mode = "";

    if (m_pInventory->ModifyFrame() <= m_BriefInfo_CalcFrame)
    {
        return false;
    }
    GetSuitableAmmoTotal(); // update m_BriefInfo_CalcFrame

    info.grenade = "";

    const u32 at_size = m_ammoTypes.size();
    if (unlimited_ammo() || at_size == 0)
    {
        info.fmj_ammo._set("--");
        info.ap_ammo._set("--");
        info.third_ammo._set("--"); //Alundaio
        info.total_ammo = "--";
    }
    else
    {
        // GetSuitableAmmoTotal(); //mp = all type
        //Alundaio: Added third ammo type and cleanup
        info.fmj_ammo._set("");
        info.ap_ammo._set("");
        info.third_ammo._set("");

        int total = 0;
        if (at_size >= 1)
        {
            const int fmj = GetAmmoCount(0);
            xr_sprintf(int_str, "%d", fmj);
            info.fmj_ammo._set(int_str);
            total += fmj;
        }
        if (at_size >= 2)
        {
            const int ap = GetAmmoCount(1);
            xr_sprintf(int_str, "%d", ap);
            info.ap_ammo._set(int_str);
            total += ap;
        }
        if (at_size >= 3)
        {
            const int third = GetAmmoCount(2);
            xr_sprintf(int_str, "%d", third);
            info.third_ammo._set(int_str);
            total += third;
        }

        xr_sprintf(int_str, "%d", total);
        info.total_ammo = int_str;
        //-Alundaio
    }

    UpdateBriefAmmo(info);
    return true;
}

void CWeaponMagazined::UpdateBriefAmmo(II_BriefInfo& info) const
{
    const u8 type = !m_magazine.empty() && m_magazine.back().m_LocalAmmoType < m_ammoTypes.size() ?
        m_magazine.back().m_LocalAmmoType : m_ammoType;
    if (type >= m_ammoTypes.size())
    {
        info.name = "";
        info.icon = "";
        return;
    }
    LPCSTR ammo = m_ammoTypes[type].c_str();
    info.name = StringTable().translate(pSettings->r_string(ammo, "inv_name_short"));
    info.icon = ammo;
}

bool CWeaponMagazined::install_upgrade_impl(LPCSTR section, bool test)
{
    bool result = inherited::install_upgrade_impl(section, test);

    LPCSTR str;
    // fire_modes = 1, 2, -1
    bool result2 = process_if_exists_set(section, "fire_modes", &CInifile::r_string, str, test);
    if (result2 && !test)
    {
        int ModesCount = _GetItemCount(str);
        m_aFireModes.clear();
        for (int i = 0; i < ModesCount; ++i)
        {
            string16 sItem;
            _GetItem(str, i, sItem);
            m_aFireModes.push_back((s8)atoi(sItem));
        }
        m_iCurFireMode = ModesCount - 1;
    }
    result |= result2;

    result |= process_if_exists_set(
        section, "base_dispersioned_bullets_count", &CInifile::r_s32, m_iBaseDispersionedBulletsCount, test);
    result |= process_if_exists_set(
        section, "base_dispersioned_bullets_speed", &CInifile::r_float, m_fBaseDispersionedBulletsSpeed, test);

    // sounds (name of the sound, volume (0.0 - 1.0), delay (sec))
    result2 = process_if_exists_set(section, "snd_draw", &CInifile::r_string, str, test);
    if (result2 && !test)
    {
        m_sounds.LoadSound(section, "snd_draw", "sndShow", false, m_eSoundShow);
    }
    result |= result2;

    result2 = process_if_exists_set(section, "snd_holster", &CInifile::r_string, str, test);
    if (result2 && !test)
    {
        m_sounds.LoadSound(section, "snd_holster", "sndHide", false, m_eSoundHide);
    }
    result |= result2;

    result2 = process_if_exists_set(section, "snd_shoot", &CInifile::r_string, str, test);
    if (result2 && !test)
    {
        m_layered_sounds.LoadSound(section, "snd_shoot", "sndShot", false, m_eSoundShot);
    }
    result |= result2;

    result2 = process_if_exists_set(section, "snd_empty", &CInifile::r_string, str, test);
    if (result2 && !test)
    {
        m_sounds.LoadSound(section, "snd_empty", "sndEmptyClick", false, m_eSoundEmptyClick);
    }
    result |= result2;

    result2 = process_if_exists_set(section, "snd_reload", &CInifile::r_string, str, test);
    if (result2 && !test)
    {
        m_sounds.LoadSound(section, "snd_reload", "sndReload", true, m_eSoundReload);
    }
    result |= result2;

    result2 = process_if_exists_set(section, "snd_reload_empty", &CInifile::r_string, str, test);
    if (result2 && !test)
    {
        m_sounds.LoadSound(section, "snd_reload_empty", "sndReloadEmpty", true, m_eSoundReloadEmpty);
    }
    result |= result2;

    // snd_shoot1     = weapons\ak74u_shot_1 ??
    // snd_shoot2     = weapons\ak74u_shot_2 ??
    // snd_shoot3     = weapons\ak74u_shot_3 ??

    if (m_eSilencerStatus == ALife::eAddonAttachable || m_eSilencerStatus == ALife::eAddonPermanent)
    {
        result |= process_if_exists_set(
            section, "silencer_flame_particles", &CInifile::r_string, m_sSilencerFlameParticles, test);
        result |= process_if_exists_set(
            section, "silencer_smoke_particles", &CInifile::r_string, m_sSilencerSmokeParticles, test);

        result2 = process_if_exists_set(section, "snd_silncer_shot", &CInifile::r_string, str, test);
        if (result2 && !test)
        {
            m_layered_sounds.LoadSound(section, "snd_silncer_shot", "sndSilencerShot", false, m_eSoundShot);
        }
        result |= result2;
    }

    // fov for zoom mode
    result |= process_if_exists(
        section, "ironsight_zoom_factor", &CInifile::r_float, m_zoom_params.m_fIronSightZoomFactor, test);

    if (IsScopeAttached())
    {
        // if ( m_eScopeStatus == ALife::eAddonAttachable )
        {
            result |= process_if_exists(
                section, "scope_zoom_factor", &CInifile::r_float, m_zoom_params.m_fScopeZoomFactor, test);
        }
    }
    else
    {
        if (IsZoomEnabled())
        {
            result |= process_if_exists(
                section, "scope_zoom_factor", &CInifile::r_float, m_zoom_params.m_fIronSightZoomFactor, test);
        }
    }

    return result;
}
//текущая дисперсия (в радианах) оружия с учетом используемого патрона и недисперсионных пуль
float CWeaponMagazined::GetFireDispersion(float cartridge_k, bool for_crosshair)
{
    float fire_disp = GetBaseDispersion(cartridge_k);
    if (for_crosshair || !m_iBaseDispersionedBulletsCount || !m_iShotNum ||
        m_iShotNum > m_iBaseDispersionedBulletsCount)
    {
        fire_disp = inherited::GetFireDispersion(cartridge_k);
    }
    return fire_disp;
}
void CWeaponMagazined::FireBullet(const Fvector& pos, const Fvector& shot_dir, float fire_disp,
    const CCartridge& cartridge, u16 parent_id, u16 weapon_id, bool send_hit)
{
    if (m_iBaseDispersionedBulletsCount)
    {
        if (m_iShotNum <= 1)
        {
            m_fOldBulletSpeed = GetBulletSpeed();
            SetBulletSpeed(m_fBaseDispersionedBulletsSpeed);
        }
        else if (m_iShotNum > m_iBaseDispersionedBulletsCount)
        {
            SetBulletSpeed(m_fOldBulletSpeed);
        }
    }
    inherited::FireBullet(pos, shot_dir, fire_disp, cartridge, parent_id, weapon_id, send_hit, m_tracer_phase);
}
